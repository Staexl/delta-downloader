"""Runs the BitTorrent engine test cases against build\\torrent-cli.exe and writes tests\\torrent_results.json.

Every case compares the SHA-256 of each output file with the source data. Standard library only; ASCII output.
Usage: python tests\\run_torrent.py [case-name-substring ...]
"""
import hashlib
import json
import os
import shutil
import subprocess
import sys
import threading
import time
import traceback

HERE = os.path.dirname(os.path.abspath(__file__))
ROOT = os.path.dirname(HERE)
sys.path.insert(0, HERE)
import torrent_fixture as fx  # noqa: E402

CLI = os.path.join(ROOT, "build", "torrent-cli.exe")
RUNS = os.path.join(HERE, "runs")
RESULTS = os.path.join(HERE, "torrent_results.json")
MB = 1024 * 1024


class Proc:
    """A running torrent-cli with its output collected on a thread."""

    def __init__(self, args, env_extra=None):
        env = dict(os.environ)
        env["DELTA_TOR_LOOPBACK"] = "1"
        if env_extra:
            env.update(env_extra)
        self.lines = []
        self.process = subprocess.Popen([CLI] + [str(a) for a in args], stdout=subprocess.PIPE,
                                        stderr=subprocess.STDOUT, env=env, cwd=ROOT)
        self.thread = threading.Thread(target=self._read, daemon=True)
        self.thread.start()

    def _read(self):
        for raw in self.process.stdout:
            self.lines.append(raw.decode("ascii", "replace").rstrip())

    def wait(self, timeout=120):
        try:
            self.process.wait(timeout=timeout)
        except subprocess.TimeoutExpired:
            self.kill()
            raise AssertionError("torrent-cli timed out after %ds" % timeout)
        self.thread.join(timeout=5)
        return self.process.returncode

    def kill(self):
        if self.process.poll() is None:
            self.process.kill()
            self.process.wait()
        self.thread.join(timeout=5)

    def status(self):
        for line in reversed(list(self.lines)):
            if line.startswith("STATUS "):
                return parse_fields(line)
        return {}

    def final(self):
        for line in reversed(self.lines):
            if line.startswith("FINAL "):
                return parse_fields(line)
        return {}

    def result(self):
        for line in reversed(self.lines):
            if line.startswith("RESULT "):
                return line
        return ""


def parse_fields(line):
    fields = {}
    for token in line.split()[1:]:
        if "=" in token:
            key, value = token.split("=", 1)
            fields[key] = value
    return fields


def run_cli(args, env_extra=None, timeout=120):
    proc = Proc(args, env_extra)
    code = proc.wait(timeout)
    return code, proc


def sha256(path):
    digest = hashlib.sha256()
    with open(path, "rb") as handle:
        for block in iter(lambda: handle.read(1 << 20), b""):
            digest.update(block)
    return digest.hexdigest()


def case_dirs(name):
    base = os.path.join(RUNS, "torrent-" + name)
    shutil.rmtree(base, ignore_errors=True)
    state = os.path.join(base, "state")
    save = os.path.join(base, "save")
    os.makedirs(state)
    os.makedirs(save)
    return base, state, save


def write_torrent(base, torrent, filename="test.torrent"):
    path = os.path.join(base, filename)
    with open(path, "wb") as handle:
        handle.write(torrent.raw)
    return path


def output_path(save, torrent, parts):
    if torrent.multi:
        return os.path.join(save, torrent.name, *parts)
    return os.path.join(save, torrent.name)


def verify_output(save, torrent, skip=()):
    """Returns a list of problems; empty when every wanted file matches byte for byte."""
    problems = []
    visible = [(parts, data) for parts, data, pad in torrent.files if not pad]
    for index, (parts, data) in enumerate(visible):
        path = output_path(save, torrent, parts)
        if index in skip:
            if os.path.exists(path) or os.path.exists(path + ".delta-part"):
                problems.append("skipped file %d exists" % index)
            continue
        if not os.path.isfile(path):
            problems.append("missing file %d" % index)
        elif sha256(path) != hashlib.sha256(data).hexdigest():
            problems.append("hash mismatch file %d" % index)
    for folder, _, names in os.walk(save):
        for entry in names:
            if entry.endswith(".delta-part"):
                problems.append("leftover part file")
    if torrent.multi and os.path.isdir(os.path.join(save, torrent.name, ".pad")):
        problems.append("padding folder was created")
    return problems


def expect(condition, message):
    if not condition:
        raise AssertionError(message)


def expect_clean(problems):
    if problems:
        raise AssertionError("; ".join(problems))


# ------------------------------------------------------------------- cases

def case_single_file_http_tracker():
    base, state, save = case_dirs("single")
    data = fx.make_data(3 * MB + 12345, 1)
    seeder = fx.Seeder(fx.build_torrent([("single.bin", data)], "single.bin", 65536))
    seeder.start()
    tracker = fx.HttpTracker(peers=[("127.0.0.1", seeder.port)])
    tracker.start()
    try:
        torrent = fx.build_torrent([("single.bin", data)], "single.bin", 65536, announce=tracker.url)
        seeder.torrent = torrent
        code, proc = run_cli([state, save, write_torrent(base, torrent)])
        expect(code == 0 and proc.result() == "RESULT FINISHED", "result: " + proc.result())
        expect_clean(verify_output(save, torrent))
        events = tracker.events()
        expect("started" in events, "no started event: %r" % events)
        expect("completed" in events, "no completed event: %r" % events)
        expect("stopped" in events, "no stopped event: %r" % events)
        first = tracker.announces[0]
        expect(first.get("compact") == "1" and first.get("numwant") == "200", "bad announce parameters")
        expect(len(first.get("info_hash", "")) == 20, "info_hash not byte-encoded")
    finally:
        seeder.stop()
        tracker.stop()
    return "bytes=%d" % len(data)


def case_multi_file_unicode():
    base, state, save = case_dirs("multi")
    files = [
        (["docs", "résumé über.txt"], fx.make_data(100001, 2)),
        (["媒体", "ملف عربي.bin"], fx.make_data(777777, 3)),
        (["a", "b", "c", "deep.dat"], fx.make_data(5, 4)),
        (["empty.txt"], b""),
        (["big.bin"], fx.make_data(1200000, 5)),
        (["tail", "last ☃.bin"], fx.make_data(54321, 6)),
    ]
    torrent = fx.build_torrent(files, "مجلد-ünï", 32768, align_pad=True)
    seeder = fx.Seeder(torrent)
    seeder.start()
    try:
        code, proc = run_cli([state, save, write_torrent(base, torrent), "--peer", "127.0.0.1:%d" % seeder.port])
        expect(code == 0 and proc.result() == "RESULT FINISHED", "result: " + proc.result())
        expect_clean(verify_output(save, torrent))
        pad_count = sum(1 for _, _, pad in torrent.files if pad)
        expect(pad_count > 0, "fixture produced no padding files")
        visible_dirs = sorted(os.listdir(os.path.join(save, torrent.name)))
        expect(len(visible_dirs) == 6, "unexpected top level entries: %d" % len(visible_dirs))
    finally:
        seeder.stop()
    return "padding_files=%d" % pad_count


def case_file_selection():
    base, state, save = case_dirs("select")
    files = [
        (["one.bin"], fx.make_data(150000, 11)),
        (["dir", "two.bin"], fx.make_data(333333, 12)),
        (["dir", "three.bin"], fx.make_data(222222, 13)),
        (["four.bin"], fx.make_data(99999, 14)),
    ]
    torrent = fx.build_torrent(files, "selection", 65536)
    seeder = fx.Seeder(torrent)
    seeder.start()
    try:
        code, proc = run_cli([state, save, write_torrent(base, torrent), "--peer", "127.0.0.1:%d" % seeder.port,
                              "--skip", "1,2"])
        expect(code == 0 and proc.result() == "RESULT FINISHED", "result: " + proc.result())
        expect_clean(verify_output(save, torrent, skip={1, 2}))
        expect(not os.path.exists(os.path.join(save, "selection", "dir")), "folder of skipped files was created")
        final = proc.final()
        expect(int(final["total"]) == 150000 + 99999, "total wanted wrong: %s" % final.get("total"))
        # Now select a skipped file on a second run of the same job: the data must be fetched and be correct.
        code, proc = run_cli([state, save, "--resume", "--peer", "127.0.0.1:%d" % seeder.port])
        expect(code == 0, "second run failed: " + proc.result())
        expect_clean(verify_output(save, torrent, skip={1, 2}))
    finally:
        seeder.stop()
    return "skipped=2 of 4"


def case_file_reselect():
    """A file skipped in one run and selected in the next must download and verify (scratch-only pieces refetched)."""
    base, state, save = case_dirs("reselect")
    files = [
        (["a.bin"], fx.make_data(200000, 21)),
        (["b.bin"], fx.make_data(300001, 22)),
        (["c.bin"], fx.make_data(100003, 23)),
    ]
    torrent = fx.build_torrent(files, "reselect", 65536)
    seeder = fx.Seeder(torrent)
    seeder.start()
    try:
        code, proc = run_cli([state, save, write_torrent(base, torrent), "--peer", "127.0.0.1:%d" % seeder.port,
                              "--skip", "1"])
        expect(code == 0, "first run: " + proc.result())
        expect_clean(verify_output(save, torrent, skip={1}))
        code, proc = run_cli([state, save, "--resume", "--peer", "127.0.0.1:%d" % seeder.port, "--want", "1"])
        expect(code == 0 and proc.result() == "RESULT FINISHED", "second run: " + proc.result())
        expect_clean(verify_output(save, torrent))
    finally:
        seeder.stop()
    return "ok"


def case_resume():
    base, state, save = case_dirs("resume")
    data = fx.make_data(8 * MB + 777, 31)
    torrent = fx.build_torrent([("resume.bin", data)], "resume.bin", 65536)
    path = write_torrent(base, torrent)
    seeder = fx.Seeder(torrent)
    seeder.start()
    try:
        code, proc = run_cli([state, save, path, "--peer", "127.0.0.1:%d" % seeder.port,
                              "--limit-kbps", "3000", "--stop-after-bytes", str(3 * MB)])
        expect(code == 0 and proc.result() == "RESULT STOPPED", "first run result: " + proc.result())
        final = proc.final()
        done1 = int(final["done"])
        expect(done1 >= 3 * MB, "stopped too early")
        expect(done1 < len(data), "finished before the stop")
        expect(os.path.exists(os.path.join(save, "resume.bin.delta-part")), "no part file after stop")
        expect(os.path.exists(os.path.join(state, "job-1.resume")), "no resume file written")
        served_before = seeder.bytes_served
        seeder.bytes_served = 0
        code, proc = run_cli([state, save, "--resume", "--peer", "127.0.0.1:%d" % seeder.port])
        expect(code == 0 and proc.result() == "RESULT FINISHED", "second run result: " + proc.result())
        expect_clean(verify_output(save, torrent))
        needed = len(data) - done1
        slack = 2 * MB
        expect(seeder.bytes_served <= needed + slack,
               "re-downloaded verified data: served %d, needed %d" % (seeder.bytes_served, needed))
        expect(seeder.bytes_served >= needed, "second run downloaded too little")
        final = proc.final()
        expect(int(final["downloaded"]) >= len(data), "persisted download counter lost")
    finally:
        seeder.stop()
    return "first_run_verified=%d second_run_served=%d" % (done1, seeder.bytes_served)


def case_corrupt_block():
    base, state, save = case_dirs("corrupt")
    data = fx.make_data(2 * MB + 5, 41)
    torrent = fx.build_torrent([("corrupt.bin", data)], "corrupt.bin", 65536)
    seeder = fx.Seeder(torrent, corrupt_blocks=[(2, 3)])
    seeder.start()
    try:
        code, proc = run_cli([state, save, write_torrent(base, torrent), "--peer", "127.0.0.1:%d" % seeder.port])
        expect(code == 0 and proc.result() == "RESULT FINISHED", "result: " + proc.result())
        expect_clean(verify_output(save, torrent))
        expect(len(seeder.corrupt_served) == 1, "corruption was not injected")
        refetched = sum(1 for r in seeder.requests if r == (2, 3 * 16384))
        expect(refetched >= 2, "corrupt block was not requested again (%d)" % refetched)
        expect("failed verification" in " ".join(proc.lines), "no verification failure was reported")
    finally:
        seeder.stop()
    return "corrupt_served=%d refetch=%d" % (len(seeder.corrupt_served), refetched)


def case_magnet_http_tracker():
    base, state, save = case_dirs("magnet-http")
    data = fx.make_data(1 * MB + 4321, 51)
    files = [(["m1.bin"], data[:700000]), (["sub", "m2.bin"], data[700000:])]
    torrent = fx.build_torrent(files, "magnet-http", 32768)
    seeder = fx.Seeder(torrent)
    seeder.start()
    tracker = fx.HttpTracker(peers=[("127.0.0.1", seeder.port)])
    tracker.start()
    try:
        magnet = fx.magnet_for(torrent, trackers=[tracker.url], display_name="Magnet Test")
        code, proc = run_cli([state, save, magnet])
        expect(code == 0 and proc.result() == "RESULT FINISHED", "result: " + proc.result())
        expect_clean(verify_output(save, torrent))
        expect(seeder.metadata_pieces_served >= 1, "metadata was not fetched through ut_metadata")
        stored = os.path.join(state, "job-1.torrent")
        expect(os.path.exists(stored), "no stored metadata")
        with open(stored, "rb") as handle:
            parsed = fx.bdecode(handle.read())
        expect(hashlib.sha1(fx.bencode(parsed[b"info"])).digest() == torrent.info_hash, "stored info hash mismatch")
    finally:
        seeder.stop()
        tracker.stop()
    return "metadata_pieces=%d" % seeder.metadata_pieces_served


def case_magnet_udp_tracker():
    base, state, save = case_dirs("magnet-udp")
    data = fx.make_data(900000, 61)
    torrent = fx.build_torrent([("udp.bin", data)], "udp.bin", 32768)
    seeder = fx.Seeder(torrent)
    seeder.start()
    tracker = fx.UdpTracker(peers=[("127.0.0.1", seeder.port)])
    tracker.start()
    try:
        magnet = fx.magnet_for(torrent, trackers=[tracker.url])
        code, proc = run_cli([state, save, magnet])
        expect(code == 0 and proc.result() == "RESULT FINISHED", "result: " + proc.result())
        expect_clean(verify_output(save, torrent))
        expect(seeder.metadata_pieces_served >= 1, "metadata was not fetched through ut_metadata")
        events = tracker.events()
        expect(2 in events, "no UDP started event: %r" % events)
    finally:
        seeder.stop()
        tracker.stop()
    return "udp_events=%r" % tracker.events()


def case_udp_tracker_torrent():
    base, state, save = case_dirs("udp-torrent")
    data = fx.make_data(500000, 62)
    seeder = fx.Seeder(fx.build_torrent([("u.bin", data)], "u.bin", 32768))
    seeder.start()
    tracker = fx.UdpTracker(peers=[("127.0.0.1", seeder.port)])
    tracker.start()
    try:
        torrent = fx.build_torrent([("u.bin", data)], "u.bin", 32768, announce=tracker.url)
        code, proc = run_cli([state, save, write_torrent(base, torrent)])
        expect(code == 0 and proc.result() == "RESULT FINISHED", "result: " + proc.result())
        expect_clean(verify_output(save, torrent))
        events = tracker.events()
        expect(2 in events and 3 in events, "started/stopped events missing: %r" % events)
    finally:
        seeder.stop()
        tracker.stop()
    return "udp_events=%r" % tracker.events()


def case_seeder_disappears():
    base, state, save = case_dirs("disappear")
    data = fx.make_data(6 * MB + 1, 71)
    torrent = fx.build_torrent([("gone.bin", data)], "gone.bin", 65536)
    seeder = fx.Seeder(torrent, slow_ms=4)
    port = seeder.start()
    proc = Proc([state, save, write_torrent(base, torrent), "--peer", "127.0.0.1:%d" % port])
    try:
        deadline = time.time() + 40
        while time.time() < deadline:
            status = proc.status()
            if status and int(status["done"].split("/")[0]) >= 1 * MB:
                break
            time.sleep(0.1)
        else:
            raise AssertionError("no progress before the outage")
        seeder.stop()
        time.sleep(4)
        mid = int(proc.status()["done"].split("/")[0])
        expect(proc.process.poll() is None, "client exited during the outage")
        seeder.start()
        code = proc.wait(120)
        expect(code == 0 and proc.result() == "RESULT FINISHED", "result: " + proc.result())
        expect_clean(verify_output(save, torrent))
    finally:
        proc.kill()
        seeder.stop()
    return "verified_before_return=%d" % mid


def case_disconnect_and_stall():
    base, state, save = case_dirs("stall")
    data = fx.make_data(3 * MB, 81)
    torrent = fx.build_torrent([("stall.bin", data)], "stall.bin", 65536)
    seeder = fx.Seeder(torrent, disconnect_after_blocks=40, stall_after_blocks=100, stall_seconds=4)
    seeder.start()
    try:
        code, proc = run_cli([state, save, write_torrent(base, torrent), "--peer", "127.0.0.1:%d" % seeder.port])
        expect(code == 0 and proc.result() == "RESULT FINISHED", "result: " + proc.result())
        expect_clean(verify_output(save, torrent))
        expect(seeder.disconnected and seeder.stalled, "fixture switches did not trigger")
        expect(seeder.connections >= 2, "client did not reconnect after the disconnect")
    finally:
        seeder.stop()
    return "connections=%d" % seeder.connections


def case_destination_exists():
    base, state, save = case_dirs("exists")
    data = fx.make_data(300000, 91)
    torrent = fx.build_torrent([("precious.bin", data)], "precious.bin", 65536)
    seeder = fx.Seeder(torrent)
    seeder.start()
    victim = os.path.join(save, "precious.bin")
    with open(victim, "wb") as handle:
        handle.write(b"do not overwrite me")
    try:
        code, proc = run_cli([state, save, write_torrent(base, torrent), "--peer", "127.0.0.1:%d" % seeder.port,
                              "--purge"])
        expect(code != 0 and proc.result().startswith("RESULT FAILED"), "should have failed: " + proc.result())
        expect("already exists" in proc.result(), "wrong message: " + proc.result())
        expect("PURGED" in proc.lines, "purge did not run")
        expect(os.path.exists(victim), "removing the refused job deleted the user's existing file")
        with open(victim, "rb") as handle:
            expect(handle.read() == b"do not overwrite me", "existing file was modified")
        expect(not os.path.exists(victim + ".delta-part"), "part file created next to existing file")
        expect(seeder.bytes_served == 0, "data was transferred")
    finally:
        seeder.stop()
    # Same for a multi-file destination folder.
    base, state, save = case_dirs("exists-folder")
    torrent = fx.build_torrent([(["x", "a.bin"], data[:1000]), (["b.bin"], data[1000:5000])], "folder", 16384)
    os.makedirs(os.path.join(save, "folder"))
    code, proc = run_cli([state, save, write_torrent(base, torrent)])
    expect(code != 0 and "already exists" in proc.result(), "folder conflict not refused: " + proc.result())
    expect(os.listdir(os.path.join(save, "folder")) == [], "folder was modified")
    # A folder that already holds files with the torrent's names: removing the refused job must keep them.
    base, state, save = case_dirs("exists-folder-files")
    os.makedirs(os.path.join(save, "folder", "x"))
    mine = {os.path.join(save, "folder", "x", "a.bin"): b"user data one", os.path.join(save, "folder", "b.bin"): b"user data two"}
    for path, content in mine.items():
        with open(path, "wb") as handle:
            handle.write(content)
    code, proc = run_cli([state, save, write_torrent(base, torrent), "--purge"])
    expect(code != 0 and "already exists" in proc.result(), "folder with files not refused: " + proc.result())
    for path, content in mine.items():
        expect(os.path.exists(path), "purge of a refused job deleted " + path)
        with open(path, "rb") as handle:
            expect(handle.read() == content, "existing file was modified: " + path)
    return "refused"


def inspect_torrent(path):
    code, proc = run_cli(["x", "x", path, "--inspect"], timeout=30)
    return code, proc.lines


def case_malicious_torrents():
    base, state, save = case_dirs("malicious")
    results = []
    data = fx.make_data(40000, 101)

    def build(parts_list, name="evil", plen=16384):
        files, offset = [], 0
        sizes = [3000, 5000, 7000, 9000, 11000]
        for i, parts in enumerate(parts_list):
            size = sizes[i % len(sizes)]
            files.append((parts, data[offset:offset + size]))
            offset += size
        return fx.build_torrent(files, name, plen, multi=True)

    def check_paths(torrent, label):
        path = write_torrent(base, torrent, label + ".torrent")
        code, lines = inspect_torrent(path)
        expect(code == 0, "%s: inspect failed: %s" % (label, " ".join(lines)))
        for line in lines:
            if line.startswith("FILE ") or line.startswith("NAME "):
                text = line.split(" ", 2)[-1]
                parts = text.split("\\")
                for part in parts:
                    expect(part not in ("", ".", ".."), "%s: unsafe component in %r" % (label, text))
                expect(":" not in text and "/" not in text and not text.startswith("\\"), "%s: unsafe path %r" % (label, text))
        return lines

    traversal = build([["..", "..", "escaped1.txt"], ["..\\..\\escaped2.txt"], ["C:", "Windows", "escaped3.txt"],
                       ["/etc", "escaped4"], ["ok", "..", "escaped5"]], name="..")
    lines = check_paths(traversal, "traversal")
    results.append("traversal sanitized")
    reserved = build([["CON"], ["aux.txt"], ["NUL", "x"], ["com1"], ["lpt9.log"]], name="PRN")
    lines = check_paths(reserved, "reserved")
    file_lines = [l for l in lines if l.startswith("FILE ")]
    for line in file_lines:
        first = line.split(" ", 2)[-1].split("\\")[0]
        expect(first.startswith("_"), "reserved name not prefixed: %r" % first)
    expect([l for l in lines if l.startswith("NAME ")][0].split(" ", 1)[1].startswith("_"), "reserved torrent name not prefixed")
    results.append("reserved names prefixed")

    # Real downloads of the sanitized torrents must stay inside the save folder.
    for label, torrent in (("traversal", traversal), ("reserved", reserved)):
        b, st, sv = case_dirs("malicious-" + label)
        before = set()
        seeder = fx.Seeder(torrent)
        seeder.start()
        try:
            tpath = write_torrent(b, torrent)
            before = set(os.listdir(b))
            code, proc = run_cli([st, sv, tpath, "--peer", "127.0.0.1:%d" % seeder.port])
            expect(code == 0 and proc.result() == "RESULT FINISHED", "%s download: %s" % (label, proc.result()))
        finally:
            seeder.stop()
        expect(set(os.listdir(b)) == before, "%s: files appeared outside the save folder" % label)
        expect(set(os.listdir(os.path.dirname(b))) >= {os.path.basename(b)}, "")
        total = 0
        for folder, _, names in os.walk(sv):
            total += len(names)
        expect(total == 5, "%s: expected 5 files inside save, found %d" % (label, total))
        for stray in ("escaped1.txt", "escaped2.txt", "escaped3.txt", "escaped4", "escaped5"):
            for root_dir in (os.path.dirname(b), os.path.dirname(os.path.dirname(b)), RUNS):
                expect(not os.path.exists(os.path.join(root_dir, stray)), "%s: %s escaped" % (label, stray))
        results.append(label + " download contained")

    # Torrents that must be rejected.
    good_pieces = fx.build_torrent([("x.bin", data)], "x.bin", 16384)
    info_ok = fx.bdecode(good_pieces.info_raw)

    def reject(label, raw_bytes, expect_text=None):
        path = os.path.join(base, label + ".torrent")
        with open(path, "wb") as handle:
            handle.write(raw_bytes)
        code, lines = inspect_torrent(path)
        expect(code != 0 and any("INSPECT FAILED" in l for l in lines), "%s: not rejected: %s" % (label, " ".join(lines)))
        if expect_text:
            expect(any(expect_text in l for l in lines), "%s: wrong reason: %s" % (label, " ".join(lines)))
        results.append(label + " rejected")

    def with_info(**changes):
        info = dict(info_ok)
        for key, value in changes.items():
            key = key.replace("_", " ")
            if value is None:
                info.pop(key.encode(), None)
            else:
                info[key.encode()] = value
        return fx.bencode({"info": info})

    reject("truncated", good_pieces.raw[:-15])
    reject("empty", b"")
    reject("not-bencode", b"this is not a torrent file at all")
    reject("deep-nesting", b"d4:info" + b"l" * 200 + b"e" * 200 + b"e")
    reject("piece-count-too-big", with_info(pieces=os.urandom(20 * 100000)), "piece count")
    reject("piece-count-too-small", with_info(pieces=os.urandom(20)), "piece count")
    reject("pieces-not-multiple", with_info(pieces=os.urandom(37)), "pieces")
    reject("negative-length", with_info(length=-5))
    reject("huge-length", with_info(length=2 ** 60))
    reject("zero-length", with_info(length=0))
    reject("piece-length-tiny", with_info(piece_length=512))
    reject("piece-length-huge", with_info(piece_length=2 ** 27))
    reject("missing-name", with_info(name=None))
    reject("missing-pieces", with_info(pieces=None), "pieces")
    reject("v2-only", fx.bencode({"info": {"name": "v2", "piece length": 16384, "meta version": 2,
                                           "file tree": {"a.txt": {"": {"length": 5, "pieces root": b"0" * 32}}}}}),
           "v2-only")
    many = [(["f%05d" % i], b"") for i in range(20001)]
    many_info = {"name": "many", "piece length": 16384, "pieces": os.urandom(20),
                 "files": [{"length": 1 if i == 0 else 0, "path": p[0]} for i, p in enumerate(many)]}
    reject("too-many-files", fx.bencode({"info": many_info}), "too many")
    dup = fx.build_torrent([(["A.txt"], data[:1000]), (["a.TXT"], data[1000:2000])], "dup", 16384, multi=True)
    reject("duplicate-paths", dup.raw, "duplicate")
    nested = fx.build_torrent([(["a"], data[:1000]), (["a", "b"], data[1000:2000])], "nested", 16384, multi=True)
    reject("file-is-also-folder", nested.raw, "folder")
    nested_far = fx.build_torrent([(["dir", "a"], data[:1000]), (["dir", "a-b"], data[1000:1500]),
                                   (["dir", "a", "deep", "c"], data[1500:2000])], "nested2", 16384, multi=True)
    reject("file-is-also-folder-not-adjacent", nested_far.raw, "folder")
    nested_case = fx.build_torrent([(["Dir"], data[:1000]), (["dir", "x"], data[1000:2000])], "nested3", 16384, multi=True)
    reject("file-is-also-folder-case-insensitive", nested_case.raw, "folder")
    part_clash = fx.build_torrent([(["x"], data[:1000]), (["x.delta-part"], data[1000:2000])], "partclash", 16384, multi=True)
    reject("part-file-name-clash", part_clash.raw, "duplicate")
    part_dir = fx.build_torrent([(["x"], data[:1000]), (["x.delta-part", "y"], data[1000:2000])], "partdir", 16384, multi=True)
    reject("part-file-name-is-folder", part_dir.raw, "folder")
    reject("invalid-key-order-garbage", b"d4:infoi5ee")
    huge_string = b"d4:info" + b"99999999999:" + b"x" * 100 + b"e"
    reject("string-length-overflow", huge_string)
    reject("integer-overflow", b"d4:infod6:lengthi99999999999999999999e4:name1:a12:piece lengthi16384e6:pieces20:" + b"x" * 20 + b"ee")
    return "; ".join(results[:3]) + "; %d checks" % len(results)


def case_magnet_parsing():
    results = []
    h = "0123456789abcdef0123456789abcdef01234567"
    cases = [
        ("magnet:?xt=urn:btih:%s&dn=Hello%%20World&tr=http%%3A%%2F%%2Ft.example%%2Fa" % h, True),
        ("MAGNET:?xt=urn:btih:%s" % h.upper(), True),
        ("magnet:?xt=urn:btih:AAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAA", True),
        ("magnet:?dn=x&xt=urn:btih:%s&x.pe=127.0.0.1:6881&unknown=1" % h, True),
        ("magnet:?xt=urn:btmh:1220" + "ab" * 32, False),
        ("magnet:?xt=urn:btih:zzzz", False),
        ("magnet:?xt=urn:btih:%s" % h[:39], False),
        ("http://example.com/", False),
        ("magnet:?dn=nohash", False),
    ]
    for uri, ok in cases:
        code, proc = run_cli(["x", "x", uri, "--inspect"], timeout=30)
        expect((code == 0) == ok, "magnet %r: unexpected result %s" % (uri[:40], " ".join(proc.lines)))
        if ok:
            expect(any("metadata=0" in l for l in proc.lines), "metadata flag wrong")
    code, proc = run_cli(["x", "x", cases[0][0], "--inspect"], timeout=30)
    expect(any(l.startswith("NAME Hello World") for l in proc.lines), "dn not decoded")
    code, proc = run_cli(["x", "x", cases[2][0], "--inspect"], timeout=30)
    expect(any("hash=00000000000000000000000000000000" in l for l in proc.lines), "base32 decode wrong")
    return "%d magnet forms" % len(cases)


def case_two_instances_upload():
    base, state_a, save_a = case_dirs("twoway")
    state_b = os.path.join(base, "state-b")
    save_b = os.path.join(base, "save-b")
    os.makedirs(state_b)
    os.makedirs(save_b)
    files = [(["share", "one.bin"], fx.make_data(2 * MB + 999, 111)), (["share", "two.bin"], fx.make_data(700001, 112))]
    torrent = fx.build_torrent(files, "shared", 65536)
    path = write_torrent(base, torrent)
    # Instance A already owns the complete data: store the torrent as its job and place the files.
    shutil.copyfile(path, os.path.join(state_a, "job-1.torrent"))
    for parts, data in files:
        target = os.path.join(save_a, "shared", *parts)
        os.makedirs(os.path.dirname(target), exist_ok=True)
        with open(target, "wb") as handle:
            handle.write(data)
    listen_port = 41000 + (os.getpid() % 2000)
    proc_a = Proc([state_a, save_a, "--resume", "--listen", listen_port, "--seed-ratio", "-1"])
    try:
        deadline = time.time() + 30
        while time.time() < deadline:
            status = proc_a.status()
            if status.get("state") == "SEEDING":
                break
            time.sleep(0.2)
        else:
            raise AssertionError("seed instance never reached SEEDING: " + " | ".join(proc_a.lines[-3:]))
        expect(status["pieces"].split("/")[0] == status["pieces"].split("/")[1], "seed did not verify all pieces")
        code, proc_b = run_cli([state_b, save_b, path, "--peer", "127.0.0.1:%d" % listen_port], timeout=120)
        expect(code == 0 and proc_b.result() == "RESULT FINISHED", "downloader result: " + proc_b.result())
        expect_clean(verify_output(save_b, torrent))
        time.sleep(1.2)
        uploaded = int(proc_a.status()["up"])
        total = len(torrent.data)
        expect(uploaded >= total, "seed uploaded only %d of %d" % (uploaded, total))
        expect(proc_a.process.poll() is None, "seeder exited")
        # The finished files on the seed side must be untouched.
        for parts, data in files:
            expect(sha256(os.path.join(save_a, "shared", *parts)) == hashlib.sha256(data).hexdigest(), "seed data changed")
    finally:
        proc_a.kill()
    return "uploaded=%d" % uploaded


def case_dht_magnet():
    base, state, save = case_dirs("dht")
    data = fx.make_data(700000, 121)
    torrent = fx.build_torrent([("dht.bin", data)], "dht.bin", 32768)
    seeder = fx.Seeder(torrent)
    seeder.start()
    dht = fx.FakeDht(peers=[("127.0.0.1", seeder.port)])
    dht.start()
    try:
        magnet = fx.magnet_for(torrent)
        code, proc = run_cli([state, save, magnet], env_extra={"DELTA_TOR_DHT_NODE": "127.0.0.1:%d" % dht.port},
                             timeout=90)
        expect(code == 0 and proc.result() == "RESULT FINISHED", "result: " + proc.result())
        expect_clean(verify_output(save, torrent))
        expect(b"get_peers" in dht.queries, "DHT never queried: %r" % dht.queries)
        expect(seeder.metadata_pieces_served >= 1, "no ut_metadata transfer")
    finally:
        seeder.stop()
        dht.stop()
    return "dht_queries=%d" % len(dht.queries)


def case_resume_recheck_after_crash():
    """Resume file missing but data present: the job owns the folder, so a full recheck adopts the data."""
    base, state, save = case_dirs("recheck")
    data = fx.make_data(2 * MB + 31, 131)
    torrent = fx.build_torrent([("recheck.bin", data)], "recheck.bin", 65536)
    path = write_torrent(base, torrent)
    seeder = fx.Seeder(torrent)
    seeder.start()
    try:
        code, proc = run_cli([state, save, path, "--peer", "127.0.0.1:%d" % seeder.port, "--limit-kbps", "2500",
                              "--stop-after-bytes", str(1 * MB)])
        expect(code == 0, "first run: " + proc.result())
        os.remove(os.path.join(state, "job-1.resume"))
        seeder.bytes_served = 0
        code, proc = run_cli([state, save, "--resume", "--peer", "127.0.0.1:%d" % seeder.port])
        expect(code == 0 and proc.result() == "RESULT FINISHED", "second run: " + proc.result())
        expect_clean(verify_output(save, torrent))
        expect(seeder.bytes_served < len(data), "recheck did not reuse verified data")
    finally:
        seeder.stop()
    return "served_second_run=%d" % seeder.bytes_served


def case_purge_keeps_verified_files():
    base, state, save = case_dirs("purge")
    files = [(["keep", "small.bin"], fx.make_data(250000, 141)), (["big", "large.bin"], fx.make_data(6 * MB, 142))]
    torrent = fx.build_torrent(files, "purge", 65536)
    path = write_torrent(base, torrent)
    seeder = fx.Seeder(torrent)
    seeder.start()
    try:
        code, proc = run_cli([state, save, path, "--peer", "127.0.0.1:%d" % seeder.port, "--skip", "1"])
        expect(code == 0, "phase 1: " + proc.result())
        code, proc = run_cli([state, save, "--resume", "--peer", "127.0.0.1:%d" % seeder.port, "--want", "1",
                              "--limit-kbps", "2500", "--stop-after-bytes", str(2 * MB), "--purge"])
        expect(code == 0 and "PURGED" in proc.lines, "phase 2: " + proc.result())
        expect(os.path.exists(os.path.join(save, "purge", "keep", "small.bin")), "verified file was deleted")
        expect(sha256(os.path.join(save, "purge", "keep", "small.bin")) == hashlib.sha256(files[0][1]).hexdigest(), "kept file damaged")
        expect(not os.path.exists(os.path.join(save, "purge", "big")), "partial file or its folder survived")
        expect(os.listdir(state) == [], "state files survived: %r" % os.listdir(state))
        for folder, _, names in os.walk(save):
            for entry in names:
                expect(not entry.endswith(".delta-part"), "part file survived")
    finally:
        seeder.stop()
    return "ok"


def case_private_torrent_no_dht():
    base, state, save = case_dirs("private")
    data = fx.make_data(400000, 151)
    torrent = fx.build_torrent([("private.bin", data)], "private.bin", 32768, private=True)
    seeder = fx.Seeder(torrent)
    seeder.start()
    dht = fx.FakeDht(peers=[("127.0.0.1", seeder.port)])
    dht.start()
    try:
        code, proc = run_cli([state, save, write_torrent(base, torrent), "--peer", "127.0.0.1:%d" % seeder.port],
                             env_extra={"DELTA_TOR_DHT_NODE": "127.0.0.1:%d" % dht.port}, timeout=60)
        expect(code == 0 and proc.result() == "RESULT FINISHED", "result: " + proc.result())
        expect_clean(verify_output(save, torrent))
        expect(dht.queries == [], "private torrent touched the DHT: %r" % dht.queries)
    finally:
        seeder.stop()
        dht.stop()
    return "ok"


def state_trace(proc):
    """The STATE lines of a run as a list of (name, ms)."""
    trace = []
    for line in proc.lines:
        if line.startswith("STATE "):
            name, stamp = line.split()[1:3]
            trace.append((name, int(stamp.split("=")[1])))
    return trace


def case_seedflash_ratio_zero():
    """Seed ratio 0 with a slow tracker: the goal is met on completion, so SEEDING must never be published."""
    base, state, save = case_dirs("seedflash")
    data = fx.make_data(600000, 161)
    seeder = fx.Seeder(fx.build_torrent([("flash.bin", data)], "flash.bin", 32768))
    seeder.start()
    tracker = fx.HttpTracker(peers=[("127.0.0.1", seeder.port)], event_delay=1.5)
    tracker.start()
    try:
        torrent = fx.build_torrent([("flash.bin", data)], "flash.bin", 32768, announce=tracker.url)
        seeder.torrent = torrent
        code, proc = run_cli([state, save, write_torrent(base, torrent), "--seed-ratio", "0"], timeout=60)
        trace = state_trace(proc)
        names = [name for name, _ in trace]
        shown = ["%s@%d" % item for item in trace]
        expect(trace, "no STATE lines")
        expect("SEEDING" not in names, "SEEDING was published: %s" % " ".join(shown))
        expect(names[-1] == "FINISHED", "trace does not end with FINISHED: %s" % " ".join(shown))
        expect(code == 0 and proc.result() == "RESULT FINISHED", "result: " + proc.result())
        expect_clean(verify_output(save, torrent))
        events = tracker.events()
        for wanted in ("started", "completed", "stopped"):
            expect(wanted in events, "no %s event: %r" % (wanted, events))
    finally:
        seeder.stop()
        tracker.stop()
    return "trace=" + " ".join(shown)


def case_seedflash_seeding_when_wanted():
    """Counterpart: seed ratio -1 (seed forever) must show SEEDING once complete and end STOPPED."""
    base, state, save = case_dirs("seedflash-keep")
    data = fx.make_data(600000, 162)
    seeder = fx.Seeder(fx.build_torrent([("keep.bin", data)], "keep.bin", 32768))
    seeder.start()
    tracker = fx.HttpTracker(peers=[("127.0.0.1", seeder.port)])
    tracker.start()
    try:
        torrent = fx.build_torrent([("keep.bin", data)], "keep.bin", 32768, announce=tracker.url)
        seeder.torrent = torrent
        code, proc = run_cli([state, save, write_torrent(base, torrent), "--seed-ratio", "-1",
                              "--stop-after-ms", "6000"], timeout=60)
        trace = state_trace(proc)
        names = [name for name, _ in trace]
        shown = ["%s@%d" % item for item in trace]
        expect("SEEDING" in names, "SEEDING never shown: %s" % " ".join(shown))
        expect("FINISHED" not in names, "FINISHED shown for seed-forever: %s" % " ".join(shown))
        expect(names[-1] == "STOPPED", "trace does not end with STOPPED: %s" % " ".join(shown))
        expect(proc.result() == "RESULT STOPPED", "result: " + proc.result())
        expect_clean(verify_output(save, torrent))
    finally:
        seeder.stop()
        tracker.stop()
    return "trace=" + " ".join(shown)


CASES = [
    ("single_file_http_tracker", case_single_file_http_tracker),
    ("multi_file_unicode_padding", case_multi_file_unicode),
    ("file_selection", case_file_selection),
    ("file_reselect_after_skip", case_file_reselect),
    ("stop_and_resume", case_resume),
    ("resume_recheck_without_resume_file", case_resume_recheck_after_crash),
    ("corrupt_block_refetched", case_corrupt_block),
    ("magnet_ut_metadata_http_tracker", case_magnet_http_tracker),
    ("magnet_ut_metadata_udp_tracker", case_magnet_udp_tracker),
    ("torrent_udp_tracker", case_udp_tracker_torrent),
    ("seeder_disappears_and_returns", case_seeder_disappears),
    ("disconnect_and_stall", case_disconnect_and_stall),
    ("destination_exists_refused", case_destination_exists),
    ("malicious_torrents", case_malicious_torrents),
    ("magnet_parsing", case_magnet_parsing),
    ("two_instances_upload_and_listener", case_two_instances_upload),
    ("dht_magnet_loopback", case_dht_magnet),
    ("private_torrent_no_dht", case_private_torrent_no_dht),
    ("purge_keeps_verified_files", case_purge_keeps_verified_files),
    ("seedflash_ratio_zero_never_shows_seeding", case_seedflash_ratio_zero),
    ("seedflash_seed_forever_shows_seeding", case_seedflash_seeding_when_wanted),
]


def main():
    if not os.path.exists(CLI):
        print("build\\torrent-cli.exe is missing; run tests\\build_torrent_tests.ps1 first")
        return 2
    selectors = [a for a in sys.argv[1:]]
    results = []
    for name, function in CASES:
        if selectors and not any(s in name for s in selectors):
            continue
        started = time.time()
        try:
            detail = function()
            passed = True
        except Exception as error:  # noqa: BLE001 - every failure is a recorded result
            passed = False
            detail = "%s: %s" % (type(error).__name__, error)
            if not isinstance(error, AssertionError):
                detail += " | " + traceback.format_exc().splitlines()[-3].strip()
        seconds = round(time.time() - started, 2)
        results.append({"name": name, "passed": passed, "seconds": seconds, "detail": str(detail)})
        print("%s %s (%.1fs) %s" % ("PASS" if passed else "FAIL", name, seconds, "" if passed else detail.encode("ascii", "replace").decode()))
        sys.stdout.flush()
    summary = {
        "generated": time.strftime("%Y-%m-%d %H:%M:%S"),
        "passed": sum(1 for r in results if r["passed"]),
        "failed": sum(1 for r in results if not r["passed"]),
        "cases": results,
    }
    if not selectors:
        with open(RESULTS, "w") as handle:
            json.dump(summary, handle, indent=2)
    print("TOTAL passed=%d failed=%d" % (summary["passed"], summary["failed"]))
    return 0 if summary["failed"] == 0 else 1


if __name__ == "__main__":
    sys.exit(main())
