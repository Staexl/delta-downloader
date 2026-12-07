"""Native-messaging host tests for Delta Downloader 2.1 (the --native-host / chrome-extension:// branch): protocol v2 of
docs\\GRABBERS_2.1.md sections 1 and 2, and the 2.0 protocol-1 requests ({"url": ...}) it still serves.

Runs the real exe. Every instance gets DELTA_INSTANCE_TAG=<tag> (its own window class and mutex, so it can never
reach the owner's Delta), DELTA_TOR_LOOPBACK=1, and LOCALAPPDATA / USERPROFILE pointed at a folder under tests\\runs,
so neither the owner's state folder nor the owner's Downloads folder is touched. All instances are closed at the end.
The tag is EXTTEST unless DD_TEST_TAG names another one (run_open_mode.py takes it from here too).

Changes from the 2.0 suite, all deliberate in the 2.1 contract: frames up to 262144 bytes are accepted (the oversized
cases use 262145), an extra member of a protocol-1 request is ignored (that case now expects the link to be added),
a started Delta gets the link through WM_COPYDATA, so its reply is code "started" after the window took it.

Usage:  python tests\\run_native_host.py [--exe PATH] [--keep]
Exe:    --exe, else DD_VALIDATION_EXE, else build\\ext-test\\DeltaDownloader.exe (never submission\\).
Output: PASS/FAIL lines, a results.json inside the run folder tests\\runs\\ext-<timestamp>\\. Exit code 1 on any failure.
"""
import argparse
import ctypes
import json
import os
import re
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

VERSION = re.search(r'#define DD_VERSION_TEXT "([^"]+)"', (ROOT / 'src' / 'delta.h').read_text(encoding='utf-8')).group(1)

TAG = ''.join(c if c.isascii() and c.isalnum() else '_' for c in (os.environ.get('DD_TEST_TAG') or 'EXTTEST')[:23])
WINDOW_CLASS = 'DeltaDownloaderWindow.' + TAG
user32 = ctypes.windll.user32
user32.FindWindowW.argtypes = [wintypes.LPCWSTR, wintypes.LPCWSTR]
user32.FindWindowW.restype = wintypes.HWND
user32.PostMessageW.argtypes = [wintypes.HWND, wintypes.UINT, wintypes.WPARAM, wintypes.LPARAM]
user32.ShowWindow.argtypes = [wintypes.HWND, ctypes.c_int]
user32.IsIconic.argtypes = [wintypes.HWND]
WM_CLOSE = 0x0010
SW_MINIMIZE = 6

HASH_A = 'a1b2c3d4e5f60718293a4b5c6d7e8f9012345678'
HASH_B = '0123456789abcdef0123456789abcdef01234567'
AGENT = 'Mozilla/5.0 (Windows NT 10.0; Win64; x64) GrabTest/2.1'
SECRET = 'cookie-value-never-on-a-command-line'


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
    # The test-only tool overrides replace the whole lookup: pointing them at a missing file makes ping report
    # "no yt-dlp, no ffmpeg" whatever this PC has installed (its PATH holds the real WinGet package folders).
    env['DELTA_YTDLP'] = str(Path(run) / 'no-such-tool' / 'yt-dlp.exe')
    env['DELTA_FFMPEG'] = str(Path(run) / 'no-such-tool' / 'ffmpeg.exe')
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
    """A running Delta of this tag, started by this test with --state <state> (minimized and inactive if asked)."""

    def __init__(self, exe, state, env, cwd=None, minimized=False):
        self.exe, self.state, self.env = exe, Path(state), env
        startup = None
        if minimized:
            startup = subprocess.STARTUPINFO()
            startup.dwFlags |= subprocess.STARTF_USESHOWWINDOW
            startup.wShowWindow = 7   # SW_SHOWMINNOACTIVE: Delta's first ShowWindow uses it (SW_SHOWDEFAULT)
        self.process = subprocess.Popen([str(exe), '--state', str(state)], env=env, cwd=cwd, startupinfo=startup)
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
    """Closes the test window the way the title bar does, waits for exit, and kills it if it will not go."""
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


def host_call(exe, env, body, state=None, origin='chrome-extension://abcdefghijklmnopabcdefghijklmnop/', frame=None, timeout=60, extra=()):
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


def v2(url, **members):
    body = {'v': 2, 'url': url}
    body.update(members)
    return json.dumps(body).encode()


def our_processes(exe, run):
    return [p for p in list_processes() if (p.get('Name') or '').lower() == Path(exe).name.lower() and str(Path(run)).lower() in (p.get('CommandLine') or '').lower()]


def wait_file(path, timeout=40):
    end = time.monotonic() + timeout
    while time.monotonic() < end:
        if path.exists() and path.read_bytes() == PAYLOAD:
            return True
        time.sleep(.2)
    return False


def close_started(exe, run):
    """Closes a Delta this host started (its window, else its process) and waits until it is gone."""
    started_process = our_processes(exe, run)
    hwnd = find_window()
    if hwnd:
        user32.PostMessageW(hwnd, WM_CLOSE, 0, 0)
    end = time.monotonic() + 30
    while time.monotonic() < end and our_processes(exe, run):
        time.sleep(.5)
    for p in started_process:
        subprocess.run(['taskkill', '/F', '/T', '/PID', str(p['ProcessId'])], stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)


def run_all(exe, run, results):
    env = make_env(run)
    exe = Path(exe)

    # ---------------------------------------------------------------- 1. framing and invalid content, nothing running
    def reject(name, body=None, frame=None, state=None):
        reply, code, seconds = host_call(exe, env, body or b'', frame=frame, state=state)
        ok = bool(reply and reply.get('ok') is False and reply.get('code') == 'invalid' and isinstance(reply.get('message'), str) and reply['message'] and code == 1)
        started = bool(find_window())
        results.add('rejected: ' + name, ok and not started, 'reply=%s exit=%s window_started=%s %.2fs' % (say(reply), code, started, seconds))
        if started:   # a failed case must not leave an instance behind for the next one
            user32.PostMessageW(find_window(), WM_CLOSE, 0, 0)
            time.sleep(3)

    reject('zero length frame', frame=struct.pack('<I', 0))
    reject('length 65537 without its body (within the 2.1 limit, truncated)', frame=struct.pack('<I', 65537))
    reject('oversized length (262145), no body', frame=struct.pack('<I', 262145))
    reject('oversized length (262145) with a body', frame=struct.pack('<I', 262145) + b'{"url":"http://127.0.0.1/a"}' + b' ' * 262117)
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
        ('two url members', b'{"url":"http://127.0.0.1/a","url":"http://127.0.0.1/b"}'),
        # protocol 2
        ('v2: version 3', b'{"v":3,"url":"http://127.0.0.1/a"}'),
        ('v2: version as a string', b'{"v":"2","url":"http://127.0.0.1/a"}'),
        ('v2: add without a link', b'{"v":2,"action":"add"}'),
        ('v2: unknown action', b'{"v":2,"action":"remove","url":"http://127.0.0.1/a"}'),
        ('v2: hls with a magnet', b'{"v":2,"kind":"hls","url":"magnet:?xt=urn:btih:ab"}'),
        ('v2: referrer not http(s)', v2('http://127.0.0.1/a', referrer='ftp://127.0.0.1/')),
        ('v2: empty referrer', v2('http://127.0.0.1/a', referrer='')),
        ('v2: user agent with CR LF', v2('http://127.0.0.1/a', userAgent='Mozilla\r\nX-Evil: 1')),
        ('v2: empty file name', v2('http://127.0.0.1/a', filename='')),
        ('v2: cookie with a semicolon in its value', v2('http://127.0.0.1/a', cookies=[{'name': 'a', 'value': 'b;c', 'domain': '127.0.0.1'}])),
        ('v2: cookie without a domain', v2('http://127.0.0.1/a', cookies=[{'name': 'a', 'value': 'b'}])),
        ('v2: cookies not a list', v2('http://127.0.0.1/a', cookies={'name': 'a'})),
        ('v2: 301 cookies', v2('http://127.0.0.1/a', cookies=[{'name': 'c%d' % i, 'value': 'v', 'domain': '127.0.0.1'} for i in range(301)])),
        ('v2: torrent file, relative path', v2('x.torrent', kind='torrent-file')),
        ('v2: torrent file that does not exist', v2(str(Path(run) / 'missing.torrent'), kind='torrent-file')),
        ('v2: size negative', v2('http://127.0.0.1/a', size=-1)),
        ('v2: source unknown', v2('http://127.0.0.1/a', source='sidebar')),
        ('v2: lone surrogate escape', b'{"v":2,"url":"http://127.0.0.1/a","title":"\\ud800"}'),
        ('v2: invalid UTF-8', b'{"v":2,"url":"http://127.0.0.1/a","title":"\xc0\xaf"}'),
    ]:
        reject(name, body)
    reject('--state value with a quote', b'{"url":"http://127.0.0.1/a"}', state='C:\\x" --y')
    reject('--state value ending in a backslash', b'{"url":"http://127.0.0.1/a"}', state='C:\\x\\')
    results.add('invalid input created no state folder', not (Path(run) / 'localappdata' / 'DeltaDownloader').exists(), '')

    # ---------------------------------------------------------------- 2. ping, answered by the host alone
    reply, code, seconds = host_call(exe, env, b'{"v":2,"action":"ping"}')
    pong = bool(reply and reply.get('ok') is True and reply.get('code') == 'pong' and reply.get('message') == 'Delta ' + VERSION
                and reply.get('version') == VERSION and reply.get('running') is False and reply.get('tools') == {'ytdlp': False, 'ffmpeg': False} and code == 0)
    results.add('ping with Delta closed: pong, running false, nothing started', pong and not find_window() and not our_processes(exe, run)
                and not (Path(run) / 'localappdata' / 'DeltaDownloader').exists(), 'reply=%s exit=%s %.2fs' % (say(reply), code, seconds))

    # ---------------------------------------------------------------- 3. running instance receives http, https, magnet and v2 requests
    server = start_fixture()
    state_a = Path(run) / 'state-running'
    downloads = Path(run) / 'profile' / 'Downloads' / 'Delta Downloader'
    instance = None
    try:
        instance = Instance(exe, state_a, env)
        body = json.dumps({'url': server.url + '/handoff-http.bin'}).encode()
        reply, code, seconds = host_call(exe, env, body)
        target = downloads / 'handoff-http.bin'
        file_ok = wait_file(target, 30)
        passed = bool(reply and reply.get('ok') is True and reply.get('code') == 'added' and code == 0 and file_ok)
        results.add('http link: delivered to the running instance and downloaded', passed, 'reply=%s exit=%s %.2fs; file intact=%s' % (say(reply), code, seconds, file_ok))

        reply, code, seconds = host_call(exe, env, body)
        results.add('http link again (duplicate): refused reply, prompt', bool(reply and reply.get('ok') is False and reply.get('code') == 'refused' and code == 1 and seconds < 4), 'reply=%s exit=%s %.2fs' % (say(reply), code, seconds))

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
        results.add('magnet without a hash: refused reply, nothing added', bool(reply and reply.get('ok') is False and reply.get('code') == 'refused' and code == 1) and not in_state(state_a, 'no-hash-here', timeout=1.5), 'reply=%s exit=%s' % (say(reply), code))

        body = json.dumps({'url': 'MAGNET:?xt=urn:btih:%s&dn=upper' % HASH_B}).encode()
        reply, code, seconds = host_call(exe, env, body)
        results.add('magnet with an upper-case scheme and a trailing --parent-window argument', bool(reply and reply.get('ok') is True) and in_state(state_a, HASH_B), 'reply=%s' % say(reply))
        reply2, code2, _ = host_call(exe, env, json.dumps({'url': 'magnet:?xt=urn:btih:%s&dn=x' % ('c' * 40)}).encode(), extra=['--parent-window=0'])
        results.add('Chrome-style extra argument tolerated', bool(reply2 and reply2.get('ok') is True), 'reply=%s' % say(reply2))

        reply, code, _ = host_call(exe, env, json.dumps({'url': server.url + '/extra-member.bin', 'x': 1}).encode())
        results.add('protocol 1 with an extra member: ignored, link added (2.1 change)', bool(reply and reply.get('code') == 'added' and code == 0) and in_state(state_a, server.url + '/extra-member.bin'), 'reply=%s' % say(reply))

        reply, code, seconds = host_call(exe, env, b'{"v":2,"action":"ping"}')
        results.add('ping with Delta running: running true', bool(reply and reply.get('code') == 'pong' and reply.get('running') is True and code == 0), 'reply=%s %.2fs' % (say(reply), seconds))
        results.add('one instance only', sum(1 for p in list_processes() if (p.get('Name') or '').lower() == exe.name.lower() and str(state_a).lower() in (p.get('CommandLine') or '').lower()) == 1, '')
    finally:
        if instance:
            instance.close()
    results.add('running instance closed', not find_window(), '')

    # ---------------------------------------------------------------- 3b. protocol-2 requests through a running window
    # Its own instance and list: the magnets above hold every download slot (dead tracker), so later downloads would wait.
    # Started minimized and inactive, which also keeps it out of the way of anyone using the PC.
    state_v = Path(run) / 'state-v2'
    instance = None
    try:
        instance = Instance(exe, state_v, env, minimized=True)
        # v2 capture through the running window: cookies, referrer, user agent, the browser's name; no activation
        hwnd = find_window()
        user32.ShowWindow(hwnd, SW_MINIMIZE)
        time.sleep(1)
        iconic_before = bool(user32.IsIconic(hwnd))
        cookies = [{'name': 'delta_session', 'value': 'ok', 'domain': '127.0.0.1', 'path': '/require-cookie', 'secure': False, 'hostOnly': True, 'httpOnly': True, 'expires': 0},
                   {'name': 'other_site', 'value': SECRET, 'domain': 'localhost', 'path': '/', 'secure': False, 'hostOnly': True, 'httpOnly': False, 'expires': 0},
                   {'name': 'secure_only', 'value': 'x', 'domain': '127.0.0.1', 'path': '/', 'secure': True, 'hostOnly': True, 'httpOnly': False, 'expires': 0}]
        with server.lock:
            mark = len(server.headers_log)
        capture = v2(server.url + '/require-cookie/dl?id=7', source='capture', filename='Captured File.bin', referrer=server.url + '/page.html',
                     userAgent=AGENT, size=len(PAYLOAD), cookies=cookies)
        reply, code, seconds = host_call(exe, env, capture)
        iconic_after = bool(user32.IsIconic(hwnd))
        file_ok = wait_file(downloads / 'Captured File.bin')
        with server.lock:
            entries = [e for e in server.headers_log[mark:] if e['endpoint'].startswith('/require-cookie/')]
        wire = bool(entries) and all(e['cookie'] == 'delta_session=ok' and e['referer'] == server.url + '/page.html' and e['user_agent'] == AGENT and e['user_agents'] == 1 for e in entries)
        results.add('v2 capture: added, cookies/referrer/user agent on the wire, browser name kept', bool(reply and reply.get('code') == 'added' and code == 0) and file_ok and wire,
                    'reply=%s %.2fs file=%s requests=%d first=%s' % (say(reply), seconds, file_ok, len(entries), entries[:1]))
        results.add('v2 capture: Delta not brought to the front (window stays minimized)', iconic_before and iconic_after,
                    'minimized before the send=%s, right after the reply=%s, after the download=%s' % (iconic_before, iconic_after, bool(user32.IsIconic(hwnd))))
        reply, code, _ = host_call(exe, env, capture)
        second_ok = wait_file(downloads / 'Captured File (2).bin')
        results.add('v2 capture of the same file again: added as "Captured File (2).bin"', bool(reply and reply.get('code') == 'added') and second_ok, 'reply=%s' % say(reply))
        reply, code, _ = host_call(exe, env, v2(server.url + '/files/menu-send.bin', source='menu', referrer=server.url + '/page.html'))
        time.sleep(1)
        results.add('v2 menu send: added and Delta restored', bool(reply and reply.get('code') == 'added') and not user32.IsIconic(hwnd) and wait_file(downloads / 'menu-send.bin'), 'reply=%s' % say(reply))
        saved = state_v / 'requests'
        sidecars = list(saved.glob('job-*.json')) if saved.exists() else []
        secret_saved = any(SECRET in p.read_text(encoding='utf-8') for p in sidecars)
        results.add('v2 options saved beside the list (requests\\job-<id>.json)', len(sidecars) >= 2 and secret_saved, '%d files' % len(sidecars))

        reply, code, _ = host_call(exe, env, v2(server.url + '/v.m3u8', kind='hls', source='media'))
        results.add('v2 hls stream: added as a stream job', bool(reply and reply.get('code') == 'added' and reply.get('ok') is True and code == 0), 'reply=%s' % say(reply))
        reply, code, _ = host_call(exe, env, v2(server.url + '/watch', kind='page', source='menu'))
        # make_env hides yt-dlp from the instance, so a page video must come back as needs-tool with the install hint.
        results.add('v2 page video without yt-dlp: needs-tool with the winget command', bool(reply and reply.get('code') == 'needs-tool'
                    and 'winget install yt-dlp.yt-dlp' in reply.get('message', '') and code == 1), 'reply=%s' % say(reply))
        torrent = make_torrent(Path(run), 'browser-torrent', b't' * 5000)
        reply, code, _ = host_call(exe, env, v2(str(torrent), kind='torrent-file', source='capture'))
        results.add('v2 torrent file: read and added', bool(reply and reply.get('code') == 'added' and code == 0) and in_state(state_v, 'browser-torrent'), 'reply=%s' % say(reply))
        results.add('one instance only (v2 list)', sum(1 for p in list_processes() if (p.get('Name') or '').lower() == exe.name.lower() and str(state_v).lower() in (p.get('CommandLine') or '').lower()) == 1, '')
    finally:
        if instance:
            instance.close()
        server.shutdown()
    results.add('v2 instance closed', not find_window(), '')

    # ---------------------------------------------------------------- 4. window exists but does not answer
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
        started = our_processes(exe, run)
        passed = bool(reply and reply.get('ok') is False and reply.get('code') == 'unresponsive' and code == 1 and 'not answering' in reply.get('message', '') and not started and not state_h.exists())
        results.add('unresponsive window: "not answering" reply, no second instance, no state folder', passed, 'reply=%s exit=%s %.2fs started=%d' % (say(reply), code, seconds, len(started)))
        reply, code, seconds = host_call(exe, env, v2('http://127.0.0.1:9/hung-v2.bin', source='capture', cookies=[{'name': 'a', 'value': SECRET, 'domain': '127.0.0.1'}]), state=state_h)
        results.add('unresponsive window, v2 request: still answered', bool(reply and reply.get('code') == 'unresponsive' and code == 1 and seconds < 15) and not our_processes(exe, run), 'reply=%s %.2fs' % (say(reply), seconds))
        reply, code, seconds = host_call(exe, env, b'{"v":2,"action":"ping"}')
        results.add('ping with a hung window: answered by the host at once', bool(reply and reply.get('code') == 'pong' and reply.get('running') is True and seconds < 5), 'reply=%s %.2fs' % (say(reply), seconds))
    finally:
        hung.kill()
        hung.wait()
    for _ in range(30):
        if not find_window():
            break
        time.sleep(.2)

    # ---------------------------------------------------------------- 5. nothing running: the host starts Delta on the test's --state, then delivers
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
            ok_reply = bool(reply and reply.get('ok') is True and reply.get('code') == 'started' and code == 0)
            appeared = in_state(state_s, marker_text, timeout=40)
            file_ok = wait_file(downloads / 'started-http.bin') if file_check else True
            lines = [p.get('CommandLine') or '' for p in our_processes(exe, run)]
            clean = bool(lines) and not any(link in line for line in lines) and all('--state' in line for line in lines)
            results.add('no instance, %s link: host starts Delta on --state and the job appears' % label, ok_reply and appeared and file_ok and bool(find_window()), 'reply=%s exit=%s %.2fs job_in_state=%s file_ok=%s' % (say(reply), code, seconds, appeared, file_ok))
            results.add('  the started Delta has no link on its command line', clean, '; '.join(lines))
            hwnd_before = find_window()
            if hwnd_before:
                reply_b, _, _ = host_call(exe, env, json.dumps({'url': link}).encode(), state=state_s)
                results.add('  second message goes to that instance, not a new one', bool(reply_b and reply_b.get('code') in ('added', 'refused')) and len(our_processes(exe, run)) == 1, 'reply=%s' % say(reply_b))
        finally:
            close_started(exe, run)
            server.shutdown()
        results.add('  instance closed', not find_window(), '')

    server = start_fixture()
    state_v = Path(run) / 'state-started-v2'
    try:
        with server.lock:
            mark = len(server.headers_log)
        link = server.url + '/require-cookie/started-v2?token=%s' % ('q' * 8)
        body = v2(link, source='capture', filename='started-v2.bin', referrer=server.url + '/page.html', userAgent=AGENT,
                  cookies=[{'name': 'delta_session', 'value': 'ok', 'domain': '127.0.0.1', 'path': '/', 'secure': False, 'hostOnly': True, 'httpOnly': True, 'expires': 0},
                           {'name': 'secret', 'value': SECRET, 'domain': '127.0.0.1', 'path': '/', 'secure': False, 'hostOnly': True, 'httpOnly': False, 'expires': 0}])
        reply, code, seconds = host_call(exe, env, body, state=state_v)
        lines = [p.get('CommandLine') or '' for p in our_processes(exe, run)]
        file_ok = wait_file(downloads / 'started-v2.bin')
        with server.lock:
            entries = [e for e in server.headers_log[mark:] if e['endpoint'] == '/require-cookie/started-v2']
        wire = bool(entries) and all(e['cookie'] == 'delta_session=ok; secret=' + SECRET and e['user_agent'] == AGENT for e in entries)
        results.add('no instance, v2 capture with cookies: started, delivered after the window came up, downloaded', bool(reply and reply.get('code') == 'started' and code == 0) and file_ok and wire,
                    'reply=%s %.2fs file=%s requests=%d' % (say(reply), seconds, file_ok, len(entries)))
        # (the state folder is named state-started-v2, so look for the link itself, not its last segment)
        clean = bool(lines) and not any(SECRET in line or link in line or 'require-cookie' in line or 'token=' in line for line in lines) \
            and all('--state' in line for line in lines)
        results.add('  no link and no cookie value on the started Delta\'s command line', clean, '; '.join(lines))
    finally:
        close_started(exe, run)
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
