"""Deterministic BitTorrent test swarm (Python standard library only).

Provides: bencode helpers, a torrent builder, an HTTP tracker, a UDP tracker, a fake DHT node and a seeder that
speaks the peer wire protocol (BEP 3, 10, 9) with switches for corrupt blocks, stalls, slow serving and
mid-transfer disconnects. Everything binds to 127.0.0.1 with OS assigned ports.
"""
import hashlib
import http.server
import os
import random
import socket
import socketserver
import struct
import threading
import time
import urllib.parse

BLOCK = 16384


# ----------------------------------------------------------------- bencode

def bencode(value):
    if isinstance(value, bool):
        value = int(value)
    if isinstance(value, int):
        return b"i" + str(value).encode() + b"e"
    if isinstance(value, str):
        value = value.encode("utf-8")
    if isinstance(value, (bytes, bytearray)):
        return str(len(value)).encode() + b":" + bytes(value)
    if isinstance(value, (list, tuple)):
        return b"l" + b"".join(bencode(v) for v in value) + b"e"
    if isinstance(value, dict):
        items = []
        for key, item in value.items():
            key_bytes = key.encode("utf-8") if isinstance(key, str) else key
            items.append((key_bytes, item))
        items.sort(key=lambda pair: pair[0])
        return b"d" + b"".join(bencode(k) + bencode(v) for k, v in items) + b"e"
    raise TypeError("cannot bencode %r" % type(value))


def bdecode_prefix(data, position=0):
    """Returns (value, next_position). Dictionary keys are returned as bytes."""
    lead = data[position:position + 1]
    if lead == b"i":
        end = data.index(b"e", position)
        return int(data[position + 1:end]), end + 1
    if lead == b"l":
        position += 1
        items = []
        while data[position:position + 1] != b"e":
            item, position = bdecode_prefix(data, position)
            items.append(item)
        return items, position + 1
    if lead == b"d":
        position += 1
        result = {}
        while data[position:position + 1] != b"e":
            key, position = bdecode_prefix(data, position)
            value, position = bdecode_prefix(data, position)
            result[key] = value
        return result, position + 1
    colon = data.index(b":", position)
    length = int(data[position:colon])
    start = colon + 1
    return data[start:start + length], start + length


def bdecode(data):
    value, position = bdecode_prefix(data, 0)
    if position != len(data):
        raise ValueError("trailing data")
    return value


# ---------------------------------------------------------------- torrents

class Torrent:
    def __init__(self):
        self.raw = b""
        self.info_raw = b""
        self.info_hash = b""
        self.data = b""
        self.files = []          # list of (parts, data, is_pad)
        self.name = ""
        self.piece_length = 0
        self.multi = False

    @property
    def piece_count(self):
        return (len(self.data) + self.piece_length - 1) // self.piece_length

    def piece(self, index):
        start = index * self.piece_length
        return self.data[start:start + self.piece_length]


def make_data(size, seed):
    return _fast_random(size, seed)


def _fast_random(size, seed):
    rng = random.Random(seed)
    out = bytearray()
    while len(out) < size:
        out += rng.getrandbits(8 * 4096).to_bytes(4096, "little")
    return bytes(out[:size])


def build_torrent(files, name, piece_length, announce=None, announce_list=None, multi=None, private=False,
                  extra_info=None, extra_root=None, align_pad=False):
    """files: list of (parts, data). With align_pad a BEP 47 padding file is inserted after each file so the next
    one starts on a piece boundary."""
    torrent = Torrent()
    torrent.name = name
    torrent.piece_length = piece_length
    torrent.multi = multi if multi is not None else len(files) > 1 or isinstance(files[0][0], list) and len(files[0][0]) > 1
    entries = []
    stream = bytearray()
    for index, (parts, data) in enumerate(files):
        parts = list(parts) if isinstance(parts, (list, tuple)) else [parts]
        entries.append((parts, data, False))
        stream += data
        if align_pad and index + 1 < len(files):
            gap = (-len(stream)) % piece_length
            if gap:
                entries.append(([".pad", str(gap)], bytes(gap), True))
                stream += bytes(gap)
    torrent.files = entries
    torrent.data = bytes(stream)
    pieces = b"".join(hashlib.sha1(torrent.data[i:i + piece_length]).digest()
                      for i in range(0, len(torrent.data), piece_length))
    info = {"name": name, "piece length": piece_length, "pieces": pieces}
    if torrent.multi:
        info["files"] = []
        for parts, data, is_pad in entries:
            entry = {"length": len(data), "path": parts}
            if is_pad:
                entry["attr"] = "p"
            info["files"].append(entry)
    else:
        info["length"] = len(torrent.data)
    if private:
        info["private"] = 1
    if extra_info:
        info.update(extra_info)
    root = {"info": info}
    if announce:
        root["announce"] = announce
    if announce_list:
        root["announce-list"] = announce_list
    if extra_root:
        root.update(extra_root)
    torrent.info_raw = bencode(info)
    torrent.info_hash = hashlib.sha1(torrent.info_raw).digest()
    torrent.raw = bencode(root)
    return torrent


def magnet_for(torrent, trackers=(), display_name=None):
    uri = "magnet:?xt=urn:btih:" + torrent.info_hash.hex()
    if display_name:
        uri += "&dn=" + urllib.parse.quote(display_name)
    for tracker in trackers:
        uri += "&tr=" + urllib.parse.quote(tracker, safe="")
    return uri


# ----------------------------------------------------------------- seeder

class Seeder:
    """Serves one torrent over the BitTorrent peer wire protocol."""

    def __init__(self, torrent, port=0, ext=True, serve_metadata=True, corrupt_blocks=None, slow_ms=0,
                 stall_after_blocks=None, stall_seconds=0, disconnect_after_blocks=None, bind_host="127.0.0.1"):
        self.torrent = torrent
        self.port = port
        self.bind_host = bind_host
        self.ext = ext
        self.serve_metadata = serve_metadata
        self.corrupt_remaining = set(corrupt_blocks or [])
        self.corrupt_served = []
        self.slow_ms = slow_ms
        self.stall_after_blocks = stall_after_blocks
        self.stall_seconds = stall_seconds
        self.disconnect_after_blocks = disconnect_after_blocks
        self.lock = threading.Lock()
        self.bytes_served = 0
        self.blocks_served = 0
        self.requests = []
        self.connections = 0
        self.handshakes = 0
        self.metadata_pieces_served = 0
        self.stalled = False
        self.disconnected = False
        self.listener = None
        self.sockets = []
        self.running = False
        self.thread = None

    def start(self):
        listener = socket.socket(socket.AF_INET, socket.SOCK_STREAM)
        listener.setsockopt(socket.SOL_SOCKET, socket.SO_REUSEADDR, 1)
        listener.bind((self.bind_host, self.port))
        listener.listen(16)
        listener.settimeout(0.2)
        self.port = listener.getsockname()[1]
        self.listener = listener
        self.running = True
        self.thread = threading.Thread(target=self._accept_loop, daemon=True)
        self.thread.start()
        return self.port

    def stop(self):
        self.running = False
        if self.listener is not None:
            try:
                self.listener.close()
            except OSError:
                pass
            self.listener = None
        with self.lock:
            sockets = list(self.sockets)
            self.sockets = []
        for sock in sockets:
            try:
                sock.shutdown(socket.SHUT_RDWR)
            except OSError:
                pass
            try:
                sock.close()
            except OSError:
                pass
        if self.thread is not None:
            self.thread.join(timeout=2)
            self.thread = None

    def _accept_loop(self):
        listener = self.listener
        while self.running:
            try:
                connection, _ = listener.accept()
            except socket.timeout:
                continue
            except OSError:
                return
            with self.lock:
                self.sockets.append(connection)
                self.connections += 1
            threading.Thread(target=self._serve, args=(connection,), daemon=True).start()

    @staticmethod
    def _read_exact(sock, count):
        data = b""
        while len(data) < count:
            chunk = sock.recv(count - len(data))
            if not chunk:
                raise ConnectionError("closed")
            data += chunk
        return data

    def _send_message(self, sock, message_id, payload=b""):
        sock.sendall(struct.pack(">IB", len(payload) + 1, message_id) + payload)

    def _serve(self, sock):
        try:
            sock.settimeout(60)
            handshake = self._read_exact(sock, 68)
            if handshake[1:20] != b"BitTorrent protocol" or handshake[28:48] != self.torrent.info_hash:
                return
            with self.lock:
                self.handshakes += 1
            remote_ext = bool(handshake[25] & 0x10) and self.ext
            reserved = bytearray(8)
            if self.ext:
                reserved[5] |= 0x10
            sock.sendall(b"\x13BitTorrent protocol" + bytes(reserved) + self.torrent.info_hash +
                         b"-FX0001-" + bytes(random.Random(self.port).getrandbits(8) for _ in range(12)))
            remote_md_id = 0
            if remote_ext:
                hello = {"m": {"ut_metadata": 3}, "p": self.port, "v": "FixtureSeeder 1.0", "reqq": 64}
                if self.serve_metadata:
                    hello["metadata_size"] = len(self.torrent.info_raw)
                self._send_message(sock, 20, b"\x00" + bencode(hello))
            count = self.torrent.piece_count
            bits = bytearray((count + 7) // 8)
            for index in range(count):
                bits[index >> 3] |= 0x80 >> (index & 7)
            self._send_message(sock, 5, bytes(bits))
            while self.running:
                header = self._read_exact(sock, 4)
                length = struct.unpack(">I", header)[0]
                if length == 0:
                    continue
                body = self._read_exact(sock, length)
                message_id = body[0]
                payload = body[1:]
                if message_id == 2:
                    self._send_message(sock, 1)
                elif message_id == 6:
                    piece, begin, size = struct.unpack(">III", payload)
                    if not self._serve_block(sock, piece, begin, size):
                        return
                elif message_id == 20:
                    ext_id = payload[0]
                    if ext_id == 0:
                        try:
                            remote = bdecode(payload[1:])
                            remote_md_id = remote.get(b"m", {}).get(b"ut_metadata", 0)
                        except Exception:
                            remote_md_id = 0
                    elif ext_id == 3 and self.serve_metadata and remote_md_id:
                        message, end = bdecode_prefix(payload, 1)
                        if message.get(b"msg_type") == 0:
                            self._serve_metadata(sock, remote_md_id, message[b"piece"])
        except (ConnectionError, OSError, socket.timeout):
            pass
        finally:
            try:
                sock.close()
            except OSError:
                pass
            with self.lock:
                if sock in self.sockets:
                    self.sockets.remove(sock)

    def _serve_block(self, sock, piece, begin, size):
        data = self.torrent.data
        start = piece * self.torrent.piece_length + begin
        chunk = data[start:start + size]
        with self.lock:
            self.requests.append((piece, begin))
            if self.disconnect_after_blocks is not None and not self.disconnected \
                    and self.blocks_served >= self.disconnect_after_blocks:
                self.disconnected = True
                return False
            do_stall = (self.stall_after_blocks is not None and not self.stalled
                        and self.blocks_served >= self.stall_after_blocks)
            if do_stall:
                self.stalled = True
            key = (piece, begin // BLOCK)
            if key in self.corrupt_remaining:
                self.corrupt_remaining.discard(key)
                self.corrupt_served.append(key)
                chunk = bytes([chunk[0] ^ 0xFF]) + chunk[1:]
            self.blocks_served += 1
            self.bytes_served += len(chunk)
        if do_stall:
            time.sleep(self.stall_seconds)
        if self.slow_ms:
            time.sleep(self.slow_ms / 1000.0)
        self._send_message(sock, 7, struct.pack(">II", piece, begin) + chunk)
        return True

    def _serve_metadata(self, sock, remote_id, piece):
        info = self.torrent.info_raw
        offset = piece * BLOCK
        if offset >= len(info):
            body = bencode({"msg_type": 2, "piece": piece})
        else:
            chunk = info[offset:offset + BLOCK]
            body = bencode({"msg_type": 1, "piece": piece, "total_size": len(info)}) + chunk
            with self.lock:
                self.metadata_pieces_served += 1
        self._send_message(sock, 20, bytes([remote_id]) + body)


# --------------------------------------------------------- trackers & DHT

def compact_peers(peers):
    return b"".join(socket.inet_aton(ip) + struct.pack(">H", port) for ip, port in peers)


class _TrackerHandler(http.server.BaseHTTPRequestHandler):
    def log_message(self, *args):
        pass

    def do_GET(self):
        tracker = self.server.tracker
        query = urllib.parse.urlparse(self.path)
        params = urllib.parse.parse_qs(query.query, encoding="latin-1")
        with tracker.lock:
            tracker.announces.append({k: v[0] for k, v in params.items()})
        if tracker.event_delay and params.get("event", [""])[0] in ("completed", "stopped"):
            time.sleep(tracker.event_delay)
        if tracker.fail_message:
            body = bencode({"failure reason": tracker.fail_message})
        else:
            body = bencode({"interval": 60, "peers": compact_peers(tracker.peers)})
        try:
            self.send_response(200)
            self.send_header("Content-Length", str(len(body)))
            self.end_headers()
            self.wfile.write(body)
        except OSError:
            pass                                # the client gave up waiting (delayed answers): not an error here


class HttpTracker:
    def __init__(self, peers=(), fail_message=None, event_delay=0.0):
        self.peers = list(peers)
        self.fail_message = fail_message
        self.event_delay = event_delay      # seconds to hold the answer to "completed" / "stopped" announces
        self.announces = []
        self.lock = threading.Lock()
        self.server = None

    def start(self):
        class Server(socketserver.ThreadingMixIn, http.server.HTTPServer):
            daemon_threads = True
        self.server = Server(("127.0.0.1", 0), _TrackerHandler)
        self.server.tracker = self
        self.port = self.server.server_address[1]
        threading.Thread(target=self.server.serve_forever, daemon=True).start()
        return self.port

    @property
    def url(self):
        return "http://127.0.0.1:%d/announce" % self.port

    def events(self):
        with self.lock:
            return [a.get("event", "") for a in self.announces]

    def stop(self):
        if self.server is not None:
            self.server.shutdown()
            self.server.server_close()
            self.server = None


class UdpTracker:
    def __init__(self, peers=()):
        self.peers = list(peers)
        self.announces = []
        self.connections = {}
        self.lock = threading.Lock()
        self.running = False

    def start(self):
        self.sock = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
        self.sock.bind(("127.0.0.1", 0))
        self.sock.settimeout(0.2)
        self.port = self.sock.getsockname()[1]
        self.running = True
        self.thread = threading.Thread(target=self._loop, daemon=True)
        self.thread.start()
        return self.port

    @property
    def url(self):
        return "udp://127.0.0.1:%d/announce" % self.port

    def _loop(self):
        while self.running:
            try:
                packet, address = self.sock.recvfrom(2048)
            except (socket.timeout, ConnectionResetError):
                continue
            except OSError:
                return
            if len(packet) >= 16 and struct.unpack(">Q", packet[:8])[0] == 0x41727101980 \
                    and struct.unpack(">I", packet[8:12])[0] == 0:
                transaction = packet[12:16]
                connection_id = random.getrandbits(63)
                self.connections[connection_id] = time.time()
                self.sock.sendto(struct.pack(">I", 0) + transaction + struct.pack(">Q", connection_id), address)
            elif len(packet) >= 98 and struct.unpack(">I", packet[8:12])[0] == 1:
                connection_id = struct.unpack(">Q", packet[:8])[0]
                transaction = packet[12:16]
                if connection_id not in self.connections:
                    self.sock.sendto(struct.pack(">I", 3) + transaction + b"bad connection id", address)
                    continue
                event = struct.unpack(">I", packet[80:84])[0]
                with self.lock:
                    self.announces.append({"event": event, "info_hash": packet[16:36]})
                reply = struct.pack(">I", 1) + transaction + struct.pack(">III", 60, 0, 1) + compact_peers(self.peers)
                self.sock.sendto(reply, address)

    def events(self):
        with self.lock:
            return [a["event"] for a in self.announces]

    def stop(self):
        self.running = False
        try:
            self.sock.close()
        except OSError:
            pass
        self.thread.join(timeout=2)


class FakeDht:
    """A minimal DHT node: answers every get_peers with the configured peer list and find_node with no nodes."""

    def __init__(self, peers=()):
        self.peers = list(peers)
        self.queries = []
        self.bad_packets = []
        self.node_id = os.urandom(20)
        self.running = False

    def start(self):
        self.sock = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
        self.sock.bind(("127.0.0.1", 0))
        self.sock.settimeout(0.2)
        self.port = self.sock.getsockname()[1]
        self.running = True
        self.thread = threading.Thread(target=self._loop, daemon=True)
        self.thread.start()
        return self.port

    def _loop(self):
        while self.running:
            try:
                packet, address = self.sock.recvfrom(2048)
            except (socket.timeout, ConnectionResetError):
                continue
            except OSError:
                return
            try:
                message = bdecode(packet)
                kind = message.get(b"q")
                transaction = message[b"t"]
            except Exception:
                self.bad_packets.append(packet)
                continue
            self.queries.append(kind)
            reply = {b"id": self.node_id}
            if kind == b"get_peers":
                reply[b"token"] = b"tok12345"
                reply[b"values"] = [socket.inet_aton(ip) + struct.pack(">H", port) for ip, port in self.peers]
            elif kind == b"find_node":
                reply[b"nodes"] = b""
            elif kind == b"announce_peer":
                pass
            self.sock.sendto(bencode({b"t": transaction, b"y": b"r", b"r": reply}), address)

    def stop(self):
        self.running = False
        try:
            self.sock.close()
        except OSError:
            pass
        self.thread.join(timeout=2)
