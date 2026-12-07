"""Builds and runs torrent_choose_test.c against a local seeder and tracker (loopback only).

    python tests/run_torrent_choose.py
"""
import os
import subprocess
import sys
import tempfile
from pathlib import Path

root = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(root / 'tests'))
import torrent_fixture as fx  # noqa: E402

out = root / 'build' / 'torrent-choose'
out.mkdir(parents=True, exist_ok=True)
exe = out / 'torrent-choose-test.exe'
sources = ['tests/torrent_choose_test.c', 'src/engine.c', 'src/hls.c', 'src/ytdlp.c', 'src/request.c', 'src/json.c']
sources += [str(p.relative_to(root)) for p in sorted((root / 'src' / 'torrent').glob('*.c'))]
flags = ['-std=c11', '-O2', '-Wall', '-Wextra', '-Wno-unused-parameter', '-DUNICODE', '-D_UNICODE', '-D_WIN32_WINNT=0x0A00', '-municode', '-static-libgcc', '-Isrc']
libs = ['-lwinhttp', '-lshell32', '-lole32', '-lshlwapi', '-luuid', '-lws2_32', '-lbcrypt', '-liphlpapi']
subprocess.run(['gcc', *flags, *sources, '-o', str(exe), *libs], cwd=root, check=True)

runs = root / 'tests' / 'runs'
runs.mkdir(exist_ok=True)
failures = 0
for kind in ('magnet', 'torrent'):
    base = Path(tempfile.mkdtemp(prefix=f'choose-{kind}-', dir=runs))
    save = base / 'save'
    save.mkdir()
    data = fx.make_data(900_000, 77)
    files = [(['a.bin'], data[:400_000]), (['sub', 'b.bin'], data[400_000:600_000]), (['sub', 'skip-me.bin'], data[600_000:])]
    torrent = fx.build_torrent(files, f'choose-{kind}', 32768)
    seeder = fx.Seeder(torrent)
    seeder.start()
    tracker = fx.HttpTracker(peers=[('127.0.0.1', seeder.port)])
    tracker.start()
    try:
        if kind == 'magnet':
            source = fx.magnet_for(torrent, trackers=[tracker.url], display_name='Choose Test')
        else:
            torrent = fx.build_torrent(files, f'choose-{kind}', 32768, announce=tracker.url)
            source = str(base / 'choose.torrent')
            Path(source).write_bytes(torrent.raw)
        env = dict(os.environ, DELTA_INSTANCE_TAG='CHOOSETEST', DELTA_TOR_LOOPBACK='1')   # the seeder is on 127.0.0.1
        proc = subprocess.Popen([str(exe), str(base / 'state'), str(save), source], stdin=subprocess.PIPE, stdout=subprocess.PIPE, text=True, env=env)
        print(f'--- {kind}')
        for line in proc.stdout:
            line = line.rstrip()
            if line == 'BEFORE':
                found = [p for p in save.rglob('*') if p.is_file() and p.stat().st_size > 0]
                ok = not found
                print(('PASS' if ok else 'FAIL') + f' nothing written to the folder before the choice {found if found else ""}')
                failures += not ok
                proc.stdin.write('\n')
                proc.stdin.flush()
                continue
            print(line)
            failures += line.startswith('FAIL')
        failures += proc.wait(timeout=90) != 0
        folder = save / f'choose-{kind}'
        for relative, content, wanted in (('a.bin', files[0][1], True), ('sub/b.bin', files[1][1], True), ('sub/skip-me.bin', files[2][1], False)):
            path = folder / relative
            complete = path.exists() and path.read_bytes() == content
            ok = complete if wanted else not complete
            print(('PASS' if ok else 'FAIL') + (f' {relative} downloaded intact' if wanted else f' {relative} left out'))
            failures += not ok
    finally:
        seeder.stop()
        tracker.stop()

print('run_torrent_choose:', 'FAILED' if failures else 'all passed')
sys.exit(1 if failures else 0)
