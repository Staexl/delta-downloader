"""Deterministic HTTP cases used to verify the real C transfer engine."""
import hashlib
import json
import re
import threading
import time
import sys
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer
from urllib.parse import urlparse, parse_qs

PAYLOAD = bytes(range(256)) * (4 * 1024) + b'Delta Downloader integrity fixture\n'
CHANGED = bytes(reversed(range(256))) * (4 * 1024) + b'Delta Downloader integrity fixture\n'
class Fixture(ThreadingHTTPServer):
    daemon_threads = True
    def __init__(self, address=('127.0.0.1', 0)):
        super().__init__(address, Handler)
        self.requests = []
        self.changed = False
        self.faults = set()
        self.hold = False
        self.lock = threading.Lock()
    @property
    def url(self): return f'http://127.0.0.1:{self.server_port}'
    def handle_error(self, request, client_address):
        if isinstance(sys.exc_info()[1], (ConnectionError, BrokenPipeError)):
            return
        super().handle_error(request, client_address)

class Handler(BaseHTTPRequestHandler):
    protocol_version = 'HTTP/1.1'
    def log_message(self, *_): pass
    def do_HEAD(self): self.serve(False)
    def do_GET(self): self.serve(True)
    def serve(self, body):
        endpoint = urlparse(self.path).path
        with self.server.lock:
            self.server.requests.append({'method':self.command,'path':endpoint,'range':self.headers.get('Range'),'if_range':self.headers.get('If-Range'),'time':time.monotonic()})
        if endpoint == '/404':
            self.send_response(404); self.send_header('Content-Length', '0'); self.end_headers(); return
        if endpoint == '/redirect':
            self.send_response(302); self.send_header('Location','/range'); self.send_header('Content-Length','0'); self.end_headers(); return
        if endpoint == '/headless' and not body:
            self.send_response(405); self.send_header('Content-Length','0'); self.end_headers(); return
        payload = CHANGED if endpoint == '/changing' and self.server.changed else PAYLOAD
        if endpoint == '/zero': payload = b''
        tag = '"delta-v2"' if payload is CHANGED else '"delta-v1"'
        if endpoint == '/chunked':
            self.send_response(200); self.send_header('Transfer-Encoding','chunked'); self.end_headers()
            if body:
                try:
                    for offset in range(0,len(payload),16384):
                        block=payload[offset:offset+16384]
                        self.wfile.write(f'{len(block):x}\r\n'.encode()+block+b'\r\n')
                    self.wfile.write(b'0\r\n\r\n')
                except (ConnectionError,OSError): pass
            return
        start, end = 0, len(payload)-1
        ranged = self.headers.get('Range')
        match = re.fullmatch(r'bytes=(\d+)-(\d*)',ranged or '')
        if self.headers.get('If-Range') and self.headers['If-Range'] != tag: match=None
        if endpoint in ('/plain','/ignore'): match=None
        if match and len(payload):
            start=int(match[1]); end=min(int(match[2]) if match[2] else end,end)
            if start > end:
                self.send_response(416); self.send_header('Content-Range',f'bytes */{len(payload)}'); self.send_header('Content-Length','0'); self.end_headers(); return
        self.send_response(206 if match and len(payload) else 200)
        if endpoint != '/no-validator': self.send_header('ETag',tag)
        self.send_header('Content-Type','application/octet-stream')
        if endpoint != '/plain': self.send_header('Accept-Ranges','bytes')
        self.send_header('Content-Length',str(max(0,end-start+1)))
        if match and len(payload):
            announced_start = start+1 if endpoint=='/bad-range' else start
            self.send_header('Content-Range',f'bytes {announced_start}-{end}/{len(payload)}')
        self.end_headers()
        if not body: return
        outgoing=payload[start:end+1]
        should_fault=False
        if endpoint=='/truncated':
            with self.server.lock:
                if end not in self.server.faults:
                    self.server.faults.add(end); should_fault=True
        if should_fault: outgoing=outgoing[:max(1,len(outgoing)//2)]
        try:
            if endpoint=='/hold' and self.server.hold:
                self.wfile.write(outgoing[:10000]); self.wfile.flush(); outgoing=outgoing[10000:]
                deadline=time.monotonic()+20
                while self.server.hold and time.monotonic()<deadline: time.sleep(.02)
            for offset in range(0,len(outgoing),8192):
                self.wfile.write(outgoing[offset:offset+8192]); self.wfile.flush()
                if endpoint in ('/slow','/changing'): time.sleep(.025)
            if should_fault:
                self.close_connection=True
                self.connection.shutdown(2)
        except (ConnectionError,OSError): pass

def start_fixture():
    server=Fixture()
    threading.Thread(target=server.serve_forever,daemon=True).start()
    return server

if __name__ == '__main__':
    import argparse
    parser=argparse.ArgumentParser();parser.add_argument('--port',type=int,default=18473)
    args=parser.parse_args()
    server=Fixture(('127.0.0.1',args.port))
    print(json.dumps({'url':server.url,'bytes':len(PAYLOAD),'sha256':hashlib.sha256(PAYLOAD).hexdigest()}),flush=True)
    try: server.serve_forever()
    except KeyboardInterrupt: pass
