"""Loopback HLS server for Delta Downloader's media tests (hls-test --fixture now, engine end-to-end in phase 2).

Serves master and media playlists, MPEG-TS and fMP4 segments, byte ranges, AES-128 encrypted segments with
known keys (pure-Python AES, so no package is needed), a live playlist, protected and broken streams, flaky and
slow segments, cases that need a cookie or a referrer, and a log of every request (with Cookie, Referer and
User-Agent) for checking what the engine sends.

  python hls_fixture.py                  serve on 127.0.0.1, print {"url": ...}, stop when stdin closes
  python hls_fixture.py --self-check     start, fetch and verify every case with urllib, stop
  python hls_fixture.py --run EXE ARGS   start, run EXE ARGS --fixture <url>, stop; exit code of EXE
  python hls_fixture.py --check-cookies PATH   read a cookies.txt the way yt-dlp does (see check_cookies)
Options: --port N (default: any free port), --safe-types (custom content types for every binary response, in
case a download manager such as IDM intercepts the usual ones).
Import: fixture = HlsFixture(); fixture.start(); fixture.url; fixture.requests(); fixture.reset(); fixture.stop()

Paths (all under the base URL):
  /ts/master.m3u8          muxed variants lo / hi (chosen) / audio-only; /expected/ts = hi segments
  /ts/hi/index.m3u8        media playlist with ?token= query strings on the segments
  /fmp4/index.m3u8         EXT-X-MAP and segments as byte ranges of one file; /expected/fmp4
  /aes/index.m3u8          AES-128: sequence IV, explicit IV, key rotation, METHOD=NONE; /expected/aes
  /redirect/master.m3u8    302 to /ts/master.m3u8 (relative URIs resolve against the final address)
  /separate/master.m3u8    every variant keeps its sound in an AUDIO group with URIs
  /live/index.m3u8         no EXT-X-ENDLIST, sliding media sequence
  /protected/index.m3u8    SAMPLE-AES with a FairPlay key
  /missing/index.m3u8      one segment answers 404
  /html/index.m3u8         one segment answers 200 with a web page
  /flaky/index.m3u8        every segment answers 503 twice first; /expected/flaky
  /slow/index.m3u8         256 KiB segments sent at about 128 KiB/s (pause/resume); /expected/slow
  /cookie/index.m3u8       playlist, key and segments need "Cookie: session=ok"; /expected/cookie
  /referer/index.m3u8      everything needs "Referer: http://page.test/watch"; /expected/referer
  /big/index.m3u8          20 001 segments
  /control/requests        JSON log; /control/reset; /control/outage?mode=503|drop|off (segments and keys only;
                           playlists keep answering)
"""
import json
import os
import re
import subprocess
import sys
import threading
import time
import urllib.error
import urllib.request
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer
from urllib.parse import parse_qs, urlparse

# ------------------------------------------------------------------ AES-128 (FIPS-197), CBC, PKCS#7


def _rotl8(value, shift):
    return ((value << shift) | (value >> (8 - shift))) & 0xFF


def _make_sboxes():
    sbox = [0] * 256
    p = q = 1
    while True:
        p = (p ^ (p << 1) ^ (0x1B if p & 0x80 else 0)) & 0xFF
        q ^= (q << 1) & 0xFF
        q ^= (q << 2) & 0xFF
        q ^= (q << 4) & 0xFF
        if q & 0x80:
            q ^= 0x09
        sbox[p] = q ^ _rotl8(q, 1) ^ _rotl8(q, 2) ^ _rotl8(q, 3) ^ _rotl8(q, 4) ^ 0x63
        if p == 1:
            break
    sbox[0] = 0x63
    inverse = [0] * 256
    for index, value in enumerate(sbox):
        inverse[value] = index
    return sbox, inverse


SBOX, INV_SBOX = _make_sboxes()
SHIFT = [(i % 4) + 4 * (((i // 4) + (i % 4)) % 4) for i in range(16)]
INV_SHIFT = [(i % 4) + 4 * (((i // 4) - (i % 4)) % 4) for i in range(16)]


def _xt(a):
    return ((a << 1) ^ 0x1B) & 0xFF if a & 0x80 else a << 1


def _mul(a, b):
    result = 0
    while b:
        if b & 1:
            result ^= a
        a = _xt(a)
        b >>= 1
    return result


MUL = {n: [_mul(a, n) for a in range(256)] for n in (9, 11, 13, 14)}


def _expand_key(key):
    words = list(key)
    rcon = 1
    for i in range(4, 44):
        temp = words[(i - 1) * 4:i * 4]
        if i % 4 == 0:
            temp = [SBOX[b] for b in temp[1:] + temp[:1]]
            temp[0] ^= rcon
            rcon = _xt(rcon)
        words += [words[(i - 4) * 4 + j] ^ temp[j] for j in range(4)]
    return [words[16 * r:16 * r + 16] for r in range(11)]


def _encrypt_block(round_keys, block):
    state = [b ^ k for b, k in zip(block, round_keys[0])]
    for round_index in range(1, 11):
        state = [SBOX[b] for b in state]
        state = [state[SHIFT[i]] for i in range(16)]
        if round_index != 10:
            mixed = []
            for c in range(4):
                a0, a1, a2, a3 = state[4 * c:4 * c + 4]
                mixed += [_xt(a0) ^ _xt(a1) ^ a1 ^ a2 ^ a3, a0 ^ _xt(a1) ^ _xt(a2) ^ a2 ^ a3,
                          a0 ^ a1 ^ _xt(a2) ^ _xt(a3) ^ a3, _xt(a0) ^ a0 ^ a1 ^ a2 ^ _xt(a3)]
            state = mixed
        state = [b ^ k for b, k in zip(state, round_keys[round_index])]
    return bytes(state)


def _decrypt_block(round_keys, block):
    m9, m11, m13, m14 = MUL[9], MUL[11], MUL[13], MUL[14]
    state = [b ^ k for b, k in zip(block, round_keys[10])]
    for round_index in range(9, -1, -1):
        state = [state[INV_SHIFT[i]] for i in range(16)]
        state = [INV_SBOX[b] for b in state]
        state = [b ^ k for b, k in zip(state, round_keys[round_index])]
        if round_index:
            mixed = []
            for c in range(4):
                a0, a1, a2, a3 = state[4 * c:4 * c + 4]
                mixed += [m14[a0] ^ m11[a1] ^ m13[a2] ^ m9[a3], m9[a0] ^ m14[a1] ^ m11[a2] ^ m13[a3],
                          m13[a0] ^ m9[a1] ^ m14[a2] ^ m11[a3], m11[a0] ^ m13[a1] ^ m9[a2] ^ m14[a3]]
            state = mixed
    return bytes(state)


def aes_cbc_encrypt(key, iv, data, pad=True):
    if pad:
        count = 16 - len(data) % 16
        data = data + bytes([count]) * count
    if len(data) % 16:
        raise ValueError('data is not a whole number of blocks')
    round_keys = _expand_key(key)
    out, previous = bytearray(), iv
    for i in range(0, len(data), 16):
        previous = _encrypt_block(round_keys, bytes(a ^ b for a, b in zip(data[i:i + 16], previous)))
        out += previous
    return bytes(out)


def aes_cbc_decrypt(key, iv, data, pad=True):
    if not data or len(data) % 16:
        raise ValueError('data is not a whole number of blocks')
    round_keys = _expand_key(key)
    out, previous = bytearray(), iv
    for i in range(0, len(data), 16):
        block = data[i:i + 16]
        out += bytes(a ^ b for a, b in zip(_decrypt_block(round_keys, block), previous))
        previous = block
    if pad:
        count = out[-1]
        if count < 1 or count > 16 or out[-count:] != bytes([count]) * count:
            raise ValueError('bad padding')
        del out[-count:]
    return bytes(out)


def sequence_iv(sequence):
    return sequence.to_bytes(16, 'big')

# ------------------------------------------------------------------ content


def ts_segment(variant, index, packets):
    out = bytearray()
    for p in range(packets):
        packet = bytearray(188)
        packet[0] = 0x47
        for i in range(1, 188):
            packet[i] = (variant * 97 + index * 31 + p * 7 + i) & 0xFF
        out += packet
    return bytes(out)


def box(kind, index, size):
    payload = bytes((index * 13 + i * 3) & 0xFF for i in range(size - 8))
    return size.to_bytes(4, 'big') + kind.encode() + payload


KEY_ONE = bytes.fromhex('00112233445566778899aabbccddeeff')
KEY_TWO = bytes.fromhex('2b7e151628aed2a6abf7158809cf4f3c')
KEY_COOKIE = bytes.fromhex('0f1e2d3c4b5a69788796a5b4c3d2e1f0')
IV_TWO = bytes.fromhex('0f0e0d0c0b0a09080706050403020100')
REFERER = 'http://page.test/watch'
PLAYLIST, TS, MP4, KEY, DATA = ('application/vnd.apple.mpegurl', 'video/mp2t', 'video/mp4', 'application/octet-stream',
                                'application/x-delta-test')


def media_playlist(entries, sequence=0, head='', end=True, version=3):
    lines = ['#EXTM3U', '#EXT-X-VERSION:%d' % version, '#EXT-X-TARGETDURATION:4', '#EXT-X-MEDIA-SEQUENCE:%d' % sequence]
    if end:
        lines.append('#EXT-X-PLAYLIST-TYPE:VOD')
    if head:
        lines.append(head)
    for entry in entries:
        lines.append(entry if entry.startswith('#') else '#EXTINF:4.000,\n' + entry)
    if end:
        lines.append('#EXT-X-ENDLIST')
    return ('\n'.join(lines) + '\n').encode()


class Content:
    """Every static response, built once: path -> (body, content type)."""

    def __init__(self):
        self.files, self.expected = {}, {}
        add = self.add
        hi = [ts_segment(2, i, 30 + i) for i in range(8)]
        lo = [ts_segment(1, i, 12) for i in range(6)]
        audio = [b'\xff\xf1' + bytes((i * 5 + j) & 0xFF for j in range(900)) for i in range(4)]
        for i, segment in enumerate(hi):
            add('/ts/hi/seg%d.ts' % i, segment, TS)
        for i, segment in enumerate(lo):
            add('/ts/lo/seg%d.ts' % i, segment, TS)
        for i, segment in enumerate(audio):
            add('/ts/aud/seg%d.aac' % i, segment, 'audio/aac')
        add('/ts/hi/index.m3u8', media_playlist(['seg%d.ts?token=abc%d' % (i, i) for i in range(len(hi))]), PLAYLIST)
        add('/ts/lo/index.m3u8', media_playlist(['seg%d.ts' % i for i in range(len(lo))]), PLAYLIST)
        add('/ts/aud/index.m3u8', media_playlist(['seg%d.aac' % i for i in range(len(audio))]), PLAYLIST)
        add('/ts/master.m3u8', (
            '#EXTM3U\n#EXT-X-VERSION:3\n'
            '#EXT-X-STREAM-INF:BANDWIDTH=800000,RESOLUTION=640x360,CODECS="avc1.4d401e,mp4a.40.2"\nlo/index.m3u8\n'
            '#EXT-X-STREAM-INF:BANDWIDTH=2400000,RESOLUTION=1280x720,CODECS="avc1.4d401f,mp4a.40.2"\nhi/index.m3u8?session=xyz\n'
            '#EXT-X-STREAM-INF:BANDWIDTH=64000,CODECS="mp4a.40.2"\naud/index.m3u8\n').encode(), PLAYLIST)
        self.expected['ts'] = b''.join(hi)
        self.expected['ts-lo'] = b''.join(lo)   # the 640x360 variant (a 360p or 480p limit picks it)

        init = box('ftyp', 1, 720)
        fragments = [box('moof', i, 3000 + 400 * i) for i in range(5)]
        media = init + b''.join(fragments)
        add('/fmp4/media.mp4', media, MP4)
        entries, offset = [], len(init)
        for i, fragment in enumerate(fragments):
            entries.append('#EXTINF:4.000,\n#EXT-X-BYTERANGE:%d%s\nmedia.mp4' % (len(fragment), '@%d' % offset if i in (0, 3) else ''))
            offset += len(fragment)
        add('/fmp4/index.m3u8', media_playlist(entries, head='#EXT-X-MAP:URI="media.mp4",BYTERANGE="%d@0"' % len(init), version=7), PLAYLIST)
        self.expected['fmp4'] = media

        plain = [ts_segment(3, i, 20 + i) for i in range(6)]
        for i in range(3):
            add('/aes/s%d.ts' % i, aes_cbc_encrypt(KEY_ONE, sequence_iv(100 + i), plain[i]), TS)
        for i in (3, 4):
            add('/aes/s%d.ts' % i, aes_cbc_encrypt(KEY_TWO, IV_TWO, plain[i]), TS)
        add('/aes/s5.ts', plain[5], TS)
        add('/aes/keys/one.key', KEY_ONE, KEY)
        add('/aes/keys/two.key', KEY_TWO, KEY)
        add('/aes/index.m3u8', media_playlist([
            '#EXT-X-KEY:METHOD=AES-128,URI="keys/one.key"', 's0.ts', 's1.ts', 's2.ts',
            '#EXT-X-KEY:METHOD=AES-128,URI="/aes/keys/two.key?v=2",IV=0x%s' % IV_TWO.hex().upper(), 's3.ts', 's4.ts',
            '#EXT-X-KEY:METHOD=NONE', 's5.ts'], sequence=100), PLAYLIST)
        self.expected['aes'] = b''.join(plain)

        add('/separate/master.m3u8', (
            '#EXTM3U\n#EXT-X-VERSION:4\n'
            '#EXT-X-MEDIA:TYPE=AUDIO,GROUP-ID="aud",LANGUAGE="en",NAME="English",DEFAULT=YES,AUTOSELECT=YES,URI="audio/en.m3u8"\n'
            '#EXT-X-STREAM-INF:BANDWIDTH=2000000,RESOLUTION=1280x720,CODECS="avc1.4d401f,mp4a.40.2",AUDIO="aud"\nvideo/720.m3u8\n'
            '#EXT-X-STREAM-INF:BANDWIDTH=900000,RESOLUTION=640x360,CODECS="avc1.4d401e,mp4a.40.2",AUDIO="aud"\nvideo/360.m3u8\n').encode(), PLAYLIST)
        add('/separate/video/720.m3u8', media_playlist(['/ts/hi/seg%d.ts' % i for i in range(len(hi))]), PLAYLIST)
        add('/separate/video/360.m3u8', media_playlist(['/ts/lo/seg%d.ts' % i for i in range(len(lo))]), PLAYLIST)
        add('/separate/audio/en.m3u8', media_playlist(['/ts/aud/seg%d.aac' % i for i in range(len(audio))]), PLAYLIST)
        add('/protected/index.m3u8', media_playlist([
            '#EXT-X-KEY:METHOD=SAMPLE-AES,URI="skd://fixture-key",KEYFORMAT="com.apple.streamingkeydelivery",KEYFORMATVERSIONS="1"',
            '/ts/hi/seg0.ts', '/ts/hi/seg1.ts']), PLAYLIST)
        add('/missing/index.m3u8', media_playlist(['/ts/hi/seg0.ts', 'gone.ts', '/ts/hi/seg2.ts']), PLAYLIST)
        add('/html/index.m3u8', media_playlist(['/ts/hi/seg0.ts', 'page.ts']), PLAYLIST)
        add('/html/page.ts', b'<!DOCTYPE html>\n<html><head><title>Sign in</title></head><body>Please sign in.</body></html>\n', 'text/html; charset=utf-8')

        flaky = [ts_segment(4, i, 10 + i) for i in range(4)]
        for i, segment in enumerate(flaky):
            add('/flaky/seg%d.ts' % i, segment, TS)
        add('/flaky/index.m3u8', media_playlist(['seg%d.ts' % i for i in range(len(flaky))]), PLAYLIST)
        self.expected['flaky'] = b''.join(flaky)

        slow = [bytes((i * 7 + j) & 0xFF for j in range(188)) * 1394 for i in range(6)]
        for i, segment in enumerate(slow):
            add('/slow/seg%d.ts' % i, b'\x47' + segment[1:], TS)
        add('/slow/index.m3u8', media_playlist(['seg%d.ts' % i for i in range(len(slow))]), PLAYLIST)
        self.expected['slow'] = b''.join(b'\x47' + segment[1:] for segment in slow)

        guarded = [ts_segment(5, i, 15 + i) for i in range(3)]
        for i, segment in enumerate(guarded):
            add('/cookie/seg%d.ts' % i, aes_cbc_encrypt(KEY_COOKIE, sequence_iv(i), segment), TS)
            add('/referer/seg%d.ts' % i, segment, TS)
        add('/cookie/key.bin', KEY_COOKIE, KEY)
        add('/cookie/index.m3u8', media_playlist(['#EXT-X-KEY:METHOD=AES-128,URI="key.bin"'] + ['seg%d.ts' % i for i in range(3)]), PLAYLIST)
        add('/referer/index.m3u8', media_playlist(['seg%d.ts' % i for i in range(3)]), PLAYLIST)
        self.expected['cookie'] = self.expected['referer'] = b''.join(guarded)

        add('/big/index.m3u8', media_playlist(['/ts/hi/seg%d.ts' % (i % 8) for i in range(20001)]), PLAYLIST)
        for name, value in self.expected.items():
            add('/expected/' + name, value, DATA)

    def add(self, path, body, content_type):
        self.files[path] = (body, content_type)

# ------------------------------------------------------------------ server


class Server(ThreadingHTTPServer):
    daemon_threads = True

    def handle_error(self, request, client_address):
        if isinstance(sys.exc_info()[1], (ConnectionError, BrokenPipeError, TimeoutError)):
            return
        super().handle_error(request, client_address)


class Handler(BaseHTTPRequestHandler):
    protocol_version = 'HTTP/1.1'
    server_version = 'DeltaHlsFixture/1.0'

    def log_message(self, *_):
        pass

    def do_HEAD(self):
        self.serve(False)

    def do_GET(self):
        self.serve(True)

    def reply(self, status, body=b'', content_type='text/plain; charset=utf-8', extra=None, send_body=True):
        self.send_response(status)
        self.send_header('Content-Type', content_type)
        self.send_header('Content-Length', str(len(body)))
        for name, value in (extra or {}).items():
            self.send_header(name, value)
        self.end_headers()
        if send_body and body:
            try:
                self.wfile.write(body)
            except (ConnectionError, OSError):
                pass
        return status

    def serve(self, send_body):
        fixture = self.server.fixture
        parsed = urlparse(self.path)
        path, query = parsed.path, parse_qs(parsed.query)
        entry = {'method': self.command, 'path': path, 'query': parsed.query, 'range': self.headers.get('Range'),
                 'cookie': self.headers.get('Cookie'), 'referer': self.headers.get('Referer'),
                 'userAgent': self.headers.get('User-Agent'), 'time': time.time(), 'status': None}
        # Logged when the request arrives (a slow answer finishes much later), so reset() separates runs cleanly.
        if not path.startswith('/control/'):
            fixture.log(entry)
        entry['status'] = self.route(fixture, path, query, send_body)

    def route(self, fixture, path, query, send_body):
        if path == '/control/requests':
            return self.reply(200, json.dumps(fixture.requests()).encode(), 'application/json')
        if path == '/control/reset':
            fixture.reset()
            return self.reply(200, b'ok')
        if path == '/control/outage':
            fixture.set_outage((query.get('mode') or ['off'])[0])
            return self.reply(200, b'ok')
        outage = fixture.outage
        if outage == '503' and not path.endswith('.m3u8'):
            return self.reply(503, b'outage', extra={'Retry-After': '1'})
        if outage == 'drop' and not path.endswith('.m3u8'):
            self.close_connection = True
            return 0
        if path == '/redirect/master.m3u8':
            return self.reply(302, b'', extra={'Location': '/ts/master.m3u8'}, send_body=send_body)
        if path == '/live/index.m3u8':
            sequence = int(time.time() // 4)
            return self.reply(200, media_playlist(['/ts/hi/seg%d.ts' % ((sequence + i) % 8) for i in range(3)], sequence=sequence, end=False),
                              PLAYLIST, send_body=send_body)
        if path.startswith('/cookie/') and 'session=ok' not in re.split(r';\s*', self.headers.get('Cookie') or ''):
            return self.reply(403, b'sign in first', send_body=send_body)
        if path.startswith('/referer/') and self.headers.get('Referer') != REFERER:
            return self.reply(403, b'hotlinking is not allowed', send_body=send_body)
        if path.startswith('/flaky/seg') and fixture.count(path) <= 2:
            return self.reply(503, b'busy', extra={'Retry-After': '1'}, send_body=send_body)
        found = fixture.content.files.get(path)
        if not found:
            return self.reply(404, b'not found', send_body=send_body)
        body, content_type = found
        if fixture.safe_types and content_type in (TS, MP4, KEY, 'audio/aac'):
            content_type = DATA
        start, end = 0, len(body) - 1
        ranged = self.headers.get('Range')
        if ranged:
            match = re.fullmatch(r'bytes=(\d+)-(\d*)', ranged.strip())
            if not match or int(match[1]) >= len(body) or (match[2] and int(match[2]) < int(match[1])):
                return self.reply(416, b'', extra={'Content-Range': 'bytes */%d' % len(body)}, send_body=send_body)
            start = int(match[1])
            end = min(int(match[2]), end) if match[2] else end
        part = body[start:end + 1]
        extra = {'Accept-Ranges': 'bytes'}
        status = 206 if ranged else 200
        if ranged:
            extra['Content-Range'] = 'bytes %d-%d/%d' % (start, end, len(body))
        if not path.startswith('/slow/seg'):
            return self.reply(status, part, content_type, extra, send_body)
        self.send_response(status)
        self.send_header('Content-Type', content_type)
        self.send_header('Content-Length', str(len(part)))
        for name, value in extra.items():
            self.send_header(name, value)
        self.end_headers()
        if send_body:
            try:
                for offset in range(0, len(part), 16384):
                    self.wfile.write(part[offset:offset + 16384])
                    self.wfile.flush()
                    time.sleep(0.125)
            except (ConnectionError, OSError):
                pass
        return status


class HlsFixture:
    def __init__(self, port=0, safe_types=False):
        self.content = Content()
        self.safe_types = safe_types
        self.outage = 'off'
        self._lock = threading.Lock()
        self._log, self._counts = [], {}
        self._server = Server(('127.0.0.1', port), Handler)
        self._server.fixture = self
        self._thread = None

    @property
    def url(self):
        return 'http://127.0.0.1:%d' % self._server.server_port

    def start(self):
        self._thread = threading.Thread(target=self._server.serve_forever, daemon=True)
        self._thread.start()
        return self

    def stop(self):
        self._server.shutdown()
        self._server.server_close()

    def log(self, entry):
        with self._lock:
            self._log.append(entry)

    def count(self, path):
        with self._lock:
            self._counts[path] = self._counts.get(path, 0) + 1
            return self._counts[path]

    def requests(self):
        with self._lock:
            return list(self._log)

    def reset(self):
        with self._lock:
            self._log, self._counts = [], {}
            self.outage = 'off'

    def set_outage(self, mode):
        self.outage = mode if mode in ('503', 'drop') else 'off'

    def add_folder(self, prefix, folder):
        """Serves every file of a folder under prefix (for media made by the caller, e.g. with a real ffmpeg)."""
        types = {'.m3u8': PLAYLIST, '.ts': TS, '.aac': 'audio/aac', '.mp4': MP4, '.m4s': MP4}
        for path in sorted(os.listdir(folder)):
            full = os.path.join(folder, path)
            if os.path.isfile(full):
                with open(full, 'rb') as handle:
                    self.content.add(prefix + path, handle.read(), types.get(os.path.splitext(path)[1].lower(), DATA))

    def add_file(self, path, body, content_type=DATA):
        """Serves body at path exactly as requested (percent-encoded paths stay encoded)."""
        self.content.add(path, body, content_type)

# ------------------------------------------------------------------ self-check


def _get(url, headers=None):
    request = urllib.request.Request(url, headers=headers or {})
    try:
        with urllib.request.urlopen(request, timeout=30) as response:
            return response.status, dict(response.headers), response.read()
    except urllib.error.HTTPError as error:
        return error.code, dict(error.headers), error.read()


def self_check():
    results = []

    def check(condition, name):
        results.append((bool(condition), name))
        if not condition:
            print('FAIL: ' + name)

    key = bytes(range(16))
    check(SBOX[0x00] == 0x63 and SBOX[0x01] == 0x7C and SBOX[0x53] == 0xED and INV_SBOX[0x63] == 0x00, 'AES S-box values')
    check(_encrypt_block(_expand_key(key), bytes.fromhex('00112233445566778899aabbccddeeff')).hex() == '69c4e0d86a7b0430d8cdb78070b4c55a',
          'AES-128 FIPS-197 appendix C.1 encrypt')
    check(_decrypt_block(_expand_key(key), bytes.fromhex('69c4e0d86a7b0430d8cdb78070b4c55a')).hex() == '00112233445566778899aabbccddeeff',
          'AES-128 FIPS-197 appendix C.1 decrypt')
    nist_plain = bytes.fromhex('6bc1bee22e409f96e93d7e117393172aae2d8a571e03ac9c9eb76fac45af8e51'
                               '30c81c46a35ce411e5fbc1191a0a52eff69f2445df4f9b17ad2b417be66c3710')
    nist_cipher = bytes.fromhex('7649abac8119b246cee98e9b12e9197d5086cb9b507219ee95db113a917678b2'
                                '73bed6b8e3c1743b7116e69e222295163ff1caa1681fac09120eca307586e1a7')
    iv = bytes(range(16))
    check(aes_cbc_encrypt(KEY_TWO, iv, nist_plain, pad=False) == nist_cipher, 'AES-128-CBC SP 800-38A F.2.1 encrypt')
    check(aes_cbc_decrypt(KEY_TWO, iv, nist_cipher, pad=False) == nist_plain, 'AES-128-CBC SP 800-38A F.2.2 decrypt')
    check(all(aes_cbc_decrypt(KEY_ONE, iv, aes_cbc_encrypt(KEY_ONE, iv, nist_plain[:n])) == nist_plain[:n] for n in range(34)),
          'AES-128-CBC PKCS#7 round trip, lengths 0..33')

    fixture = HlsFixture().start()
    base = fixture.url
    content = fixture.content
    try:
        status, headers, master = _get(base + '/ts/master.m3u8')
        check(status == 200 and master.startswith(b'#EXTM3U') and b'hi/index.m3u8?session=xyz' in master
              and headers.get('Content-Type') == PLAYLIST, 'ts master playlist')
        status, _, media = _get(base + '/ts/hi/index.m3u8?session=xyz')
        check(status == 200 and media.count(b'#EXTINF') == 8 and b'#EXT-X-ENDLIST' in media, 'ts media playlist')
        joined = b''.join(_get(base + '/ts/hi/seg%d.ts?token=abc%d' % (i, i))[2] for i in range(8))
        check(joined == _get(base + '/expected/ts')[2] and joined[:1] == b'\x47', 'ts segments equal /expected/ts')
        status, _, redirected = _get(base + '/redirect/master.m3u8')
        check(status == 200 and redirected == master, 'redirected master')

        playlist = _get(base + '/fmp4/index.m3u8')[2].decode()
        map_match = re.search(r'#EXT-X-MAP:URI="media.mp4",BYTERANGE="(\d+)@(\d+)"', playlist)
        pieces, previous_end = [], 0
        if map_match:
            length, offset = int(map_match[1]), int(map_match[2])
            pieces.append((offset, length))
        for match in re.finditer(r'#EXT-X-BYTERANGE:(\d+)(?:@(\d+))?', playlist):
            length = int(match[1])
            offset = int(match[2]) if match[2] else previous_end
            pieces.append((offset, length))
            previous_end = offset + length
        assembled, ranges_ok = b'', True
        for offset, length in pieces:
            status, headers, body = _get(base + '/fmp4/media.mp4', {'Range': 'bytes=%d-%d' % (offset, offset + length - 1)})
            ranges_ok = ranges_ok and status == 206 and len(body) == length and \
                headers.get('Content-Range') == 'bytes %d-%d/%d' % (offset, offset + length - 1, len(content.files['/fmp4/media.mp4'][0]))
            assembled += body
        check(map_match and len(pieces) == 6 and ranges_ok, 'fmp4 byte ranges answered with 206 and Content-Range')
        check(assembled == _get(base + '/expected/fmp4')[2], 'fmp4 init section and ranges equal /expected/fmp4')
        check(_get(base + '/fmp4/media.mp4', {'Range': 'bytes=999999-'})[0] == 416, 'range past the end: 416')

        playlist = _get(base + '/aes/index.m3u8')[2].decode()
        one, two = _get(base + '/aes/keys/one.key')[2], _get(base + '/aes/keys/two.key?v=2')[2]
        decrypted = b''
        for i in range(6):
            body = _get(base + '/aes/s%d.ts' % i)[2]
            if i < 3:
                body = aes_cbc_decrypt(one, sequence_iv(100 + i), body)
            elif i < 5:
                body = aes_cbc_decrypt(two, IV_TWO, body)
            decrypted += body
        check('IV=0x' + IV_TWO.hex().upper() in playlist and '#EXT-X-MEDIA-SEQUENCE:100' in playlist and 'METHOD=NONE' in playlist,
              'aes playlist: sequence IV, explicit IV, NONE')
        check(decrypted == _get(base + '/expected/aes')[2], 'aes segments decrypt to /expected/aes')

        separate = _get(base + '/separate/master.m3u8')[2]
        check(b'AUDIO="aud"' in separate and b'URI="audio/en.m3u8"' in separate and _get(base + '/separate/audio/en.m3u8')[0] == 200,
              'separate-audio master')
        live = _get(base + '/live/index.m3u8')[2]
        check(b'#EXT-X-MEDIA-SEQUENCE:' in live and b'#EXT-X-ENDLIST' not in live, 'live playlist has no ENDLIST')
        check(b'SAMPLE-AES' in _get(base + '/protected/index.m3u8')[2], 'protected playlist')
        check(_get(base + '/missing/gone.ts')[0] == 404, 'missing segment: 404')
        status, headers, page = _get(base + '/html/page.ts')
        check(status == 200 and page.startswith(b'<!DOCTYPE html>') and headers.get('Content-Type', '').startswith('text/html'), 'web page segment')
        check([_get(base + '/flaky/seg0.ts')[0] for _ in range(3)] == [503, 503, 200], 'flaky segment: 503, 503, then 200')
        check(_get(base + '/cookie/index.m3u8')[0] == 403 and _get(base + '/cookie/key.bin')[0] == 403, 'cookie case refuses without the cookie')
        status, _, guarded = _get(base + '/cookie/seg1.ts', {'Cookie': 'theme=dark; session=ok'})
        cookie_key = _get(base + '/cookie/key.bin', {'Cookie': 'session=ok'})[2]
        check(status == 200 and aes_cbc_decrypt(cookie_key, sequence_iv(1), guarded) == ts_segment(5, 1, 16), 'cookie case serves with the cookie')
        check(_get(base + '/referer/seg0.ts')[0] == 403 and _get(base + '/referer/seg0.ts', {'Referer': REFERER})[0] == 200, 'referer case')
        check(_get(base + '/big/index.m3u8')[2].count(b'#EXTINF') == 20001, 'big playlist: 20 001 segments')
        started = time.time()
        status, _, slow = _get(base + '/slow/seg0.ts')
        check(status == 200 and len(slow) == 188 * 1394 and time.time() - started > 1.0, 'slow segment is slow')

        _get(base + '/control/outage?mode=503')
        check(_get(base + '/ts/hi/seg0.ts')[0] == 503 and _get(base + '/ts/master.m3u8')[0] == 200, 'outage 503 hits segments only')
        _get(base + '/control/outage?mode=drop')
        try:
            _get(base + '/ts/hi/seg0.ts')
            dropped = False
        except Exception:
            dropped = True
        check(dropped, 'outage drop closes the connection')
        _get(base + '/control/outage?mode=off')
        check(_get(base + '/ts/hi/seg0.ts')[0] == 200, 'outage off')
        _get(base + '/ts/hi/seg1.ts', {'User-Agent': 'DeltaDownloader/2.1', 'Referer': REFERER, 'Cookie': 'a=b'})
        log = json.loads(_get(base + '/control/requests')[2])
        check(any(e['path'] == '/ts/hi/seg1.ts' and e['userAgent'] == 'DeltaDownloader/2.1' and e['referer'] == REFERER and e['cookie'] == 'a=b'
                  for e in log), 'request log records cookie, referrer and user agent')
        _get(base + '/control/reset')
        check(json.loads(_get(base + '/control/requests')[2]) == [] and _get(base + '/flaky/seg0.ts')[0] == 503, 'reset clears the log and counters')
    finally:
        fixture.stop()
    failed = sum(1 for ok, _ in results if not ok)
    print('hls_fixture self-check: %d checks, %d failed' % (len(results), failed))
    return 1 if failed else 0


def check_cookies(path):
    """Reads a cookies.txt the way yt-dlp does (field check, UTF-8, then MozillaCookieJar._really_load) and
    compares it with the sample list in tests/ytdlp_test.c (ytdlp-test.exe --write-cookies PATH)."""
    import http.cookiejar
    import io
    with open(path, encoding='utf-8') as handle:
        text = handle.read()
    for line in text.splitlines():
        if line.startswith('#') or not line.strip():
            continue
        fields = line.split('\t')
        if len(fields) != 7 or (fields[4] and not fields[4].isdigit()):
            print('cookies.txt: yt-dlp would skip the line %r' % line)
            return 1
    jar = http.cookiejar.MozillaCookieJar()
    jar._really_load(io.StringIO(text), path, True, True)
    found = sorted((c.domain, c.domain_specified, c.path, c.secure, c.name, c.value) for c in jar)
    expected = sorted([('example.com', False, '/', True, 'sid', 'abc123'), ('.example.com', True, '/videos', False, 'pref', 'a=b; c'),
                       ('.sub.example.org', True, '/', False, 'lang', 'été'), ('example.com', False, '/', False, 'neg', '')])
    if found != expected:
        print('cookies.txt: read %r' % found)
        return 1
    print('cookies.txt: Python MozillaCookieJar (as yt-dlp loads it) read the 4 expected cookies')
    return 0


def main(argv):
    port, safe = 0, False
    if '--port' in argv:
        port = int(argv[argv.index('--port') + 1])
    if '--safe-types' in argv:
        safe = True
    if '--self-check' in argv:
        return self_check()
    if '--check-cookies' in argv:
        return check_cookies(argv[argv.index('--check-cookies') + 1])
    if '--run' in argv:
        command = argv[argv.index('--run') + 1:]
        if not command:
            print('--run needs a program')
            return 2
        if os.path.exists(command[0]):
            command[0] = os.path.abspath(command[0])
        fixture = HlsFixture(port, safe).start()
        try:
            return subprocess.run(command + ['--fixture', fixture.url], timeout=900).returncode
        finally:
            fixture.stop()
    fixture = HlsFixture(port, safe).start()
    print(json.dumps({'url': fixture.url}), flush=True)
    try:
        sys.stdin.read()
    except KeyboardInterrupt:
        pass
    fixture.stop()
    return 0


if __name__ == '__main__':
    sys.exit(main(sys.argv[1:]))
