"""Persistent settings and remove safety checks against the current C engine."""
import json
import os
import subprocess
import time
from pathlib import Path
from http_fixture import start_fixture, PAYLOAD

root = Path(__file__).resolve().parent.parent
output = Path(os.environ.get('DD_VALIDATION_OUTPUT', str(root / 'evidence' / 'validation.json')))
runs = Path(os.environ.get('DD_VALIDATION_RUNS', str(root / 'tests' / 'runs')))
folder = runs / ('state-' + time.strftime('%Y%m%d-%H%M%S'))
folder.mkdir(parents=True)
binary = Path(os.environ.get('DD_STATE_VALIDATION_CLI', str(root / 'build' / 'engine-state-1.3.exe')))
tests = []


def execute(*arguments):
    result = subprocess.run([str(binary), *map(str, arguments)], capture_output=True, timeout=25)
    return result.returncode, result.stdout.decode('utf-8', errors='replace') + result.stderr.decode('utf-8', errors='replace')


server = start_fixture()
try:
    destination = folder / 'Downloads - Δ'
    state = folder / 'settings'
    written, write_log = execute(state, 'settings-write', destination)
    read, read_log = execute(state, 'settings-read', destination)
    tests.append({'name': 'settings survive process restart', 'result': 'PASS' if written == 0 and read == 0 else 'FAIL',
                  'details': 'Unicode destination, parallelism5, connections7,512KiB/s, overnight22:00–06:00; ' + write_log.strip() + '; ' + read_log.strip()})
    for mode, endpoint, expected_file in [('remove-paused', '/slow', False), ('remove-completed', '/range', True)]:
        state = folder / mode
        target = folder / (mode + '.bin')
        code, log = execute(state, mode, server.url + endpoint, target)
        (folder / (mode + '.log')).write_text(log, encoding='utf-8')
        parts = list((state / 'parts').glob('*'))
        correct_file = target.exists() and target.read_bytes() == PAYLOAD if expected_file else not target.exists()
        passed = code == 0 and correct_file and not parts
        tests.append({'name': 'remove completed history preserves file' if expected_file else 'remove paused job clears only owned partial files',
                      'result': 'PASS' if passed else 'FAIL',
                      'details': f'exit={code}; final_file_exists={target.exists()}; remaining_parts={len(parts)}; history_absent_after_restart={code == 0}; integrity={correct_file}; {log.strip()}'})
finally:
    server.shutdown()

report = json.loads(output.read_text(encoding='utf-8'))
report['tests'].extend(tests)
report['state_regression_logs'] = str(folder)
output.write_text(json.dumps(report, indent=2, ensure_ascii=False), encoding='utf-8')
for test in tests:
    print(test['result'] + ' ' + test['name'] + ': ' + test['details'])
raise SystemExit(any(test['result'] != 'PASS' for test in tests))
