"""Starts and stops one real Delta Downloader instance for the app suite.

Every instance gets its own state folder (passed with --state), DELTA_INSTANCE_TAG=APPTEST (own window
class and single-instance mutex), DELTA_TOR_LOOPBACK=1 (torrent listener and DHT on 127.0.0.1) and a
LOCALAPPDATA under the run folder, and exposes its WebView2 page on the DevTools port.
"""
import os
import subprocess
import time
from pathlib import Path

from cdp import CdpError, Page, find_page, port_answers
import win32

ROOT = Path(__file__).resolve().parents[2]
DEFAULT_EXE = ROOT / "build" / "app-test" / "DeltaDownloader.exe"
TAG = "APPTEST"
WINDOW_CLASS = "DeltaDownloaderWindow." + TAG
DEVTOOLS_PORT = 9331


class AppError(RuntimeError):
    pass


# Observer only: notes when the interface applied a new engine snapshot (state.jobs is replaced on
# every applied snapshot) and how regularly page timers run. Read back by App.health().
HEALTH_WATCH = """(() => {
  if (window.__suiteHealth) return true;
  const health = window.__suiteHealth = { applied: 0, last: Date.now(), maxSnapshotGap: 0, tick: Date.now(), maxTickGap: 0, longGaps: [] };
  let previous = window.__delta.state.jobs;
  setInterval(() => {
    const now = Date.now();
    health.maxTickGap = Math.max(health.maxTickGap, now - health.tick);
    health.tick = now;
    if (window.__delta.state.jobs !== previous) {
      previous = window.__delta.state.jobs;
      const gap = now - health.last;
      health.maxSnapshotGap = Math.max(health.maxSnapshotGap, gap);
      if (gap > 2000 && health.longGaps.length < 20) health.longGaps.push([new Date(now).toISOString().slice(11, 23), gap]);
      health.last = now;
      health.applied += 1;
    }
  }, 100);
  return true;
})()"""


class App:
    def __init__(self, exe, state, run_root, env=None, log=print):
        self.exe = Path(exe)
        self.state = Path(state)
        self.run_root = Path(run_root)
        self.extra_env = dict(env or {})
        self.log = log
        self.process = None
        self.handle = None
        self.hwnd = None
        self.page = None
        self.children = {}          # pid -> ProcessHandle of WebView2 processes below the app
        self.kills = []             # what had to be killed instead of closing normally
        self.console_errors = []
        self.started_at = None

    # ------------------------------------------------------------ start

    def environment(self):
        env = dict(os.environ)
        local = self.run_root / "localappdata"
        local.mkdir(parents=True, exist_ok=True)
        # USERPROFILE must stay real: with it redirected the WebView2 browser never opens the DevTools
        # port. The default download folder of a fresh state is moved into the run folder by the case
        # context instead (Context.launch), before anything is added.
        env.update({
            "WEBVIEW2_ADDITIONAL_BROWSER_ARGUMENTS": "--remote-debugging-port=%d" % DEVTOOLS_PORT,
            "DELTA_INSTANCE_TAG": TAG,
            "DELTA_TOR_LOOPBACK": "1",
            "LOCALAPPDATA": str(local),
        })
        for key in ("DELTA_DEVTOOLS", "DELTA_UI_DIR", "DELTA_DEBUG_LOG"):
            env.pop(key, None)
        env.update(self.extra_env)
        return env

    def start(self, timeout=60.0):
        if win32.find_window(WINDOW_CLASS):
            raise AppError("another APPTEST window is still open")
        deadline = time.monotonic() + 20
        while port_answers(DEVTOOLS_PORT) and time.monotonic() < deadline:
            time.sleep(0.25)
        if port_answers(DEVTOOLS_PORT):
            raise AppError("DevTools port %d is still taken by an earlier instance" % DEVTOOLS_PORT)
        self.state.mkdir(parents=True, exist_ok=True)
        info = subprocess.STARTUPINFO()
        info.dwFlags |= subprocess.STARTF_USESHOWWINDOW
        info.wShowWindow = win32.SW_SHOWNOACTIVATE      # appear without taking the owner's keyboard focus
        self.started_at = time.monotonic()
        self.process = subprocess.Popen([str(self.exe), "--state", str(self.state)], env=self.environment(),
                                        startupinfo=info, cwd=str(self.run_root))
        self.handle = win32.ProcessHandle(self.process.pid, self.exe.name)
        end = time.monotonic() + timeout
        while time.monotonic() < end and not self.hwnd:
            if self.process.poll() is not None:
                raise AppError("the app exited during start-up with code %s" % self.process.returncode)
            hwnd = win32.find_window(WINDOW_CLASS, self.process.pid)
            if hwnd and win32.is_visible(hwnd):
                self.hwnd = hwnd
            else:
                time.sleep(0.1)
        if not self.hwnd:
            raise AppError("the window did not appear")
        target = find_page(DEVTOOLS_PORT, timeout=max(5.0, end - time.monotonic()))
        self.page = Page(target["webSocketDebuggerUrl"])
        self.page.listeners.append(self._watch_console)
        # Runtime and Log replay what was logged before we attached, so start-up errors are seen too.
        self.page.send("Runtime.enable")
        self.page.send("Log.enable")
        self.page.send("Page.enable")
        # Keyboard focus behaves as in a focused window even while the owner works in another app.
        self.page.send("Emulation.setFocusEmulationEnabled", {"enabled": True})
        self.wait_ready(max(5.0, end - time.monotonic()))
        self.page.evaluate(HEALTH_WATCH)
        self.track_children()
        return self

    def health(self):
        """How regularly the page applied engine snapshots and ran its timers (for diagnosing stale views)."""
        try:
            return self.page.evaluate("JSON.stringify(window.__suiteHealth && Object.assign({}, window.__suiteHealth, "
                                      "{ sinceLastSnapshot: Date.now() - window.__suiteHealth.last, sinceLastTick: Date.now() - window.__suiteHealth.tick }))", timeout=5)
        except Exception as error:
            return "unavailable (%s)" % error

    def wait_ready(self, timeout):
        end = time.monotonic() + timeout
        last = None
        while time.monotonic() < end:
            try:
                last = self.page.evaluate("Boolean(document.readyState === 'complete' && window.__delta && window.__delta.state.primed)")
                if last:
                    return
            except CdpError as error:
                last = str(error)
            time.sleep(0.15)
        raise AppError("the interface did not finish loading (%s)" % last)

    def _watch_console(self, stamp, method, params):
        if method == "Runtime.consoleAPICalled" and params.get("type") in ("error", "assert"):
            text = " ".join(str(arg.get("value", arg.get("description", ""))) for arg in params.get("args", []))
            self.console_errors.append("console.%s: %s" % (params.get("type"), text))
        elif method == "Runtime.exceptionThrown":
            detail = params.get("exceptionDetails", {})
            self.console_errors.append("exception: %s" % (detail.get("exception", {}).get("description") or detail.get("text")))
        elif method == "Log.entryAdded":
            entry = params.get("entry", {})
            if entry.get("level") == "error":
                self.console_errors.append("log(%s): %s %s" % (entry.get("source"), entry.get("text"), entry.get("url", "")))

    def track_children(self):
        if not self.process:
            return
        for pid, name in win32.descendants(self.process.pid):
            if pid not in self.children:
                self.children[pid] = win32.ProcessHandle(pid, name)

    # ------------------------------------------------------------ stop

    def running(self):
        return self.process is not None and self.process.poll() is None

    def close(self, timeout=30.0):
        """Closes the window the way the caption's close button does and waits for every process to end.
        Returns True when nothing had to be killed."""
        if not self.process:
            return True
        self.track_children()
        clean = True
        if self.page:
            try:
                self.page.close()
            except Exception:
                pass
            self.page = None
        if self.running() and self.hwnd and win32.exists(self.hwnd):
            win32.syscommand(self.hwnd, win32.SC_CLOSE)
        try:
            self.process.wait(timeout=timeout)
        except subprocess.TimeoutExpired:
            clean = False
            self.kills.append("DeltaDownloader.exe pid %d did not exit %d s after the window was closed" % (self.process.pid, timeout))
            self.process.kill()
            self.process.wait(timeout=10)
        for pid, child in list(self.children.items()):
            if not child.wait(15):
                clean = False
                self.kills.append("%s pid %d still running 15 s after the app exited" % (child.name, pid))
                child.kill()
                child.wait(5)
            child.close()
        self.children.clear()
        if self.handle:
            self.handle.close()
            self.handle = None
        end = time.monotonic() + 15
        while port_answers(DEVTOOLS_PORT) and time.monotonic() < end:
            time.sleep(0.2)
        self.exit_code = self.process.returncode
        self.process = None
        self.hwnd = None
        return clean

    def kill(self):
        """Last resort, used when a case failed and the window may be stuck behind a native dialog."""
        if not self.process:
            return
        self.track_children()
        if self.page:
            try:
                self.page.close()
            except Exception:
                pass
            self.page = None
        if self.running():
            self.kills.append("DeltaDownloader.exe pid %d killed after a failure" % self.process.pid)
            self.process.kill()
            try:
                self.process.wait(timeout=10)
            except subprocess.TimeoutExpired:
                pass
        for pid, child in list(self.children.items()):
            if not child.wait(10):
                self.kills.append("%s pid %d killed after a failure" % (child.name, pid))
                child.kill()
            child.close()
        self.children.clear()
        self.process = None
        self.hwnd = None
