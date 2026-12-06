"""Web download cases: start-up, the Add dialog, pause/resume/remove, outages, mirrors, link changes."""
import math
import re
import subprocess
import time
from pathlib import Path

from context import (MIB, CaseFailure, add_through_dialog, make_payload, menu_item, open_add_dialog,
                     open_row_menu, range_starts, row_button, sha256, sha256_file, wait_parts, wait_status)
from harness import WINDOW_CLASS
from ui import CTRL
import win32

FAST_PATIENCE = {"DELTA_STALL_PATIENCE_MS": "3000"}
# The version the app under test should show: read from the source, so a version bump never breaks the suite.
VERSION = re.search(r'#define DD_VERSION_TEXT "([^"]+)"',
                    (Path(__file__).resolve().parents[2] / "src" / "delta.h").read_text(encoding="utf-8")).group(1)


def percent_value(text):
    try:
        return float(text.rstrip("%"))
    except (AttributeError, ValueError):
        return None


def percent_matches(text, done, total):
    """True when text is what ui\\js\\format.js percentText shows for done/total
    (whole numbers rounded down from 10 %, one decimal below)."""
    shown = percent_value(text)
    if shown is None or not total:
        return False
    value = min(1.0, max(0.0, done / total)) * 100
    if value >= 100:
        return shown == 100
    if value >= 10:
        return shown == math.floor(value)
    return abs(shown - value) <= 0.051


def segment_bases(total, connections):
    sizes = [total // connections + (1 if i < total % connections else 0) for i in range(connections)]
    bases, offset = [], 0
    for size in sizes:
        bases.append(offset)
        offset += size
    return bases, sizes


def check_continued(ctx, requests, saved, total, connections, what):
    """Every segment that was not finished must continue exactly where its saved bytes end."""
    bases, sizes = segment_bases(total, connections)
    starts = range_starts(requests)
    for index in range(connections):
        have = saved.get(index, 0)
        if have >= sizes[index]:
            continue
        inside = [s for s in starts if bases[index] <= s < bases[index] + sizes[index]]
        ctx.check(inside, "%s: segment %d was requested again" % (what, index))
        ctx.check(min(inside) == bases[index] + have,
                  "%s: segment %d continued at byte %d, where its %d saved bytes end (first request at %d)"
                  % (what, index, bases[index] + have, have, min(inside)))


# ---------------------------------------------------------------- 1. start-up

def startup(ctx):
    # A true first run: no setup at all (this case adds nothing, so the default folder is never written).
    app, ui = ctx.launch(prepare=False)
    ready_in = time.monotonic() - app.started_at
    hwnd = app.hwnd
    dpi = win32.dpi(hwnd)
    ctx.check(win32.is_visible(hwnd) and win32.class_name(hwnd) == WINDOW_CLASS,
              "the window %s is visible" % WINDOW_CLASS)
    ctx.check(win32.window_text(hwnd) == "Delta Downloader", "window title is 'Delta Downloader'")
    x, y, width, height = win32.rect(hwnd)
    scale = win32.dpi(hwnd) / 96.0
    ctx.check(width >= 900 * scale - 1 and height >= 600 * scale - 1, "window is at least its minimum size (%dx%d)" % (width, height))
    ctx.check(ui.js("location.href") == "https://delta.app/index.html", "the page is https://delta.app/index.html")
    ctx.check(ui.js("document.title") == "Delta Downloader", "page title is Delta Downloader")
    time.sleep(1.0)   # late resource errors would arrive by now
    ctx.check(not app.console_errors, "no console errors or failed loads (%r)" % app.console_errors)
    ctx.check(ui.visible("#empty") and ui.text("#empty") == "Paste a link anywhere with Ctrl V, drop a .torrent file, or press Ctrl N.", "the empty list says 'Paste a link anywhere with Ctrl V, drop a .torrent file, or press Ctrl N.' (design pass: ghost rows plus one line)")
    stage = ui.stage()
    ctx.check(stage.get("empty") and "Your next download starts here" in stage["text"], "the stage invites the first download")
    counts = ui.tab_counts()
    ctx.check(all(entry["count"] == 0 for entry in counts.values()) and counts["queued"]["hidden"] and counts["failed"]["hidden"]
              and counts["all"]["selected"], "tabs show 0 and Queued/Failed are hidden: %r" % counts)
    folder = ui.text("#status-folder")
    ctx.check(folder.startswith("Saving to ") and folder.endswith("\\Downloads\\Delta Downloader"), "status bar names the default folder (%s)" % folder)
    ctx.check(ui.js("document.documentElement.dataset.theme") == "midnight", "the default theme is Midnight")
    # Version, where the interface shows it: Settings > About.
    ui.click("#btn-settings")
    ui.wait("document.querySelector('#dlg-settings').open", what="Settings to open")
    ui.click('#settings-nav [data-pane="About"]')
    ui.wait("document.querySelector('#settings-panes [data-pane=\"About\"]').classList.contains('on')", what="the About pane")
    heading = ui.text('#settings-panes [data-pane="About"] h3')
    ctx.check(heading == "Delta Downloader " + VERSION, "About shows %r" % heading)
    ui.click("#dlg-settings .sheet-head [data-close]")
    ui.wait("!document.querySelector('#dlg-settings').open", what="Settings to close")
    shot = ctx.screenshot(ui, "startup")
    if not shot:
        # No frame while another window covers Delta: bring it up (without taking the focus) and retry.
        win32.raise_window(hwnd)
        time.sleep(0.5)
        shot = ctx.screenshot(ui, "startup")
        ctx.note("the first screenshot timed out; it worked after raising the window" if shot else "no screenshot even after raising the window")
    ctx.check(bool(shot), "a screenshot of the page could be taken")
    colours = 0
    try:
        from PIL import Image
        with Image.open(shot) as image:
            found = image.convert("RGB").getcolors(maxcolors=1 << 20)
            colours = len(found) if found else 1 << 20
        ctx.check(colours > 50, "the window paints the interface (%d colours in a screenshot)" % colours)
    except ImportError:
        ctx.note("PIL is missing: the screenshot was saved but not analysed")
    ctx.check(not app.console_errors, "still no console errors after opening Settings (%r)" % app.console_errors)
    close_started = time.monotonic()
    ctx.close(app)
    closed_in = time.monotonic() - close_started
    ctx.check((app.state / "window.dat").exists() and (app.state / "downloads.bin").exists(), "closing saved window.dat and downloads.bin")
    version = subprocess.run([str(app.exe), "--version"], capture_output=True, timeout=20)
    printed = version.stdout.decode("utf-8", "replace").strip()
    ctx.check(VERSION in printed, "--version prints %r" % printed)
    return "window %dx%d at %d dpi, interface ready %.1f s after launch, no console errors, empty list and stage, About shows %s, closed cleanly in %.1f s" % (
        width, height, dpi, ready_in, VERSION, closed_in)


# ---------------------------------------------------------------- 2. the Add dialog

def add_dialog(ctx):
    payload = make_payload(3 * MIB + 12345, 21)
    source = ctx.source(payload, '"add1"')
    app, ui = ctx.launch()
    open_add_dialog(ui)
    ctx.check(ui.active() == "#add-links in #dlg-add", "the links box has the focus when the dialog opens")
    # A line that is not a link.
    ui.fill("#add-links", "not a link")
    summary = ui.wait("document.querySelector('#add-summary').innerText.includes('not recognised') && document.querySelector('#add-summary').innerText")
    disabled = ui.js("document.querySelector('#add-start').disabled && document.querySelector('#add-paused').disabled")
    ctx.check(disabled, "the summary says %r and both add buttons are disabled" % summary)
    ui.key("Enter", CTRL)
    message = ui.wait("!document.querySelector('#add-error').hidden && document.querySelector('#add-error').innerText", what="the error message")
    ctx.check(message == "This line is not a web or magnet link: not a link", "Ctrl+Enter explains the problem: %r" % message)
    ctx.check(not ui.jobs(), "nothing was added")
    # A web link the engine refuses.
    ui.fill("#add-links", "http://user:secret@127.0.0.1:%d/file.bin" % source.port)
    ui.fill("#add-dir", str(ctx.downloads))
    ui.click("#add-start")
    message = ui.wait("!document.querySelector('#add-error').hidden && document.querySelector('#add-error').innerText.includes('credentials') && document.querySelector('#add-error').innerText",
                      what="the engine's refusal")
    ctx.check(ui.open_dialog() == "dlg-add" and not ui.jobs() and not source.requests,
              "a link with credentials is refused in the dialog, which stays open: %r" % message)
    # A good link, an explicit destination folder that does not exist yet, and a file name.
    target = ctx.downloads / "explicit"
    ui.fill("#add-links", source.url("/files/report.bin"))
    summary = ui.wait("document.querySelector('#add-summary').innerText === '1 web link' && document.querySelector('#add-summary').innerText")
    ctx.check(ui.visible("#add-name") and ui.visible("#add-more"), "one web link shows the file name field and More options")
    ui.fill("#add-dir", str(target))
    ui.fill("#add-name", "renamed.bin")
    ui.click("#add-start")
    ui.wait("!document.querySelector('#dlg-add').open", what="the dialog to close")
    jobs = ui.jobs()
    ctx.check(len(jobs) == 1 and jobs[0]["name"] == "renamed.bin", "one job named renamed.bin was added")
    job_id = jobs[0]["id"]
    seen = []
    row = wait_status(ui, job_id, "completed", timeout=30, seen=seen)
    ctx.check(row["state"] == "Completed" and row["percent"] == "100%" and row["size"] == "3.01 MiB",
              "the row shows Completed, 100%% and 3.01 MiB (%s, %s, %s)" % (row["state"], row["percent"], row["size"]))
    final = target / "renamed.bin"
    ctx.check(final.exists() and sha256_file(final) == sha256(payload), "the file on disk is byte-exact (%s)" % final)
    ctx.check(sorted(p.name for p in target.iterdir()) == ["renamed.bin"], "nothing else was written to the folder")
    ctx.check(not ctx.parts(app, job_id), "the partial files were cleaned up")
    stage = ui.stage()
    ctx.check(stage.get("job") == job_id and stage["title"] == "renamed.bin" and stage["note"] == str(final) and stage["toggle"] == "Open",
              "the stage shows the finished file and its path")
    toast = ui.wait("[...document.querySelectorAll('#toasts .toast')].map((t) => t.innerText).find((t) => t.includes('Finished: renamed.bin'))",
                    timeout=6, what="the Finished toast")
    ctx.check(bool(toast), "a toast announces the finished file")
    # Adding the same file again must not overwrite it.
    before = final.stat().st_mtime_ns
    open_add_dialog(ui)
    ui.fill("#add-links", source.url("/files/report.bin"))
    ui.fill("#add-dir", str(target))
    ui.fill("#add-name", "renamed.bin")
    ui.click("#add-start")
    message = ui.wait("!document.querySelector('#add-error').hidden && document.querySelector('#add-error').innerText", what="the refusal")
    ctx.check("already exists" in message and len(ui.jobs()) == 1 and final.stat().st_mtime_ns == before,
              "an existing file is never overwritten: %r" % message)
    ui.click("#dlg-add .sheet-head [data-close]")
    ui.wait("!document.querySelector('#dlg-add').open", what="the dialog to close")
    ctx.close(app)
    return "invalid line and credential link refused with messages; %s downloaded to an explicit new folder under its typed name, byte-exact; existing file not overwritten" % row["size"]


# ---------------------------------------------------------------- 3. pause, resume, remove

def pause_resume_remove(ctx):
    total = 8 * MIB
    payload = make_payload(total, 31)
    source = ctx.source(payload, '"pr1"', kbps=150)
    app, ui = ctx.launch()
    [job] = add_through_dialog(ui, [source.url("/pause/movie.mp4")], ctx.downloads)
    job_id = job["id"]
    wait_status(ui, job_id, "downloading", timeout=20)
    wait_parts(ctx, app, job_id, int(1.5 * MIB))
    ui.click(row_button(job_id, "toggle"))
    row = wait_status(ui, job_id, "paused", timeout=10)
    ctx.check(row["state"] == "Paused" and row["toggle"] == "Resume", "the row shows Paused with a Resume button")
    time.sleep(1.0)
    saved = ctx.segment_sizes(app, job_id)
    kept = sum(saved.values())
    time.sleep(2.0)
    ctx.check(ctx.segment_sizes(app, job_id) == saved, "nothing more is written while paused (%d bytes kept)" % kept)
    engine = ui.job(job_id)
    ctx.check(engine["done"] == kept and engine["status"] == "paused", "the engine counts exactly the %d bytes on disk" % kept)
    row = ui.row(job_id)
    shown = percent_value(row["percent"])
    ctx.check(percent_matches(row["percent"], kept, total), "the row shows %s for %d of %d bytes" % (row["percent"], kept, total))
    stage = ui.stage()
    ctx.check(stage["state"] == "Paused" and stage["note"] == "Kept on disk. Resume when you are ready." and "of 8.00 MiB" in stage["stats"].get("Size", ""),
              "the stage says the data is kept (%s, %r)" % (stage["stats"].get("Size"), stage["note"]))
    mark = source.mark()
    source.kbps = 0
    ui.click(row_button(job_id, "toggle"))
    lowest, statuses = 100.0, []
    end = time.monotonic() + 40
    while time.monotonic() < end:
        row = ui.row(job_id)
        statuses.append(row["status"])
        value = percent_value(row["percent"])
        if value is not None:
            lowest = min(lowest, value)
        if row["status"] == "completed":
            break
        time.sleep(0.1)
    ctx.check(row["status"] == "completed", "the resumed download completed (%s)" % row["status"])
    ctx.check(lowest >= shown - 0.01, "progress never went below the paused %.1f%% (lowest %.1f%%)" % (shown, lowest))
    check_continued(ctx, source.since(mark), saved, total, len(saved), "resume")
    final = ctx.downloads / "movie.mp4"
    ctx.check(sha256_file(final) == sha256(payload), "movie.mp4 is byte-exact after pause and resume")

    # Remove an unfinished download: its partial data goes, nothing else does.
    other = make_payload(6 * MIB, 32)
    slow = ctx.source(other, '"pr2"', kbps=100)
    keep = ctx.downloads / "keep-me.txt"
    keep.write_text("not Delta's", encoding="utf-8")
    [job] = add_through_dialog(ui, [slow.url("/remove/partial.iso")], ctx.downloads)
    removed_id = job["id"]
    wait_parts(ctx, app, removed_id, 512 * 1024)
    open_row_menu(ui, removed_id)
    menu_item(ui, "Remove from list")
    ui.wait("document.querySelector('#dlg-confirm').open", what="the confirmation")
    text = ui.text("#confirm-text")
    ctx.check(ui.text("#confirm-title") == "Remove this download?" and "is deleted" in text, "the confirmation warns: %r" % text)
    ui.click("#confirm-ok")
    ui.wait("!document.querySelector('#rows .row[data-id=\"%d\"]')" % removed_id, what="the row to go")
    end = time.monotonic() + 10
    while ctx.parts(app, removed_id) and time.monotonic() < end:
        time.sleep(0.1)
    ctx.check(not ctx.parts(app, removed_id), "the partial files of the removed download were deleted")
    after = sorted(p.name for p in ctx.downloads.iterdir())
    ctx.check(after == ["keep-me.txt", "movie.mp4"] and sha256_file(final) == sha256(payload) and keep.read_text(encoding="utf-8") == "not Delta's",
              "everything else in the folder is untouched: %r" % after)
    quiet = slow.mark()
    time.sleep(1.5)
    ctx.check(not slow.since(quiet), "the removed download stopped asking its server")
    # Removing a finished download keeps its file.
    open_row_menu(ui, job_id)
    menu_item(ui, "Remove from list")
    ui.wait("document.querySelector('#dlg-confirm').open", what="the confirmation")
    ctx.check("Finished files stay on disk." in ui.text("#confirm-text"), "the confirmation says finished files stay")
    ui.click("#confirm-ok")
    ui.wait("!document.querySelector('#rows .row[data-id=\"%d\"]')" % job_id, what="the row to go")
    ctx.check(final.exists() and sha256_file(final) == sha256(payload), "removing the finished download kept its file")
    ctx.close(app)
    return "paused at %.1f%% (%d bytes, unchanged while paused), resumed from the saved bytes on every connection, byte-exact; removing a partial download deleted only its parts; removing a finished one kept the file" % (shown, kept)


# ---------------------------------------------------------------- 4. outage

def outage(ctx):
    total = 8 * MIB
    payload = make_payload(total, 41)
    source = ctx.source(payload, '"out1"', kbps=120)
    app, ui = ctx.launch()              # the shipped 15 s patience
    [job] = add_through_dialog(ui, [source.url("/big/outage.bin")], ctx.downloads)
    job_id = job["id"]
    wait_status(ui, job_id, "downloading", timeout=20)
    wait_parts(ctx, app, job_id, 1 * MIB)
    stopped = time.monotonic()
    ctx.stop_source(source)
    seen = []
    wait_status(ui, job_id, "waiting", timeout=45, seen=seen)
    parked_after = time.monotonic() - stopped
    # Read everything while the first 3 s wait is still running.
    stage = ui.stage()
    engine = ui.job(job_id)
    on_disk = ctx.parts_bytes(app, job_id)
    counts = ui.tab_counts()
    countdown = []
    end = time.monotonic() + 3.5
    while time.monotonic() < end:
        row = ui.row(job_id)
        if row["status"] != "waiting" and countdown:
            break
        if row["state"].startswith("Retry in") and (not countdown or countdown[-1] != row["state"]):
            countdown.append(row["state"])
        time.sleep(0.1)
    numbers = [int(text.split()[2]) for text in countdown if text.split()[2].isdigit()]
    ctx.check(len(numbers) >= 2 and any(b < a for a, b in zip(numbers, numbers[1:])),
              "the row counts down to the next try: %r" % countdown)
    ctx.check(parked_after >= 10, "the job was parked %.1f s after the server stopped (the patience is 15 s)" % parked_after)
    ctx.check("Next try" in stage["stats"] and "partial file is kept" in stage["note"],
              "the stage shows the next try (%s) and says the partial file is kept (%r)" % (stage["stats"].get("Next try"), stage["note"]))
    ctx.check(engine["status"] == "waiting" and engine["done"] >= MIB and on_disk >= engine["done"],
              "%d bytes are kept on disk while waiting (engine counts %d)" % (on_disk, engine["done"]))
    ctx.check(counts["active"]["count"] == 1, "a waiting job counts as active")
    saved = ctx.segment_sizes(app, job_id)
    ctx.check(sum(saved.values()) >= engine["done"], "the partial files still hold the kept bytes")
    mark = source.mark()
    source.kbps = 0
    source.start()
    returned = time.monotonic()
    row = wait_status(ui, job_id, "completed", timeout=90)
    resumed_after = time.monotonic() - returned
    check_continued(ctx, source.since(mark), saved, total, len(saved), "after the outage")
    ctx.check(sha256_file(ctx.downloads / "outage.bin") == sha256(payload), "outage.bin is byte-exact")
    # A missing file fails at once instead of waiting.
    started = time.monotonic()
    [job] = add_through_dialog(ui, [source.url("/gone/missing.bin")], ctx.downloads)
    seen = []
    row = wait_status(ui, job["id"], "error", timeout=20, seen=seen)
    elapsed = time.monotonic() - started
    ctx.check(elapsed < 10 and not any(status == "waiting" for status, _ in seen), "the 404 failed after %.1f s without waiting" % elapsed)
    ctx.check(row["state"] == "Failed" and "404" in row["sub"], "the row says Failed and names the 404: %r" % row["sub"])
    counts = ui.tab_counts()
    ctx.check(not counts["failed"]["hidden"] and counts["failed"]["count"] == 1, "the Failed tab appears with 1")
    ctx.close(app)
    return "parked as waiting %.1f s after the server stopped, countdown %s, %d bytes kept; resumed %.1f s after the server returned from the saved offsets, byte-exact; 404 failed in %.1f s" % (
        parked_after, "→".join(str(n) for n in numbers), on_disk, resumed_after, elapsed)


# ---------------------------------------------------------------- 5. mirrors

def mirrors(ctx):
    payload = make_payload(6 * MIB, 51)
    dead = ctx.source(payload, start=False)
    mirror = ctx.source(payload, '"mirrorA"')
    app, ui = ctx.launch(env=FAST_PATIENCE)
    [job] = add_through_dialog(ui, [dead.url("/dead/first.bin")], ctx.downloads, mirrors=[mirror.url("/copy/first.bin")])
    job_id = job["id"]
    row = ui.row(job_id)
    ctx.check(row["sub"].endswith("· 1 mirror"), "the row lists the mirror (%r)" % row["sub"])
    wait_status(ui, job_id, "completed", timeout=60)
    engine = ui.job(job_id)
    ctx.check(engine["mirrorIndex"] == 1, "the mirror finished the download (source %d)" % engine["mirrorIndex"])
    ctx.check(sha256_file(ctx.downloads / "first.bin") == sha256(payload), "first.bin is byte-exact")

    total = 8 * MIB
    second = make_payload(total, 52)
    primary = ctx.source(second, '"primaryB"', kbps=120)
    backup = ctx.source(second, '"mirrorB"', kbps=150)
    [job] = add_through_dialog(ui, [primary.url("/b/second.bin")], ctx.downloads, mirrors=[backup.url("/mirror/second.bin")])
    job_id = job["id"]
    wait_status(ui, job_id, "downloading", timeout=20)
    wait_parts(ctx, app, job_id, 1 * MIB)
    mark = backup.mark()
    ctx.stop_source(primary)
    end = time.monotonic() + 40
    while time.monotonic() < end:
        engine = ui.job(job_id)
        if engine["mirrorIndex"] == 1 and engine["status"] == "downloading" and engine["done"] > 0:
            break
        time.sleep(0.2)
    ctx.check(engine["mirrorIndex"] == 1 and engine["status"] == "downloading", "the mirror took over (%s, source %d)" % (engine["status"], engine["mirrorIndex"]))
    saved_at_switch = {}
    first_requests = backup.since(mark)
    # The inspector names the source in use.
    ui.click('#stage-card [data-stage="details"]')
    ui.wait("!document.querySelector('#inspector').hidden", what="the details panel")
    ui.click('#inspector-tabs [data-itab="sources"]')
    read_table = """(() => { const rows = [...document.querySelectorAll('#inspector-body tbody tr')];
        return rows.map((r) => [...r.cells].map((c) => c.innerText.trim())); })()"""
    try:
        # The page polls every 0.5 s, so the switch must show within a couple of refreshes.
        ui.wait("(() => { const t = %s; return t.length === 2 && t[1][2] === 'In use' && t[0][2] === ''; })()" % read_table,
                timeout=3, what="Mirror 1 marked as in use")
    except Exception:
        pass
    table = ui.js(read_table)
    ctx.check(len(table) == 2 and table[1][0] == "Mirror 1" and table[1][2] == "In use" and table[0][2] == "",
              "the Sources tab marks Mirror 1 as in use: %r" % table)
    starts = range_starts(first_requests)
    bases, sizes = segment_bases(total, 4)
    ctx.check(starts and all(s not in bases for s in starts), "the mirror continued from saved bytes, not from the start (%r)" % starts)
    backup.kbps = 0
    wait_status(ui, job_id, "completed", timeout=90)
    ctx.check(sha256_file(ctx.downloads / "second.bin") == sha256(second), "second.bin is byte-exact")
    ctx.close(app)
    return "dead primary: mirror downloaded first.bin; live primary stopped mid-transfer: mirror took over from the saved bytes (Sources tab shows 'In use'), byte-exact (3 s patience)"


# ---------------------------------------------------------------- 6. change link

def change_link(ctx):
    payload = make_payload(5 * MIB, 61)
    good = ctx.source(payload, '"good"')
    app, ui = ctx.launch(env=FAST_PATIENCE)
    old_url = good.url("/gone/expired.bin")
    [job] = add_through_dialog(ui, [old_url], ctx.downloads)
    job_id = job["id"]
    wait_status(ui, job_id, "error", timeout=20)
    open_row_menu(ui, job_id)
    menu_item(ui, "Change link or mirrors")
    ui.wait("document.querySelector('#dlg-link').open", what="the link dialog")
    ctx.check(ui.value("#link-url") == old_url and "expired.bin" in ui.text("#link-lead"), "the dialog shows the old link")
    new_url = good.url("/fresh/expired.bin")
    ui.fill("#link-url", new_url)
    ui.click('#link-form button[type="submit"]')
    ui.wait("!document.querySelector('#dlg-link').open", what="the link dialog to close")
    toast = ui.wait("[...document.querySelectorAll('#toasts .toast')].map((t) => t.innerText).find((t) => t.includes('Sources updated'))",
                    timeout=5, what="the confirmation toast")
    wait_status(ui, job_id, "completed", timeout=30)
    ctx.check(ui.job(job_id)["url"] == new_url, "the job now uses the new link")
    ctx.check(sha256_file(ctx.downloads / "expired.bin") == sha256(payload), "expired.bin is byte-exact")

    total = 8 * MIB
    second = make_payload(total, 62)
    old = ctx.source(second, '"old"', kbps=120)
    new = ctx.source(second, '"new"')
    [job] = add_through_dialog(ui, [old.url("/old/moved.bin")], ctx.downloads)
    job_id = job["id"]
    wait_status(ui, job_id, "downloading", timeout=20)
    wait_parts(ctx, app, job_id, 1 * MIB)
    ctx.stop_source(old)
    wait_status(ui, job_id, "waiting", timeout=30)
    saved = ctx.segment_sizes(app, job_id)
    kept = sum(saved.values())
    open_row_menu(ui, job_id)
    menu_item(ui, "Change link or mirrors")
    ui.wait("document.querySelector('#dlg-link').open", what="the link dialog")
    lead = ui.text("#link-lead")
    ctx.check("already downloaded" in lead, "the dialog promises to keep the data: %r" % lead)
    mark = new.mark()
    ui.fill("#link-url", new.url("/new/moved.bin"))
    ui.click('#link-form button[type="submit"]')
    ui.wait("!document.querySelector('#dlg-link').open", what="the link dialog to close")
    wait_status(ui, job_id, "completed", timeout=60)
    check_continued(ctx, new.since(mark), saved, total, len(saved), "after the link change")
    ctx.check(sha256_file(ctx.downloads / "moved.bin") == sha256(second), "moved.bin is byte-exact")
    ctx.close(app)
    return "404 link replaced in the dialog and completed; a waiting download moved to a new server kept its %d bytes and continued from them, byte-exact" % kept
