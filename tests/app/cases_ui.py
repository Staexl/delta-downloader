"""Interface cases: keyboard, drag and drop, settings, persistence across restarts, window state."""
import time

from cases_http import FAST_PATIENCE, check_continued, percent_matches, percent_value
from cases_torrent import swarm, tree
from context import (choose_files, MIB, CaseFailure, add_through_dialog, make_payload, menu_item, open_add_dialog,
                     open_row_menu, row_button, sha256, sha256_file, wait_parts, wait_status)
from ui import CTRL, SHIFT
import torrent_fixture as fx
import win32

RUNNING = ("queued", "connecting", "downloading", "waiting")


def wait_row_status(ui, job_id, statuses, timeout=10):
    return wait_status(ui, job_id, statuses, timeout=timeout)


# ---------------------------------------------------------------- 8. keyboard

def keyboard(ctx):
    payload = make_payload(4 * MIB, 81)
    source = ctx.source(payload, '"kb"', kbps=40)
    app, ui = ctx.launch()
    links = [source.url("/kb/one.bin"), source.url("/kb/two.bin"), source.url("/kb/three.bin")]

    # Ctrl+N, then the whole Add dialog by keyboard.
    ui.key("n", CTRL)
    ui.wait("document.querySelector('#dlg-add').open", what="Ctrl+N to open the Add dialog")
    ctx.check(ui.active() == "#add-links in #dlg-add", "Ctrl+N opens Add with the focus in the links box")
    ui.type("\n".join(links))
    ui.wait("document.querySelector('#add-summary').innerText === '3 web links'", what="the summary to count 3 links")
    order = []
    for _ in range(5):
        ui.key("Tab")
        order.append(ui.active())
    expected = ['#add-torrent-file in #dlg-add "Open .torrent file"', "#add-dir in #dlg-add", '#add-browse in #dlg-add "Browse"',
                '#add-paused in #dlg-add "Add paused"', '#add-start in #dlg-add "Download now"']
    ctx.check(order == expected, "Tab walks the Add dialog in reading order: %r" % order)
    # Past the last control the focus must never reach the page behind the dialog. With synthetic input it
    # leaves the page for one press ("body": the window has no OS focus to hand it to) and comes back at the
    # dialog's top; real keyboard focus could not be checked without taking the owner's focus.
    close_button = 'button[data-close][type=button] in #dlg-add "Close"'
    outside = []
    for _ in range(3):
        ui.key("Tab")
        where = ui.active()
        if where == close_button:
            break
        outside.append(where)
    ctx.check(where == close_button and all(item == "body" for item in outside),
              "Tab after the last control comes back at the dialog's Close button without touching the page behind (%r)" % (outside + [where]))
    ctx.note("Tab after 'Download now': %s" % ("left the page for %d press(es), then the dialog's Close button" % len(outside) if outside else "wrapped straight to Close"))
    outside = []
    for _ in range(3):
        ui.key("Tab", SHIFT)
        where = ui.active()
        if where == expected[-1]:
            break
        outside.append(where)
    ctx.check(where == expected[-1] and all(item == "body" for item in outside),
              "Shift+Tab from the top comes back at Download now without touching the page behind (%r)" % (outside + [where]))
    back = []
    for _ in range(4):
        ui.key("Tab", SHIFT)
        back.append(ui.active())
    ctx.check(back == list(reversed(expected[:4])), "Shift+Tab walks back: %r" % back)
    ui.key("Tab")
    ctx.check(ui.active() == "#add-dir in #dlg-add", "Tab reaches Save to")
    ui.key("a", CTRL)
    ui.type(str(ctx.downloads))
    ctx.check(ui.value("#add-dir") == str(ctx.downloads), "typing over the selection replaces the folder")
    ui.key("Tab")
    ui.key("Tab")
    ctx.check(ui.active() == '#add-paused in #dlg-add "Add paused"', "two more Tabs reach Add paused")
    ui.key("Enter")
    ui.wait("!document.querySelector('#dlg-add').open", what="Enter on Add paused to add")
    ui.wait("document.querySelectorAll('#rows .row').length === 3", what="three rows")
    rows = ui.rows()
    ctx.check(all(row["status"] == "paused" for row in rows), "Enter on 'Add paused' added three paused downloads")
    ids = [row["id"] for row in rows]
    focus_after_add = ui.active()

    # Put the keyboard focus on the list the way a user does: click its empty part.
    area = ui.js("""(() => { const list = document.querySelector('#rows').getBoundingClientRect();
        const rows = [...document.querySelectorAll('#rows .row')]; const last = rows[rows.length - 1].getBoundingClientRect();
        return { x: list.left + list.width / 2, y: Math.min(list.bottom - 6, last.bottom + 24), bottom: list.bottom, lastBottom: last.bottom }; })()""")
    ctx.check(area["y"] > area["lastBottom"], "the list has empty space below its rows")
    ui.mouse("mouseMoved", area["x"], area["y"])
    ui.mouse("mousePressed", area["x"], area["y"], buttons=1)
    ui.mouse("mouseReleased", area["x"], area["y"])
    ctx.check(ui.is_focused("#rows") and not any(row["selected"] for row in ui.rows()), "clicking the empty list focuses it and clears the selection")

    def selected():
        return [row["id"] for row in ui.rows() if row["selected"]]

    def cursor():
        return next((row["id"] for row in ui.rows() if row["cursor"]), None)

    ui.key("ArrowDown")
    ui.wait("Boolean(document.querySelector('#rows .row[data-cursor]'))", what="a cursor row")
    ctx.check(selected() == [ids[0]] and cursor() == ids[0], "ArrowDown selects the first row")
    ui.key("ArrowDown")
    ctx.check(selected() == [ids[1]] and cursor() == ids[1], "ArrowDown moves to the second row")
    ui.key("ArrowDown", SHIFT)
    ctx.check(selected() == ids[1:3] and cursor() == ids[2], "Shift+ArrowDown extends the selection")
    ui.key("ArrowUp")
    ctx.check(selected() == [ids[1]], "ArrowUp moves back up with a single selection")
    ui.key("a", CTRL)
    ctx.check(selected() == ids, "Ctrl+A selects every row")
    ui.key("Escape")
    ctx.check(selected() == [] and cursor() is None, "Escape clears the selection")
    ui.key("ArrowDown")
    first = ids[0]
    ui.key(" ")
    wait_row_status(ui, first, RUNNING)
    ui.key(" ")
    wait_row_status(ui, first, "paused")
    ctx.note("Space resumed and paused the selected download")
    ui.key("Enter")
    wait_row_status(ui, first, RUNNING)
    ui.key("Enter")
    wait_row_status(ui, first, "paused")
    ctx.note("Enter resumed and paused the selected download")

    # Delete asks first; the safe button has the focus.
    ui.key("Delete")
    ui.wait("document.querySelector('#dlg-confirm').open", what="the confirmation")
    ctx.check(ui.active() == 'button[data-close][type=button] in #dlg-confirm "Cancel"', "the confirmation opens with the focus on Cancel (%s)" % ui.active())
    ui.key("Escape")
    ui.wait("!document.querySelector('#dlg-confirm').open", what="Escape to close the confirmation")
    ctx.check(ui.row(first) is not None and ui.is_focused("#rows"), "Escape keeps the download and returns the focus to the list (%s)" % ui.active())
    ui.key("Delete")
    ui.wait("document.querySelector('#dlg-confirm').open", what="the confirmation")
    ui.key("Enter")
    ui.wait("!document.querySelector('#dlg-confirm').open", what="Enter on Cancel to close")
    ctx.check(ui.row(first) is not None, "Enter on Cancel keeps the download")
    ui.key("Delete")
    ui.wait("document.querySelector('#dlg-confirm').open", what="the confirmation")
    ui.key("Tab")
    ctx.check(ui.active() == '#confirm-ok in #dlg-confirm "Remove"', "Tab moves to Remove")
    ui.key("Enter")
    ui.wait("!document.querySelector('#rows .row[data-id=\"%d\"]')" % first, what="the row to go")
    end = time.monotonic() + 10
    while ctx.parts(app, first) and time.monotonic() < end:
        time.sleep(0.1)
    ctx.check(not ctx.parts(app, first) and ui.is_focused("#rows"), "Delete, Tab, Enter removed it (no partial files left) and the focus is back on the list")

    # Search.
    ui.key("f", CTRL)
    ctx.check(ui.is_focused("#search"), "Ctrl+F focuses the search box")
    ui.type("two")
    ui.wait("document.querySelectorAll('#rows .row').length === 1", what="the search to filter")
    ctx.check([row["name"] for row in ui.rows()] == ["two.bin"], "typing filters the list to two.bin")
    ui.key("Escape")
    ui.wait("document.querySelectorAll('#rows .row').length === 2", what="Escape to clear the search")
    ctx.check(ui.value("#search") == "", "Escape clears the search")

    # Settings shortcut and dialogs opened with the mouse.
    ui.key(",", CTRL)
    ui.wait("document.querySelector('#dlg-settings').open", what="Ctrl+, to open Settings")
    ui.key("Escape")
    ui.wait("!document.querySelector('#dlg-settings').open", what="Escape to close Settings")
    ctx.check(ui.is_focused("#search"), "closing Settings returns the focus to where it was (%s)" % ui.active())
    for button, dialog in (("#btn-add", "#dlg-add"), ("#btn-settings", "#dlg-settings")):
        ui.click(button)
        ui.wait("document.querySelector('%s').open" % dialog, what=dialog)
        ui.key("Escape")
        ui.wait("!document.querySelector('%s').open" % dialog, what="Escape to close " + dialog)
        ctx.check(ui.is_focused(button), "Escape closes %s and the focus returns to %s (%s)" % (dialog, button, ui.active()))

    # The row menu.
    target = ids[1]
    ui.click(row_button(target, "more"))
    ui.wait("!document.querySelector('#menu').hidden", what="the row menu")
    ctx.check(ui.js("document.activeElement.closest('#menu') !== null"), "the menu opens with the focus on its first entry (%s)" % ui.active())
    ui.key("Escape")
    ui.wait("document.querySelector('#menu').hidden", what="Escape to close the menu")
    ctx.check(ui.is_focused(row_button(target, "more")), "Escape closes the menu and the focus returns to its button (%s)" % ui.active())

    # Ctrl+Enter in the links box adds and starts.
    ui.key("n", CTRL)
    ui.wait("document.querySelector('#dlg-add').open", what="the Add dialog")
    ui.type(source.url("/kb/four.bin"))
    # Tab to the folder box. Since 2.1 a single web link also shows the "This link is" choice on the way, so
    # count the steps instead of assuming two.
    tabs = 0
    while ui.active() != "#add-dir in #dlg-add" and tabs < 6:
        ui.key("Tab")
        tabs += 1
    ctx.check(ui.active() == "#add-dir in #dlg-add", "Tab reaches the folder box in %d steps (past the link-kind choice)" % tabs)
    ui.key("a", CTRL)
    ui.type(str(ctx.downloads))
    for _ in range(tabs):
        ui.key("Tab", SHIFT)
    ctx.check(ui.active() == "#add-links in #dlg-add", "Shift+Tab returns to the links box")
    source.kbps = 0
    ui.key("Enter", CTRL)
    ui.wait("!document.querySelector('#dlg-add').open", what="Ctrl+Enter to add")
    added = next(job for job in ui.jobs() if job["name"] == "four.bin")
    wait_status(ui, added["id"], "completed", timeout=30)
    ctx.check(sha256_file(ctx.downloads / "four.bin") == sha256(payload), "Ctrl+Enter started four.bin, which completed byte-exact")
    ctx.close(app)
    return ("Add dialog fully by keyboard (Tab order %s); arrows, Shift+arrows, Ctrl+A, Escape, Space, Enter, Delete (focus on Cancel), "
            "Ctrl+F, Ctrl+, and Ctrl+Enter work; focus returns to the opener after every dialog and the menu" % " → ".join(
                item.split(" in ")[0] for item in expected))


# ---------------------------------------------------------------- 9. drag and drop

def drag_and_drop(ctx):
    payload = make_payload(2 * MIB + 5, 91)
    source = ctx.source(payload, '"dd"')
    files = [(["a.bin"], fx.make_data(MIB + 3, 92)), (["b.bin"], fx.make_data(200 * 1024 + 7, 93))]
    torrent, tracker, seeder = swarm(ctx, files, "Dropped Magnet")
    app, ui = ctx.launch()
    box = ui.point_of("#rows")
    x, y = box["x"], box["y"]
    link = source.url("/drag/web-link.bin")
    items = [{"mimeType": "text/uri-list", "data": link}, {"mimeType": "text/plain", "data": link}]
    for kind in ("dragEnter", "dragOver"):
        app.page.send("Input.dispatchDragEvent", {"type": kind, "x": x, "y": y, "data": {"items": items, "dragOperationsMask": 1}})
    ui.wait("!document.querySelector('#drop').hidden", timeout=3, what="the drop overlay")
    ctx.check("Drop to add" in ui.text("#drop") and ui.open_dialog() is None, "dragging a link over the window shows 'Drop to add' and adds nothing yet")
    # A drag that leaves the window is not tested: DevTools' dragCancel delivers no dragleave to the page.
    app.page.send("Input.dispatchDragEvent", {"type": "drop", "x": x, "y": y, "data": {"items": items, "dragOperationsMask": 1}})
    ui.wait("document.querySelector('#dlg-add').open", timeout=5, what="the Add dialog after the drop")
    ctx.check(ui.value("#add-links") == link and ui.js("document.querySelector('#drop').hidden"), "dropping a web link opens Add with the link filled in")
    ui.fill("#add-dir", str(ctx.downloads))
    ui.click("#add-start")
    ui.wait("!document.querySelector('#dlg-add').open", what="the dialog to close")
    job = next(job for job in ui.jobs() if job["url"] == link)
    wait_status(ui, job["id"], "completed", timeout=30)
    ctx.check(sha256_file(ctx.downloads / "web-link.bin") == sha256(payload), "the dropped link downloaded byte-exact")

    magnet = fx.magnet_for(torrent, [tracker.url], "Dropped Magnet")
    ui.drop(x, y, items=[{"mimeType": "text/plain", "data": magnet}])
    ui.wait("document.querySelector('#dlg-add').open", timeout=5, what="the Add dialog after dropping a magnet")
    ctx.check(ui.value("#add-links") == magnet and ui.text("#add-summary") == "1 magnet link", "dropping magnet text opens Add with the magnet")
    ui.fill("#add-dir", str(ctx.downloads))
    ui.click("#add-start")
    ui.wait("!document.querySelector('#dlg-add').open", what="the dialog to close")
    job = next(job for job in ui.jobs() if job["kind"] == "torrent")
    choose_files(ui, len(files))
    wait_status(ui, job["id"], "completed", timeout=60)
    for parts, data in files:
        path = ctx.downloads.joinpath("Dropped Magnet", *parts)
        ctx.check(path.exists() and sha256_file(path) == sha256(data), "%s from the dropped magnet is byte-exact" % parts[-1])

    note = ctx.folder / "notes.txt"
    note.write_text("not a torrent", encoding="utf-8")
    ui.drop(x, y, files=[str(note)])
    toast = ui.wait("[...document.querySelectorAll('#toasts .toast')].map((t) => t.innerText).find((t) => t.includes('Only .torrent files'))",
                    timeout=5, what="the refusal toast")
    ctx.check(ui.open_dialog() is None, "dropping a .txt file is refused with a toast: %r" % toast)
    ctx.close(app)
    return ("drag events reach the page (Input.dispatchDragEvent): 'Drop to add' overlay while dragging; a dropped web link and a dropped magnet "
            "open Add pre-filled and complete byte-exact; a dropped .txt file is refused (a dropped .torrent file is covered by the torrents case). "
            "Not covered: a drag leaving the window (DevTools cannot send it) and the Windows OLE layer from Explorer or a browser, "
            "which synthetic DevTools events bypass")


# ---------------------------------------------------------------- 10. settings

def canvas(ui):
    return ui.js("getComputedStyle(document.documentElement).getPropertyValue('--canvas').trim().toLowerCase()")


def body_colour(ui):
    return ui.js("getComputedStyle(document.body).backgroundColor")


def open_settings(ui, pane="General"):
    ui.click("#btn-settings")
    ui.wait("document.querySelector('#dlg-settings').open", what="Settings")
    if pane != "General":
        ui.click('#settings-nav [data-pane="%s"]' % pane)
    ui.wait("document.querySelector('#settings-panes [data-pane=\"%s\"]').classList.contains('on')" % pane, what="the %s pane" % pane)


def settings_shown(ui):
    return ui.js("""(() => { const v = (s) => document.querySelector(s).value; const c = (s) => document.querySelector(s).checked;
        return { dir: v('#set-dir'), theme: (document.querySelector('[name="set-theme"]:checked') || {}).value,
                 motion: (document.querySelector('[name="set-motion"]:checked') || {}).value, parallel: v('#set-parallel'),
                 connections: v('#set-connections'), limit: v('#set-limit'), uplimit: v('#set-uplimit'), resume: c('#set-resume'),
                 retry: c('#set-retry'), retryLimit: v('#set-retry-limit'), seed: v('#set-seed'), peers: v('#set-peers'),
                 port: v('#set-port'), incoming: c('#set-incoming'), proxy: v('#set-proxy') }; })()""")


def settings(ctx):
    payload = make_payload(256 * 1024 + 9, 101)
    source = ctx.source(payload, '"set"')
    custom = ctx.folder / "custom-downloads"
    port = 40000 + int(time.time()) % 9000
    # A real first run (no setup): this case changes the download folder through Settings before adding anything.
    app, ui = ctx.launch(prepare=False)
    defaults = settings_shown_after_open(ui)
    ctx.check(defaults["theme"] == "midnight" and defaults["parallel"] == "3" and defaults["connections"] == "4" and defaults["seed"] == "0"
              and defaults["incoming"] and defaults["retry"] and not defaults["resume"], "Settings opens with the defaults: %r" % defaults)
    ui.fill("#set-dir", str(custom))
    ui.click('[name="set-theme"][value="caramella"] + span')
    ui.click('[name="set-motion"][value="reduced"] + span')
    ui.click('#settings-nav [data-pane="Transfers"]')
    ui.fill("#set-parallel", "2")
    ui.fill("#set-connections", "3")
    ui.fill("#set-limit", "512")
    ui.fill("#set-uplimit", "64")
    ui.click("#set-resume + .track")
    ui.click('#settings-nav [data-pane="Recovery"]')
    ui.fill("#set-retry-limit", "30")
    ui.click('#settings-nav [data-pane="Torrents"]')
    ui.click("#set-seed")
    ui.key("ArrowDown")
    ui.key("ArrowDown")
    ui.key("Enter")
    ui.fill("#set-peers", "80")
    ui.fill("#set-port", str(port))
    ui.click("#set-incoming + .track")
    ui.click('#settings-nav [data-pane="Network"]')
    ui.fill("#set-proxy", "not a proxy")
    ui.click('#settings-form button[type="submit"]')
    message = ui.wait("!document.querySelector('#settings-error').hidden && document.querySelector('#settings-error').innerText", what="the proxy error")
    ctx.check(ui.open_dialog() == "dlg-settings" and "host:port" in message, "a bad proxy is refused and Settings stays open: %r" % message)
    ctx.check(canvas(ui) == "#071426", "nothing changed yet (still Midnight)")
    ui.fill("#set-proxy", "127.0.0.1:8080")
    ui.click('#settings-form button[type="submit"]')
    ui.wait("!document.querySelector('#dlg-settings').open", what="Settings to close")
    ui.wait("[...document.querySelectorAll('#toasts .toast')].some((t) => t.innerText.includes('Settings saved'))", timeout=4, what="the saved toast")
    ctx.check(ui.js("document.documentElement.dataset.theme") == "caramella" and canvas(ui) == "#ffe2f7" and body_colour(ui) == "rgb(255, 226, 247)",
              "Caramella applies at once (canvas %s, body %s)" % (canvas(ui), body_colour(ui)))
    ctx.check(ui.js("document.documentElement.dataset.motion") == "reduced", "reduced motion applies at once")
    ui.wait("document.querySelector('#status-folder').innerText.endsWith(%r)" % ("custom-downloads"), timeout=4, what="the status bar folder")
    ctx.check("Limit 512 KiB/s" in ui.text("#status-note"), "the status bar shows the speed limit (%r)" % ui.text("#status-note"))
    engine = ui.bridge("getSettings")["settings"]
    wanted = {"downloadDir": str(custom), "theme": "caramella", "maxParallel": 2, "connections": 3, "speedLimit": 512, "uploadLimit": 64,
              "resumeOnStart": True, "autoRetry": True, "retryLimitMinutes": 30, "seedRatio": 200, "torrentMaxPeers": 80,
              "torrentPort": port, "torrentIncoming": False, "proxy": "127.0.0.1:8080"}
    differences = {key: (engine.get(key), value) for key, value in wanted.items() if engine.get(key) != value}
    ctx.check(not differences, "the engine took every value (differences: %r)" % differences)

    app, ui = ctx.relaunch(app)
    ctx.check(ui.js("document.documentElement.dataset.theme") == "caramella" and canvas(ui) == "#ffe2f7", "Caramella is back after the restart")
    shown = settings_shown_after_open(ui)
    expected = {"dir": str(custom), "theme": "caramella", "motion": "reduced", "parallel": "2", "connections": "3", "limit": "512",
                "uplimit": "64", "resume": True, "retry": True, "retryLimit": "30", "seed": "200", "peers": "80", "port": str(port),
                "incoming": False, "proxy": "127.0.0.1:8080"}
    differences = {key: (shown.get(key), value) for key, value in expected.items() if shown.get(key) != value}
    ctx.check(not differences, "Settings shows every saved value after the restart (differences: %r)" % differences)
    ui.click("#dlg-settings .sheet-foot [data-close]")
    ui.wait("!document.querySelector('#dlg-settings').open", what="Settings to close")

    # The new default folder is used by the Add dialog.
    open_add_dialog(ui)
    ctx.check(ui.value("#add-dir") == str(custom), "the Add dialog offers the new download folder")
    ui.fill("#add-links", source.url("/settings/default-folder.bin"))
    ui.click("#add-start")
    ui.wait("!document.querySelector('#dlg-add').open", what="the dialog to close")
    job = ui.jobs()[0]
    wait_status(ui, job["id"], "completed", timeout=30)
    ctx.check(sha256_file(custom / "default-folder.bin") == sha256(payload), "the download landed in the new folder, byte-exact")

    # The theme button switches at once and the choice survives a restart.
    ui.click("#btn-theme")
    ctx.check(ui.js("document.documentElement.dataset.theme") == "grid" and canvas(ui) == "#ffffff",
              "the theme button moves on to the next theme (Grid) at once")
    app, ui = ctx.relaunch(app)
    ctx.check(ui.js("document.documentElement.dataset.theme") == "grid" and ui.bridge("getSettings")["settings"]["theme"] == "grid",
              "Grid is back after the next restart")
    ctx.close(app)
    return ("14 settings changed through the interface (folder, theme, motion, parallel, connections, limits, resume, retry limit, seeding, "
            "peers, port, incoming, proxy) persisted across a restart; Caramella and the theme button apply at once; bad proxy refused; "
            "new folder used for downloads")


def settings_shown_after_open(ui):
    open_settings(ui)
    return settings_shown(ui)


# ---------------------------------------------------------------- 11. persistence

def persistence(ctx):
    finished = make_payload(4 * MIB, 111)
    partial = make_payload(8 * MIB, 112)
    outage = make_payload(8 * MIB, 113)
    fast = ctx.source(finished, '"done"')
    slow = ctx.source(partial, '"paused"', kbps=120)
    flaky = ctx.source(outage, '"waiting"', kbps=120)
    app, ui = ctx.launch(env=FAST_PATIENCE)
    [done_job] = add_through_dialog(ui, [fast.url("/p/finished.bin")], ctx.downloads)
    wait_status(ui, done_job["id"], "completed", timeout=30)
    [paused_job] = add_through_dialog(ui, [slow.url("/p/paused.bin")], ctx.downloads)
    wait_parts(ctx, app, paused_job["id"], MIB)
    ui.click(row_button(paused_job["id"], "toggle"))
    wait_status(ui, paused_job["id"], "paused", timeout=10)
    [waiting_job] = add_through_dialog(ui, [flaky.url("/p/waiting.bin")], ctx.downloads)
    wait_parts(ctx, app, waiting_job["id"], MIB)
    ctx.stop_source(flaky)
    wait_status(ui, waiting_job["id"], "waiting", timeout=30)
    time.sleep(0.5)
    before = {job["id"]: job for job in ui.jobs()}
    rows_before = {row["id"]: row for row in ui.rows()}
    saved = {job_id: ctx.segment_sizes(app, job_id) for job_id in (paused_job["id"], waiting_job["id"])}
    for job_id in saved:
        ctx.check(sum(saved[job_id].values()) == before[job_id]["done"], "job %d: %d bytes on disk before closing" % (job_id, before[job_id]["done"]))

    app, ui = ctx.relaunch(app, env=FAST_PATIENCE)
    after = {job["id"]: job for job in ui.jobs()}
    rows = {row["id"]: row for row in ui.rows()}
    ctx.check(set(after) == set(before), "all three downloads are listed after the restart")
    row = rows[done_job["id"]]
    ctx.check(row["status"] == "completed" and row["state"] == "Completed" and row["percent"] == "100%" and row["size"] == "4.00 MiB",
              "the finished download is still Completed, 4.00 MiB, 100%")
    for job_id, label in ((paused_job["id"], "paused"), (waiting_job["id"], "waiting")):
        row, job = rows[job_id], after[job_id]
        # Running and waiting transfers come back paused unless "Continue unfinished downloads" is on.
        ctx.check(row["status"] == "paused" and row["state"] == "Paused" and row["toggle"] == "Resume",
                  "the %s download comes back Paused with a Resume button (%s)" % (label, row["state"]))
        ctx.check(job["done"] == before[job_id]["done"] == sum(ctx.segment_sizes(app, job_id).values()),
                  "the %s download kept exactly its %d bytes" % (label, job["done"]))
        ctx.check(row["percent"] == rows_before[job_id]["percent"] and percent_matches(row["percent"], job["done"], job["total"]),
                  "the %s download shows the same %s as before the restart" % (label, row["percent"]))
    ctx.check(ctx.downloads.joinpath("finished.bin").exists() and sha256_file(ctx.downloads / "finished.bin") == sha256(finished),
              "finished.bin is still there, byte-exact")

    slow.kbps = 0
    flaky.kbps = 0
    flaky.start()
    marks = {paused_job["id"]: (slow, slow.mark()), waiting_job["id"]: (flaky, flaky.mark())}
    for job_id in marks:
        ui.click(row_button(job_id, "toggle"))
    for job_id, (server, mark) in marks.items():
        wait_status(ui, job_id, "completed", timeout=60)
        check_continued(ctx, server.since(mark), saved[job_id], 8 * MIB, len(saved[job_id]), "job %d after the restart" % job_id)
    ctx.check(sha256_file(ctx.downloads / "paused.bin") == sha256(partial) and sha256_file(ctx.downloads / "waiting.bin") == sha256(outage),
              "both resumed downloads are byte-exact")
    ctx.close(app)
    return ("after a restart: Completed stays Completed; the paused download (%d bytes) and the waiting one (%d bytes) come back Paused with "
            "the same progress and bytes, resume from exactly those bytes and finish byte-exact" % (before[paused_job["id"]]["done"], before[waiting_job["id"]]["done"]))


# ---------------------------------------------------------------- 12. window state

def window_state(ctx):
    app, ui = ctx.launch()
    hwnd = app.hwnd
    scale = win32.dpi(hwnd) / 96.0
    left, top, width, height = win32.work_area(hwnd)
    wanted = (left + 40, top + 30, min(int(1100 * scale), width - 80), min(int(720 * scale), height - 60))
    win32.move(hwnd, *wanted)
    time.sleep(0.4)
    first = win32.rect(hwnd)
    ctx.check(first == wanted, "the window moved and resized to %r (now %r)" % (wanted, first))
    inner = ui.wait("window.innerWidth > 0 && [window.innerWidth, window.innerHeight]", what="the page size")
    ctx.check(abs(inner[0] * scale - first[2]) < 40 * scale, "the page follows the new width (%d css px)" % inner[0])
    app, ui = ctx.relaunch(app)
    hwnd = app.hwnd
    second = win32.rect(hwnd)
    ctx.check(second == first, "size and position are restored after a restart (%r)" % (second,))
    win32.syscommand(hwnd, win32.SC_MAXIMIZE)
    end = time.monotonic() + 5
    while not win32.is_maximized(hwnd) and time.monotonic() < end:
        time.sleep(0.1)
    ctx.check(win32.is_maximized(hwnd), "the window maximised")
    app, ui = ctx.relaunch(app)
    hwnd = app.hwnd
    ctx.check(win32.is_maximized(hwnd), "it comes back maximised")
    ctx.check(win32.placement(hwnd)["normal"] == first, "and remembers its normal size and position (%r)" % (win32.placement(hwnd)["normal"],))
    win32.syscommand(hwnd, win32.SC_RESTORE)
    end = time.monotonic() + 5
    while win32.is_maximized(hwnd) and time.monotonic() < end:
        time.sleep(0.1)
    time.sleep(0.3)
    ctx.check(win32.rect(hwnd) == first, "restoring returns to the remembered rectangle")

    # Minimised during a download: the list must be current right after the window comes back.
    total = 4 * MIB
    payload = make_payload(total, 121)
    source = ctx.source(payload, '"min"', kbps=40)
    app.page.send("Emulation.setFocusEmulationEnabled", {"enabled": False})   # let the page see that it is hidden
    if ui.js("document.visibilityState") != "visible":
        win32.raise_window(hwnd)
        ui.wait("document.visibilityState === 'visible'", timeout=3, what="the page to be visible")
    [job] = add_through_dialog(ui, [source.url("/min/background.bin")], ctx.downloads)
    job_id = job["id"]
    wait_status(ui, job_id, "downloading", timeout=20)
    wait_parts(ctx, app, job_id, total // 20)
    before = percent_value(ui.row(job_id)["percent"])
    win32.syscommand(hwnd, win32.SC_MINIMIZE)
    ui.wait("document.visibilityState === 'hidden'", timeout=5, what="the page to notice it is minimised")
    ctx.check(win32.is_minimized(hwnd), "the window is minimised and the page hidden")
    time.sleep(5)
    hidden_shown = percent_value(ui.row(job_id)["percent"])
    win32.syscommand(hwnd, win32.SC_RESTORE)
    restored = time.monotonic()
    ui.wait("document.visibilityState === 'visible'", timeout=5, what="the page to be visible again")
    lag, current = None, None
    while time.monotonic() - restored < 3:
        shown = ui.row(job_id)
        engine = ui.job(job_id)
        current = (shown["percent"], engine["done"], engine["total"])
        if percent_matches(shown["percent"], engine["done"], engine["total"]) or abs(percent_value(shown["percent"]) - engine["done"] * 100.0 / engine["total"]) <= 1.0:
            lag = time.monotonic() - restored
            break
        time.sleep(0.05)
    ctx.check(lag is not None and lag <= 1.0, "the row is current %.2f s after the restore (%r)" % (lag if lag is not None else -1, current))
    after = percent_value(ui.row(job_id)["percent"])
    ctx.check(after >= before + 5, "it shows the progress made while minimised (%.0f%% before, %.0f%% after)" % (before, after))
    shot = ctx.screenshot(ui, "after-restore")
    ctx.check(bool(shot), "the restored window paints again")
    # Pause and resume so the rest arrives over new, unthrottled connections.
    source.kbps = 0
    ui.click(row_button(job_id, "toggle"))
    wait_status(ui, job_id, "paused", timeout=10)
    ui.click(row_button(job_id, "toggle"))
    wait_status(ui, job_id, "completed", timeout=60)
    ctx.check(sha256_file(ctx.downloads / "background.bin") == sha256(payload), "background.bin is byte-exact")
    ctx.close(app)
    return ("window %dx%d at (%d,%d) and the maximised state persist across restarts; minimised 5 s during a download (%.0f%% → %.0f%%, the hidden "
            "page showed %.0f%%), the row was current %.2f s after the restore" % (first[2], first[3], first[0], first[1], before, after, hidden_shown, lag))
