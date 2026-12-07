"""Stream jobs in the engine (docs\\GRABBERS_2.1.md section 4), tested without any window.

Drives streams-harness.exe (tests\\streams_harness.c: the engine plus the real bridge, built by
tests\\build_review_tests.ps1) against tests\\hls_fixture.py (loopback HLS server) and ytdlp-stub.exe (a stand-in for
yt-dlp, built by tests\\build_media_tests.ps1). The harness runs in a controlled environment: PATH and LOCALAPPDATA
point into the run folder and DELTA_YTDLP / DELTA_FFMPEG choose the stub or a missing file, so the yt-dlp installed on
this PC is never used, except by --real-ytdlp, which runs it once against the loopback fixture (never the internet).

Usage:  python tests\\run_streams.py [--bin FOLDER] [--keep] [--real-ytdlp] [case-name-substring ...]
        FOLDER holds streams-harness.exe and ytdlp-stub.exe (default build\\grab-media).
        Runs in tests\\runs\\grab-media-streams-<time>\\ (removed when every case passes, unless --keep).
Output: PASS/FAIL lines and results.json in the run folder; exit code 1 on any failure.
"""
import argparse
import json
import os
import queue
import shutil
import subprocess
import sys
import threading
import time
from pathlib import Path

HERE = Path(__file__).resolve().parent
ROOT = HERE.parent
sys.path.insert(0, str(HERE))
from hls_fixture import REFERER, HlsFixture  # noqa: E402

AGENT = 'Mozilla/5.0 (Windows NT 10.0; Win64; x64) DeltaStreams/1.0'
SESSION = {'name': 'session', 'value': 'ok', 'domain': '127.0.0.1', 'path': '/', 'secure': False, 'hostOnly': True, 'httpOnly': False}
FOREIGN = {'name': 'foreign', 'value': 'no', 'domain': '.other.example', 'path': '/', 'secure': False, 'hostOnly': False, 'httpOnly': False}


class Shell:
    """One harness process on a state folder."""

    def __init__(self, exe, state, downloads, env):
        self.process = subprocess.Popen([str(exe), str(state), str(downloads)], stdin=subprocess.PIPE, stdout=subprocess.PIPE, env=env)
        self.lines = queue.Queue()
        self.next_id = 100
        threading.Thread(target=self._pump, daemon=True).start()
        if self.read() != ['READY']:
            raise RuntimeError('harness did not start')

    def _pump(self):
        for raw in self.process.stdout:
            self.lines.put(raw.decode('utf-8', errors='replace').rstrip('\r\n'))
        self.lines.put(None)

    def read_line(self, timeout=180):
        line = self.lines.get(timeout=timeout)
        if line is None:
            raise RuntimeError('harness exited unexpectedly')
        return line

    def read(self, timeout=180):
        return self.read_line(timeout).split('\t')

    def send(self, *arguments):
        self.process.stdin.write(('\t'.join(str(a) for a in arguments) + '\n').encode('utf-8'))
        self.process.stdin.flush()

    def cmd(self, *arguments):
        self.send(*arguments)
        return self.read()

    def status(self):
        self.send('status')
        jobs = {}
        while True:
            fields = self.read()
            if fields == ['END']:
                return jobs
            fields += [''] * (13 - len(fields))
            jobs[int(fields[1])] = {'kind': fields[2], 'status': fields[3], 'done': int(fields[4]), 'total': int(fields[5]),
                                    'name': fields[6], 'path': fields[7], 'error': fields[8], 'detail': fields[9],
                                    'seg_done': int(fields[10]), 'seg_total': int(fields[11]), 'page': fields[12]}

    def job(self, job_id):
        return self.status().get(job_id)

    def events(self):
        self.send('events')
        found = []
        while True:
            line = self.read_line()
            if line == 'END':
                return found
            found.append(json.loads(line.split('\t', 1)[1]))

    def bridge(self, command, **members):
        self.next_id += 1
        body = dict(members, id=self.next_id, cmd=command)
        self.send('bridge', json.dumps(body))
        line = self.read_line()
        text = line.split('\t', 1)[1]
        return self.next_id, (None if text == '(later)' else json.loads(text))

    def external(self, body):
        """A browser request through bridge_external_request: (result code, the external event)."""
        result = int(self.cmd('external', json.dumps(body))[1])
        events = [event for event in self.events() if event.get('event') == 'external']
        return result, events[-1] if events else None

    def env(self, name, value=''):
        return self.cmd('env', name, value)

    def wait(self, job_id, status, timeout_ms=30000):
        return self.cmd('wait', job_id, status, timeout_ms)

    def wait_for(self, job_id, field, text, timeout_ms=30000):
        return self.cmd('waitfor', job_id, field, text, timeout_ms)

    def idle(self, job_id, timeout_ms=15000):
        """Waits until the job's worker thread has ended (a pause shows at once, the workers stop a moment later)."""
        return self.cmd('idle', job_id, timeout_ms) == ['IDLE']

    def close(self):
        if self.process.poll() is None:
            try:
                self.process.stdin.write(b'quit\n')
                self.process.stdin.flush()
                self.process.wait(timeout=60)
            except Exception:
                self.process.kill()


class Run:
    def __init__(self, args):
        stamp = time.strftime('%Y%m%d-%H%M%S')
        self.folder = ROOT / 'tests' / 'runs' / ('grab-media-streams-%s-%d' % (stamp, os.getpid()))
        self.state = self.folder / 'state'
        self.downloads = self.folder / 'downloads'
        self.scripts = self.folder / 'scripts'
        self.tools = self.folder / 'tools'
        for folder in (self.state, self.downloads, self.scripts, self.tools, self.folder / 'local'):
            folder.mkdir(parents=True, exist_ok=True)
        self.bin = Path(args.bin).resolve()
        self.harness = self.bin / 'streams-harness.exe'
        self.stub = self.bin / 'ytdlp-stub.exe'
        self.ffmpeg = self.tools / 'ffmpeg.exe'
        self.ffmpeg.write_bytes(b'MZ')
        self.missing = self.folder / 'missing' / 'yt-dlp.exe'
        self.fixture = HlsFixture().start()
        self.results = []
        self.shell = None

    def url(self, path):
        return self.fixture.url + path

    def environment(self):
        env = {key: value for key, value in os.environ.items() if not key.upper().startswith('DELTA_')}
        system = os.environ.get('SystemRoot', r'C:\Windows')
        env.update(PATH=system + r'\System32;' + system, LOCALAPPDATA=str(self.folder / 'local'), DELTA_YTDLP=str(self.missing),
                   DELTA_FFMPEG=str(self.folder / 'missing' / 'ffmpeg.exe'), PYTHONIOENCODING='utf-8')
        return env

    def start_shell(self):
        self.shell = Shell(self.harness, self.state, self.downloads, self.environment())
        return self.shell

    def check(self, case, condition, name, detail=''):
        self.results.append({'case': case, 'check': name, 'ok': bool(condition), 'detail': str(detail)[:600]})
        print(('PASS' if condition else 'FAIL') + ': %s: %s%s' % (case, name, '' if condition else '  [%s]' % str(detail)[:400]), flush=True)
        return bool(condition)

    def script(self, name, lines):
        path = self.scripts / (name + '.txt')
        path.write_text('\n'.join(lines) + '\n', encoding='utf-8')
        return str(path)

    def use_stub(self, script_name=None, lines=None, ffmpeg=True):
        shell = self.shell
        shell.env('DELTA_YTDLP', str(self.stub))
        shell.env('DELTA_FFMPEG', str(self.ffmpeg) if ffmpeg else str(self.folder / 'missing' / 'ffmpeg.exe'))
        if script_name:
            shell.env('DELTA_STUB_SCRIPT', self.script(script_name, lines))

    def no_tools(self):
        self.shell.env('DELTA_YTDLP', str(self.missing))
        self.shell.env('DELTA_FFMPEG', str(self.folder / 'missing' / 'ffmpeg.exe'))

    def parts(self, job_id):
        return self.state / 'parts' / ('job-%d' % job_id)

    def sidecar(self, job_id):
        path = self.state / 'requests' / ('job-%d.json' % job_id)
        return json.loads(path.read_text(encoding='utf-8')) if path.exists() else None

    def add_stream(self, kind, url, title=None, start=True, directory=''):
        members = {'url': url, 'kind': kind, 'dir': directory, 'start': start}
        if title is not None:
            members['title'] = title
        _, reply = self.shell.bridge('addStream', **members)
        return reply

    def snapshot_job(self, job_id):
        _, reply = self.shell.bridge('snapshot')
        for job in reply.get('jobs', []):
            if job['id'] == job_id:
                return job
        return None

    def wait_segments(self, job_id, count, timeout=40):
        limit = time.time() + timeout
        while time.time() < limit:
            job = self.shell.job(job_id)
            if job and job['seg_done'] >= count:
                return job
            time.sleep(0.1)
        return self.shell.job(job_id)

    def gone(self, path, timeout=6):
        limit = time.time() + timeout
        while time.time() < limit:
            if not Path(path).exists():
                return True
            time.sleep(0.1)
        return not Path(path).exists()


def pid_gone(path, timeout=6):
    """The process whose id the stub wrote has ended (or never existed)."""
    import ctypes
    try:
        pid = int(Path(path).read_text().strip())
    except (OSError, ValueError):
        return False
    kernel = ctypes.windll.kernel32
    handle = kernel.OpenProcess(0x00100000, False, pid)   # SYNCHRONIZE
    if not handle:
        return True
    try:
        return kernel.WaitForSingleObject(handle, int(timeout * 1000)) == 0
    finally:
        kernel.CloseHandle(handle)


def read_args(path):
    data = Path(path).read_bytes().decode('utf-16-le')
    return data.split('\0')[:-1]

# ------------------------------------------------------------------ HLS cases


def case_ts_master(run):
    c, shell, expected = 'ts master', run.shell, run.fixture.content.expected['ts']
    reply = run.add_stream('hls', run.url('/ts/master.m3u8'))
    job_id = reply.get('job', 0) if reply else 0
    run.check(c, reply and reply.get('ok') and job_id > 0, 'addStream replies {"job": id}', reply)
    run.check(c, shell.wait(job_id, 'Completed')[0] == 'REACHED', 'completes')
    job = shell.job(job_id) or {}
    path = Path(job.get('path', ''))
    run.check(c, job.get('kind') == 'hls' and job.get('name') == 'master.ts' and path.parent == run.downloads, 'named after the playlist, .ts', job)
    run.check(c, path.exists() and path.read_bytes() == expected, 'the chosen variant, every segment in order')
    run.check(c, job.get('seg_done') == 8 and job.get('seg_total') == 8 and job.get('done') == job.get('total') == len(expected), 'segments and size', job)
    run.check(c, run.gone(run.parts(job_id)) and run.sidecar(job_id) is None, 'parts folder removed; no browser options, no sidecar')
    view = run.snapshot_job(job_id) or {}
    run.check(c, view.get('kind') == 'hls' and view.get('segments') == {'done': 8, 'total': 8} and view.get('page') == '' and 'tool' not in view,
              'snapshot JSON: kind, segments, page', view)
    _, detail = shell.bridge('detail', job=job_id)
    run.check(c, detail.get('ok') and 'segments' not in detail and 'files' not in detail and 'peers' not in detail, 'detail has no connection lanes', detail)


def case_fmp4_title(run):
    c, shell, expected = 'fmp4 title', run.shell, run.fixture.content.expected['fmp4']
    reply = run.add_stream('hls', run.url('/fmp4/index.m3u8'), title='Clip: Part 1')
    job_id = reply.get('job', 0)
    run.check(c, shell.wait(job_id, 'Completed')[0] == 'REACHED', 'completes')
    job = shell.job(job_id) or {}
    run.check(c, job.get('name') == 'Clip_ Part 1.mp4', 'title names the output; fMP4 becomes .mp4', job.get('name'))
    run.check(c, Path(job.get('path', '')).read_bytes() == expected, 'init section and byte ranges in order')
    sidecar = run.sidecar(job_id) or {}
    run.check(c, sidecar.get('title') == 'Clip: Part 1', 'title kept in the sidecar', sidecar)


def case_aes(run):
    c, shell, expected = 'aes-128', run.shell, run.fixture.content.expected['aes']
    run.fixture.reset()
    job_id = run.add_stream('hls', run.url('/aes/index.m3u8')).get('job', 0)
    run.check(c, shell.wait(job_id, 'Completed')[0] == 'REACHED', 'completes')
    job = shell.job(job_id) or {}
    run.check(c, Path(job.get('path', '')).read_bytes() == expected, 'decrypted: sequence IV, explicit IV, key rotation, METHOD=NONE')
    keys = [entry['path'] for entry in run.fixture.requests() if entry['path'].startswith('/aes/keys/')]
    run.check(c, sorted(keys) == ['/aes/keys/one.key', '/aes/keys/two.key'], 'each key fetched once', keys)


def case_browser_options(run):
    c, shell, expected = 'cookies referrer agent', run.shell, run.fixture.content.expected['cookie']
    run.fixture.reset()
    body = {'v': 2, 'kind': 'hls', 'url': run.url('/cookie/index.m3u8'), 'referrer': REFERER, 'userAgent': AGENT,
            'title': 'Guarded stream', 'source': 'media', 'cookies': [SESSION, FOREIGN]}
    result, event = shell.external(body)
    job_id = event.get('job', 0) if event else 0
    run.check(c, result == 1 and event and event.get('ok') and job_id > 0, 'browser request added (code 1, external event)', (result, event))
    run.check(c, shell.wait(job_id, 'Completed')[0] == 'REACHED', 'completes')
    job = shell.job(job_id) or {}
    run.check(c, Path(job.get('path', '')).read_bytes() == expected and job.get('name') == 'Guarded stream.ts', 'saved under the title', job.get('name'))
    log = [entry for entry in run.fixture.requests() if entry['path'].startswith('/cookie/')]
    kinds = sorted({entry['path'].rsplit('/', 1)[1].split('.')[-1] for entry in log})
    run.check(c, len(log) >= 5 and kinds == ['bin', 'm3u8', 'ts'], 'playlist, key and segments requested', [e['path'] for e in log])
    run.check(c, all(entry['cookie'] == 'session=ok' for entry in log), 'only the matching cookie on every request', [e['cookie'] for e in log])
    run.check(c, all(entry['referer'] == REFERER and entry['userAgent'] == AGENT for entry in log), 'referrer and user agent on every request')
    run.check(c, len([e for e in log if e['path'] == '/cookie/key.bin']) == 1, 'key fetched once')
    run.check(c, job.get('page') == REFERER, 'page = the referring page')
    sidecar = run.sidecar(job_id) or {}
    run.check(c, sidecar.get('page') == REFERER and sidecar.get('title') == 'Guarded stream' and sidecar.get('userAgent') == AGENT
              and len(sidecar.get('cookies', [])) == 2, 'sidecar keeps page, title, agent and cookies', sidecar)
    view = run.snapshot_job(job_id) or {}
    run.check(c, view.get('page') == REFERER, 'snapshot JSON page', view.get('page'))
    result, event = shell.external({'v': 2, 'kind': 'hls', 'url': run.url('/referer/index.m3u8'), 'referrer': REFERER})
    job_id = event.get('job', 0) if event else 0
    run.check(c, result == 1 and shell.wait(job_id, 'Completed')[0] == 'REACHED'
              and Path(shell.job(job_id)['path']).read_bytes() == run.fixture.content.expected['referer'], 'hotlink-protected stream with the referrer')
    job_id = run.add_stream('hls', run.url('/referer/index.m3u8')).get('job', 0)
    fields = shell.wait(job_id, 'Error')
    run.check(c, fields[0] == 'REACHED' and '403' in (shell.job(job_id) or {}).get('error', ''), 'the same stream without the referrer fails (HTTP 403)', fields)


def case_pause_resume(run):
    c, shell, expected = 'pause resume', run.shell, run.fixture.content.expected['slow']
    shell.cmd('set', 'connections', 2)
    run.fixture.reset()
    job_id = run.add_stream('hls', run.url('/slow/index.m3u8'), title='Slow stream').get('job', 0)
    job = run.wait_segments(job_id, 2)
    run.check(c, job and job['seg_done'] >= 2 and job['status'] == 'Downloading' and job['detail'].startswith('Segment '), 'progress: "Segment n of 6"', job)
    shell.cmd('pause', job_id)
    run.check(c, shell.wait(job_id, 'Paused', 10000)[0] == 'REACHED' and shell.idle(job_id), 'pauses; its workers stop')
    finished = sorted(int(p.name[4:9]) for p in run.parts(job_id).glob('seg-*.part'))
    run.check(c, len(finished) >= 2 and not list(run.parts(job_id).glob('*.tmp')), 'finished segments kept, no partial ones', finished)
    run.fixture.reset()
    shell.cmd('start', job_id)
    run.check(c, shell.wait(job_id, 'Completed', 60000)[0] == 'REACHED', 'resumes and completes')
    fetched = {entry['path'] for entry in run.fixture.requests()}
    run.check(c, not any('/slow/seg%d.ts' % index in fetched for index in finished), 'segments saved before the pause are not fetched again', sorted(fetched))
    job = shell.job(job_id) or {}
    run.check(c, Path(job.get('path', '')).read_bytes() == expected and job.get('seg_done') == job.get('seg_total') == 6, 'complete file')
    shell.cmd('set', 'connections', 4)


def case_outage(run):
    c, shell, expected = 'outage parking', run.shell, run.fixture.content.expected['slow']
    shell.cmd('set', 'connections', 2)
    shell.cmd('set', 'auto_retry', 1)
    run.fixture.reset()
    job_id = run.add_stream('hls', run.url('/slow/index.m3u8'), title='Outage stream').get('job', 0)
    run.wait_segments(job_id, 1)
    run.fixture.set_outage('503')
    fields = shell.wait(job_id, 'Waiting', 40000)
    job = shell.job(job_id) or {}
    run.check(c, fields[0] == 'REACHED' and 'retries by itself' in job.get('detail', ''), 'server outage parks the job (Waiting)', (fields, job))
    saved = sorted(int(p.name[4:9]) for p in run.parts(job_id).glob('seg-*.part'))
    run.fixture.set_outage('off')
    marker = len(run.fixture.requests())
    run.check(c, shell.wait(job_id, 'Completed', 90000)[0] == 'REACHED', 'retries by itself and completes after the outage')
    later = {entry['path'] for entry in run.fixture.requests()[marker:]}
    run.check(c, saved and not any('/slow/seg%d.ts' % index in later for index in saved), 'segments saved before the outage are kept', (saved, sorted(later)))
    run.check(c, Path((shell.job(job_id) or {}).get('path', '')).read_bytes() == expected, 'complete file')
    shell.cmd('set', 'auto_retry', 0)
    shell.cmd('set', 'connections', 4)


def case_restart(run):
    c, expected = 'restart', run.fixture.content.expected['slow']
    shell = run.shell
    shell.cmd('set', 'connections', 2)
    job_id = run.add_stream('hls', run.url('/slow/index.m3u8'), title='Restart stream').get('job', 0)
    run.wait_segments(job_id, 2)
    shell.cmd('pause', job_id)
    shell.wait(job_id, 'Paused', 10000)
    shell.cmd('set', 'connections', 4)
    shell.close()
    shell = run.start_shell()
    job = shell.job(job_id) or {}
    run.check(c, job.get('kind') == 'hls' and job.get('status') == 'Paused' and job.get('seg_done', 0) >= 2 and job.get('seg_total') == 6
              and job.get('done', 0) > 0, 'after a restart: still a paused stream with its saved segments', job)
    shell.cmd('start', job_id)
    run.check(c, shell.wait(job_id, 'Completed', 60000)[0] == 'REACHED' and Path(shell.job(job_id)['path']).read_bytes() == expected, 'resumes after the restart')


def case_errors(run):
    c, shell = 'stream errors', run.shell
    shell.cmd('set', 'auto_retry', 1)
    cases = [('/live/index.m3u8', "Live streams can't be saved."), ('/protected/index.m3u8', "This stream is protected and can't be saved."),
             ('/missing/index.m3u8', '404'), ('/html/index.m3u8', 'web page'), ('/big/index.m3u8', '20 000 segments')]
    for path, text in cases:
        job_id = run.add_stream('hls', run.url(path)).get('job', 0)
        fields = shell.wait(job_id, 'Error', 40000)
        error = (shell.job(job_id) or {}).get('error', '')
        run.check(c, fields[0] == 'REACHED' and text in error, '%s -> error, not parked' % path, (fields, error))
    shell.cmd('set', 'auto_retry', 0)


def case_remove(run):
    c, shell = 'remove stream', run.shell
    shell.cmd('set', 'connections', 2)
    job_id = run.add_stream('hls', run.url('/slow/index.m3u8'), title='Removed stream').get('job', 0)
    run.wait_segments(job_id, 1)
    run.check(c, run.parts(job_id).exists(), 'parts folder exists while running')
    shell.cmd('remove', job_id)
    run.check(c, job_id not in shell.status(), 'job gone')
    run.check(c, run.gone(run.parts(job_id), 10), 'parts folder deleted')
    run.check(c, not (run.downloads / 'Removed stream.ts').exists(), 'no output')
    shell.cmd('set', 'connections', 4)


def case_name_taken(run):
    c, shell = 'name taken', run.shell
    taken = run.downloads / 'taken.ts'
    taken.write_bytes(b'keep')
    job_id = run.add_stream('hls', run.url('/ts/hi/index.m3u8'), title='taken').get('job', 0)
    run.check(c, shell.wait(job_id, 'Completed')[0] == 'REACHED', 'completes')
    job = shell.job(job_id) or {}
    run.check(c, job.get('name') == 'taken (2).ts' and taken.read_bytes() == b'keep', 'an existing file is never replaced: "taken (2).ts"', job.get('name'))


def case_separate(run):
    c, shell = 'separate sound', run.shell
    run.no_tools()
    job_id = run.add_stream('hls', run.url('/separate/master.m3u8')).get('job', 0)
    fields = shell.wait(job_id, 'Error')
    job = shell.job(job_id) or {}
    run.check(c, fields[0] == 'REACHED' and job.get('kind') == 'hls' and 'keeps its sound separately' in job.get('error', '')
              and 'yt-dlp' in job.get('error', ''), 'without yt-dlp: the contract message (mentions yt-dlp)', job)
    args_file = run.folder / 'separate-args.bin'
    run.use_stub('separate', [
        'args ' + str(args_file), 'out [delta-title] Separate Stream', 'out [delta] downloading|0|5000|NA|NA|NA',
        'out [delta] finished|5000|5000|NA|NA|NA', 'out [Merger] Merging formats into "{dir}\\Separate Stream [sep].mp4"',
        'file Separate Stream [sep].mp4 5000', 'out [delta-file] {dir}\\Separate Stream [sep].mp4', 'exit 0'])
    url = run.url('/separate/master.m3u8')
    job_id = run.add_stream('hls', url).get('job', 0)
    fields = shell.wait_for(job_id, 'kind', 'media')
    run.check(c, fields[0] == 'REACHED', 'with yt-dlp: the job becomes a page video job', fields)
    run.check(c, shell.wait(job_id, 'Completed')[0] == 'REACHED', 'yt-dlp saves it')
    job = shell.job(job_id) or {}
    run.check(c, job.get('name') == 'Separate Stream [sep].mp4' and Path(job.get('path', '')).stat().st_size == 5000, 'file from yt-dlp', job)
    args = read_args(args_file) if args_file.exists() else []
    run.check(c, args[-2:] == ['--', url], 'yt-dlp got the same link', args[-3:])
    view = run.snapshot_job(job_id) or {}
    run.check(c, view.get('kind') == 'media' and view.get('tool') == 'yt-dlp' and 'segments' not in view, 'snapshot JSON: media, tool', view)

# ------------------------------------------------------------------ page video cases (yt-dlp stub)


def case_media_full(run):
    c, shell = 'page video', run.shell
    url = 'https://video.example/watch?v=m1'
    run.use_stub('full', [
        'out [delta-title] Media T\u00eftle', 'out [delta] downloading|0|1000|NA|NA|NA', 'out [delta] downloading|500|1000|NA|250.0|2',
        'out [delta] finished|1000|1000|NA|NA|NA', 'out [delta] downloading|100|300|NA|50.0|4', 'out [delta] finished|300|300|NA|NA|NA',
        'out [Merger] Merging formats into "{dir}\\Media T\u00eftle [m1].mp4"', 'sleep 1500', 'file Media T\u00eftle [m1].mp4 1300',
        'out [delta-file] {dir}\\Media T\u00eftle [m1].mp4', 'exit 0'])
    result, event = shell.external({'v': 2, 'kind': 'page', 'url': url, 'title': 'Media Title', 'referrer': REFERER, 'userAgent': AGENT})
    job_id = event.get('job', 0) if event else 0
    run.check(c, result == 1 and job_id > 0, 'page request added', (result, event))
    fields = shell.wait_for(job_id, 'detail', 'Merging video and sound')
    run.check(c, fields[0] == 'REACHED' and fields[1] == 'Downloading', 'detail "Merging video and sound" while the status stays downloading', fields)
    view = run.snapshot_job(job_id) or {}
    run.check(c, view.get('kind') == 'media' and view.get('tool') == 'yt-dlp' and view.get('page') == url and view.get('status') == 'downloading'
              and 'Merging' in view.get('detail', ''), 'snapshot JSON while merging', view)
    run.check(c, shell.wait(job_id, 'Completed')[0] == 'REACHED', 'completes')
    job = shell.job(job_id) or {}
    path = Path(job.get('path', ''))
    run.check(c, job.get('name') == 'Media T\u00eftle [m1].mp4' and path.parent == run.downloads and path.stat().st_size == 1300
              and job.get('done') == job.get('total') == 1300, 'final file and name from [delta-file] (UTF-8)', job)
    run.check(c, run.gone(run.parts(job_id)), 'temporary folder removed')
    sidecar = run.sidecar(job_id) or {}
    run.check(c, sidecar.get('page') == url and sidecar.get('title') == 'Media Title', 'sidecar title and page', sidecar)


def case_media_arguments(run):
    c, shell = 'page video arguments', run.shell
    args_file, cookies_file = run.folder / 'media-args.bin', run.folder / 'media-cookies.txt'
    lines = ['args ' + str(args_file), 'cookies ' + str(cookies_file), 'file args-video.mp4 10', 'out [delta-file] {dir}\\args-video.mp4', 'exit 0']
    run.use_stub('arguments', lines)
    url = 'https://video.example/watch?v=args'
    cookies = [SESSION, {'name': 'site', 'value': 'v1', 'domain': '.example.org', 'path': '/videos', 'secure': True, 'hostOnly': False,
                         'httpOnly': True, 'expires': 1893456000}]
    result, event = shell.external({'v': 2, 'kind': 'page', 'url': url, 'referrer': REFERER, 'userAgent': AGENT, 'cookies': cookies})
    job_id = event.get('job', 0) if event else 0
    run.check(c, result == 1 and shell.wait(job_id, 'Completed')[0] == 'REACHED', 'completes')
    args = read_args(args_file) if args_file.exists() else []
    temp = str(run.parts(job_id))

    def value(option, index=0):
        positions = [i for i, item in enumerate(args) if item == option]
        return args[positions[index] + 1] if len(positions) > index and positions[index] + 1 < len(args) else None
    run.check(c, value('--referer') == REFERER and value('--user-agent') == AGENT, 'referrer and user agent passed', args)
    run.check(c, value('--cookies') == temp + '\\cookies.txt', 'cookies passed as a file in the job folder', value('--cookies'))
    run.check(c, value('-P') == str(run.downloads) and value('-P', 1) == 'temp:' + temp, 'download and temporary folders', (value('-P'), value('-P', 1)))
    run.check(c, value('--ffmpeg-location') == str(run.tools) and value('-f') == 'bv*+ba/b' and value('--encoding') == 'utf-8', 'ffmpeg, formats, encoding')
    run.check(c, args[-2:] == ['--', url], 'the link last, after "--"', args[-2:])
    text = cookies_file.read_text(encoding='utf-8') if cookies_file.exists() else ''
    run.check(c, text.startswith('# Netscape HTTP Cookie File\n') and '127.0.0.1\tFALSE\t/\tFALSE\t0\tsession\tok\n' in text
              and '.example.org\tTRUE\t/videos\tTRUE\t1893456000\tsite\tv1\n' in text, 'yt-dlp read a Netscape cookies file', text)
    run.check(c, run.gone(run.parts(job_id)), 'cookies file and temporary folder deleted after the run')
    run.use_stub('arguments-no-ffmpeg', lines, ffmpeg=False)
    job_id = run.add_stream('media', 'https://video.example/watch?v=plain').get('job', 0)
    run.check(c, shell.wait(job_id, 'Completed')[0] == 'REACHED', 'completes without ffmpeg')
    args = read_args(args_file) if args_file.exists() else []
    run.check(c, value('-f') == 'b' and '--ffmpeg-location' not in args and '--merge-output-format' not in args and '--cookies' not in args,
              'without ffmpeg: -f b, no merge options; no cookies, no file', args)


def case_media_failures(run):
    c, shell = 'page video failures', run.shell
    run.use_stub('error', ['err ERROR: [generic] first problem', 'out WARNING: ignored', 'err ERROR: [generic] Unable to download webpage: test failure', 'exit 1'])
    job_id = run.add_stream('media', 'https://video.example/watch?v=err').get('job', 0)
    fields = shell.wait(job_id, 'Error')
    run.check(c, fields[0] == 'REACHED' and (shell.job(job_id) or {}).get('error') == '[generic] Unable to download webpage: test failure', 'last ERROR line', fields)
    run.use_stub('nofile', ['out [delta] finished|10|10|NA|NA|NA', 'exit 0'])
    job_id = run.add_stream('media', 'https://video.example/watch?v=nofile').get('job', 0)
    shell.wait(job_id, 'Error')
    run.check(c, (shell.job(job_id) or {}).get('error') == 'yt-dlp finished but saved no file.', 'exit 0 without a file')
    run.use_stub('code', ['exit 7'])
    job_id = run.add_stream('media', 'https://video.example/watch?v=code').get('job', 0)
    shell.wait(job_id, 'Error')
    run.check(c, (shell.job(job_id) or {}).get('error') == 'yt-dlp stopped (exit code 7)', 'exit code message')


def case_media_pause_resume(run):
    c, shell = 'page video pause', run.shell
    pid_file, args_file = run.folder / 'pause.pid', run.folder / 'resume-args.bin'
    run.use_stub('pause', ['pid ' + str(pid_file), 'out [delta] downloading|100|1000|NA|NA|NA', 'tempfile clip.f137.mp4.part 100', 'hang'])
    job_id = run.add_stream('media', 'https://video.example/watch?v=pause', title='Pause video').get('job', 0)
    run.check(c, shell.wait(job_id, 'Downloading')[0] == 'REACHED', 'downloading')
    started = time.time()
    shell.cmd('pause', job_id)
    run.check(c, shell.wait(job_id, 'Paused', 10000)[0] == 'REACHED' and shell.idle(job_id) and time.time() - started < 5, 'pauses within seconds')
    run.check(c, pid_gone(pid_file), 'yt-dlp ended (Job object)')
    run.check(c, (run.parts(job_id) / 'clip.f137.mp4.part').exists(), 'partial file kept for --continue')
    run.use_stub('resume', ['args ' + str(args_file), 'out [delta] downloading|1000|1000|NA|NA|NA', 'file Pause video [p].mp4 1000',
                            'out [delta-file] {dir}\\Pause video [p].mp4', 'exit 0'])
    shell.cmd('start', job_id)
    run.check(c, shell.wait(job_id, 'Completed')[0] == 'REACHED', 'resumes: yt-dlp runs again and completes')
    run.check(c, '--continue' in (read_args(args_file) if args_file.exists() else []), 'the new run continues (--continue)')
    run.check(c, run.gone(run.parts(job_id)), 'temporary folder removed after completion')


def case_media_remove(run):
    c, shell = 'page video remove', run.shell
    pid_file = run.folder / 'remove.pid'
    run.use_stub('remove', ['pid ' + str(pid_file), 'out [delta-title] W\u00f6rld Video', 'out [delta] downloading|10|1000|NA|NA|NA',
                            'tempfile x.part 10', 'hang'])
    job_id = run.add_stream('media', 'https://video.example/watch?v=remove').get('job', 0)
    fields = shell.wait_for(job_id, 'name', 'W\u00f6rld Video')
    run.check(c, fields[0] == 'REACHED', 'the title names the job until the file is known', fields)
    time.sleep(0.3)
    shell.cmd('remove', job_id)
    run.check(c, job_id not in shell.status(), 'job gone')
    run.check(c, pid_gone(pid_file), 'yt-dlp ended')
    run.check(c, run.gone(run.parts(job_id), 10), 'parts\\job-<id> deleted')


def case_needs_tool(run):
    c, shell = 'needs tool', run.shell
    run.no_tools()
    before = set(shell.status())
    result, event = shell.external({'v': 2, 'kind': 'page', 'url': 'https://video.example/watch?v=tool'})
    run.check(c, result == 4 and event and not event.get('ok') and 'winget install yt-dlp.yt-dlp' in event.get('error', ''),
              'browser page request without yt-dlp: code 4 (needs-tool) and the winget command', (result, event))
    _, reply = shell.bridge('addStream', url='https://video.example/watch?v=tool', kind='media', dir='', start=True)
    run.check(c, reply and not reply.get('ok') and 'yt-dlp' in reply.get('error', '') and 'winget install yt-dlp.yt-dlp' in reply.get('error', ''),
              'Add dialog refuses with the install command', reply)
    run.check(c, set(shell.status()) == before, 'nothing added')
    run.use_stub()
    job_id = run.add_stream('media', 'https://video.example/watch?v=gone', start=False).get('job', 0)
    run.no_tools()
    shell.cmd('start', job_id)
    shell.wait(job_id, 'Error')
    error = (shell.job(job_id) or {}).get('error', '')
    run.check(c, error == 'Install yt-dlp: winget install yt-dlp.yt-dlp (and ffmpeg: winget install Gyan.FFmpeg)', 'an existing page video job gets the install hint', error)
    view = run.snapshot_job(job_id) or {}
    run.check(c, view.get('status') == 'error' and 'yt-dlp' in view.get('error', ''), 'the interface sees a tool problem (needsTool)', view)


def case_tools(run):
    c, shell = 'getTools', run.shell
    copy = run.tools / 'yt-dlp.exe'
    shutil.copyfile(run.stub, copy)
    shell.env('DELTA_YTDLP', str(copy))
    shell.env('DELTA_FFMPEG', str(run.ffmpeg))
    shell.env('DELTA_STUB_VERSION', '2099.12.31')
    shell.events()
    request_id, reply = shell.bridge('getTools')
    run.check(c, reply is None, 'answered later (yt-dlp --version runs on a worker thread)')
    answer = None
    limit = time.time() + 30
    while time.time() < limit and answer is None:
        answer = next((event for event in shell.events() if event.get('id') == request_id), None)
        time.sleep(0.1)
    expected = {'id': request_id, 'ok': True, 'ytdlp': {'found': True, 'path': str(copy), 'version': '2099.12.31'},
                'ffmpeg': {'found': True, 'path': str(run.ffmpeg)}}
    run.check(c, answer == expected, 'reply posted with the request id, exactly the contract shape', answer)
    run.no_tools()
    request_id, reply = shell.bridge('getTools')
    answer = None
    limit = time.time() + 30
    while time.time() < limit and answer is None:
        answer = next((event for event in shell.events() if event.get('id') == request_id), None)
        time.sleep(0.1)
    run.check(c, answer and answer['ytdlp'] == {'found': False, 'path': '', 'version': ''} and answer['ffmpeg'] == {'found': False, 'path': ''},
              'tools missing', answer)
    shell.env('DELTA_STUB_VERSION', '')

def option(args, name, index=0):
    positions = [i for i, item in enumerate(args) if item == name]
    return args[positions[index] + 1] if len(positions) > index and positions[index] + 1 < len(args) else None


def case_formats(run):
    """2.2: what a stream or page video is saved as (best, a picture limit, or MP3)."""
    c, shell = 'formats', run.shell
    # a page video limited to 720p: yt-dlp sorts by res:720; the snapshot and the sidecar keep the format
    args_file = run.folder / 'format-720-args.bin'
    run.use_stub('format-720', ['args ' + str(args_file), 'out [delta] finished|20|20|NA|NA|NA', 'out [delta-step] merge', 'sleep 1500',
                                'file Clip [f7].mp4 20', 'out [delta-file] {dir}\\Clip [f7].mp4', 'exit 0'])
    result, event = shell.external({'v': 2, 'kind': 'page', 'url': 'https://video.example/watch?v=f7', 'format': '720p'})
    job_id = event.get('job', 0) if event else 0
    run.check(c, result == 1 and job_id > 0, '720p page request added', (result, event))
    fields = shell.wait_for(job_id, 'detail', 'Merging video and sound')
    run.check(c, fields[0] == 'REACHED' and fields[1] == 'Downloading', '[delta-step] merge: "Merging video and sound"', fields)
    view = run.snapshot_job(job_id) or {}
    run.check(c, view.get('format') == '720p' and view.get('category') == 'Videos', 'snapshot JSON carries the format', view)
    run.check(c, shell.wait(job_id, 'Completed')[0] == 'REACHED', '720p completes')
    args = read_args(args_file) if args_file.exists() else []
    run.check(c, option(args, '-S') == 'res:720,fps,ext:mp4:m4a' and option(args, '-f') == 'bv*+ba/b' and '-x' not in args
              and 'post_process:[delta-step] %(requested_formats&merge|single)s' in args, 'yt-dlp sorts by res:720 and prints the step', args)
    run.check(c, (run.sidecar(job_id) or {}).get('format') == '720p', 'sidecar keeps the format', run.sidecar(job_id))

    # MP3: extraction arguments, "Converting to MP3" while ffmpeg works, filed under Music, saved as .mp3
    args_file = run.folder / 'format-mp3-args.bin'
    run.use_stub('format-mp3', ['args ' + str(args_file), 'out [delta-title] Song T\u00eftle', 'out [delta] downloading|0|500|NA|NA|NA',
                                'out [delta] finished|500|500|NA|NA|NA', 'out [delta-step] single', 'sleep 1500',
                                'file Song T\u00eftle [s1].mp3 700', 'out [delta-file] {dir}\\Song T\u00eftle [s1].mp3', 'exit 0'])
    result, event = shell.external({'v': 2, 'kind': 'page', 'url': 'https://video.example/watch?v=s1', 'format': 'mp3', 'referrer': REFERER})
    job_id = event.get('job', 0) if event else 0
    run.check(c, result == 1 and job_id > 0, 'MP3 page request added', (result, event))
    view = run.snapshot_job(job_id) or {}
    run.check(c, view.get('kind') == 'media' and view.get('format') == 'mp3' and view.get('category') == 'Music', 'an MP3 job is filed under Music', view)
    fields = shell.wait_for(job_id, 'detail', 'Converting to MP3')
    run.check(c, fields[0] == 'REACHED' and fields[1] == 'Downloading', '"Converting to MP3" while the status stays downloading', fields)
    run.check(c, shell.wait(job_id, 'Completed')[0] == 'REACHED', 'MP3 completes')
    job, view = shell.job(job_id) or {}, run.snapshot_job(job_id) or {}
    run.check(c, job.get('name') == 'Song T\u00eftle [s1].mp3' and Path(job.get('path', '')).stat().st_size == 700 and view.get('category') == 'Music',
              'saved as .mp3 under Music', (job, view.get('category')))
    args = read_args(args_file) if args_file.exists() else []
    run.check(c, option(args, '-f') == 'ba/b' and '-x' in args and option(args, '--audio-format') == 'mp3' and option(args, '--audio-quality') == '0'
              and '--embed-metadata' in args and '--embed-thumbnail' in args and option(args, '--convert-thumbnails') == 'jpg'
              and option(args, '--ffmpeg-location') == str(run.tools) and '-S' not in args and '--merge-output-format' not in args,
              'yt-dlp turns the sound into a tagged MP3', args)
    run.check(c, (run.sidecar(job_id) or {}).get('format') == 'mp3', 'sidecar: format mp3', run.sidecar(job_id))

    # one file and no merge: "Finishing the video"
    run.use_stub('format-single', ['out [delta-step] single', 'sleep 1500', 'file One [o1].mp4 10', 'out [delta-file] {dir}\\One [o1].mp4', 'exit 0'])
    job_id = run.add_stream('media', 'https://video.example/watch?v=o1').get('job', 0)
    fields = shell.wait_for(job_id, 'detail', 'Finishing the video')
    run.check(c, fields[0] == 'REACHED', 'one file: "Finishing the video", not "Merging"', fields)
    run.check(c, shell.wait(job_id, 'Completed')[0] == 'REACHED' and (run.snapshot_job(job_id) or {}).get('format') == 'best',
              'no format asked: best', run.snapshot_job(job_id))

    # the Add dialog's addStream takes a format too; an unknown one is refused everywhere
    args_file = run.folder / 'format-add-args.bin'
    run.use_stub('format-add', ['args ' + str(args_file), 'file Add [a1].mp4 10', 'out [delta-file] {dir}\\Add [a1].mp4', 'exit 0'])
    _, reply = shell.bridge('addStream', url='https://video.example/watch?v=a1', kind='media', dir='', start=True, format='1080p')
    job_id = reply.get('job', 0) if reply else 0
    run.check(c, job_id > 0 and shell.wait(job_id, 'Completed')[0] == 'REACHED', 'addStream with format 1080p completes', reply)
    args = read_args(args_file) if args_file.exists() else []
    run.check(c, option(args, '-S') == 'res:1080,fps,ext:mp4:m4a', 'the Add dialog format reaches yt-dlp', args)
    before = set(shell.status())
    _, reply = shell.bridge('addStream', url='https://video.example/watch?v=bad', kind='media', dir='', start=True, format='4k')
    run.check(c, reply and not reply.get('ok') and 'format' in reply.get('error', ''), 'addStream: unknown format refused', reply)
    result, _ = shell.external({'v': 2, 'kind': 'page', 'url': 'https://video.example/watch?v=bad', 'format': '4k'})
    run.check(c, result == 3 and set(shell.status()) == before, 'browser request with an unknown format: invalid (3), nothing added', result)

    # MP3 without ffmpeg: hand-off code 5 with the ffmpeg command, nothing added; an existing MP3 job gets the same hint
    run.use_stub(ffmpeg=False)
    result, event = shell.external({'v': 2, 'kind': 'page', 'url': 'https://video.example/watch?v=noff', 'format': 'mp3'})
    run.check(c, result == 5 and event and not event.get('ok') and 'winget install Gyan.FFmpeg' in event.get('error', '') and set(shell.status()) == before,
              'MP3 without ffmpeg: code 5 and the ffmpeg command', (result, event))
    _, reply = shell.bridge('addStream', url='https://video.example/watch?v=noff', kind='media', dir='', start=True, format='mp3')
    run.check(c, reply and not reply.get('ok') and 'Gyan.FFmpeg' in reply.get('error', '') and set(shell.status()) == before,
              'Add dialog: MP3 without ffmpeg refused with the command', reply)
    run.use_stub()
    _, reply = shell.bridge('addStream', url='https://video.example/watch?v=later', kind='media', dir='', start=False, format='mp3')
    job_id = reply.get('job', 0) if reply else 0
    run.use_stub(ffmpeg=False)
    shell.cmd('start', job_id)
    shell.wait(job_id, 'Error')
    error = (shell.job(job_id) or {}).get('error', '')
    run.check(c, error == 'MP3 needs ffmpeg. Install it with: winget install Gyan.FFmpeg', 'an MP3 job whose ffmpeg is gone fails with the command', error)
    shell.cmd('remove', job_id)

    # a stream playlist: a picture limit picks the variant; MP3 hands the playlist to yt-dlp
    result, event = shell.external({'v': 2, 'kind': 'hls', 'url': run.url('/ts/master.m3u8'), 'format': '480p', 'title': 'Small stream'})
    job_id = event.get('job', 0) if event else 0
    run.check(c, result == 1 and shell.wait(job_id, 'Completed')[0] == 'REACHED', '480p stream completes', (result, event))
    job = shell.job(job_id) or {}
    path = Path(job.get('path', ''))
    run.check(c, job.get('kind') == 'hls' and path.exists() and path.read_bytes() == run.fixture.content.expected['ts-lo'],
              '480p: the 640x360 variant, not the 720p one', job)
    run.use_stub('format-hls-mp3', ['file Stream [hls].mp3 30', 'out [delta-file] {dir}\\Stream [hls].mp3', 'exit 0'])
    result, event = shell.external({'v': 2, 'kind': 'hls', 'url': run.url('/ts/master.m3u8'), 'format': 'mp3', 'referrer': REFERER})
    job_id = event.get('job', 0) if event else 0
    view = run.snapshot_job(job_id) or {}
    run.check(c, result == 1 and view.get('kind') == 'media' and view.get('format') == 'mp3' and view.get('page') == REFERER,
              'MP3 from a stream playlist: a yt-dlp job, page = the referring page', view)
    run.check(c, shell.wait(job_id, 'Completed')[0] == 'REACHED', 'MP3 from a stream playlist completes')

    # the format survives a restart
    run.use_stub()
    _, reply = shell.bridge('addStream', url='https://video.example/watch?v=keep', kind='media', dir='', start=False, format='mp3')
    job_id = reply.get('job', 0) if reply else 0
    shell.close()
    shell = run.start_shell()
    view = run.snapshot_job(job_id) or {}
    run.check(c, view.get('format') == 'mp3' and view.get('category') == 'Music' and view.get('status') == 'paused',
              'after a restart: still a paused MP3 job', view)
    shell.cmd('remove', job_id)

# ------------------------------------------------------------------ optional: the real yt-dlp against the fixture


def find_real_tool(name):
    local = Path(os.environ.get('LOCALAPPDATA', ''))
    for folder in os.environ.get('PATH', '').split(os.pathsep):
        candidate = Path(folder.strip().strip('"')) / name
        if folder.strip() and candidate.is_file():
            return candidate
    packages = local / 'Microsoft' / 'WinGet' / 'Packages'
    for candidate in sorted(packages.glob('*/' + name)) + sorted(packages.glob('*/*/bin/' + name)):
        return candidate
    return None


def make_real_media(run, ffmpeg):
    """Genuine H.264 / AAC HLS media made locally by ffmpeg's test sources: a video-only and a sound-only playlist
    (a master with a separate AUDIO group) and a muxed playlist. Nothing is fetched from anywhere."""
    folder = run.folder / 'real'
    folder.mkdir(exist_ok=True)
    video = ['-f', 'lavfi', '-i', 'testsrc2=duration=4:size=320x180:rate=25']
    sound = ['-f', 'lavfi', '-i', 'sine=frequency=440:duration=4']
    h264 = ['-c:v', 'libx264', '-preset', 'ultrafast', '-pix_fmt', 'yuv420p', '-g', '25']
    hls = ['-f', 'hls', '-hls_time', '1', '-hls_playlist_type', 'vod']
    for arguments in (video + h264 + hls + ['-hls_segment_filename', 'v%03d.ts', 'video.m3u8'],
                      sound + ['-c:a', 'aac', '-b:a', '64k'] + hls + ['-hls_segment_filename', 'a%03d.ts', 'audio.m3u8'],
                      video + sound + h264 + ['-c:a', 'aac', '-b:a', '64k', '-shortest'] + hls + ['-hls_segment_filename', 'm%03d.ts', 'muxed.m3u8']):
        subprocess.run([str(ffmpeg), '-hide_banner', '-loglevel', 'error', '-y'] + arguments, cwd=str(folder), check=True, timeout=180)
    master = ('#EXTM3U\n#EXT-X-VERSION:3\n'
              '#EXT-X-MEDIA:TYPE=AUDIO,GROUP-ID="aud",NAME="English",LANGUAGE="en",DEFAULT=YES,AUTOSELECT=YES,URI="audio.m3u8"\n'
              '#EXT-X-STREAM-INF:BANDWIDTH=600000,RESOLUTION=320x180,CODECS="avc1.42c00d,mp4a.40.2",AUDIO="aud"\nvideo.m3u8\n')
    (folder / 'master.m3u8').write_text(master, encoding='utf-8')
    run.fixture.add_folder('/real/', str(folder))
    # The same master under a non-ASCII name: yt-dlp's generic title comes from it, so [delta-title] / [delta-file]
    # carry UTF-8 (the reason for --encoding utf-8).
    run.fixture.add_file('/real/vid%C3%A9o-%E6%97%A5%E6%9C%AC.m3u8', master.encode('utf-8'), 'application/vnd.apple.mpegurl')
    return folder


def probe_streams(ffmpeg, path):
    ffprobe = Path(ffmpeg).with_name('ffprobe.exe')
    if not ffprobe.exists():
        return None
    result = subprocess.run([str(ffprobe), '-v', 'error', '-show_entries', 'stream=codec_type,codec_name', '-of', 'csv=p=0', str(path)],
                            capture_output=True, text=True, timeout=60)
    return sorted(line.strip() for line in result.stdout.splitlines() if line.strip())


def case_real_ytdlp(run):
    c, shell = 'real yt-dlp (loopback)', run.shell
    ytdlp, ffmpeg = find_real_tool('yt-dlp.exe'), find_real_tool('ffmpeg.exe')
    if not run.check(c, ytdlp is not None and ffmpeg is not None, 'yt-dlp and ffmpeg installed', (ytdlp, ffmpeg)):
        return
    make_real_media(run, ffmpeg)
    shell.env('DELTA_YTDLP', str(ytdlp))
    shell.env('DELTA_FFMPEG', str(ffmpeg))
    _, version = shell.bridge('getTools')
    answer = None
    limit = time.time() + 60
    while time.time() < limit and answer is None:
        answer = next((event for event in shell.events() if 'ytdlp' in event), None)
        time.sleep(0.2)
    run.check(c, answer and answer['ytdlp']['found'] and answer['ytdlp']['version'] and answer['ffmpeg']['found'], 'getTools finds both, with the version', answer)
    run.fixture.reset()
    url = run.url('/real/vid%C3%A9o-%E6%97%A5%E6%9C%AC.m3u8')
    result, event = shell.external({'v': 2, 'kind': 'page', 'url': url, 'referrer': REFERER, 'userAgent': AGENT, 'cookies': [SESSION]})
    job_id = event.get('job', 0) if event else 0
    fields = shell.wait(job_id, 'Completed', 300000)
    job = shell.job(job_id) or {}
    run.check(c, result == 1 and fields[0] == 'REACHED', 'separate video and sound downloaded and merged by yt-dlp and ffmpeg', (fields, job))
    path = Path(job.get('path', ''))
    run.check(c, path.exists() and path.parent == run.downloads and path.suffix in ('.mp4', '.mkv') and job.get('name') == path.name
              and 'é' in path.name and '日' in path.name, 'final file and its non-ASCII name from [delta-file]', job)
    streams = probe_streams(ffmpeg, path) if path.exists() else None
    run.check(c, streams is None or (any(s.endswith('video') for s in streams) and any(s.endswith('audio') for s in streams)),
              'the merged file has a video and a sound stream (ffprobe)', streams)
    log = [entry for entry in run.fixture.requests() if entry['path'].startswith('/real/')]
    run.check(c, log and all(entry['userAgent'] == AGENT for entry in log), 'every request with the browser user agent', {e['userAgent'] for e in log})
    run.check(c, log and all(entry['referer'] == REFERER for entry in log), 'every request with the referrer', {e['referer'] for e in log})
    run.check(c, log and all(entry['cookie'] and 'session=ok' in entry['cookie'] for entry in log), 'every request with the cookie from cookies.txt',
              {e['cookie'] for e in log})
    run.check(c, run.gone(run.parts(job_id)), 'temporary folder and cookies.txt removed')
    job_id = run.add_stream('media', run.url('/real/muxed.m3u8'), title='Real muxed').get('job', 0)
    fields = shell.wait(job_id, 'Completed', 300000)
    job = shell.job(job_id) or {}
    run.check(c, fields[0] == 'REACHED' and Path(job.get('path', '')).exists(), 'a muxed playlist through yt-dlp', (fields, job))
    # 2.2: the sound alone as an MP3 (this page has no cover picture: the MP3 must still be saved)
    _, reply = shell.bridge('addStream', url=run.url('/real/master.m3u8'), kind='media', dir='', start=True, title='Real sound', format='mp3')
    job_id = reply.get('job', 0) if reply else 0
    fields = shell.wait(job_id, 'Completed', 300000)
    job = shell.job(job_id) or {}
    path = Path(job.get('path', ''))
    run.check(c, fields[0] == 'REACHED' and path.exists() and path.suffix == '.mp3' and job.get('name') == path.name,
              'MP3: the sound alone saved as .mp3 (no cover picture on offer)', (fields, job))
    streams = probe_streams(ffmpeg, path) if path.exists() else None
    run.check(c, streams is None or streams == ['mp3,audio'], 'the MP3 holds one MP3 sound stream (ffprobe)', streams)
    view = run.snapshot_job(job_id) or {}
    run.check(c, view.get('category') == 'Music' and view.get('format') == 'mp3' and run.gone(run.parts(job_id)), 'filed under Music, temporary folder removed', view)
    run.results[-1]['tools'] = {'ytdlp': str(ytdlp), 'ffmpeg': str(ffmpeg), 'version': (answer or {}).get('ytdlp', {}).get('version')}


CASES = [
    ('ts master', case_ts_master), ('fmp4 title', case_fmp4_title), ('aes-128', case_aes), ('cookies referrer agent', case_browser_options),
    ('pause resume', case_pause_resume), ('outage parking', case_outage), ('stream errors', case_errors), ('remove stream', case_remove),
    ('name taken', case_name_taken), ('separate sound', case_separate), ('page video', case_media_full),
    ('page video arguments', case_media_arguments), ('page video failures', case_media_failures), ('page video pause', case_media_pause_resume),
    ('page video remove', case_media_remove), ('needs tool', case_needs_tool), ('getTools', case_tools), ('formats', case_formats), ('restart', case_restart),
]


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument('--bin', default=str(ROOT / 'build' / 'grab-media'))
    parser.add_argument('--keep', action='store_true')
    parser.add_argument('--real-ytdlp', action='store_true')
    parser.add_argument('cases', nargs='*')
    args = parser.parse_args()
    run = Run(args)
    for needed in (run.harness, run.stub):
        if not needed.exists():
            print('Missing %s (build it with tests\\build_review_tests.ps1 / tests\\build_media_tests.ps1)' % needed)
            return 2
    selected = [(name, function) for name, function in CASES if not args.cases or any(part in name for part in args.cases)]
    if args.real_ytdlp:
        selected.append(('real yt-dlp (loopback)', case_real_ytdlp))
    started = time.time()
    try:
        run.start_shell()
        for name, function in selected:
            try:
                function(run)
            except Exception as error:   # a broken case must not hide the others
                run.check(name, False, 'case raised', repr(error))
                if run.shell.process.poll() is not None:
                    run.start_shell()
    finally:
        if run.shell:
            run.shell.close()
        run.fixture.stop()
    failed = [result for result in run.results if not result['ok']]
    summary = {'checks': len(run.results), 'failed': len(failed), 'seconds': round(time.time() - started, 1), 'results': run.results}
    (run.folder / 'results.json').write_text(json.dumps(summary, indent=2), encoding='utf-8')
    print('run_streams: %d checks, %d failed, %.0f s (%s)' % (len(run.results), len(failed), time.time() - started, run.folder))
    if not failed and not args.keep:
        shutil.rmtree(run.folder, ignore_errors=True)
    return 1 if failed else 0


if __name__ == '__main__':
    sys.exit(main())
