"""Recovery tests for the download engine: server outages, mirrors and refreshed links.

Drives build/delta-shell.exe (tests/recovery_harness.c) against loopback sources that can be
stopped and restarted. Every case checks the final file byte for byte (SHA-256).

    python tests/run_recovery.py            # all cases
    python tests/run_recovery.py mirror     # cases whose name contains "mirror"
"""
import hashlib
import json
import os
import queue
import subprocess
import sys
import threading
import time
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
from recovery_fixture import Source, make_payload  # noqa: E402

ROOT = Path(__file__).resolve().parents[1]
SHELL = ROOT / "build" / "delta-shell.exe"
RUN = ROOT / "tests" / "runs" / ("recovery-" + time.strftime("%Y%m%d-%H%M%S"))
SIZE = 8 * 1024 * 1024
SEGMENT = SIZE // 4
MIB = 1024 * 1024
A = make_payload(SIZE, 1)
B = make_payload(SIZE, 2)


def sha(data):
    return hashlib.sha256(data).hexdigest()


class Shell:
    """One engine process with its own state folder."""

    def __init__(self, name, patience=2500):
        self.folder = RUN / name
        self.state = self.folder / "state"
        self.out = self.folder / "out"
        self.out.mkdir(parents=True, exist_ok=True)
        environment = dict(os.environ, DELTA_STALL_PATIENCE_MS=str(patience))
        self.process = subprocess.Popen([str(SHELL), str(self.state)], stdin=subprocess.PIPE,
                                        stdout=subprocess.PIPE, env=environment)
        self.lines = queue.Queue()
        threading.Thread(target=self._pump, daemon=True).start()
        if self.read() != ["READY"]:
            raise RuntimeError("engine shell did not start")

    def _pump(self):
        for raw in self.process.stdout:
            self.lines.put(raw.decode("utf-8", errors="replace").rstrip("\r\n"))
        self.lines.put(None)

    def read(self, timeout=90):
        line = self.lines.get(timeout=timeout)
        if line is None:
            raise RuntimeError("engine shell exited unexpectedly")
        return line.split("\t")

    def cmd(self, *arguments):
        self.process.stdin.write(("\t".join(str(a) for a in arguments) + "\n").encode("utf-8"))
        self.process.stdin.flush()
        return self.read()

    def status(self):
        self.process.stdin.write(b"status\n")
        self.process.stdin.flush()
        jobs = []
        while True:
            fields = self.read()
            if fields == ["END"]:
                return jobs
            fields += [""] * (10 - len(fields))
            jobs.append({"id": fields[1], "status": fields[2], "done": int(fields[3]), "total": int(fields[4]),
                         "mirror": int(fields[5]), "retries": int(fields[6]), "resumable": int(fields[7]),
                         "detail": fields[8], "error": fields[9]})

    def parts_bytes(self):
        folder = self.state / "parts"
        return sum(p.stat().st_size for p in folder.glob("*")) if folder.exists() else 0

    def close(self):
        if self.process.poll() is None:
            try:
                self.process.stdin.write(b"quit\n")
                self.process.stdin.flush()
                self.process.wait(timeout=30)
            except Exception:
                self.process.kill()


def resumed_ranges(requests):
    """Ranged GETs that start inside a segment, i.e. that continue from saved bytes."""
    starts = [int(r["range"].split("=")[1].split("-")[0]) for r in requests if r["method"] == "GET" and r["range"]]
    return [s for s in starts if s % SEGMENT]


def file_matches(path, payload):
    return path.exists() and sha(path.read_bytes()) == sha(payload)


# ---------------------------------------------------------------- cases

def outage_then_automatic_resume():
    source = Source(A, '"a1"', kbps=500).start()
    shell = Shell("outage-resume")
    try:
        shell.cmd("set", "auto_retry", 1)
        target = shell.out / "file.bin"
        job = shell.cmd("add", source.url(), target)[1]
        shell.cmd("waitbytes", job, MIB, 20000)
        source.stop()
        waiting = shell.cmd("wait", job, "Waiting", 25000)
        kept, parts = int(waiting[2]), shell.parts_bytes()
        mark = source.mark()
        source.start()
        done = shell.cmd("wait", job, "Completed", 60000)
        resumed = resumed_ranges(source.since(mark))
        ok = waiting[0] == "REACHED" and kept >= MIB and parts >= kept and done[0] == "REACHED" \
            and file_matches(target, A) and bool(resumed)
        return ok, "parked=%s kept=%d bytes parts=%d; after restart %s; resumed range starts=%d; integrity=%s" % (
            waiting[0], kept, parts, done[0], len(resumed), file_matches(target, A))
    finally:
        shell.close()
        source.stop()


def outage_without_auto_retry_fails_then_manual_resume():
    source = Source(A, '"a1"', kbps=500).start()
    shell = Shell("outage-manual")
    try:
        shell.cmd("set", "auto_retry", 0)
        target = shell.out / "file.bin"
        job = shell.cmd("add", source.url(), target)[1]
        shell.cmd("waitbytes", job, MIB, 20000)
        source.stop()
        failed = shell.cmd("wait", job, "Error", 25000)
        kept = int(failed[2])
        mark = source.mark()
        source.start()
        shell.cmd("start", job)
        done = shell.cmd("wait", job, "Completed", 60000)
        resumed = resumed_ranges(source.since(mark))
        ok = failed[0] == "REACHED" and kept >= MIB and done[0] == "REACHED" and file_matches(target, A) and bool(resumed)
        return ok, "without retry ended %s with %d bytes kept; manual resume %s; resumed starts=%d; integrity=%s" % (
            failed[1], kept, done[0], len(resumed), file_matches(target, A))
    finally:
        shell.close()
        source.stop()


def mirror_takes_over_mid_transfer():
    primary = Source(A, '"primary"', kbps=500).start()
    mirror = Source(A, '"mirror"', kbps=3000).start()
    shell = Shell("mirror-takeover")
    try:
        shell.cmd("set", "auto_retry", 1)
        target = shell.out / "file.bin"
        job = shell.cmd("add", primary.url(), target, mirror.url("/copy/file.bin"))[1]
        shell.cmd("waitbytes", job, MIB, 20000)
        mark = mirror.mark()
        primary.stop()
        done = shell.cmd("wait", job, "Completed", 60000)
        state = shell.status()[0]
        continued = resumed_ranges(mirror.since(mark))
        ok = done[0] == "REACHED" and state["mirror"] == 1 and file_matches(target, A) and bool(continued)
        return ok, "%s on source %d; mirror continued from saved bytes at %d range starts; integrity=%s" % (
            done[0], state["mirror"], len(continued), file_matches(target, A))
    finally:
        shell.close()
        primary.stop()
        mirror.stop()


def dead_primary_falls_back_to_mirror():
    primary = Source(A).reserve_port()
    mirror = Source(A, '"mirror"').start()
    shell = Shell("mirror-dead-primary")
    try:
        shell.cmd("set", "auto_retry", 1)
        target = shell.out / "file.bin"
        job = shell.cmd("add", primary.url(), target, mirror.url())[1]
        done = shell.cmd("wait", job, "Completed", 90000)
        state = shell.status()[0]
        ok = done[0] == "REACHED" and state["mirror"] == 1 and file_matches(target, A)
        return ok, "%s from source %d; integrity=%s" % (done[0], state["mirror"], file_matches(target, A))
    finally:
        shell.close()
        mirror.stop()


def refreshed_link_keeps_partial_data():
    first = Source(A, '"first"', kbps=400).start()
    second = Source(A, '"second"', kbps=4000).start()
    shell = Shell("refresh-link")
    try:
        target = shell.out / "file.bin"
        job = shell.cmd("add", first.url("/old/file.bin"), target)[1]
        shell.cmd("waitbytes", job, MIB, 20000)
        shell.cmd("pause", job)
        shell.cmd("wait", job, "Paused", 8000)
        kept = shell.status()[0]["done"]
        answer = ["ERROR"]
        deadline = time.time() + 8
        while answer[0] != "OK" and time.time() < deadline:
            answer = shell.cmd("seturl", job, second.url("/new/file.bin"))
            time.sleep(0.1)
        mark = second.mark()
        shell.cmd("start", job)
        done = shell.cmd("wait", job, "Completed", 60000)
        continued = resumed_ranges(second.since(mark))
        ok = answer[0] == "OK" and kept >= MIB and done[0] == "REACHED" and file_matches(target, A) and bool(continued)
        return ok, "link change %s with %d bytes kept; %s; new address continued at %d range starts; integrity=%s" % (
            answer[0], kept, done[0], len(continued), file_matches(target, A))
    finally:
        shell.close()
        first.stop()
        second.stop()


def changed_file_on_same_server_restarts_cleanly():
    source = Source(A, '"a1"', kbps=500).start()
    shell = Shell("changed-file")
    try:
        shell.cmd("set", "auto_retry", 1)
        target = shell.out / "file.bin"
        job = shell.cmd("add", source.url(), target)[1]
        shell.cmd("waitbytes", job, MIB, 20000)
        source.stop()
        shell.cmd("wait", job, "Waiting", 25000)
        source.payload, source.etag = B, '"b1"'
        source.start()
        done = shell.cmd("wait", job, "Completed", 60000)
        ok = done[0] == "REACHED" and file_matches(target, B)
        return ok, "%s; file equals the new content=%s; mixed with old content=%s" % (
            done[0], file_matches(target, B), target.exists() and not file_matches(target, B))
    finally:
        shell.close()
        source.stop()


def busy_server_is_retried():
    source = Source(A, '"a1"').start()
    source.busy_until = time.monotonic() + 5
    shell = Shell("busy-503")
    try:
        shell.cmd("set", "auto_retry", 1)
        target = shell.out / "file.bin"
        started = time.monotonic()
        job = shell.cmd("add", source.url("/busy/file.bin"), target)[1]
        done = shell.cmd("wait", job, "Completed", 60000)
        elapsed = time.monotonic() - started
        ok = done[0] == "REACHED" and elapsed >= 4 and file_matches(target, A)
        return ok, "%s after %.1f s of HTTP 503; integrity=%s" % (done[0], elapsed, file_matches(target, A))
    finally:
        shell.close()
        source.stop()


def missing_file_fails_without_waiting():
    source = Source(A).start()
    shell = Shell("missing-404")
    try:
        shell.cmd("set", "auto_retry", 1)
        started = time.monotonic()
        job = shell.cmd("add", source.url("/gone/file.bin"), shell.out / "file.bin")[1]
        failed = shell.cmd("wait", job, "Error", 20000)
        elapsed = time.monotonic() - started
        state = shell.status()[0]
        ok = failed[0] == "REACHED" and "404" in state["error"] and elapsed < 10
        return ok, "%s in %.1f s: %s" % (failed[1], elapsed, state["error"])
    finally:
        shell.close()
        source.stop()


def pause_during_outage_stops_retrying():
    source = Source(A, '"a1"', kbps=500).start()
    shell = Shell("pause-in-outage")
    try:
        shell.cmd("set", "auto_retry", 1)
        target = shell.out / "file.bin"
        job = shell.cmd("add", source.url(), target)[1]
        shell.cmd("waitbytes", job, MIB, 20000)
        source.stop()
        shell.cmd("wait", job, "Waiting", 25000)
        shell.cmd("pause", job)
        source.start()
        mark = source.mark()
        shell.cmd("sleep", 6000)
        still = shell.status()[0]
        quiet = not source.since(mark)
        shell.cmd("start", job)
        done = shell.cmd("wait", job, "Completed", 60000)
        ok = still["status"] == "Paused" and quiet and done[0] == "REACHED" and file_matches(target, A)
        return ok, "after pause: %s, requests while paused=%d; resume %s; integrity=%s" % (
            still["status"], len(source.since(mark)) if not quiet else 0, done[0], file_matches(target, A))
    finally:
        shell.close()
        source.stop()


def restart_during_outage_keeps_partial_data():
    source = Source(A, '"a1"', kbps=500).start()
    shell = Shell("restart-in-outage")
    try:
        shell.cmd("set", "auto_retry", 1)
        target = shell.out / "file.bin"
        job = shell.cmd("add", source.url(), target)[1]
        shell.cmd("waitbytes", job, MIB, 20000)
        source.stop()
        waiting = shell.cmd("wait", job, "Waiting", 25000)
        kept = int(waiting[2])
        shell.close()
        shell = Shell("restart-in-outage")
        reopened = shell.status()[0]
        mark = source.mark()
        source.start()
        shell.cmd("start", job)
        done = shell.cmd("wait", job, "Completed", 60000)
        resumed = resumed_ranges(source.since(mark))
        ok = reopened["status"] == "Paused" and reopened["done"] == kept and done[0] == "REACHED" \
            and file_matches(target, A) and bool(resumed)
        return ok, "reopened %s with %d of %d kept bytes; %s; resumed starts=%d; integrity=%s" % (
            reopened["status"], reopened["done"], kept, done[0], len(resumed), file_matches(target, A))
    finally:
        shell.close()
        source.stop()


CASES = [
    outage_then_automatic_resume,
    outage_without_auto_retry_fails_then_manual_resume,
    mirror_takes_over_mid_transfer,
    dead_primary_falls_back_to_mirror,
    refreshed_link_keeps_partial_data,
    changed_file_on_same_server_restarts_cleanly,
    busy_server_is_retried,
    missing_file_fails_without_waiting,
    pause_during_outage_stops_retrying,
    restart_during_outage_keeps_partial_data,
]


def main():
    RUN.mkdir(parents=True, exist_ok=True)
    wanted = sys.argv[1] if len(sys.argv) > 1 else ""
    results = []
    for case in CASES:
        if wanted not in case.__name__:
            continue
        started = time.monotonic()
        try:
            passed, details = case()
        except Exception as error:  # a hung or crashed shell is a failure, not a crash of the runner
            passed, details = False, "exception: %r" % (error,)
        elapsed = time.monotonic() - started
        results.append({"name": case.__name__, "result": "PASS" if passed else "FAIL", "seconds": round(elapsed, 1), "details": details})
        print("%s %s (%.1fs): %s" % ("PASS" if passed else "FAIL", case.__name__, elapsed, details), flush=True)
    passed = sum(r["result"] == "PASS" for r in results)
    report = {"payload_bytes": SIZE, "payload_sha256": sha(A), "passed": passed, "total": len(results), "tests": results, "run": str(RUN)}
    if not wanted:
        (ROOT / "tests" / "recovery_results.json").write_text(json.dumps(report, indent=2), encoding="utf-8")
    print("TOTAL passed=%d failed=%d" % (passed, len(results) - passed))
    return 0 if passed == len(results) else 1


if __name__ == "__main__":
    sys.exit(main())
