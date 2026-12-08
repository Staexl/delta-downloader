"""Torrent cases: a .torrent file with file selection, a magnet link through a tracker, the seeding
limit (all on loopback), and the opt-in public Debian torrent."""
import os
import time
import urllib.request
from pathlib import Path

from context import (choose_files, MIB, CaseFailure, add_through_dialog, free_port, open_add_dialog, sha256, sha256_file,
                     wait_status)
from leecher import leech
from ui import CTRL
import torrent_fixture as fx
import win32

USE_NATIVE_PICKER = os.environ.get("DELTA_APPTEST_NATIVE_PICKER") == "1"


def tree(folder):
    return sorted(str(path.relative_to(folder)) for path in Path(folder).rglob("*") if path.is_file())


def swarm(ctx, files, name, slow_ms=3):
    tracker = fx.HttpTracker()
    tracker.start()
    ctx.on_cleanup(tracker.stop)
    torrent = fx.build_torrent(files, name, 64 * 1024, announce=tracker.url)
    seeder = fx.Seeder(torrent, slow_ms=slow_ms)
    seeder.start()
    ctx.on_cleanup(seeder.stop)
    tracker.peers = [("127.0.0.1", seeder.port)]
    return torrent, tracker, seeder


def open_torrent_file(ctx, ui, app, path):
    """Brings a .torrent file into the Add dialog the way a user does: dropped on the window (default) or,
    with DELTA_APPTEST_NATIVE_PICKER=1, through 'Open .torrent file' and the native Open dialog
    (which makes Windows remember the folder for DeltaDownloader.exe, so it is off by default)."""
    if USE_NATIVE_PICKER:
        open_add_dialog(ui)
        ui.click("#add-torrent-file")
        dialog = win32.owned_dialog(app.hwnd, timeout=10)
        ctx.check(bool(dialog), "the native Open dialog appeared")
        ctx.check(win32.fill_file_dialog(dialog, str(path)), "the file name was typed into the Open dialog")
        return "native Open dialog"
    box = ui.point_of("#rows")
    ui.drop(box["x"], box["y"], files=[str(path)])
    ui.wait("document.querySelector('#dlg-add').open", what="the Add dialog after the drop")
    return "dropped on the window"


def torrents(ctx):
    # ---- torrent A: four files, one of them deselected; seeding off (the default ratio 0)
    files_a = [(["Disc 1", "track-01.flac"], fx.make_data(2 * MIB + 12345, 11)),
               (["Disc 1", "track-02.flac"], fx.make_data(MIB + 777, 12)),
               (["cover Δ.png"], fx.make_data(300 * 1024 + 5, 13)),
               (["notes", "readme.txt"], fx.make_data(40 * 1024 + 3, 14))]
    torrent_a, tracker_a, seeder_a = swarm(ctx, files_a, "Delta Test Album")
    files_b = [(["clip.mkv"], fx.make_data(3 * MIB + 99, 21)), (["subs", "clip.en.srt"], fx.make_data(20 * 1024 + 1, 22))]
    torrent_b, tracker_b, seeder_b = swarm(ctx, files_b, "Delta Test Clip")
    torrent_path = ctx.folder / "album.torrent"
    torrent_path.write_bytes(torrent_a.raw)
    port = free_port()
    app, ui = ctx.launch()
    ctx.setup_settings(app, ui, {"torrentIncoming": True, "torrentPort": port, "seedRatio": 0})

    how = open_torrent_file(ctx, ui, app, torrent_path)
    ui.wait("!document.querySelector('#add-torrent').hidden", timeout=10, what="the torrent card")
    # The files are a folder tree: each box's title keeps the whole path.
    names = ui.js("[...document.querySelectorAll('#add-torrent [data-pick]')].map((b) => b.nextElementSibling.title)")
    picks = ui.js("[...document.querySelectorAll('#add-torrent [data-pick]')].map((b) => Number(b.dataset.pick))")
    ctx.check(ui.text("#add-torrent .torrent-head b") == "Delta Test Album" and len(names) == 4,
              "the card shows the torrent and its 4 files (%s): %r" % (how, names))
    summary_all = ui.text("#add-torrent-summary")
    skip = picks[names.index("notes\\readme.txt")]
    ui.click('#add-torrent [data-pick="%d"]' % skip)
    summary = ui.wait("document.querySelector('#add-torrent-summary').innerText.startsWith('3 files') && document.querySelector('#add-torrent-summary').innerText",
                      what="the summary to count 3 files")
    ctx.check(summary != summary_all, "deselecting readme.txt updates the summary (%s -> %s)" % (summary_all, summary))
    ui.fill("#add-dir", str(ctx.downloads))
    ui.click("#add-start")
    ui.wait("!document.querySelector('#dlg-add').open", what="the dialog to close")
    job_a = next(job for job in ui.jobs() if job["kind"] == "torrent")
    seen = []
    row = wait_status(ui, job_a["id"], "completed", timeout=60, seen=seen)
    statuses = [status for status, _ in seen]
    ctx.check("seeding" not in statuses, "with 'Stop uploading' the torrent never showed Seeding (%s)" % sorted(set(statuses)))
    root = ctx.downloads / "Delta Test Album"
    wanted = files_a[:3]
    for parts, data in wanted:
        path = root.joinpath(*parts)
        ctx.check(path.exists() and sha256_file(path) == sha256(data), "%s is byte-exact" % "\\".join(parts))
    expected_tree = sorted("Delta Test Album\\" + "\\".join(parts) for parts, _ in wanted)
    ctx.check(tree(ctx.downloads) == expected_tree, "only the selected files were written: %r" % tree(ctx.downloads))
    engine = ui.job(job_a["id"])
    wanted_bytes = sum(len(data) for _, data in wanted)
    ctx.check(engine["total"] == wanted_bytes and engine["done"] == wanted_bytes, "the job counts only the selected bytes (%d)" % engine["total"])
    ctx.check(row["state"] == "Completed" and row["sub"] == "Torrent · 4 files", "the row shows Completed and 'Torrent · 4 files'")
    # The details panel lists the skipped file.
    ui.click('#stage-card [data-stage="details"]')
    ui.wait("!document.querySelector('#inspector').hidden", what="the details panel")
    ui.click('#inspector-tabs [data-itab="files"]')
    files_view = ui.wait("""(() => { const rows = [...document.querySelectorAll('#inspector-body tbody tr')];
        return rows.length === 4 && rows.map((r) => [r.querySelector('span').textContent, r.querySelector('output').textContent, r.querySelector('input').checked]); })()""",
                         what="the Files tab")
    skipped = [entry for entry in files_view if entry[0] == "notes\\readme.txt"][0]
    ctx.check(skipped[1] == "Skipped" and not skipped[2] and all(entry[1] == "100%" for entry in files_view if entry is not skipped),
              "the Files tab shows readme.txt as skipped and the rest at 100%%: %r" % files_view)
    ui.click("#btn-inspector-close")

    # ---- torrent B: magnet link, then seed until the leecher took as much as Delta downloaded
    ui.click("#btn-settings")
    ui.wait("document.querySelector('#dlg-settings').open", what="Settings")
    ui.click('#settings-nav [data-pane="Torrents"]')
    ui.click("#set-seed")
    ui.key("ArrowDown")
    ui.key("Enter")
    ui.wait("document.querySelector('#set-seed').value === '100'", what="the seeding choice to change")
    ui.click('#settings-form button[type="submit"]')
    ui.wait("!document.querySelector('#dlg-settings').open", what="Settings to close")
    saved = ui.bridge("getSettings")["settings"]
    ctx.check(saved["seedRatio"] == 100 and saved["torrentPort"] == port and saved["torrentIncoming"],
              "'Share until I gave back as much as I got' is saved (ratio %d) and the test port %d stays (%d, incoming %s)"
              % (saved["seedRatio"], port, saved["torrentPort"], saved["torrentIncoming"]))
    magnet = fx.magnet_for(torrent_b, [tracker_b.url], "Delta Test Clip")
    [job_b] = add_through_dialog(ui, [magnet], ctx.downloads)
    choose_files(ui, len(files_b))
    seen = []
    row = wait_status(ui, job_b["id"], "seeding", timeout=60, seen=seen)
    phases = [state for status, state in seen if status == "connecting"]
    ctx.check(seeder_b.metadata_pieces_served >= 1, "the torrent details came from the peer (metadata pieces served: %d)" % seeder_b.metadata_pieces_served)
    ctx.check(row["state"] == "Seeding" and row["toggle"] == "Stop seeding", "the finished magnet download shows Seeding with 'Stop seeding'")
    root_b = ctx.downloads / "Delta Test Clip"
    for parts, data in files_b:
        path = root_b.joinpath(*parts)
        ctx.check(path.exists() and sha256_file(path) == sha256(data), "%s is byte-exact" % "\\".join(parts))
    total_b = len(torrent_b.data)
    result = leech("127.0.0.1", port, torrent_b, timeout=60)
    ctx.check(result.complete, "a leecher downloaded every piece from Delta and each one verified (%r)" % result)
    row = wait_status(ui, job_b["id"], "completed", timeout=30)
    engine = ui.job(job_b["id"])
    ctx.check(total_b <= engine["uploaded"] <= total_b + 16 * 16384,
              "seeding stopped once Delta had uploaded as much as it downloaded (uploaded %d of %d)" % (engine["uploaded"], total_b))
    again = leech("127.0.0.1", port, torrent_b, timeout=8)
    ctx.check(again.bytes == 0, "after the goal Delta uploads nothing more (%r)" % again)
    ctx.check(row["state"] == "Completed" and row["toggle"] == "Show in folder", "the row shows Completed after seeding")
    ctx.close(app)
    return ("%s with readme.txt deselected: 3 files byte-exact, the skipped one never written, never Seeding at ratio 0; magnet: metadata from the peer, "
            "both files byte-exact, Seeding until a leecher took %d bytes, then Completed and no further uploads" % (how, result.bytes))


# ---------------------------------------------------------------- 13. public Debian torrent (opt-in)

DEBIAN_INDEX = "https://cdimage.debian.org/debian-cd/current/amd64/bt-cd/"


def debian_torrent(ctx):
    local = sorted((Path(__file__).resolve().parents[1] / "runs" / "torrent-smoke").glob("debian-*-amd64-netinst.iso.torrent"))
    if local:
        return local[-1]
    page = urllib.request.urlopen(DEBIAN_INDEX, timeout=30).read().decode("utf-8", "replace")
    import re
    names = sorted(set(re.findall(r'href="(debian-[0-9.]+-amd64-netinst\.iso\.torrent)"', page)))
    if not names:
        raise CaseFailure("no netinst torrent listed at %s" % DEBIAN_INDEX)
    target = ctx.folder / names[-1]
    target.write_bytes(urllib.request.urlopen(DEBIAN_INDEX + names[-1], timeout=30).read())
    return target


def network_debian(ctx):
    """Public swarm: downloads 12 MiB of the Debian netinst ISO, then removes the job and its data.
    Needs the internet, real (non-loopback) torrent sockets and no incoming connections; the DHT socket
    may make Windows Firewall ask once. Run only with --network, with the owner present."""
    torrent = debian_torrent(ctx)
    app, ui = ctx.launch(env={"DELTA_TOR_LOOPBACK": "0"})
    ctx.setup_settings(app, ui, {"torrentIncoming": False, "seedRatio": 0})
    how = open_torrent_file(ctx, ui, app, torrent)
    ui.wait("!document.querySelector('#add-torrent').hidden", timeout=15, what="the torrent card")
    ui.fill("#add-dir", str(ctx.downloads))
    ui.click("#add-start")
    ui.wait("!document.querySelector('#dlg-add').open", what="the dialog to close")
    job = next(job for job in ui.jobs() if job["kind"] == "torrent")
    target = 12 * MIB
    best_peers, last = 0, None
    end = time.monotonic() + 180
    while time.monotonic() < end:
        last = ui.job(job["id"])
        best_peers = max(best_peers, last["peers"])
        if last["done"] >= target or last["status"] in ("error", "completed"):
            break
        time.sleep(1)
    ctx.check(last["done"] >= target and best_peers > 0, "verified %d bytes from %d peers (status %s, %r)" % (last["done"], best_peers, last["status"], last["detail"] or last["error"]))
    row = ui.row(job["id"])
    ctx.check(row["status"] == "downloading" and row["percent"].endswith("%"), "the row shows live progress (%s %s)" % (row["state"], row["percent"]))
    ui.click('#rows .row[data-id="%d"] [data-act="toggle"]' % job["id"])
    wait_status(ui, job["id"], "paused", timeout=15)
    from context import menu_item, open_row_menu
    open_row_menu(ui, job["id"])
    menu_item(ui, "Remove from list")
    ui.wait("document.querySelector('#dlg-confirm').open", what="the confirmation")
    ui.click("#confirm-ok")
    ui.wait("!document.querySelector('#rows .row[data-id=\"%d\"]')" % job["id"], what="the row to go")
    end = time.monotonic() + 15
    while tree(ctx.downloads) and time.monotonic() < end:
        time.sleep(0.5)
    ctx.check(not tree(ctx.downloads), "removing the unfinished torrent deleted its data: %r" % tree(ctx.downloads))
    ctx.close(app)
    return "%s (%s): %d bytes verified from up to %d peers, removed with its data" % (torrent.name, how, last["done"], best_peers)
