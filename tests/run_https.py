import hashlib
import json
import os
import subprocess
import time
import urllib.request
from pathlib import Path
root=Path(os.path.abspath(__file__)).parent.parent
folder=Path(os.environ.get('DD_VALIDATION_RUNS', str(root/'tests'/'runs')))/('https-'+time.strftime('%Y%m%d-%H%M%S'));folder.mkdir(parents=True)
report_path=Path(os.environ.get('DD_VALIDATION_OUTPUT', str(root/'evidence'/'validation.json')))
binary=Path(os.environ.get('DD_VALIDATION_CLI', str(root/'build'/'delta-cli.exe')))
url='https://www.rfc-editor.org/rfc/rfc9110.txt'
started=time.monotonic()
result=subprocess.run([str(binary),str(folder/'state'),url,str(folder/'rfc9110.txt'),'0','4','0'],stdout=subprocess.PIPE,stderr=subprocess.STDOUT,timeout=90)
text=result.stdout.decode('utf-8',errors='replace');(folder/'download.log').write_text(text,encoding='utf-8')
details=f'exit={result.returncode}; seconds={time.monotonic()-started:.2f}; '
passed=False
if result.returncode==0:
    expected=urllib.request.urlopen(url,timeout=30).read()
    actual=(folder/'rfc9110.txt').read_bytes()
    passed=actual==expected
    details+=f'bytes={len(actual)}; SHA-256={hashlib.sha256(actual).hexdigest()}; matches independent TLS urllib fetch={passed}'
else: details+=text[-400:]
report=json.loads(report_path.read_text(encoding='utf-8'))
report['tests'].append({'name':'public HTTPS with certificate validation','result':'PASS' if passed else 'FAIL','details':details,'url':url})
report['limitations']=['Controlled fixture tests and one public HTTPS transfer verify Delta behavior, not exact equivalence to IDM.','Browser extension loading and end-to-end browser handoff remain unverified unless separately recorded.']
report_path.write_text(json.dumps(report,indent=2,ensure_ascii=False),encoding='utf-8')
print(('PASS' if passed else 'FAIL')+' '+details)
raise SystemExit(0 if passed else 1)
