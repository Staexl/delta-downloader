"""Browser request options in the engine (docs\\GRABBERS_2.1.md section 3), tested without any window.

Drives browser-requests-harness.exe (tests\\browser_requests_harness.c, built by tests\\build_review_tests.ps1)
against tests\\http_fixture.py and checks what reached the server: Cookie, Referer and User-Agent on every request
(probe, ranged segments, redirect hops, mirrors, a changed link), redirect handling, file names, rename_if_exists,
and the saved options in <state>\\requests\\. 127.0.0.1 and localhost reach the same fixture and count as two hosts.
The last case loads a list written by the 2.0 engine (built from build\\snapshots\\2026-11-30-before-grabbers).

Usage:  python tests\\run_browser_requests.py [--bin FOLDER] [--keep] [case-name-substring ...]
        FOLDER holds browser-requests-harness.exe (default build\\). Runs in tests\\runs\\browser-<timestamp>\\.
Output: PASS/FAIL lines and results.json in the run folder; exit code 1 on any failure.
"""
import argparse
import json
import os
import queue
import shutil
import struct
import subprocess
import sys
import threading
import time
from pathlib import Path

HERE = Path(__file__).resolve().parent
ROOT = HERE.parent
sys.path.insert(0, str(HERE))
from http_fixture import PAYLOAD, start_fixture  # noqa: E402

SNAPSHOT = ROOT / 'build' / 'snapshots' / '2026-11-30-before-grabbers'
AGENT = 'Mozilla/5.0 (Windows NT 10.0; Win64; x64) DeltaTest/1.0 "quoted" \\ agent'
OWN_AGENT = 'DeltaDownloader/2.1'


class Shell:
    """One harness process on a state folder."""

    def __init__(self, exe, state, downloads):
        self.process = subprocess.Popen([str(exe), str(state), str(downloads)], stdin=subprocess.PIPE, stdout=subprocess.PIPE)
        self.lines = queue.Queue()
        threading.Thread(target=self._pump, daemon=True).start()
        if self.read() != ['READY']:
            raise RuntimeError('harness did not start')

    def _pump(self):
        for raw in self.process.stdout:
            self.lines.put(raw.decode('utf-8', errors='replace').rstrip('\r\n'))
        self.lines.put(None)

    def read(self, timeout=120):
        line = self.lines.get(timeout=timeout)
        if line is None:
            raise RuntimeError('harness exited unexpectedly')
        return line.split('\t')

    def cmd(self, *arguments):
        self.process.stdin.write(('\t'.join(str(a) for a in arguments) + '\n').encode('utf-8'))
        self.process.stdin.flush()
        return self.read()

    def request(self, body, paused=False):
        return self.cmd('request', json.dumps(body), 'paused' if paused else 'start')

    def status(self):
        self.process.stdin.write(b'status\n')
        self.process.stdin.flush()
        jobs = {}
        while True:
            fields = self.read()
            if fields == ['END']:
                return jobs
            fields += [''] * (8 - len(fields))
            jobs[int(fields[1])] = {'status': fields[2], 'done': int(fields[3]), 'total': int(fields[4]), 'name': fields[5], 'path': fields[6], 'error': fields[7]}

    def close(self):
        if self.process.poll() is None:
            try:
                self.process.stdin.write(b'quit\n')
                self.process.stdin.flush()
                self.process.wait(timeout=60)
            except Exception:
                self.process.kill()


def cookie(name, value, domain, path='/', secure=False, host_only=None, expires=0):
    return {'name': name, 'value': value, 'domain': domain, 'path': path, 'secure': secure, 'httpOnly': False,
            'hostOnly': (not domain.startswith('.')) if host_only is None else host_only, 'expires': expires}


def v2(url, **members):
    body = {'v': 2, 'url': url, 'source': members.pop('source', 'capture')}
    body.update(members)
    return body


class Context:
    def __init__(self, exe, run):
        self.exe, self.run = exe, run
        self.server = start_fixture()
        self.port = self.server.server_port
        self.base = 'http://127.0.0.1:%d' % self.port
        self.other = 'http://localhost:%d' % self.port
        self.downloads = run / 'downloads'
        self.downloads.mkdir(parents=True, exist_ok=True)
        self.state = run / 'state'
        self.shell = Shell(exe, self.state, self.downloads)

    def mark(self):
        with self.server.lock:
            return len(self.server.headers_log)

    def log(self, mark, endpoint=None):
        with self.server.lock:
            entries = list(self.server.headers_log[mark:])
        return [e for e in entries if endpoint is None or e['endpoint'] == endpoint]

    def add(self, body, paused=False):
        reply = self.shell.request(body, paused)
        if reply[0] != 'ADDED':
            raise AssertionError('request not added: %s' % reply)
        return int(reply[1])

    def finish(self, job, timeout=60000):
        reply = self.shell.cmd('wait', job, 'Completed', timeout)
        return reply[0] == 'REACHED', reply

    def job(self, job):
        return self.shell.status().get(job)

    def file_ok(self, name):
        path = self.downloads / name
        return path.exists() and path.read_bytes() == PAYLOAD

    def close(self):
        self.shell.close()
        self.server.shutdown()


def kinds(entries):
    """HEAD, the 0-0 range probe, and ranged segment GETs seen."""
    return {'head': any(e['method'] == 'HEAD' for e in entries),
            'probe': any(e['method'] == 'GET' and e['range'] == 'bytes=0-0' for e in entries),
            'segments': sum(1 for e in entries if e['method'] == 'GET' and e['range'] and e['range'] != 'bytes=0-0')}


def all_carry(entries, cookie_header=None, referer=None, agent=OWN_AGENT):
    return bool(entries) and all(e['cookie'] == cookie_header and e['cookies'] == (1 if cookie_header else 0)
                                 and e['referer'] == referer and e['user_agent'] == agent and e['user_agents'] == 1 for e in entries)


def describe(entries):
    return '; '.join('%s %s host=%s cookie=%r referer=%r agent=%r range=%s' % (e['method'], e['path'], e['host'], e['cookie'], e['referer'], e['user_agent'], e['range']) for e in entries[:6])


# ---------------------------------------------------------------- cases

def cookie_rules_on_the_wire(ctx):
    now = time.time()
    cookies = [
        cookie('host', '1', '127.0.0.1'),
        cookie('dir', '2', '127.0.0.1', path='/cookies/dir'),
        cookie('slash', '3', '127.0.0.1', path='/cookies/'),
        cookie('exact', '4', '127.0.0.1', path='/cookies/dir/rules.bin'),
        cookie('partial', 'x', '127.0.0.1', path='/cook'),
        cookie('deeper', 'x', '127.0.0.1', path='/cookies/dir/rules.bin/more'),
        cookie('otherpath', 'x', '127.0.0.1', path='/other'),
        cookie('secure', 'x', '127.0.0.1', secure=True),
        cookie('expired', 'x', '127.0.0.1', expires=1000),
        cookie('future', '5', '127.0.0.1', expires=now + 3600),
        cookie('elsewhere', 'x', 'localhost'),
        cookie('ipsuffix', 'x', '.0.0.1', host_only=False),
        cookie('ipdomain', '6', '127.0.0.1', host_only=False),
        cookie('accent', 'café', '127.0.0.1'),
    ]
    expected = 'exact=4; dir=2; slash=3; host=1; future=5; ipdomain=6'
    mark = ctx.mark()
    job = ctx.add(v2(ctx.base + '/cookies/dir/rules.bin', cookies=cookies))
    done, reply = ctx.finish(job)
    entries = ctx.log(mark, '/cookies/dir/rules.bin')
    seen = kinds(entries)
    ok = done and ctx.file_ok('rules.bin') and all_carry(entries, expected) and seen['head'] and seen['probe'] and seen['segments'] >= 1
    return ok, 'finished=%s requests=%d kinds=%s; %s' % (reply, len(entries), seen, describe(entries))


def domain_cookies_on_localhost(ctx):
    cookies = [cookie('d1', '1', 'localhost', host_only=False), cookie('d2', '2', '.localhost', host_only=False),
               cookie('d3', '3', 'LOCALHOST', host_only=True), cookie('d4', 'x', 'calhost', host_only=False),
               cookie('d5', 'x', 'sub.localhost', host_only=False), cookie('d6', 'x', '127.0.0.1')]
    mark = ctx.mark()
    job = ctx.add(v2(ctx.other + '/dom/domain.bin', cookies=cookies))
    done, reply = ctx.finish(job)
    entries = ctx.log(mark, '/dom/domain.bin')
    return done and ctx.file_ok('domain.bin') and all_carry(entries, 'd1=1; d2=2; d3=3'), 'finished=%s; %s' % (reply, describe(entries))


def cookie_rules_direct(ctx):
    """The engine's cookie choice for addresses the fixture cannot serve (subdomains, https)."""
    future = time.time() + 3600
    checks = [
        ([cookie('sid', '1', '.example.com', host_only=False)], 'https://a.b.example.com/x', 'sid=1'),
        ([cookie('sid', '1', '.example.com', host_only=False)], 'https://example.com/x', 'sid=1'),
        ([cookie('sid', '1', '.example.com', host_only=False)], 'https://badexample.com/x', None),
        ([cookie('sid', '1', 'example.com', host_only=False)], 'https://a.example.com/x', 'sid=1'),
        ([cookie('sid', '1', 'example.com')], 'https://a.example.com/x', None),
        ([cookie('sid', '1', 'Example.COM')], 'https://example.com/x', 'sid=1'),
        ([cookie('sid', '1', 'example.com', secure=True)], 'https://example.com/x', 'sid=1'),
        ([cookie('sid', '1', 'example.com', secure=True)], 'http://example.com/x', None),
        ([cookie('sid', '1', '.0.0.1', host_only=False)], 'http://10.0.0.1/x', None),
        ([cookie('p', '1', 'e.com', path='/a')], 'https://e.com/a', 'p=1'),
        ([cookie('p', '1', 'e.com', path='/a')], 'https://e.com/a/b', 'p=1'),
        ([cookie('p', '1', 'e.com', path='/a')], 'https://e.com/ab', None),
        ([cookie('p', '1', 'e.com', path='/a')], 'https://e.com/', None),
        ([cookie('p', '1', 'e.com', path='/a/')], 'https://e.com/a', None),
        ([cookie('p', '1', 'e.com', path='/a/')], 'https://e.com/a/b', 'p=1'),
        ([cookie('p', '1', 'e.com', path='/a')], 'https://e.com/a?x=/b#/c', 'p=1'),
        ([cookie('p', '1', 'e.com')], 'https://e.com', 'p=1'),
        ([cookie('old', '1', 'e.com', expires=1000), cookie('new', '2', 'e.com', expires=future)], 'https://e.com/', 'new=2'),
        ([cookie('s', '1', 'e.com'), cookie('l', '2', 'e.com', path='/x/y'), cookie('m', '3', 'e.com', path='/x'), cookie('t', '4', 'e.com')],
         'https://e.com/x/y/z', 'l=2; m=3; s=1; t=4'),
        ([cookie('a', 'café', 'e.com'), cookie('b', 'plain', 'e.com')], 'https://e.com/', 'b=plain'),
        ([cookie('a', 'x "y" =z', 'e.com')], 'https://e.com/', 'a=x "y" =z'),
        ([cookie('only', '1', 'e.com')], 'https://other.com/', None),
    ]
    failures = []
    for cookies, url, expected in checks:
        reply = ctx.shell.cmd('cookies', json.dumps(v2('https://e.com/', cookies=cookies)), url)
        actual = reply[1] if reply[0] == 'HEADER' else None if reply[0] == 'NONE' else 'ERROR'
        if actual != expected:
            failures.append('%s -> %r (expected %r)' % (url, actual, expected))
    return not failures, '%d checks; %s' % (len(checks), '; '.join(failures) or 'all as expected')


def redirect_location_resolution(ctx):
    base = 'http://h.test:81/a/b/c?q=1#frag'
    checks = [
        ('d', 'http://h.test:81/a/b/d'), ('../d', 'http://h.test:81/a/d'), ('./d/', 'http://h.test:81/a/b/d/'),
        ('/x/./y/../z', 'http://h.test:81/x/z'), ('?n=2', 'http://h.test:81/a/b/c?n=2'), ('#f', 'http://h.test:81/a/b/c?q=1'),
        ('//other.test:82/p', 'http://other.test:82/p'), ('https://x.test/a/../b?k=v#z', 'https://x.test/b?k=v'),
        ('../../../../e', 'http://h.test:81/e'), ('  /spaced  ', 'http://h.test:81/spaced'), ('..', 'http://h.test:81/a/'),
        ('HTTP://UPPER.test/Path', 'HTTP://UPPER.test/Path'), ('d?x=../y', 'http://h.test:81/a/b/d?x=../y'),
        ('http:relative', None), ('javascript:alert(1)', None), ('mailto:a@b.c', None),
    ]
    failures = []
    for location, expected in checks:
        reply = ctx.shell.cmd('resolve', base, location)
        actual = reply[1] if reply[0] == 'RESOLVED' else None
        if actual != expected:
            failures.append('%r -> %r (expected %r)' % (location, actual, expected))
    reply = ctx.shell.cmd('resolve', 'http://bare.test', 'x')
    if reply != ['RESOLVED', 'http://bare.test/x']:
        failures.append('no base path -> %s' % reply)
    return not failures, '%d checks; %s' % (len(checks) + 1, '; '.join(failures) or 'all as expected')


def cross_host_redirect_drops_cookies(ctx):
    cookies = [cookie('a', '1', '127.0.0.1'), cookie('b', '2', 'localhost')]
    mark = ctx.mark()
    job = ctx.add(v2(ctx.base + '/redirect-cross/cross.bin', cookies=cookies, referrer=ctx.base + '/page', userAgent=AGENT))
    done, reply = ctx.finish(job)
    first, second = ctx.log(mark, '/redirect-cross/cross.bin'), ctx.log(mark, '/files/cross.bin')
    ok = done and ctx.file_ok('cross.bin') and all_carry(first, 'a=1', ctx.base + '/page', AGENT) \
        and all_carry(second, 'b=2', ctx.base + '/page', AGENT) and all(e['host'].startswith('localhost') for e in second) \
        and all(e['host'].startswith('127.0.0.1') for e in first)
    return ok, 'finished=%s; first hop: %s | second hop: %s' % (reply, describe(first), describe(second))


def same_host_redirect_keeps_cookies(ctx):
    mark = ctx.mark()
    job = ctx.add(v2(ctx.base + '/redirect-same/same.bin', cookies=[cookie('a', '1', '127.0.0.1'), cookie('b', '2', 'localhost')]))
    done, reply = ctx.finish(job)
    first, second = ctx.log(mark, '/redirect-same/same.bin'), ctx.log(mark, '/files/same.bin')
    return done and ctx.file_ok('same.bin') and all_carry(first, 'a=1') and all_carry(second, 'a=1'), \
        'finished=%s; %s | %s' % (reply, describe(first), describe(second))


def protocol_relative_and_status_codes(ctx):
    cookies = [cookie('a', '1', '127.0.0.1'), cookie('b', '2', 'localhost')]
    results = []
    mark = ctx.mark()
    job = ctx.add(v2(ctx.base + '/redirect-protocol-relative/proto.bin', cookies=cookies))
    done, _ = ctx.finish(job)
    results.append(done and ctx.file_ok('proto.bin') and all_carry(ctx.log(mark, '/files/proto.bin'), 'b=2'))
    for code in (301, 303, 307, 308):
        name = 'code%d.bin' % code
        mark = ctx.mark()
        job = ctx.add(v2(ctx.base + '/redirect-code/%d/%s' % (code, name), cookies=cookies))
        done, _ = ctx.finish(job)
        results.append(done and ctx.file_ok(name) and all_carry(ctx.log(mark, '/files/' + name), 'a=1'))
    return all(results), 'protocol-relative, 301, 303, 307, 308: %s' % results


def relative_redirects_and_naming(ctx):
    mark = ctx.mark()
    job = ctx.add(v2(ctx.base + '/redirect-relative/a/start', cookies=[cookie('a', '1', '127.0.0.1')]))
    done, reply = ctx.finish(job)
    hops = [ctx.log(mark, p) for p in ('/redirect-relative/a/start', '/redirect-relative/a/next', '/files/relative.bin')]
    info = ctx.job(job)
    ok = done and all(all_carry(h, 'a=1') for h in hops) and info and info['name'] == 'relative.bin' and ctx.file_ok('relative.bin')
    return ok, 'finished=%s name=%s hops=%s' % (reply, info and info['name'], [len(h) for h in hops])


def redirect_limit(ctx):
    cookies = [cookie('a', '1', '127.0.0.1')]
    mark = ctx.mark()
    job = ctx.add(v2(ctx.base + '/redirect-chain/9', cookies=cookies))
    ten, reply_ten = ctx.finish(job)
    info = ctx.job(job)
    mark = ctx.mark()
    job = ctx.add(v2(ctx.base + '/redirect-chain/10', cookies=cookies))
    reply = ctx.shell.cmd('wait', job, 'Error', 60000)
    after = ctx.log(mark)
    reached_last = any(e['endpoint'] == '/redirect-chain/0' for e in after)
    followed_too_far = any(e['endpoint'] == '/files/chain.bin' for e in after)
    ok = ten and info['name'] == 'chain.bin' and reply[0] == 'REACHED' and reached_last and not followed_too_far
    return ok, '10 redirects: %s (name %s); 11 redirects: %s, last hop requested=%s, target requested=%s' % (
        reply_ten[0], info['name'], reply, reached_last, followed_too_far)


def automatic_redirects_without_cookies(ctx):
    mark = ctx.mark()
    job = ctx.add(v2(ctx.base + '/redirect-chain/3', referrer=ctx.base + '/auto', userAgent=AGENT))
    done, reply = ctx.finish(job)
    entries = [e for e in ctx.log(mark) if e['endpoint'].startswith('/redirect-chain/') or e['endpoint'] == '/files/chain.bin']
    return done and all_carry(entries, None, ctx.base + '/auto', AGENT), 'finished=%s; %d requests; %s' % (reply, len(entries), describe(entries))


def referer_and_agent_on_the_wire(ctx):
    referrer = ctx.base + '/page/été?q=ü'
    sent = ctx.base + '/page/%C3%A9t%C3%A9?q=%C3%BC'
    mark = ctx.mark()
    job = ctx.add(v2(ctx.base + '/files/agent.bin', referrer=referrer, userAgent=AGENT))
    done, reply = ctx.finish(job)
    entries = ctx.log(mark, '/files/agent.bin')
    seen = kinds(entries)
    first = done and ctx.file_ok('agent.bin') and all_carry(entries, None, sent, AGENT) and seen['head'] and seen['probe'] and seen['segments'] >= 1
    mark = ctx.mark()
    job = ctx.add(v2(ctx.base + '/files/agent-cookie.bin', referrer=referrer, userAgent=AGENT, cookies=[cookie('a', '1', '127.0.0.1')]))
    done, _ = ctx.finish(job)
    entries2 = ctx.log(mark, '/files/agent-cookie.bin')
    seen2 = kinds(entries2)
    second = done and all_carry(entries2, 'a=1', sent, AGENT) and seen2['head'] and seen2['probe'] and seen2['segments'] >= 1
    return first and second, 'no cookies: %s kinds=%s; with cookies: kinds=%s; %s' % (reply, seen, seen2, describe(entries))


def plain_adds_stay_as_in_2_0(ctx):
    mark = ctx.mark()
    reply = ctx.shell.cmd('add', ctx.base + '/files/plain.bin')
    done, _ = ctx.finish(int(reply[1])) if reply[0] == 'ADDED' else (False, reply)
    plain = ctx.log(mark, '/files/plain.bin')
    mark = ctx.mark()
    job = ctx.add({'url': ctx.base + '/files/protocol-one.bin', 'cookies': [cookie('a', '1', '127.0.0.1')], 'referrer': ctx.base + '/x'})
    done1, _ = ctx.finish(job)
    one = ctx.log(mark, '/files/protocol-one.bin')
    sidecar = (ctx.state / 'requests' / ('job-%d.json' % job)).exists()
    ok = done and done1 and all_carry(plain, None, None, OWN_AGENT) and all_carry(one, None, None, OWN_AGENT) and not sidecar
    return ok, 'plain add: %s; protocol 1 (cookies ignored): %s; options file=%s' % (describe(plain[:2]), describe(one[:2]), sidecar)


def filename_hint_and_server_names(ctx):
    names = {}
    for key, body in [('hint', v2(ctx.base + '/cd/hint', filename='browser-name.bin')),
                      ('server', v2(ctx.base + '/cd/server')),
                      ('server again', v2(ctx.base + '/cd/again')),
                      ('separators', v2(ctx.base + '/files/sep.bin', filename='..\\..\\evil.bin')),
                      ('reserved', v2(ctx.base + '/files/res.bin', filename='a<b>c?.bin')),
                      ('device', v2(ctx.base + '/files/dev.bin', filename='CON.txt'))]:
        job = ctx.add(body)
        done, _ = ctx.finish(job)
        names[key] = (ctx.job(job) or {}).get('name') if done else 'failed'
    expected = {'hint': 'browser-name.bin', 'server': 'server-name.bin', 'server again': 'server-name (2).bin',
                'separators': 'evil.bin', 'reserved': 'a_b_c_.bin', 'device': '_CON.txt'}
    files = all(ctx.file_ok(n) for n in expected.values())
    escaped = (ctx.downloads.parent.parent / 'evil.bin').exists() or (ctx.downloads.parent / 'evil.bin').exists()
    return names == expected and files and not escaped, 'names=%s files intact=%s left the folder=%s' % (names, files, escaped)


def final_address_names(ctx):
    names = {}
    reply = ctx.shell.cmd('add', ctx.base + '/latest/download')
    if reply[0] == 'ADDED':
        ctx.finish(int(reply[1]))
        names['plain'] = ctx.job(int(reply[1]))['name']
    job = ctx.add(v2(ctx.base + '/latest/download', cookies=[cookie('a', '1', '127.0.0.1')]))
    ctx.finish(job)
    names['cookies'] = ctx.job(job)['name']
    reply = ctx.shell.cmd('add', ctx.base + '/latest/download')
    if reply[0] == 'ADDED':
        ctx.finish(int(reply[1]))
        names['plain, name taken'] = ctx.job(int(reply[1]))['name']
    for key, path in [('has extension', '/get/file.bin'), ('no extension anywhere', '/latest/noext')]:
        job = ctx.add(v2(ctx.base + path))
        ctx.finish(job)
        names[key] = ctx.job(job)['name']
    expected = {'plain': 'real-name.zip', 'cookies': 'real-name (2).zip', 'plain, name taken': 'download',
                'has extension': 'file.bin', 'no extension anywhere': 'noext'}
    return names == expected and ctx.file_ok('real-name.zip') and ctx.file_ok('real-name (2).zip'), 'names=%s' % names


def rename_if_exists(ctx):
    (ctx.downloads / 'dup.bin').write_bytes(b'owner file')
    first = ctx.add(v2(ctx.base + '/files/dup.bin'))
    ctx.finish(first)
    second = ctx.add(v2(ctx.base + '/files/dup.bin', source='menu'), paused=True)
    plain = ctx.shell.cmd('add', ctx.base + '/files/dup.bin')
    late = ctx.add(v2(ctx.base + '/files/late.bin', source='popup'), paused=True)
    (ctx.downloads / 'late.bin').write_bytes(b'appeared meanwhile')
    ctx.shell.cmd('start', late)
    done, _ = ctx.finish(late)
    names = (ctx.job(first)['name'], ctx.job(second)['name'], ctx.job(late)['name'])
    owner_kept = (ctx.downloads / 'dup.bin').read_bytes() == b'owner file' and (ctx.downloads / 'late.bin').read_bytes() == b'appeared meanwhile'
    ctx.shell.cmd('remove', second)
    ok = names == ('dup (2).bin', 'dup (3).bin', 'late (2).bin') and plain[0] == 'ERROR' and done and owner_kept and ctx.file_ok('late (2).bin')
    return ok, 'names=%s plain add=%s owner files kept=%s' % (names, plain, owner_kept)


def change_link_and_mirror_keep_options(ctx):
    cookies = [cookie('a', '1', '127.0.0.1'), cookie('b', '2', 'localhost')]
    job = ctx.add(v2(ctx.base + '/files/before.bin', cookies=cookies, referrer=ctx.base + '/r', userAgent=AGENT), paused=True)
    changed = ctx.shell.cmd('seturl', job, ctx.base + '/files/after.bin')
    mark = ctx.mark()
    ctx.shell.cmd('start', job)
    done, _ = ctx.finish(job)
    after = ctx.log(mark, '/files/after.bin')
    link_ok = changed == ['OK'] and done and all_carry(after, 'a=1', ctx.base + '/r', AGENT)
    job = ctx.add(v2(ctx.base + '/404', cookies=cookies, filename='mirror.bin'), paused=True)
    mirrors = ctx.shell.cmd('mirrors', job, ctx.other + '/files/mirror.bin')
    mark = ctx.mark()
    ctx.shell.cmd('start', job)
    done, reply = ctx.finish(job)
    original, mirror = ctx.log(mark, '/404'), ctx.log(mark, '/files/mirror.bin')
    mirror_ok = mirrors == ['OK'] and done and ctx.file_ok('mirror.bin') and all_carry(original, 'a=1') and all_carry(mirror, 'b=2')
    return link_ok and mirror_ok, 'changed link: %s; mirror: %s %s | %s' % (describe(after[:2]), reply, describe(original[:2]), describe(mirror[:2]))


def saved_options_lifecycle(ctx):
    requests = ctx.state / 'requests'
    cookies = [cookie('sid', 's3cret', '127.0.0.1', path='/files', secure=False, expires=time.time() + 7200)]
    job = ctx.add(v2(ctx.base + '/files/kept.bin', cookies=cookies, referrer=ctx.base + '/from', userAgent=AGENT, title='Kept é'), paused=True)
    plain = ctx.shell.cmd('add', ctx.base + '/files/kept-plain.bin')
    path = requests / ('job-%d.json' % job)
    saved = json.loads(path.read_text(encoding='utf-8')) if path.exists() else {}
    content_ok = saved.get('referrer') == ctx.base + '/from' and saved.get('userAgent') == AGENT and saved.get('title') == 'Kept é' \
        and saved.get('renameIfExists') is True and len(saved.get('cookies', [])) == 1 and saved['cookies'][0]['value'] == 's3cret' \
        and saved['cookies'][0]['path'] == '/files' and saved['cookies'][0]['hostOnly'] is True
    plain_file = plain[0] == 'ADDED' and (requests / ('job-%s.json' % plain[1])).exists()
    leftovers = list(requests.glob('pending-*'))
    ctx.shell.close()
    (requests / 'job-9999.json').write_text(path.read_text(encoding='utf-8'), encoding='utf-8')
    (requests / 'pending-1-1.tmp').write_text('{}', encoding='utf-8')
    ctx.shell = Shell(ctx.exe, ctx.state, ctx.downloads)
    orphans_gone = not (requests / 'job-9999.json').exists() and not (requests / 'pending-1-1.tmp').exists() and path.exists()
    mark = ctx.mark()
    ctx.shell.cmd('start', job)
    done, reply = ctx.finish(job)
    entries = ctx.log(mark, '/files/kept.bin')
    loaded = done and all_carry(entries, 'sid=s3cret', ctx.base + '/from', AGENT)
    ctx.shell.cmd('remove', job)
    removed = not path.exists()
    with open(ctx.state / 'downloads.bin', 'rb') as handle:
        version = struct.unpack('<I', handle.read(12)[8:12])[0]
    ok = content_ok and not plain_file and not leftovers and orphans_gone and loaded and removed and version == 5
    return ok, 'file content ok=%s plain job has none=%s temp files=%d orphans removed=%s used after restart=%s (%s) deleted on remove=%s list version=%d' % (
        content_ok, not plain_file, len(leftovers), orphans_gone, loaded, reply[0], removed, version)


def legacy_list_loads_unchanged(ctx):
    """A list written by the 2.0 engine (no options files) loads and behaves as before."""
    legacy = ctx.run / 'legacy'
    legacy.mkdir(exist_ok=True)
    shell_exe = legacy / 'delta-shell-2.0.exe'
    source = SNAPSHOT / 'tests' / 'recovery_harness.c'
    if not source.exists() or not shutil.which('gcc'):
        return None, 'skipped: no 2.0 snapshot or no gcc'
    build = subprocess.run(['gcc', '-std=c11', '-O2', '-DUNICODE', '-D_UNICODE', '-D_WIN32_WINNT=0x0A00', '-DDD_NO_TORRENT', '-municode',
                            str(source), str(SNAPSHOT / 'src' / 'engine.c'), '-I' + str(SNAPSHOT / 'src'), '-o', str(shell_exe),
                            '-lwinhttp', '-lshell32', '-lole32', '-lshlwapi', '-luuid', '-lws2_32', '-lbcrypt'], capture_output=True)
    if build.returncode:
        return False, 'could not build the 2.0 engine shell: %s' % build.stderr.decode(errors='replace')[:300]
    state, out = legacy / 'state', legacy / 'downloads'
    out.mkdir(exist_ok=True)
    process = subprocess.Popen([str(shell_exe), str(state)], stdin=subprocess.PIPE, stdout=subprocess.PIPE)

    def old(*arguments):
        process.stdin.write(('\t'.join(str(a) for a in arguments) + '\n').encode('utf-8'))
        process.stdin.flush()
        return process.stdout.readline().decode('utf-8', 'replace').rstrip('\r\n').split('\t')
    try:
        ready = process.stdout.readline().strip() == b'READY'
        done_id = old('add', ctx.base + '/files/legacy-done.bin', out / 'legacy-done.bin')[1]
        finished = old('wait', done_id, 'Completed', 60000)[0] == 'REACHED'
        paused_id = old('addpaused', ctx.base + '/files/legacy-paused.bin', out / 'legacy-paused.bin')[1]
        old('quit')
        process.wait(timeout=60)
    finally:
        if process.poll() is None:
            process.kill()
    before = (state / 'downloads.bin').read_bytes()
    header_before = struct.unpack('<II', before[8:16])
    shell = Shell(ctx.exe, state, out)
    try:
        jobs = shell.status()
        listed = jobs.get(int(done_id), {}).get('status') == 'Completed' and jobs.get(int(paused_id), {}).get('status') == 'Paused' \
            and jobs[int(done_id)]['path'] == str(out / 'legacy-done.bin') and jobs[int(paused_id)]['name'] == 'legacy-paused.bin'
        no_requests_folder = not (state / 'requests').exists()
        mark = ctx.mark()
        shell.cmd('start', paused_id)
        resumed = shell.cmd('wait', paused_id, 'Completed', 60000)[0] == 'REACHED'
        entries = ctx.log(mark, '/files/legacy-paused.bin')
    finally:
        shell.close()
    after = (state / 'downloads.bin').read_bytes()
    header_after = struct.unpack('<II', after[8:16])
    ok = ready and finished and listed and no_requests_folder and resumed and all_carry(entries, None, None, OWN_AGENT) \
        and header_after == header_before and header_before[0] == 5 and not (state / 'requests').exists()
    return ok, '2.0 list (version %d, %d-byte jobs): listed unchanged=%s, no options folder=%s, resumed=%s with %s, saved again as version %d' % (
        header_before[0], header_before[1], listed, no_requests_folder, resumed, describe(entries[:1]), header_after[0])


CASES = [cookie_rules_on_the_wire, domain_cookies_on_localhost, cookie_rules_direct, redirect_location_resolution,
         cross_host_redirect_drops_cookies, same_host_redirect_keeps_cookies, protocol_relative_and_status_codes,
         relative_redirects_and_naming, redirect_limit, automatic_redirects_without_cookies, referer_and_agent_on_the_wire,
         plain_adds_stay_as_in_2_0, filename_hint_and_server_names, final_address_names, rename_if_exists,
         change_link_and_mirror_keep_options, saved_options_lifecycle, legacy_list_loads_unchanged]


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument('--bin', default=str(ROOT / 'build'))
    parser.add_argument('--keep', action='store_true')
    parser.add_argument('only', nargs='*')
    args = parser.parse_args()
    exe = Path(args.bin).resolve() / 'browser-requests-harness.exe'
    if not exe.exists():
        print('missing %s (build it with tests\\build_review_tests.ps1 first)' % exe)
        return 2
    run = ROOT / 'tests' / 'runs' / time.strftime('browser-%Y%m%d-%H%M%S')
    run.mkdir(parents=True)
    results = []
    ctx = Context(exe, run)
    try:
        for case in CASES:
            if args.only and not any(word in case.__name__ for word in args.only):
                continue
            started = time.monotonic()
            try:
                passed, details = case(ctx)
            except Exception as error:  # report and go on with the next case
                passed, details = False, 'exception: %r' % error
            result = 'SKIP' if passed is None else 'PASS' if passed else 'FAIL'
            results.append({'name': case.__name__, 'result': result, 'details': details, 'seconds': round(time.monotonic() - started, 2)})
            print('%s %s: %s' % (result, case.__name__, details), flush=True)
    finally:
        ctx.close()
    (run / 'results.json').write_text(json.dumps(results, indent=2), encoding='utf-8')
    failed = [r for r in results if r['result'] == 'FAIL']
    print('%d of %d passed (%d skipped); run folder %s' % (sum(r['result'] == 'PASS' for r in results), len(results),
                                                          sum(r['result'] == 'SKIP' for r in results), run))
    if not args.keep and not failed:
        shutil.rmtree(run, ignore_errors=True)
    return 1 if failed else 0


if __name__ == '__main__':
    raise SystemExit(main())
