"""Controllable loopback file sources for the recovery tests.

A Source can be stopped (every open connection is cut and new ones are refused, like a server
that went down) and started again on the same port, optionally with different content.
"""
import random
import re
import socket
import threading
import time
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer


def make_payload(size, seed):
    return random.Random(seed).randbytes(size)


class _Handler(BaseHTTPRequestHandler):
    protocol_version = "HTTP/1.1"

    def log_message(self, *_):
        pass

    def do_HEAD(self):
        self._serve(False)

    def do_GET(self):
        self._serve(True)

    def _serve(self, body):
        source = self.server.source
        path = self.path.split("?")[0]
        ranged = self.headers.get("Range")
        with source.lock:
            source.requests.append({"method": self.command, "path": path, "range": ranged,
                                    "if_range": self.headers.get("If-Range"), "time": time.monotonic()})
        if path.startswith("/gone"):
            self._empty(404)
            return
        if path.startswith("/busy") and time.monotonic() < source.busy_until:
            self._empty(503)
            return
        payload, tag = source.payload, source.etag
        start, end = 0, len(payload) - 1
        match = re.fullmatch(r"bytes=(\d+)-(\d*)", ranged or "")
        if self.headers.get("If-Range") and self.headers["If-Range"] != tag:
            match = None
        if match:
            start = int(match[1])
            end = min(int(match[2]) if match[2] else end, end)
            if start > end:
                self.send_response(416)
                self.send_header("Content-Range", "bytes */%d" % len(payload))
                self.send_header("Content-Length", "0")
                self.end_headers()
                return
        self.send_response(206 if match else 200)
        self.send_header("ETag", tag)
        self.send_header("Accept-Ranges", "bytes")
        self.send_header("Content-Type", "application/octet-stream")
        self.send_header("Content-Length", str(end - start + 1))
        if match:
            self.send_header("Content-Range", "bytes %d-%d/%d" % (start, end, len(payload)))
        self.end_headers()
        if not body:
            return
        chunk = 8192
        pause = chunk / (source.kbps * 1024.0) if source.kbps else 0
        try:
            for offset in range(start, end + 1, chunk):
                if source.dead:
                    # Cut the transfer the way a crashed server would.
                    self.connection.shutdown(socket.SHUT_RDWR)
                    self.close_connection = True
                    return
                self.wfile.write(payload[offset:min(offset + chunk, end + 1)])
                if pause:
                    time.sleep(pause)
        except (ConnectionError, OSError):
            pass

    def _empty(self, status):
        self.send_response(status)
        self.send_header("Content-Length", "0")
        self.end_headers()


class _Server(ThreadingHTTPServer):
    daemon_threads = True
    allow_reuse_address = True

    def handle_error(self, request, client_address):
        pass


class Source:
    def __init__(self, payload, etag='"v1"', kbps=0):
        self.payload = payload
        self.etag = etag
        self.kbps = kbps
        self.port = 0
        self.dead = True
        self.busy_until = 0.0
        self.requests = []
        self.lock = threading.Lock()
        self._server = None

    def start(self):
        self._server = _Server(("127.0.0.1", self.port), _Handler)
        self._server.source = self
        self.port = self._server.server_port
        self.dead = False
        threading.Thread(target=self._server.serve_forever, daemon=True).start()
        return self

    def stop(self):
        self.dead = True
        if self._server:
            self._server.shutdown()
            self._server.server_close()
            self._server = None
        time.sleep(0.2)

    def reserve_port(self):
        """Picks a port that is free now, for a source that is never started (a dead address)."""
        probe = socket.socket()
        probe.bind(("127.0.0.1", 0))
        self.port = probe.getsockname()[1]
        probe.close()
        return self

    def url(self, path="/file.bin"):
        return "http://127.0.0.1:%d%s" % (self.port, path)

    def mark(self):
        with self.lock:
            return len(self.requests)

    def since(self, mark):
        with self.lock:
            return list(self.requests[mark:])
