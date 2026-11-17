"""Native-messaging host tests for Delta Downloader 2.0 (the --native-host / chrome-extension:// branch).

Runs the real exe. Every instance gets DELTA_INSTANCE_TAG=EXTTEST (its own window class and mutex, so it can never
reach the owner's Delta), DELTA_TOR_LOOPBACK=1, and LOCALAPPDATA / USERPROFILE pointed at a folder under tests\\runs,
so neither the owner's state folder nor the owner's Downloads folder is touched. All instances are closed at the end.

Usage:  python tests\\run_native_host.py [--exe PATH] [--keep]
Exe:    --exe, else DD_VALIDATION_EXE, else build\\ext-test\\DeltaDownloader.exe (never submission\\).
Output: PASS/FAIL lines, a results.json inside the run folder tests\\runs\\ext-<timestamp>\\. Exit code 1 on any failure.
"""
import argparse
import ctypes
import json
import os
import shutil
import struct
import subprocess
import sys
import time
from ctypes import wintypes
from pathlib import Path

HERE = Path(os.path.abspath(__file__)).parent
ROOT = HERE.parent
sys.path.insert(0, str(HERE))
from http_fixture import start_fixture, PAYLOAD  # noqa: E402

TAG = 'EXTTEST'
WINDOW_CLASS = 'DeltaDownloaderWindow.' + TAG
user32 = ctypes.windll.user32
user32.FindWindowW.argtypes = [wintypes.LPCWSTR, wintypes.LPCWSTR]
user32.FindWindowW.restype = wintypes.HWND
user32.PostMessageW.argtypes = [wintypes.HWND, wintypes.UINT, wintypes.WPARAM, wintypes.LPARAM]
WM_CLOSE = 0x0010

HASH_A = 'a1b2c3d4e5f60718293a4b5c6d7e8f9012345678'
HASH_B = '0123456789abcdef0123456789abcdef01234567'


def find_window():
    return user32.FindWindowW(WINDOW_CLASS, None)


def make_env(run):
    """Environment for every child: test tag, loopback torrents, and a private LOCALAPPDATA / USERPROFILE."""
    env = dict(os.environ)
    env['DELTA_INSTANCE_TAG'] = TAG
    env['DELTA_TOR_LOOPBACK'] = '1'
    env['LOCALAPPDATA'] = str(Path(run) / 'localappdata')
    env['USERPROFILE'] = str(Path(run) / 'profile')
    env.pop('DELTA_UI_DIR', None)
    (Path(run) / 'localappdata').mkdir(parents=True, exist_ok=True)
    (Path(run) / 'profile').mkdir(parents=True, exist_ok=True)
    return env


def list_processes():
    """All processes as dicts with ProcessId, Name, CommandLine (one PowerShell call)."""
    script = 'Get-CimInstance Win32_Process | Select-Object ProcessId,Name,CommandLine | ConvertTo-Json -Compress'
    out = subprocess.run(['powershell', '-NoProfile', '-Command', script], stdout=subprocess.PIPE, timeout=60).stdout.decode('utf-8', 'replace')
    data = json.loads(out or '[]')
    return data if isinstance(data, list) else [data]


def leftovers(run_root, exe):
    """Processes belonging to this run: our exe (any copy of this tag's build path) or anything whose command line names the run folder."""
    needle = str(run_root).lower()
    exe_name = str(exe).lower()
    found = []
    for process in list_processes():
        line = (process.get('CommandLine') or '').lower()
        name = (process.get('Name') or '').lower()
        if name == Path(exe).name.lower() and (needle in line or exe_name in line):
            found.append(process)
        elif name == 'msedgewebview2.exe' and needle in line:
            found.append(process)
    return found


def kill_leftovers(run_root, exe):
    for process in leftovers(run_root, exe):
        subprocess.run(['taskkill', '/F', '/T', '/PID', str(process['ProcessId'])], stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)


class Instance:
    """A running EXTTEST Delta started by this test with --state <state>."""

    def __init__(self, exe, state, env, cwd=None):
        self.exe, self.state, self.env = exe, Path(state), env
        self.process = subprocess.Popen([str(exe), '--state', str(state)], env=env, cwd=cwd)
        self.wait_window()

    def wait_window(self, timeout=40):
        end = time.monotonic() + timeout
        while time.monotonic() < end:
            if find_window():
                return
            if self.process.poll() is not None:
                raise RuntimeError('instance exited early with %s' % self.process.returncode)
            time.sleep(.2)
        raise RuntimeError('instance window did not appear')

    def close(self):
        close_window(self.process)


def close_window(process, timeout=30):
    """Closes the EXTTEST window the way the title bar does, waits for exit, and kills it if it will not go."""
    hwnd = find_window()
    if hwnd:
        user32.PostMessageW(hwnd, WM_CLOSE, 0, 0)
    try:
        process.wait(timeout=timeout)
    except subprocess.TimeoutExpired:
        process.kill()
        process.wait()
    for _ in range(50):
        if not find_window():
            break
        time.sleep(.1)


def state_text(state):
    path = Path(state) / 'downloads.bin'
    try:
        return path.read_bytes()
    except OSError:
        return b''


def in_state(state, text, timeout=15):
    """True when the saved job list holds the text (names are stored as UTF-16LE). Polls: the instance saves after an add."""
    needle = text.encode('utf-16le')
    end = time.monotonic() + timeout
    while time.monotonic() < end:
        if needle in state_text(state):
            return True
        time.sleep(.25)
    return False


def host_call(exe, env, body, state=None, origin='chrome-extension://abcdefghijklmnopabcdefghijklmnop/', frame=None, timeout=30, extra=()):
    """Sends one native message (or a raw frame) and returns (reply dict or None, exit code, seconds)."""
    arguments = [str(exe), origin] + list(extra)
    if state is not None:
        arguments += ['--state', str(state)]
    data = frame if frame is not None else struct.pack('<I', len(body)) + body
    started = time.monotonic()
    result = subprocess.run(arguments, input=data, stdout=subprocess.PIPE, stderr=subprocess.PIPE, env=env, timeout=timeout)
    elapsed = time.monotonic() - started
    out = result.stdout
    if len(out) < 4:
        return None, result.returncode, elapsed
    size = struct.unpack('<I', out[:4])[0]
    if size != len(out) - 4:
        return None, result.returncode, elapsed
    return json.loads(out[4:]), result.returncode, elapsed


def make_torrent(directory, name, content):
    """A minimal valid single-file .torrent (one piece) and its path."""
    import hashlib

    def bencode(value):
        if isinstance(value, int):
            return b'i%de' % value
        if isinstance(value, bytes):
            return b'%d:%s' % (len(value), value)
        if isinstance(value, str):
            return bencode(value.encode())
        if isinstance(value, list):
            return b'l' + b''.join(bencode(v) for v in value) + b'e'
        return b'd' + b''.join(bencode(k) + bencode(value[k]) for k in sorted(value)) + b'e'
    info = {'name': name, 'length': len(content), 'piece length': 16384, 'pieces': hashlib.sha1(content).digest()}
    meta = {'announce': 'http://127.0.0.1:9/announce', 'info': info}
    path = Path(directory) / (name + '.torrent')
    path.write_bytes(bencode(meta))
    return path


class Results:
    def __init__(self):
        self.items = []

    def add(self, name, passed, details=''):
        self.items.append({'name': name, 'result': 'PASS' if passed else 'FAIL', 'details': details})
        print(('PASS ' if passed else 'FAIL ') + name + (': ' + details if details else ''), flush=True)

    @property
    def failed(self):
        return any(i['result'] == 'FAIL' for i in self.items)


def say(reply):
    return json.dumps(reply)


def run_all(exe, run, results):
    env = make_env(run)
    exe = Path(exe)

    # ---------------------------------------------------------------- 1. framing and invalid content, nothing running
    def reject(name, body=None, frame=None, state=None):
        reply, code, seconds = host_call(exe, env, body or b'', frame=frame, state=state)
        ok = bool(reply and reply.get('ok') is False and isinstance(reply.get('message'), str) and reply['message'] and code == 1)
        started = bool(find_window())
        results.add('rejected: ' + name, ok and not started, 'reply=%s exit=%s window_started=%s %.2fs' % (say(reply), code, started, seconds))
        if started:   # a failed case must not leave an instance behind for the next one
            user32.PostMessageW(find_window(), WM_CLOSE, 0, 0)
            time.sleep(3)

    reject('zero length frame', frame=struct.pack('<I', 0))
    reject('oversized length (65537), no body', frame=struct.pack('<I', 65537))
    reject('oversized length with a body', frame=struct.pack('<I', 70000) + b'{"url":"http://127.0.0.1/a"}' + b' ' * 69970)
    reject('huge length (4 GB)', frame=struct.pack('<I', 0xFFFFFFFF) + b'{}')
    reject('truncated body', frame=struct.pack('<I', 200) + b'{"url":"http://127.0.0.1/a"}')
    reject('truncated length prefix', frame=b'\x05\x00')
    reject('empty stdin', frame=b'')
    for name, body in [
        ('empty object', b'{}'),
        ('not JSON', b'hello'),
        ('FTP scheme', b'{"url":"ftp://example.com/a"}'),
        ('javascript scheme', b'{"url":"javascript:alert(1)"}'),
        ('file scheme', b'{"url":"file:///C:/x.torrent"}'),
        ('local torrent path', b'{"url":"C:\\\\x.torrent"}'),
        ('missing brace', b'{"url":"http://127.0.0.1/a"'),
        ('trailing garbage', b'{"url":"http://127.0.0.1/a"}x'),
        ('embedded NUL', b'{"url":"http://127.0.0.1/a"}\0garbage'),
        ('escaped command quote', b'{"url":"http://127.0.0.1/a\\"b"}'),
        ('decoded quote (\\u0022)', b'{"url":"magnet:?xt=urn:btih:ab\\u0022 --state C:\\\\evil"}'),
        ('decoded NUL (\\u0000)', b'{"url":"magnet:?xt=urn:btih:ab\\u0000"}'),
        ('credentials in http link', b'{"url":"http://user:pw@127.0.0.1/a"}'),
        ('credentials in https link', b'{"url":"https://user@127.0.0.1/a"}'),
        ('magnet without question mark', b'{"url":"magnet:xt=urn:btih:ab"}'),
        ('magnet with a raw space', b'{"url":"magnet:?xt=urn:btih:ab dn=x"}'),
        ('extra property', b'{"url":"http://127.0.0.1/a","x":1}'),
    ]:
        reject(name, body)
    reject('--state value with a quote', b'{"url":"http://127.0.0.1/a"}', state='C:\\x" --y')
    reject('--state value ending in a backslash', b'{"url":"http://127.0.0.1/a"}', state='C:\\x\\')
    results.add('invalid input created no state folder', not (Path(run) / 'localappdata' / 'DeltaDownloader').exists(), '')

    # ---------------------------------------------------------------- 2. running instance receives http, https, magnet
    server = start_fixture()
    state_a = Path(run) / 'state-running'
    downloads = Path(run) / 'profile' / 'Downloads' / 'Delta Downloader'
    instance = None
    try:
        instance = Instance(exe, state_a, env)
        body = json.dumps({'url': server.url + '/handoff-http.bin'}).encode()
        reply, code, seconds = host_call(exe, env, body)
        target = downloads / 'handoff-http.bin'
        for _ in range(150):
            if target.exists() and target.read_bytes() == PAYLOAD:
                break
            time.sleep(.2)
        passed = bool(reply and reply.get('ok') is True and code == 0 and target.exists() and target.read_bytes() == PAYLOAD)
        results.add('http link: delivered to the running instance and downloaded', passed, 'reply=%s exit=%s %.2fs; file intact=%s' % (say(reply), code, seconds, target.exists() and target.read_bytes() == PAYLOAD))

        reply, code, seconds = host_call(exe, env, body)
        results.add('http link again (duplicate): refused reply, prompt', bool(reply and reply.get('ok') is False and code == 1 and seconds < 4), 'reply=%s exit=%s %.2fs' % (say(reply), code, seconds))

        body = json.dumps({'url': 'https://127.0.0.1:9/handoff-https.bin'}).encode()
        reply, code, seconds = host_call(exe, env, body)
        passed = bool(reply and reply.get('ok') is True and code == 0) and in_state(state_a, 'https://127.0.0.1:9/handoff-https.bin')
        results.add('https link: delivered and the job is in the saved list', passed, 'reply=%s exit=%s %.2fs' % (say(reply), code, seconds))

        body = json.dumps({'url': 'magnet:?xt=urn:btih:%s&dn=handoff-magnet&tr=http%%3A%%2F%%2F127.0.0.1%%3A9%%2Fannounce' % HASH_A}).encode()
        reply, code, seconds = host_call(exe, env, body)
        passed = bool(reply and reply.get('ok') is True and code == 0) and in_state(state_a, HASH_A)
        results.add('magnet link: delivered and the job is in the saved list', passed, 'reply=%s exit=%s %.2fs' % (say(reply), code, seconds))

        reply, code, seconds = host_call(exe, env, body)
        results.add('magnet link again (duplicate): refused reply', bool(reply and reply.get('ok') is False and code == 1 and seconds < 4), 'reply=%s exit=%s %.2fs' % (say(reply), code, seconds))

        body = json.dumps({'url': 'magnet:?dn=no-hash-here'}).encode()
        reply, code, seconds = host_call(exe, env, body)
        results.add('magnet without a hash: refused reply, nothing added', bool(reply and reply.get('ok') is False and code == 1) and not in_state(state_a, 'no-hash-here', timeout=1.5), 'reply=%s exit=%s' % (say(reply), code))

        body = json.dumps({'url': 'MAGNET:?xt=urn:btih:%s&dn=upper' % HASH_B}).encode()
        reply, code, seconds = host_call(exe, env, body)
        results.add('magnet with an upper-case scheme and a trailing --parent-window argument', bool(reply and reply.get('ok') is True) and in_state(state_a, HASH_B), 'reply=%s' % say(reply))
        reply2, code2, _ = host_call(exe, env, json.dumps({'url': 'magnet:?xt=urn:btih:%s&dn=x' % ('c' * 40)}).encode(), extra=['--parent-window=0'])
        results.add('Chrome-style extra argument tolerated', bool(reply2 and reply2.get('ok') is True), 'reply=%s' % say(reply2))
        results.add('one instance only', sum(1 for p in list_processes() if (p.get('Name') or '').lower() == exe.name.lower() and str(state_a).lower() in (p.get('CommandLine') or '').lower()) == 1, '')
    finally:
        if instance:
            instance.close()
        server.shutdown()
    results.add('running instance closed', not find_window(), '')

    # ---------------------------------------------------------------- 3. window exists but does not answer
    hung_code = r'''
import ctypes, sys, time
from ctypes import wintypes
u = ctypes.windll.user32
WNDPROC = ctypes.WINFUNCTYPE(ctypes.c_ssize_t, wintypes.HWND, wintypes.UINT, wintypes.WPARAM, wintypes.LPARAM)
class WNDCLASSW(ctypes.Structure):
    _fields_ = [('style', wintypes.UINT), ('lpfnWndProc', WNDPROC), ('cbClsExtra', ctypes.c_int), ('cbWndExtra', ctypes.c_int),
                ('hInstance', wintypes.HINSTANCE), ('hIcon', wintypes.HANDLE), ('hCursor', wintypes.HANDLE), ('hbrBackground', wintypes.HANDLE),
                ('lpszMenuName', wintypes.LPCWSTR), ('lpszClassName', wintypes.LPCWSTR)]
u.DefWindowProcW.argtypes = [wintypes.HWND, wintypes.UINT, wintypes.WPARAM, wintypes.LPARAM]
u.DefWindowProcW.restype = ctypes.c_ssize_t
u.CreateWindowExW.argtypes = [wintypes.DWORD, wintypes.LPCWSTR, wintypes.LPCWSTR, wintypes.DWORD, ctypes.c_int, ctypes.c_int, ctypes.c_int, ctypes.c_int, wintypes.HWND, wintypes.HANDLE, wintypes.HINSTANCE, wintypes.LPVOID]
u.CreateWindowExW.restype = wintypes.HWND
proc = WNDPROC(lambda h, m, w, l: u.DefWindowProcW(h, m, w, l))
wc = WNDCLASSW(); wc.lpfnWndProc = proc; wc.lpszClassName = sys.argv[1]
if not u.RegisterClassW(ctypes.byref(wc)): sys.exit(2)
if not u.CreateWindowExW(0, sys.argv[1], 'hung', 0, 0, 0, 10, 10, None, None, None, None): sys.exit(3)
print('ready', flush=True)
time.sleep(120)   # never reads a message: SendMessage to this window times out
'''
    hung = subprocess.Popen([sys.executable, '-c', hung_code, WINDOW_CLASS], stdout=subprocess.PIPE, env=env)
    try:
        ready = hung.stdout.readline().strip() == b'ready'
        results.add('stand-in window that never answers is up', ready and bool(find_window()), '')
        state_h = Path(run) / 'state-hung'
        body = json.dumps({'url': 'magnet:?xt=urn:btih:%s&dn=hung' % ('d' * 40)}).encode()
        reply, code, seconds = host_call(exe, env, body, state=state_h)
        time.sleep(1.0)
        started = [p for p in list_processes() if (p.get('Name') or '').lower() == exe.name.lower() and str(Path(run)).lower() in (p.get('CommandLine') or '').lower()]
        passed = bool(reply and reply.get('ok') is False and code == 1 and 'not answering' in reply.get('message', '') and not started and not state_h.exists())
        results.add('unresponsive window: "not answering" reply, no second instance, no state folder', passed, 'reply=%s exit=%s %.2fs started=%d' % (say(reply), code, seconds, len(started)))
    finally:
        hung.kill()
        hung.wait()
    for _ in range(30):
        if not find_window():
            break
        time.sleep(.2)

    # ---------------------------------------------------------------- 4. nothing running: the host starts Delta on the test's --state
    for label, url, marker, file_check in [
        ('magnet', 'magnet:?xt=urn:btih:%s&dn=started-by-host' % ('e' * 40), 'e' * 40, False),
        ('http', None, '/started-http.bin', True),
    ]:
        server = start_fixture()
        state_s = Path(run) / ('state-started-' + label)
        try:
            link = url or (server.url + '/started-http.bin')
            marker_text = marker if not file_check else link
            reply, code, seconds = host_call(exe, env, json.dumps({'url': link}).encode(), state=state_s)
            ok_reply = bool(reply and reply.get('ok') is True and 'Starting Delta' in reply.get('message', '') and code == 0)
            appeared = in_state(state_s, marker_text, timeout=40)
            file_ok = True
            if file_check:
                target = downloads / 'started-http.bin'
                for _ in range(150):
                    if target.exists() and target.read_bytes() == PAYLOAD:
                        break
                    time.sleep(.2)
                file_ok = target.exists() and target.read_bytes() == PAYLOAD
            results.add('no instance, %s link: host starts Delta on --state and the job appears' % label, ok_reply and appeared and file_ok and bool(find_window()), 'reply=%s exit=%s %.2fs job_in_state=%s file_ok=%s' % (say(reply), code, seconds, appeared, file_ok))
            hwnd_before = find_window()
            if hwnd_before:
                reply_b, _, _ = host_call(exe, env, json.dumps({'url': link}).encode(), state=state_s)
                results.add('  second message goes to that instance, not a new one', bool(reply_b and 'Starting' not in reply_b.get('message', '')), 'reply=%s' % say(reply_b))
        finally:
            started_process = [p for p in list_processes() if (p.get('Name') or '').lower() == exe.name.lower() and str(Path(run)).lower() in (p.get('CommandLine') or '').lower()]
            hwnd = find_window()
            if hwnd:
                user32.PostMessageW(hwnd, WM_CLOSE, 0, 0)
            end = time.monotonic() + 30
            while time.monotonic() < end and any(True for p in list_processes() if (p.get('Name') or '').lower() == exe.name.lower() and str(Path(run)).lower() in (p.get('CommandLine') or '').lower()):
                time.sleep(.5)
            for p in started_process:
                subprocess.run(['taskkill', '/F', '/T', '/PID', str(p['ProcessId'])], stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
            server.shutdown()
        results.add('  instance closed', not find_window(), '')


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument('--exe')
    parser.add_argument('--keep', action='store_true', help='keep the run folder')
    args = parser.parse_args()
    exe = Path(args.exe or os.environ.get('DD_VALIDATION_EXE') or ROOT / 'build' / 'ext-test' / 'DeltaDownloader.exe').resolve()
    if 'submission' in [part.lower() for part in exe.parts]:
        print('refusing to test the shipped executable under submission\\')
        return 2
    if not exe.exists():
        print('missing executable: %s (build it with build.ps1 -OutputPath ... first)' % exe)
        return 2
    if find_window():
        print('an %s instance is already running; close it first' % TAG)
        return 2
    run = ROOT / 'tests' / 'runs' / time.strftime('ext-%Y%m%d-%H%M%S')
    run.mkdir(parents=True)
    results = Results()
    try:
        run_all(exe, run, results)
    except Exception as error:  # report, then clean up
        import traceback
        traceback.print_exc()
        results.add('test run completed without an exception', False, repr(error))
    finally:
        kill_leftovers(run, exe)
        time.sleep(1)
        remaining = leftovers(run, exe)
        results.add('no process of this run left', not remaining, ', '.join('%s(%s)' % (p['Name'], p['ProcessId']) for p in remaining))
    (run / 'results.json').write_text(json.dumps(results.items, indent=2), encoding='utf-8')
    print('%d of %d passed; run folder %s' % (sum(1 for i in results.items if i['result'] == 'PASS'), len(results.items), run))
    if not args.keep and not results.failed:
        shutil.rmtree(run, ignore_errors=True)
    return 1 if results.failed else 0


if __name__ == '__main__':
    raise SystemExit(main())
