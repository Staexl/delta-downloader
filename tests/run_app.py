"""End-to-end checks of the real Delta Downloader app (WebView2 build), driven like a user through the
WebView2 DevTools port: real clicks, typing and key presses, checked against what the interface shows
and against the bytes on disk. See tests\\app\\README.md.

    python tests\\run_app.py                      # every case except the public-internet one
    python tests\\run_app.py --only outage         # one case (comma-separated names also work)
    python tests\\run_app.py --repeat 3            # three rounds
    python tests\\run_app.py --network             # also the public Debian torrent (owner present: firewall)
    python tests\\run_app.py --exe build\\DeltaDownloader-2.0.0.exe

Writes tests\\app_results.json and exits non-zero when a case fails.
"""
import argparse
import faulthandler
import json
import subprocess
import sys
import time
import traceback
from pathlib import Path

HERE = Path(__file__).resolve().parent
sys.path.insert(0, str(HERE / "app"))

from context import CaseFailure, Context, NotAutomatable   # noqa: E402
from harness import DEFAULT_EXE, ROOT, WINDOW_CLASS          # noqa: E402
from ui import UiFailure                                     # noqa: E402
import cases_http                                            # noqa: E402
import cases_torrent                                         # noqa: E402
import cases_ui                                              # noqa: E402
import win32                                                 # noqa: E402

CASES = [
    ("startup", cases_http.startup),
    ("add_dialog", cases_http.add_dialog),
    ("pause_resume_remove", cases_http.pause_resume_remove),
    ("outage", cases_http.outage),
    ("mirrors", cases_http.mirrors),
    ("change_link", cases_http.change_link),
    ("torrents", cases_torrent.torrents),
    ("keyboard", cases_ui.keyboard),
    ("drag_and_drop", cases_ui.drag_and_drop),
    ("settings", cases_ui.settings),
    ("persistence", cases_ui.persistence),
    ("window_state", cases_ui.window_state),
]
NETWORK_CASES = [("network_debian", cases_torrent.network_debian)]


def log(message):
    print(time.strftime("%H:%M:%S ") + message, flush=True)


def leftovers(run_folder):
    """Delta processes from this suite's executables and WebView2 processes whose profile is in this run."""
    script = ("Get-CimInstance Win32_Process -Filter \"Name='msedgewebview2.exe' or Name='DeltaDownloader.exe'\" | "
              "Select-Object ProcessId,Name,ExecutablePath,CommandLine | ConvertTo-Json -Compress")
    try:
        output = subprocess.run(["powershell", "-NoProfile", "-Command", script], capture_output=True, timeout=60).stdout
        entries = json.loads(output.decode("utf-8", "replace") or "[]")
    except Exception as error:
        return ["process check failed: %r" % error]
    if isinstance(entries, dict):
        entries = [entries]
    found = []
    needle = str(run_folder).lower()
    for entry in entries:
        command = (entry.get("CommandLine") or "").lower()
        # WebView2 children carry --user-data-dir=<case state>\webview; app instances carry --state <case state>.
        if needle in command or (entry.get("Name") == "DeltaDownloader.exe" and "\\tests\\runs\\app-" in command):
            found.append("%s pid %s (%s)" % (entry.get("Name"), entry.get("ProcessId"), command[:160]))
    if win32.find_window(WINDOW_CLASS):
        found.append("an APPTEST window is still open")
    return found


def trim(folder):
    """After a pass, drop the bulky parts of a case folder (downloaded payloads, WebView2 profiles) and keep
    case.log, screenshots and the small state files."""
    import shutil
    for path in sorted(Path(folder).rglob("*"), key=lambda p: len(p.parts)):
        if path.is_dir() and (path.name in ("downloads", "default-downloads", "custom-downloads", "webview", "localappdata")
                              or (path.name == "ui" and path.parent.name == "state")):
            shutil.rmtree(path, ignore_errors=True)


CASE_LIMIT = 300   # seconds; the longest case takes about 45 s


def run_case(name, function, folder, exe):
    ctx = Context(name, folder, exe, log)
    started = time.monotonic()
    result, detail = "fail", ""
    # If a case ever hangs, every thread's stack is written to stacks.txt in its folder.
    stacks = open(Path(folder) / "stacks.txt", "w", encoding="utf-8")
    faulthandler.dump_traceback_later(CASE_LIMIT, repeat=True, file=stacks)
    try:
        detail = function(ctx) or ""
        result = "pass"
    except NotAutomatable as reason:
        result, detail = "not automatable", str(reason)
    except (CaseFailure, UiFailure) as failure:
        detail = "FAILED: %s" % failure
    except Exception as error:
        detail = "ERROR: %r\n%s" % (error, traceback.format_exc(limit=6))
    if result == "fail":
        for app in list(ctx.apps):
            if app.page:
                try:
                    from ui import Ui
                    probe = Ui(app.page)
                    asked = time.monotonic()
                    reply = probe.bridge("snapshot")
                    detail += " [page health %s; a snapshot request from the suite took %.2f s%s]" % (
                        app.health(), time.monotonic() - asked, "" if isinstance(reply, dict) and "jobs" in reply else " and failed")
                    path = probe.screenshot(str(Path(folder) / "failure.png"))
                    if path:
                        detail += " [screenshot %s]" % path
                except Exception as error:
                    detail += " [diagnostics failed: %r]" % (error,)
            if app.console_errors:
                detail += " [console: %s]" % "; ".join(app.console_errors[:5])
    ctx.cleanup()
    faulthandler.cancel_dump_traceback_later()
    stacks.close()
    if Path(stacks.name).stat().st_size == 0:
        Path(stacks.name).unlink()
    else:
        detail += " [the case ran over %d s: thread stacks in %s]" % (CASE_LIMIT, stacks.name)
    seconds = round(time.monotonic() - started, 1)
    entry = {"name": name, "result": result, "seconds": seconds, "detail": detail}
    if ctx.bridge_setup:
        entry["bridge_setup"] = sorted(set(ctx.bridge_setup))
    if ctx.notes:
        entry["notes"] = ctx.notes
    if ctx.kills:
        entry["kills"] = ctx.kills
        if result == "pass":
            entry["result"] = result = "fail"
            entry["detail"] = "FAILED: processes had to be killed: %s. %s" % ("; ".join(ctx.kills), detail)
    log("%s %s (%.1f s): %s" % (result.upper(), name, seconds, entry["detail"]))
    return entry


def main():
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("--exe", default=str(DEFAULT_EXE))
    parser.add_argument("--only", default="", help="case name(s), comma-separated")
    parser.add_argument("--network", action="store_true", help="also run the public-internet Debian torrent case")
    parser.add_argument("--repeat", type=int, default=1)
    parser.add_argument("--keep-files", action="store_true",
                        help="keep downloaded files and WebView2 profiles of passing cases (failing cases always keep everything)")
    args = parser.parse_args()
    exe = Path(args.exe).resolve()
    if not exe.exists():
        print("missing executable %s (build it with build.ps1 -OutputPath ...)" % exe)
        return 2
    cases = CASES + (NETWORK_CASES if args.network else [])
    if args.only:
        wanted = [name.strip() for name in args.only.split(",") if name.strip()]
        known = dict(CASES + NETWORK_CASES)
        unknown = [name for name in wanted if name not in known]
        if unknown:
            print("unknown case(s): %s. Cases: %s" % (", ".join(unknown), ", ".join(known)))
            return 2
        cases = [(name, known[name]) for name in wanted]
    run_folder = ROOT / "tests" / "runs" / ("app-" + time.strftime("%Y%m%d-%H%M%S"))
    run_folder.mkdir(parents=True, exist_ok=True)
    log("app suite: %s, %d case(s) x %d, run folder %s" % (exe, len(cases), args.repeat, run_folder))
    results = []
    started = time.strftime("%Y-%m-%dT%H:%M:%S")
    try:
        for iteration in range(1, args.repeat + 1):
            for name, function in cases:
                folder = run_folder / ("%d-%s" % (iteration, name))
                entry = run_case(name, function, folder, exe)
                entry["iteration"] = iteration
                results.append(entry)
                if entry["result"] == "pass" and not args.keep_files:
                    trim(folder)
    except KeyboardInterrupt:
        log("interrupted")
    remaining = leftovers(run_folder)
    passed = sum(1 for entry in results if entry["result"] == "pass")
    failed = [entry for entry in results if entry["result"] == "fail"]
    report = {
        "exe": str(exe),
        "started": started,
        "finished": time.strftime("%Y-%m-%dT%H:%M:%S"),
        "repeat": args.repeat,
        "network": args.network,
        "run_folder": str(run_folder),
        "summary": {"passed": passed, "failed": len(failed), "total": len(results),
                    "not_automatable": sum(1 for entry in results if entry["result"] == "not automatable")},
        "leftover_processes": remaining,
        "cases": results,
    }
    (HERE / "app_results.json").write_text(json.dumps(report, indent=2), encoding="utf-8")
    log("TOTAL passed=%d failed=%d of %d; leftover processes: %s" % (passed, len(failed), len(results), remaining or "none"))
    return 1 if failed or remaining or len(results) < len(cases) * args.repeat else 0


if __name__ == "__main__":
    sys.exit(main())
