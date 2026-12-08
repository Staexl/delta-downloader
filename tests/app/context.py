"""Per-case context: folders, app instances, fixtures and checks, with clean-up that never leaves a
process or a server behind."""
import hashlib
import json
import os
import socket
import sys
import threading
import time
from pathlib import Path

HERE = Path(__file__).resolve().parent
sys.path.insert(0, str(HERE.parent))          # tests\: the shared fixtures

from harness import App, ROOT, WINDOW_CLASS   # noqa: E402
from recovery_fixture import Source, make_payload   # noqa: E402
from ui import Ui, UiFailure                   # noqa: E402
import win32                                   # noqa: E402

MIB = 1024 * 1024


class CaseFailure(AssertionError):
    pass


class NotAutomatable(Exception):
    """Raised by a case that cannot drive the real interface; recorded with its reason."""


def sha256_file(path):
    digest = hashlib.sha256()
    with open(path, "rb") as handle:
        for block in iter(lambda: handle.read(1 << 20), b""):
            digest.update(block)
    return digest.hexdigest()


def sha256(data):
    return hashlib.sha256(data).hexdigest()


def free_port():
    probe = socket.socket()
    probe.bind(("127.0.0.1", 0))
    port = probe.getsockname()[1]
    probe.close()
    return port


class Context:
    def __init__(self, name, folder, exe, log):
        self.name = name
        self.folder = Path(folder)
        self.folder.mkdir(parents=True, exist_ok=True)
        self.downloads = self.folder / "downloads"
        self.downloads.mkdir(exist_ok=True)
        self.exe = exe
        self._log = log
        self.apps = []
        self.sources = []
        self.stoppers = []
        self.notes = []
        self.kills = []
        self.bridge_setup = []      # direct bridge commands used for setup, listed in the result
        self.log_file = open(self.folder / "case.log", "a", encoding="utf-8")

    # ------------------------------------------------------------ reporting

    def log(self, message):
        line = "[%s] %s" % (self.name, message)
        self._log(line)
        self.log_file.write(time.strftime("%H:%M:%S ") + message + "\n")
        self.log_file.flush()

    def note(self, message):
        self.notes.append(message)
        self.log(message)

    def check(self, condition, message):
        if not condition:
            raise CaseFailure(message)
        self.log("ok: " + message)

    # ------------------------------------------------------------ apps

    def launch(self, state=None, env=None, prepare=True):
        """Starts the app on a state folder. A fresh state is prepared first (prepare=True): its default
        download folder moves into the case folder and incoming torrent connections are switched off, so
        nothing can reach the owner's Downloads folder or the shared torrent port."""
        state = Path(state) if state else self.folder / "state"
        fresh = not (state / "downloads.bin").exists()
        app = App(self.exe, state, self.folder, env=env, log=self.log)
        self.apps.append(app)
        app.start()
        self.log("app started (pid %d, %.1f s)" % (app.process.pid, time.monotonic() - app.started_at))
        ui = Ui(app.page)
        if fresh and prepare:
            self.default_downloads = self.folder / "default-downloads"
            self.setup_settings(app, ui, {"downloadDir": str(self.default_downloads), "torrentIncoming": False})
        return app, ui

    def setup_settings(self, app, ui, values):
        """Setup through the bridge. The interface keeps the settings it read at start, so its copy is then
        refreshed from the engine the same way (getSettings), and its dialogs show and save the new values.
        (A page reload would do the same, but right after a navigation Chromium drops input until the page
        has painted, which never happens while another window covers Delta.)"""
        self.bridge_setup_call(ui, "setSettings", {"settings": values})
        ui.js("import('./js/bridge.js').then((m) => m.call('getSettings')).then((reply) => { Object.assign(window.__delta.state.settings, reply.settings); return true; })")
        shown = ui.js("window.__delta.state.settings")
        wrong = {key: shown.get(key) for key, value in values.items() if shown.get(key) != value}
        if wrong:
            raise CaseFailure("the setup values did not reach the interface: %r" % wrong)

    def close(self, app, what="app"):
        """Closes the window like a user and requires a clean exit (and a quiet console until then)."""
        self.check(not app.console_errors, "%s logged no console error or exception (%r)" % (what, app.console_errors[:5]))
        clean = app.close()
        self.kills.extend(app.kills)
        app.kills.clear()
        self.check(clean, "%s closed through its window and exited by itself (exit code %s)" % (what, app.exit_code))
        if app in self.apps:
            self.apps.remove(app)

    def relaunch(self, app, env=None):
        state, extra = app.state, dict(app.extra_env)
        if env:
            extra.update(env)
        self.close(app, "app before restart")
        return self.launch(state=state, env=extra)

    def bridge_setup_call(self, ui, command, args=None):
        self.bridge_setup.append(command)
        reply = ui.bridge(command, args)
        if isinstance(reply, dict) and reply.get("failed"):
            raise CaseFailure("setup command %s failed: %s" % (command, reply["failed"]))
        return reply

    # ------------------------------------------------------------ fixtures

    def source(self, payload, etag='"v1"', kbps=0, start=True):
        source = Source(payload, etag, kbps=kbps)
        self.sources.append(source)
        return source.start() if start else source.reserve_port()

    def on_cleanup(self, stopper):
        self.stoppers.append(stopper)

    def stop_source(self, source):
        """Takes a test server down mid-case (an outage); a server that will not stop fails the case
        instead of hanging the run."""
        done = threading.Event()

        def step():
            try:
                source.stop()
            finally:
                done.set()

        threading.Thread(target=step, daemon=True).start()
        if not done.wait(15):
            raise CaseFailure("the test server on port %d did not stop within 15 s (fixture problem, not Delta)" % source.port)

    def parts(self, app_or_state, job_id):
        state = app_or_state.state if hasattr(app_or_state, "state") else Path(app_or_state)
        folder = state / "parts"
        return sorted(folder.glob("job-%d.part-*" % job_id)) if folder.exists() else []

    def parts_bytes(self, app_or_state, job_id):
        return sum(p.stat().st_size for p in self.parts(app_or_state, job_id))

    def segment_sizes(self, app_or_state, job_id):
        return {int(p.name.rsplit("-", 1)[1]): p.stat().st_size for p in self.parts(app_or_state, job_id)}

    def screenshot(self, ui, label):
        path = self.folder / ("%s.png" % label)
        return ui.screenshot(str(path))

    # ------------------------------------------------------------ clean-up

    def bounded(self, what, function, seconds=10.0):
        """Runs a clean-up step on a helper thread so a stuck server can never hang the whole run."""
        done = threading.Event()

        def step():
            try:
                function()
            except Exception:
                pass
            finally:
                done.set()

        threading.Thread(target=step, daemon=True).start()
        if not done.wait(seconds):
            self.note("clean-up step '%s' did not finish within %.0f s and was left behind" % (what, seconds))

    def cleanup(self):
        for app in list(self.apps):
            try:
                if app.running():
                    clean = app.close(timeout=20)
                    if not clean:
                        app.kill()
            except Exception:
                app.kill()
            self.kills.extend(app.kills)
        self.apps.clear()
        for stopper in reversed(self.stoppers):
            self.bounded(getattr(stopper, "__qualname__", "fixture"), stopper)
        for source in self.sources:
            self.bounded("source on port %d" % source.port, source.stop)
        self.log_file.close()


# ---------------------------------------------------------------- shared interface flows

def open_add_dialog(ui, how="button"):
    if how == "button":
        ui.click("#btn-add")
    else:
        from ui import CTRL
        ui.key("n", CTRL)
    ui.wait("document.querySelector('#dlg-add').open", what="the Add dialog to open")


def choose_files(ui, count):
    """Answers 'Choose what to download', which a magnet opens once its file list is known: takes everything."""
    ui.wait("document.querySelector('#dlg-pick').open && !document.querySelector('#pick-tree').hidden", timeout=30, what="the file list of the magnet")
    listed = ui.js("document.querySelectorAll('#pick-tree [data-pick]').length")
    if listed != count:
        raise CaseFailure("the picker lists %d files, expected %d" % (listed, count))
    ui.click("#pick-start")
    ui.wait("!document.querySelector('#dlg-pick').open", what="the picker to close")


def add_through_dialog(ui, links, folder, name=None, mirrors=None, paused=False, how="button"):
    """Fills the Add dialog like a user and submits it. Returns the ids of the new jobs (by link)."""
    before = {job["id"] for job in ui.jobs()}
    open_add_dialog(ui, how)
    ui.fill("#add-links", "\n".join(links) if isinstance(links, (list, tuple)) else links)
    ui.fill("#add-dir", str(folder))
    if name:
        ui.fill("#add-name", name)
    if mirrors:
        if not ui.js("document.querySelector('#add-more').open"):
            ui.click("#add-more > summary")
        ui.fill("#add-mirrors", "\n".join(mirrors))
    ui.click("#add-paused" if paused else "#add-start")
    ui.wait("!document.querySelector('#dlg-add').open || !document.querySelector('#add-error').hidden",
            what="the Add dialog to close")
    error = ui.text("#add-error") if ui.js("document.querySelector('#dlg-add').open") else None
    if error:
        raise CaseFailure("the Add dialog refused the links: %s" % error)
    jobs = [job for job in ui.jobs() if job["id"] not in before]
    return jobs


def wait_status(ui, job_id, statuses, timeout=30.0, seen=None):
    """Waits until the job's row shows one of the statuses; collects every status the row showed."""
    statuses = (statuses,) if isinstance(statuses, str) else tuple(statuses)
    end = time.monotonic() + timeout
    last = None
    while time.monotonic() < end:
        row = ui.row(job_id)
        if row:
            last = row
            if seen is not None:
                seen.append((row["status"], row["state"]))
            if row["status"] in statuses:
                return row
        time.sleep(0.12)
    raise CaseFailure("job %d did not reach %s within %.0f s (row: %r)" % (job_id, "/".join(statuses), timeout, last))


def wait_parts(ctx, app, job_id, minimum, timeout=30.0):
    end = time.monotonic() + timeout
    while time.monotonic() < end:
        size = ctx.parts_bytes(app, job_id)
        if size >= minimum:
            return size
        time.sleep(0.1)
    raise CaseFailure("job %d saved only %d bytes within %.0f s (wanted %d)" % (job_id, ctx.parts_bytes(app, job_id), timeout, minimum))


def row_button(job_id, act):
    return '#rows .row[data-id="%d"] [data-act="%s"]' % (job_id, act)


def menu_item(ui, label):
    """Clicks the context-menu entry with this label."""
    index = ui.js("[...document.querySelectorAll('#menu button')].findIndex((b) => b.innerText.trim() === %s)" % json.dumps(label))
    if index is None or index < 0:
        raise CaseFailure("the menu has no entry %r (it has %r)" % (label, ui.js("[...document.querySelectorAll('#menu button')].map((b) => b.innerText.trim())")))
    ui.click("#menu button:nth-of-type(%d)" % (index + 1))


def open_row_menu(ui, job_id):
    ui.click(row_button(job_id, "more"))
    ui.wait("!document.querySelector('#menu').hidden", what="the row menu to open")


def range_starts(requests, skip_probe=True):
    starts = []
    for request in requests:
        if request["method"] != "GET" or not request["range"]:
            continue
        if skip_probe and request["range"] == "bytes=0-0":
            continue
        starts.append(int(request["range"].split("=")[1].split("-")[0]))
    return starts
