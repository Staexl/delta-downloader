import hashlib
import json
import os
import subprocess
import sys
import time
from pathlib import Path
from http_fixture import start_fixture, PAYLOAD, CHANGED

ROOT = Path(os.path.abspath(__file__)).parent.parent
BIN = Path(os.environ.get('DD_VALIDATION_CLI', str(ROOT / 'build' / 'delta-cli.exe')))
REPORT = Path(os.environ.get('DD_VALIDATION_OUTPUT', str(ROOT / 'evidence' / 'validation.json')))
REPORT.parent.mkdir(parents=True, exist_ok=True)
RESULTS = []
RUN = Path(os.environ.get('DD_VALIDATION_RUNS', str(ROOT / 'tests' / 'runs'))) / time.strftime('%Y%m%d-%H%M%S')
RUN.mkdir(parents=True, exist_ok=True)
server = start_fixture()

def sha(data): return hashlib.sha256(data).hexdigest()
def record(name, passed, details):
    RESULTS.append({'name':name,'result':'PASS' if passed else 'FAIL','details':details})
    print(f'{"PASS" if passed else "FAIL"} {name}: {details}', flush=True)
def execute(state, endpoint=None, out=None, pause=0, connections=4, limit=0, timeout=35, pause_bytes=0):
    args = [str(BIN),str(state)]
    args += [server.url+endpoint,str(out),str(pause),str(connections),str(limit)] if endpoint else ['--resume']
    env=dict(os.environ)
    env.pop('DD_HARNESS_PAUSE_BYTES',None)
    if pause_bytes: env['DD_HARNESS_PAUSE_BYTES']=str(pause_bytes)
    started=time.monotonic()
    result=subprocess.run(args,stdout=subprocess.PIPE,stderr=subprocess.STDOUT,timeout=timeout,env=env)
    elapsed=time.monotonic()-started
    text=result.stdout.decode('utf-8',errors='replace')
    return result.returncode,text,elapsed

try:
    for name,path,expected,success in [
        ('segmented HTTP range','/range',PAYLOAD,True),
        ('server without range support','/plain',PAYLOAD,True),
        ('server ignoring requested ranges','/ignore',PAYLOAD,True),
        ('HEAD rejected fallback','/headless',PAYLOAD,True),
        ('HTTP redirect','/redirect',PAYLOAD,True),
        ('chunked unknown length','/chunked',PAYLOAD,True),
        ('zero byte file','/zero',b'',True),
        ('missing resource','/404',None,False),
        ('invalid Content-Range','/bad-range',None,False),
        ('no validator conservative fallback','/no-validator',PAYLOAD,True),
        ('interrupted response retry','/truncated',PAYLOAD,True),
    ]:
        key=path.strip('/');state=RUN/key;out=RUN/(key+'.bin')
        begin=len(server.requests)
        code,text,elapsed=execute(state,path,out)
        (RUN/(key+'.log')).write_text(text,encoding='utf-8')
        actual=out.read_bytes() if out.exists() else None
        passed=(code==0 and actual==expected) if success else (code!=0 and actual is None)
        req=server.requests[begin:]
        record(name,passed,f'exit={code}; {elapsed:.2f}s; requests={len(req)}; bytes={len(actual) if actual is not None else "no output"}; '+(f'SHA-256={sha(actual)}' if actual is not None else text[-240:].replace('\n',' ')))
        if key=='range':
            ranges={r['range'] for r in req if r['method']=='GET' and r['range']}
            record('multiple distinct byte ranges',len(ranges)>=4,f'{len(ranges)} distinct GET ranges')
    state=RUN/'resume';out=RUN/'resumed.bin'
    code,text,elapsed=execute(state,'/slow',out,pause=5000,connections=4,pause_bytes=100000)
    part_bytes=sum(p.stat().st_size for p in (state/'parts').glob('*'))
    record('pause saves incomplete parts',code==0 and not out.exists() and 0<part_bytes<len(PAYLOAD),f'exit={code}; persisted={part_bytes} bytes; final exists={out.exists()}')
    begin=len(server.requests)
    code,text,elapsed=execute(state)
    req=server.requests[begin:]
    record('resume after process restart',code==0 and out.exists() and out.read_bytes()==PAYLOAD,f'exit={code}; {elapsed:.2f}s; If-Range headers={sum(bool(r["if_range"]) for r in req)}; integrity={out.exists() and out.read_bytes()==PAYLOAD}')
    record('resume requests skip saved bytes',any(r['range'] and int(r['range'].split('=')[1].split('-')[0])%((len(PAYLOAD)+3)//4)!=0 for r in req if r['method']=='GET'),'; '.join(r['range'] or 'whole' for r in req if r['method']=='GET'))
    state=RUN/'changing';out=RUN/'changed.bin'
    code,_,_=execute(state,'/changing',out,pause=5000,connections=4,pause_bytes=100000)
    server.changed=True
    code,text,elapsed=execute(state)
    record('changed ETag restarts safely',code==0 and out.exists() and out.read_bytes()==CHANGED,f'exit={code}; new representation integrity={out.exists() and out.read_bytes()==CHANGED}')
    state=RUN/'hold';out=RUN/'held.bin';server.hold=True
    try:
        code,text,elapsed=execute(state,'/hold',out,pause=5000,connections=4,pause_bytes=40000)
        sizes=sorted(p.stat().st_size for p in (state/'parts').glob('*')) if (state/'parts').exists() else []
        record('pause keeps bytes that already arrived',code==0 and not out.exists() and sizes==[10000]*4,f'exit={code}; {elapsed:.2f}s; part sizes={sizes}; final exists={out.exists()}')
    finally: server.hold=False
    begin=len(server.requests)
    code,text,elapsed=execute(state)
    req=[r for r in server.requests[begin:] if r['method']=='GET' and r['path']=='/hold' and r['range']!='bytes=0-0']  # bytes=0-0 is the metadata probe
    segment=(len(PAYLOAD)+3)//4
    starts=sorted(int(r['range'].split('=')[1].split('-')[0]) for r in req if r['range'])
    record('resume continues from kept bytes',code==0 and out.exists() and out.read_bytes()==PAYLOAD and starts==[i*segment+10000 for i in range(4)],f'exit={code}; {elapsed:.2f}s; integrity={out.exists() and out.read_bytes()==PAYLOAD}; resumed range starts={starts}')
    out=RUN/'existing.bin';out.write_bytes(b'KEEP EXISTING FILE')
    code,text,_=execute(RUN/'collision','/range',out)
    record('destination collision preserved',out.read_bytes()==b'KEEP EXISTING FILE',f'exit={code}; original file unchanged; {text[-220:].replace(chr(10)," ")}')
    out=RUN/'Unicode path - Δ تحميل.bin'
    code,text,_=execute(RUN/'unicode','/range',out)
    record('Unicode destination',code==0 and out.exists() and out.read_bytes()==PAYLOAD,f'exit={code}; integrity={out.exists() and out.read_bytes()==PAYLOAD}')
    code,text,elapsed=execute(RUN/'limit','/range',RUN/'limited.bin',connections=4,limit=256,timeout=40)
    record('aggregate speed limit',code==0 and 2.5<elapsed<12,f'exit={code}; {elapsed:.2f}s for {len(PAYLOAD)} bytes at 256 KiB/s configured')
    for name,mode in [('one-job queue concurrency','--queue-test'),('daily scheduler gate','--schedule-test')]:
        out=RUN/(mode.strip('-')+'.bin')
        result=subprocess.run([str(BIN),str(RUN/mode.strip('-')),mode,server.url+'/slow',str(out)],stdout=subprocess.PIPE,stderr=subprocess.STDOUT,timeout=35)
        text=result.stdout.decode('utf-8',errors='replace')
        (RUN/(mode.strip('-')+'.log')).write_text(text,encoding='utf-8')
        passed=result.returncode==0 and out.exists() and out.read_bytes()==PAYLOAD
        if mode=='--queue-test': passed=passed and out.with_name(out.name+'.second').read_bytes()==PAYLOAD and 'QUEUE_OK' in text
        else: passed=passed and 'SCHEDULE_HOLD_OK' in text and 'SCHEDULE_OK' in text
        record(name,passed,f'exit={result.returncode}; '+text[-220:].replace('\n',' '))
finally:
    server.shutdown()
    report={'build_result':'C engine harness compiled with GCC MinGW 15.2',
            'release_path':str(ROOT/'submission'/'DeltaDownloader.exe'),
            'fixture':'local deterministic HTTP server on loopback; no IDM transfers performed',
            'fixture_bytes':len(PAYLOAD),'fixture_sha256':sha(PAYLOAD),
            'tests':RESULTS,'logs':str(RUN),
            'limitations':['These tests verify Delta against controlled HTTP responses; they do not establish equivalence with IDM.','Real HTTPS and browser end-to-end handoff require separate verification.']}
    REPORT.write_text(json.dumps(report,indent=2,ensure_ascii=False),encoding='utf-8')
    (RUN/'requests.json').write_text(json.dumps(server.requests,indent=2),encoding='utf-8')
    print(json.dumps({'passed':sum(r['result']=='PASS' for r in RESULTS),'total':len(RESULTS),'run':str(RUN)}))
sys.exit(any(r['result']!='PASS' for r in RESULTS))
