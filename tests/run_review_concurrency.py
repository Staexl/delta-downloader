"""Check public engine API concurrency against the current release sources."""
import hashlib
import json
from pathlib import Path
import subprocess
import time
from http_fixture import start_fixture, PAYLOAD

root = Path(__file__).resolve().parents[1]
folder = root / 'tests/runs' / ('review-concurrency-' + time.strftime('%Y%m%d-%H%M%S'))
folder.mkdir(parents=True)
target = folder / 'concurrent.bin'
server = start_fixture()
try:
    result = subprocess.run([str(root / 'build/ui-tick-worker-1.3.exe'), str(folder / 'state'),
                             server.url + '/slow', str(target)], capture_output=True, timeout=30)
finally:
    server.shutdown()
log = result.stdout.decode('utf-8', errors='replace') + result.stderr.decode('utf-8', errors='replace')
(folder / 'harness.log').write_text(log, encoding='utf-8')
facts = json.loads(result.stdout.decode('utf-8'))
facts['exit_code'] = result.returncode
facts['exact_fixture_integrity'] = target.exists() and target.read_bytes() == PAYLOAD
facts['passed'] = facts['passed'] and result.returncode == 0 and facts['exact_fixture_integrity']
facts['fixture_sha256'] = hashlib.sha256(PAYLOAD).hexdigest()
facts['run_directory'] = str(folder)
(root / 'evidence/review-improvements/concurrency.json').write_text(json.dumps(facts, indent=2), encoding='utf-8')
print(json.dumps(facts, indent=2))
raise SystemExit(not facts['passed'])
