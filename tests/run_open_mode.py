"""Tests for "DeltaDownloader.exe --open <link>", the mode Windows uses for magnet links and .torrent files.

Same safety rules as run_native_host.py: DELTA_INSTANCE_TAG=EXTTEST, loopback torrents, LOCALAPPDATA and USERPROFILE
under tests\\runs\\ext-open-<timestamp>\\. --open ignores --state on purpose, so the cases without a running instance
rely on that private LOCALAPPDATA: Delta starts on <LOCALAPPDATA>\\DeltaDownloader there, never on the owner's folder.

Usage:  python tests\\run_open_mode.py [--exe PATH] [--keep]      (exe: --exe, DD_VALIDATION_EXE, build\\ext-test\\DeltaDownloader.exe)
"""
import argparse
import json
import os
import shutil
import subprocess
import sys
import time
from pathlib import Path

HERE = Path(os.path.abspath(__file__)).parent
ROOT = HERE.parent
sys.path.insert(0, str(HERE))
from run_native_host import (Instance, Results, close_window, find_window, in_state, kill_leftovers, leftovers, list_processes,  # noqa: E402
                             make_env, make_torrent, user32, WM_CLOSE, TAG)

HASHES = {name: char * 40 for name, char in zip('abcde', 'abcde1')}


def open_call(command_line, env, cwd=None, timeout=30):
    """Runs the exe with an exact raw command line (as Windows does for the registered handler); returns (exit code, seconds)."""
    started = time.monotonic()
    result = subprocess.run(command_line, env=env, cwd=cwd, timeout=timeout)
    return result.returncode, time.monotonic() - started


def instances(exe, run):
    return [p for p in list_processes() if (p.get('Name') or '').lower() == Path(exe).name.lower() and str(run).lower() in (p.get('CommandLine') or '').lower()]


def run_all(exe, run, results):
    env = make_env(run)
    exe = Path(exe)
    default_state = Path(run) / 'localappdata' / 'DeltaDownloader'
    evil = Path(run) / 'evil-state'
    exe_q = '"%s"' % exe
    magnet = lambda key, tail='': 'magnet:?xt=urn:btih:%s%s' % (HASHES[key], tail)

    # ---- injection attempts with no instance and an empty private LOCALAPPDATA: nothing may start, no folder may appear
    attempts = [
        ('--state after the quoted link', '%s --open "%s" --state %s' % (exe_q, magnet('a'), evil)),
        ('quoted --state after the quoted link', '%s --open "%s" --state "%s"' % (exe_q, magnet('a'), evil)),
        ('quote closing the link inside the argument', '%s --open "%s\\" --state \\"%s"' % (exe_q, magnet('a'), evil)),
        ('second quoted argument', '%s --open "%s" "%s"' % (exe_q, magnet('a'), evil)),
        ('empty link', '%s --open ""' % exe_q),
        ('no link', '%s --open' % exe_q),
    ]
    for name, line in attempts:
        code, seconds = open_call(line, env)
        time.sleep(.3)
        up = bool(find_window())
        created = evil.exists() or default_state.exists()
        results.add('injection refused, nothing started: ' + name, code == 1 and not up and not created, 'exit=%s window=%s folder_created=%s %.2fs' % (code, up, created, seconds))
        if up:
            user32.PostMessageW(find_window(), WM_CLOSE, 0, 0)
            time.sleep(3)
    code, _ = open_call([str(exe), '--open', '%s" --state %s' % (magnet('a'), evil)], env)   # Python escapes the quote as \"
    results.add('injection refused: quote inside a single argument', code == 1 and not find_window() and not evil.exists() and not default_state.exists(), 'exit=%s' % code)

    # ---- with a running instance
    state = Path(run) / 'state-running'
    instance = None
    try:
        instance = Instance(exe, state, env)
        code, seconds = open_call('%s --open "%s"' % (exe_q, magnet('b', '&dn=via-open')), env)
        results.add('--open magnet is handed to the running instance, exit 0', code == 0 and in_state(state, HASHES['b']), 'exit=%s %.2fs' % (code, seconds))

        code, _ = open_call('%s --open %s' % (exe_q, magnet('c', '&dn=unquoted')), env)
        results.add('--open with an unquoted magnet link works too', code == 0 and in_state(state, HASHES['c']), 'exit=%s' % code)

        # a relative .torrent path: the instance has another working folder, so only a full path can work
        work = Path(run) / 'cwd'
        (work / 'sub').mkdir(parents=True)
        make_torrent(work / 'sub', 'open-relative', b'x' * 5000)
        code, _ = open_call('%s --open "sub\\open-relative.torrent"' % exe_q, env, cwd=str(work))
        results.add('--open relative .torrent path: passed as a full path, job added', code == 0 and in_state(state, 'open-relative'), 'exit=%s' % code)

        for name, line in [
            ('--state after the link', '%s --open "%s" --state %s' % (exe_q, magnet('d'), evil)),
            ('second quoted argument', '%s --open "%s" "x"' % (exe_q, magnet('d'))),
        ]:
            code, _ = open_call(line, env)
            results.add('injection refused with a running instance: ' + name, code == 1 and not in_state(state, HASHES['d'], timeout=1.5) and not evil.exists(), 'exit=%s' % code)
        results.add('still exactly one instance', len([p for p in instances(exe, run) if '--state' in (p.get('CommandLine') or '')]) == 1, '')
    finally:
        if instance:
            instance.close()
    results.add('running instance closed', not find_window(), '')

    # ---- no instance: --open starts Delta on LOCALAPPDATA\DeltaDownloader (the private one) and adds the link
    results.add('default state folder is still absent', not default_state.exists(), '')
    process = subprocess.Popen('%s --open "%s"' % (exe_q, magnet('e', '&dn=cold-start')), env=env)
    try:
        end = time.monotonic() + 40
        while time.monotonic() < end and not find_window():
            time.sleep(.2)
        up = bool(find_window())
        appeared = in_state(default_state, HASHES['e'], timeout=30)
        results.add('no instance: --open starts Delta on the default state of the private LOCALAPPDATA and adds the link', up and appeared and process.poll() is None, 'window=%s job_in_state=%s' % (up, appeared))
    finally:
        close_window(process)
    results.add('  that instance exited cleanly', process.returncode == 0, 'exit=%s' % process.returncode)
    results.add('  evil folder never created', not evil.exists(), '')


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument('--exe')
    parser.add_argument('--keep', action='store_true')
    args = parser.parse_args()
    exe = Path(args.exe or os.environ.get('DD_VALIDATION_EXE') or ROOT / 'build' / 'ext-test' / 'DeltaDownloader.exe').resolve()
    if 'submission' in [part.lower() for part in exe.parts]:
        print('refusing to test the shipped executable under submission\\')
        return 2
    if not exe.exists():
        print('missing executable: %s' % exe)
        return 2
    if find_window():
        print('an %s instance is already running; close it first' % TAG)
        return 2
    run = ROOT / 'tests' / 'runs' / time.strftime('ext-open-%Y%m%d-%H%M%S')
    run.mkdir(parents=True)
    results = Results()
    try:
        run_all(exe, run, results)
    except Exception as error:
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
