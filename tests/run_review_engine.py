"""Focused backend regression tests for the review improvements and optional features."""
import hashlib
import json
import os
from pathlib import Path
import subprocess
import threading
import time
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer

ROOT = Path(__file__).resolve().parent.parent
BINARY = ROOT / 'build/review-hardening/review-engine-test.exe'
RUN = ROOT / 'tests/runs' / ('review-backend-' + time.strftime('%Y%m%d-%H%M%S'))
RUN.mkdir(parents=True)
DATA = bytes(range(256)) * 2048 + b'Delta review regression'
RECORDS = []
REQUESTS = []

class Handler(BaseHTTPRequestHandler):
    protocol_version = 'HTTP/1.1'
    def log_message(self, *args):
        pass
    def do_HEAD(self):
        self.respond(False)
    def do_GET(self):
        self.respond(True)
    def respond(self, body):
        REQUESTS.append(self.path)
        payload = b'' if '/empty' in self.path else DATA
        low, high = 0, len(payload) - 1
        status = 200
        value = self.headers.get('Range')
        if value and payload:
            low, high_text = value.removeprefix('bytes=').split('-')
            low = int(low)
            high = min(int(high_text) if high_text else len(payload) - 1, len(payload) - 1)
            status = 206
        elif value and not payload:
            status = 416
        self.send_response(status)
        self.send_header('ETag', '"review-v1"')
        if status == 206:
            self.send_header('Content-Range', f'bytes {low}-{high}/{len(payload)}')
        elif status == 416:
            self.send_header('Content-Range', 'bytes */0')
        if '/cd' in self.path:
            self.send_header('Content-Disposition', "attachment; filename=old.zip; filename*=UTF-8''%CE%94%20verified.zip")
        self.send_header('Content-Length', str(high - low + 1 if payload else 0))
        self.send_header('Connection', 'close')
        self.end_headers()
        if body and payload:
            try:
                self.wfile.write(payload[low:high + 1])
            except (ConnectionError, OSError):
                pass

def run(name, *args):
    done = subprocess.run([str(BINARY), *map(str, args)], capture_output=True, timeout=45)
    log = done.stdout.decode('utf-8', 'replace') + done.stderr.decode('utf-8', 'replace')
    (RUN / (name + '.log')).write_text(log, encoding='utf-8')
    return done.returncode, log

def record(name, passed, detail):
    RECORDS.append({'name': name, 'result': 'PASS' if passed else 'FAIL', 'details': detail})
    print(('PASS ' if passed else 'FAIL ') + name, flush=True)

def file_test(name, url, connections, hash_value, expected_connections=None, expected_name=None, prepare=False, proxy=None):
    state = RUN / (name + '-state')
    state.mkdir()
    target = state / 'download.bin' if expected_name is None else state
    target_file = target if expected_name is None else target / expected_name
    common = [state, url, target, connections, hash_value or '-']
    if proxy:
        common.append(proxy)
    if prepare:
        code, log = run(name + '-prepare', 'prepare', *common)
        if code:
            record(name, False, log)
            return
    code, log = run(name, 'resume' if prepare else 'download', *common)
    expected_data = b'' if '/empty' in url else DATA
    passed = code == 0 and target_file.exists() and target_file.read_bytes() == expected_data
    if hash_value:
        passed = passed and 'verified=1' in log
    if expected_connections:
        passed = passed and f'connections={expected_connections} ' in log
    record(name, passed, f'exit={code}; sha256={hashlib.sha256(expected_data).hexdigest()}; ' + log.strip())

server = ThreadingHTTPServer(('127.0.0.1', 0), Handler)
threading.Thread(target=server.serve_forever, daemon=True).start()
url = f'http://127.0.0.1:{server.server_port}'
try:
    code, log = run('request-timeouts', 'timeouts', RUN / 'timeouts', url + '/range')
    record('shared session and per-request timeout escalation', code == 0, log.strip())
    file_test('sha256-match-and-override', url + '/range', 2, hashlib.sha256(DATA).hexdigest(), 2)
    file_test('md5-match', url + '/range', 1, hashlib.md5(DATA).hexdigest(), 1)
    file_test('global-connection-default', url + '/range', 0, None, 6)
    file_test('empty-sha256', url + '/empty', 0, hashlib.sha256(b'').hexdigest(), 1)
    file_test('options-survive-restart', url + '/range', 3, hashlib.sha256(DATA).hexdigest(), 3, prepare=True)
    file_test('server-utf8-filename', url + '/cd', 2, None, 2, '\u0394 verified.zip')
    file_test('explicit-filename-preserved', url + '/cd', 2, None, 2)
    collision = RUN / 'server-name-collision'
    collision.mkdir()
    (collision / '\u0394 verified.zip').write_bytes(b'existing file')
    code, log = run('server-name-collision', 'download', collision / 'state', url + '/cd', collision, 2, '-')
    record('server filename preserves existing destination', code == 0 and (collision / 'cd').read_bytes() == DATA
           and (collision / '\u0394 verified.zip').read_bytes() == b'existing file', log.strip())
    mismatch = RUN / 'mismatch'
    mismatch.mkdir()
    code, log = run('hash-mismatch', 'download', mismatch, url + '/range', mismatch / 'must-not-exist.bin', 2, '0' * 64)
    record('hash mismatch prevents final commit', code == 1 and not (mismatch / 'must-not-exist.bin').exists()
           and len(list((mismatch / 'parts').glob('*.part-*'))) == 2 and 'Checksum mismatch' in log,
           f'exit={code}; final_exists={(mismatch / "must-not-exist.bin").exists()}; ' + log.strip())
    count = len(REQUESTS)
    file_test('explicit-http-proxy', 'http://delta-download.invalid/range', 2, hashlib.sha256(DATA).hexdigest(), 2, proxy=f'127.0.0.1:{server.server_port}')
    record('HTTP proxy receives absolute target requests', any(path.startswith('http://delta-download.invalid/') for path in REQUESTS[count:]), 'Proxy fixture received actual WinHTTP requests for an unresolvable target hostname.')
    legacy = RUN / 'legacy'
    written, _ = run('legacy-write', 'legacy-write', legacy)
    read, log = run('legacy-read', 'legacy-read', legacy)
    reread, second = run('legacy-reread', 'legacy-read', legacy)
    version = int.from_bytes((legacy / 'downloads.bin').read_bytes()[8:12], 'little')
    record('v3 migration and current-format reload', written == read == reread == 0 and version == 5, f'written={written}; read={read}; reread={reread}; version={version}; {log.strip()} {second.strip()}')
    trailing = RUN / 'legacy-trailing'
    run('legacy-trailing-write', 'legacy-write', trailing)
    with (trailing / 'downloads.bin').open('ab') as stream:
        stream.write(b'trailing-data')
    read, log = run('legacy-trailing-read', 'legacy-read', trailing)
    record('legacy trailing data is preserved as corrupt backup', read == 1 and bool(list(trailing.glob('downloads-corrupt-*.bin'))), log.strip())
    corrupt = RUN / 'legacy-corrupt'
    run('legacy-corrupt-write', 'legacy-write', corrupt)
    content = bytearray((corrupt / 'downloads.bin').read_bytes())
    content[-8] ^= 1
    (corrupt / 'downloads.bin').write_bytes(content)
    read, log = run('legacy-corrupt-read', 'legacy-read', corrupt)
    record('legacy corruption is preserved as backup', read == 1 and bool(list(corrupt.glob('downloads-corrupt-*.bin'))), log.strip())
finally:
    server.shutdown()
report = {'tests': RECORDS, 'run_directory': str(RUN), 'requests': len(REQUESTS)}
# evidence/review-improvements/ is the frozen record of release 1.3.0; newer runs write elsewhere.
output = Path(os.environ.get('DD_REVIEW_OUTPUT', str(ROOT / 'evidence/release-2.0/backend-tests.json')))
output.parent.mkdir(parents=True, exist_ok=True)
output.parent.mkdir(parents=True, exist_ok=True)
output.write_text(json.dumps(report, indent=2, ensure_ascii=False), encoding='utf-8')
print(str(output))
raise SystemExit(any(row['result'] != 'PASS' for row in RECORDS))
