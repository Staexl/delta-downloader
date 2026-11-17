"""Minimal DevTools-protocol client (standard library only).

Connects to the page target of a WebView2 instance started with
WEBVIEW2_ADDITIONAL_BROWSER_ARGUMENTS=--remote-debugging-port=<port> and exchanges JSON
messages over a small WebSocket implementation (RFC 6455 client side: masked frames out,
fragmented/unmasked frames in, ping answered, close honoured).
"""
import base64
import json
import os
import socket
import struct
import threading
import time
import urllib.request


class CdpError(RuntimeError):
    pass


def http_json(port, path, timeout=2.0):
    """GET http://127.0.0.1:<port><path> without any proxy and parse the JSON reply."""
    opener = urllib.request.build_opener(urllib.request.ProxyHandler({}))
    with opener.open("http://127.0.0.1:%d%s" % (port, path), timeout=timeout) as reply:
        return json.loads(reply.read().decode("utf-8"))


def port_answers(port):
    try:
        http_json(port, "/json/version", timeout=0.5)
        return True
    except Exception:
        return False


class WebSocket:
    def __init__(self, url, timeout=10.0):
        if not url.startswith("ws://"):
            raise CdpError("unsupported WebSocket URL " + url)
        rest = url[5:]
        host_port, _, path = rest.partition("/")
        host, _, port = host_port.partition(":")
        self.sock = socket.create_connection((host, int(port or 80)), timeout=timeout)
        key = base64.b64encode(os.urandom(16)).decode("ascii")
        request = ("GET /%s HTTP/1.1\r\nHost: %s\r\nUpgrade: websocket\r\nConnection: Upgrade\r\n"
                   "Sec-WebSocket-Key: %s\r\nSec-WebSocket-Version: 13\r\n\r\n" % (path, host_port, key))
        self.sock.sendall(request.encode("ascii"))
        header = b""
        while b"\r\n\r\n" not in header:
            chunk = self.sock.recv(4096)
            if not chunk:
                raise CdpError("WebSocket handshake: connection closed")
            header += chunk
        head, _, self.buffer = header.partition(b"\r\n\r\n")
        status = head.split(b"\r\n", 1)[0]
        if b" 101 " not in status + b" ":
            raise CdpError("WebSocket handshake refused: %r" % status)
        # Every socket call is bounded: a send can never hang the suite, and the reader simply waits again
        # after a quiet period.
        self.sock.settimeout(5.0)
        self.send_lock = threading.Lock()
        self.closed = False

    def _read_exact(self, count):
        while len(self.buffer) < count:
            try:
                chunk = self.sock.recv(max(65536, count - len(self.buffer)))
            except socket.timeout:
                if self.closed:
                    raise ConnectionError("WebSocket closed locally")
                continue
            if not chunk:
                raise ConnectionError("WebSocket closed by the peer")
            self.buffer += chunk
        data, self.buffer = self.buffer[:count], self.buffer[count:]
        return data

    def send_frame(self, opcode, payload):
        header = bytearray([0x80 | opcode])
        length = len(payload)
        if length < 126:
            header.append(0x80 | length)
        elif length < 65536:
            header.append(0x80 | 126)
            header += struct.pack(">H", length)
        else:
            header.append(0x80 | 127)
            header += struct.pack(">Q", length)
        mask = os.urandom(4)
        header += mask
        masked = bytes(b ^ mask[i & 3] for i, b in enumerate(payload)) if length < 4096 else _mask_fast(payload, mask)
        with self.send_lock:
            self.sock.sendall(bytes(header) + masked)

    def send_text(self, text):
        self.send_frame(0x1, text.encode("utf-8"))

    def receive(self):
        """Returns the next complete text/binary message, or None when the socket closed."""
        message = bytearray()
        while True:
            first, second = self._read_exact(2)
            fin, opcode = first & 0x80, first & 0x0F
            length = second & 0x7F
            if length == 126:
                length = struct.unpack(">H", self._read_exact(2))[0]
            elif length == 127:
                length = struct.unpack(">Q", self._read_exact(8))[0]
            mask = self._read_exact(4) if second & 0x80 else None
            payload = self._read_exact(length) if length else b""
            if mask:
                payload = _mask_fast(payload, mask)
            if opcode == 0x8:
                self.closed = True
                return None
            if opcode == 0x9:
                self.send_frame(0xA, payload)
                continue
            if opcode == 0xA:
                continue
            message += payload
            if fin:
                return bytes(message)

    def close(self):
        if self.closed:
            return
        self.closed = True
        # Polite close frame only when no other send is in progress; never wait for one.
        if self.send_lock.acquire(timeout=2):
            try:
                self.sock.sendall(bytes([0x88, 0x80]) + os.urandom(4))
            except OSError:
                pass
            finally:
                self.send_lock.release()
        try:
            self.sock.shutdown(socket.SHUT_RDWR)
        except OSError:
            pass
        try:
            self.sock.close()
        except OSError:
            pass


def _mask_fast(payload, mask):
    # XOR with a repeated 4-byte key, using big integers for speed on large payloads.
    if not payload:
        return b""
    repeat = (mask * (len(payload) // 4 + 1))[:len(payload)]
    value = int.from_bytes(payload, "little") ^ int.from_bytes(repeat, "little")
    return value.to_bytes(len(payload), "little")


class Page:
    """One DevTools session attached to the Delta page."""

    def __init__(self, websocket_url):
        self.ws = WebSocket(websocket_url)
        self.next_id = 1
        self.pending = {}
        self.lock = threading.Lock()
        self.events = []            # every event received, in order: (time, method, params)
        self.listeners = []
        self.alive = True
        self.reader = threading.Thread(target=self._read_loop, daemon=True)
        self.reader.start()

    def _read_loop(self):
        try:
            while True:
                raw = self.ws.receive()
                if raw is None:
                    break
                message = json.loads(raw.decode("utf-8"))
                if "id" in message:
                    with self.lock:
                        waiter = self.pending.pop(message["id"], None)
                    if waiter:
                        waiter[1].append(message)
                        waiter[0].set()
                else:
                    entry = (time.monotonic(), message.get("method"), message.get("params", {}))
                    with self.lock:
                        self.events.append(entry)
                        listeners = list(self.listeners)
                    for listener in listeners:
                        try:
                            listener(*entry)
                        except Exception:
                            pass
        except (OSError, ConnectionError, ValueError):
            pass
        finally:
            self.alive = False
            with self.lock:
                waiters = list(self.pending.values())
                self.pending.clear()
            for event, box in waiters:
                event.set()

    def send(self, method, params=None, timeout=30.0):
        if not self.alive:
            raise CdpError("DevTools connection is closed (%s)" % method)
        with self.lock:
            message_id = self.next_id
            self.next_id += 1
            event, box = threading.Event(), []
            self.pending[message_id] = (event, box)
        self.ws.send_text(json.dumps({"id": message_id, "method": method, "params": params or {}}))
        if not event.wait(timeout):
            with self.lock:
                self.pending.pop(message_id, None)
            raise CdpError("DevTools call timed out: %s" % method)
        if not box:
            raise CdpError("DevTools connection closed during %s" % method)
        reply = box[0]
        if "error" in reply:
            raise CdpError("%s failed: %s" % (method, reply["error"].get("message")))
        return reply.get("result", {})

    def evaluate(self, expression, timeout=30.0, await_promise=True):
        result = self.send("Runtime.evaluate", {"expression": expression, "awaitPromise": await_promise,
                                                "returnByValue": True, "userGesture": True}, timeout=timeout)
        if "exceptionDetails" in result:
            detail = result["exceptionDetails"]
            text = detail.get("exception", {}).get("description") or detail.get("text")
            raise CdpError("page exception: %s" % text)
        return result.get("result", {}).get("value")

    def events_named(self, method, since=0.0):
        with self.lock:
            return [params for stamp, name, params in self.events if name == method and stamp >= since]

    def close(self):
        self.ws.close()
        self.reader.join(timeout=7)


def find_page(port, prefix="https://delta.app", timeout=30.0):
    """Waits for the page target and returns its description from /json/list."""
    deadline = time.monotonic() + timeout
    last_error = None
    while time.monotonic() < deadline:
        try:
            for entry in http_json(port, "/json/list"):
                if entry.get("type") == "page" and entry.get("url", "").startswith(prefix):
                    return entry
        except Exception as error:     # not listening yet
            last_error = error
        time.sleep(0.25)
    raise CdpError("no %s page on DevTools port %d (%s)" % (prefix, port, last_error))
