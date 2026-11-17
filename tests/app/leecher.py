"""A minimal BitTorrent leecher (standard library only) used to download from Delta while it seeds.

It connects to Delta's incoming port, speaks the plain peer wire protocol (no extensions), requests
every block of the torrent, checks each piece against the torrent's SHA-1 and reports what it got.
"""
import hashlib
import os
import socket
import struct
import time

BLOCK = 16384


class LeechResult:
    def __init__(self):
        self.handshake = False
        self.unchoked = False
        self.bytes = 0
        self.verified = 0
        self.bad = 0
        self.complete = False
        self.error = ""
        self.seconds = 0.0

    def __repr__(self):
        return ("handshake=%s unchoked=%s bytes=%d verified=%d bad=%d complete=%s error=%r %.1fs"
                % (self.handshake, self.unchoked, self.bytes, self.verified, self.bad, self.complete, self.error, self.seconds))


def _read_exact(sock, count):
    data = b""
    while len(data) < count:
        chunk = sock.recv(count - len(data))
        if not chunk:
            raise ConnectionError("closed by the peer")
        data += chunk
    return data


def leech(host, port, torrent, timeout=60.0, pipeline=16):
    """torrent: a torrent_fixture.Torrent (its data is the reference for every piece)."""
    result = LeechResult()
    started = time.monotonic()
    deadline = started + timeout
    count = torrent.piece_count
    lengths = [len(torrent.piece(index)) for index in range(count)]
    remote = set()
    pieces = {index: bytearray(lengths[index]) for index in range(count)}
    missing = {index: set(range(0, lengths[index], BLOCK)) for index in range(count)}
    queue = [(index, begin) for index in range(count) for begin in range(0, lengths[index], BLOCK)]
    outstanding = set()
    sock = None
    try:
        sock = socket.create_connection((host, port), timeout=10)
        sock.settimeout(1.0)
        peer_id = b"-PY0001-" + os.urandom(12)
        sock.sendall(b"\x13BitTorrent protocol" + bytes(8) + torrent.info_hash + peer_id)
        sock.settimeout(10)
        answer = _read_exact(sock, 68)
        if answer[1:20] != b"BitTorrent protocol" or answer[28:48] != torrent.info_hash:
            result.error = "wrong handshake"
            return result
        result.handshake = True
        sock.sendall(struct.pack(">IB", 1, 2))                  # interested
        sock.settimeout(0.5)
        buffer = b""
        while time.monotonic() < deadline and any(missing.values()):
            if result.unchoked:
                while len(outstanding) < pipeline and queue:
                    index, begin = queue.pop(0)
                    if index not in remote:
                        queue.append((index, begin))
                        if all(i not in remote for i, _ in queue):
                            break
                        continue
                    size = min(BLOCK, lengths[index] - begin)
                    sock.sendall(struct.pack(">IBIII", 13, 6, index, begin, size))
                    outstanding.add((index, begin))
            try:
                chunk = sock.recv(65536)
                if not chunk:
                    raise ConnectionError("closed by the peer")
                buffer += chunk
            except socket.timeout:
                continue
            while len(buffer) >= 4:
                length = struct.unpack(">I", buffer[:4])[0]
                if len(buffer) < 4 + length:
                    break
                message, buffer = buffer[4:4 + length], buffer[4 + length:]
                if not message:
                    continue                                    # keep-alive
                kind, payload = message[0], message[1:]
                if kind == 0:                                   # choke: ask again after unchoke
                    result.unchoked = False
                    queue[:0] = sorted(outstanding)
                    outstanding.clear()
                elif kind == 1:
                    result.unchoked = True
                elif kind == 4:
                    remote.add(struct.unpack(">I", payload[:4])[0])
                elif kind == 5:
                    for index in range(count):
                        if payload[index >> 3] & (0x80 >> (index & 7)):
                            remote.add(index)
                elif kind == 7:
                    index, begin = struct.unpack(">II", payload[:8])
                    block = payload[8:]
                    outstanding.discard((index, begin))
                    if index in pieces and begin in missing[index]:
                        pieces[index][begin:begin + len(block)] = block
                        missing[index].discard(begin)
                        result.bytes += len(block)
                        if not missing[index]:
                            if hashlib.sha1(bytes(pieces[index])).digest() == hashlib.sha1(torrent.piece(index)).digest():
                                result.verified += 1
                            else:
                                result.bad += 1
        result.complete = result.verified == count and not result.bad
        if not result.complete and not result.error:
            result.error = "timed out with %d of %d pieces" % (result.verified, count)
    except (OSError, ConnectionError) as error:
        result.complete = result.verified == count and not result.bad
        if not result.complete:
            result.error = str(error) or error.__class__.__name__
    finally:
        result.seconds = time.monotonic() - started
        if sock is not None:
            try:
                sock.close()
            except OSError:
                pass
    return result
