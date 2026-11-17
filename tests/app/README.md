# App suite: the real Delta Downloader, driven like a user

`tests\run_app.py` starts the real app (the full WebView2 build) once per case, drives the interface
through the WebView2 DevTools port the way a user would (mouse clicks on the real buttons, typing, key
presses, drag and drop) and checks what the interface shows against the bytes on disk and the
loopback test servers.

## Run it

```
set PYTHONIOENCODING=utf-8
python tests\run_app.py                        every case except the public-internet one
python tests\run_app.py --only outage          one case; several: --only startup,settings
python tests\run_app.py --repeat 3             three rounds (the release check)
python tests\run_app.py --exe build\DeltaDownloader-2.0.0.exe
python tests\run_app.py --network --only network_debian    public Debian torrent (see below)
python tests\run_app.py --keep-files           keep payloads and WebView2 profiles of passing cases too
```

Default executable: `build\app-test\DeltaDownloader.exe`, built with
`powershell -NoProfile -ExecutionPolicy Bypass -File build.ps1 -OutputPath build\app-test\DeltaDownloader.exe -WorkDir build\app-test`.

Results: `tests\app_results.json` (per case and round: name, result `pass`/`fail`, seconds, detail, plus
the setup bridge commands used, notes, and anything that had to be killed) and a run folder
`tests\runs\app-<timestamp>\<round>-<case>\` with `case.log` (every check that passed, with its values),
the case's state folder and, when a case fails, `failure.png` and everything it downloaded (passing cases
drop their payloads and WebView2 profile unless `--keep-files` is given). The exit code is non-zero when a
case fails, a process had to be killed, or a Delta/WebView2 process from the run is left over.

A full round takes about 3.5 minutes (`--repeat 3` about 10). Requirements: Windows 10/11 with the WebView2 Runtime, Python 3.9+
(standard library only; Pillow is used when present to check that the start-up screenshot is not blank),
nothing listening on port 9331.

## What each instance gets

- its own state folder `...\<case>\state` (`--state`), so nothing touches `%LOCALAPPDATA%\DeltaDownloader`;
- `DELTA_INSTANCE_TAG=APPTEST`: own window class and single-instance mutex, never the owner's Delta;
- `DELTA_TOR_LOOPBACK=1`: the torrent listener and the DHT bind to 127.0.0.1 (no firewall prompt);
- `LOCALAPPDATA` inside the case folder (in case anything falls back to the default state);
- `WEBVIEW2_ADDITIONAL_BROWSER_ARGUMENTS=--remote-debugging-port=9331` (DELTA_DEVTOOLS is not used);
- a fresh state is prepared right after start with one bridge call: the default download folder moves into
  the case folder and incoming torrent connections are switched off (the torrents case then picks its own
  free port). The page keeps the settings it read at start, so its copy is then refreshed from the engine
  (`getSettings`) and its dialogs show and save the prepared values. Two things that do not work: redirecting
  `USERPROFILE` (the WebView2 browser then never opens the DevTools port) and reloading the page after the
  setup (Chromium drops input until the new page paints, which does not happen while another window covers
  Delta, so the next click gets lost).

The window opens without taking the keyboard focus (`SW_SHOWNOACTIVATE`) and every input is a synthetic
DevTools event, so the owner can keep working; DevTools focus emulation keeps the page focused even when
another window is in front. Do not close or minimise the test window by hand during a run. Every case
closes its window the way the caption's close button does (`WM_SYSCOMMAND SC_CLOSE`), requires the
process to exit by itself with all its WebView2 children, and only kills as a reported fallback.

All servers are loopback, on ports chosen by the OS: `tests\recovery_fixture.py` (stoppable web sources),
`tests\torrent_fixture.py` (HTTP tracker and seeding peer) and `tests\app\leecher.py` (a small
BitTorrent client that downloads from Delta while it seeds).

## Cases

| Case | What it checks |
|---|---|
| `startup` | A true first run (no setup): the window appears with the APPTEST class and title, the page loads with no console error, failed load or exception, the empty list and stage are shown, tab counts are 0, the default folder and Midnight theme are shown, Settings > About shows "Delta Downloader 2.0.0" (and `--version` prints it), a screenshot is not blank, closing saves `window.dat` and `downloads.bin`. |
| `add_dialog` | Add dialog opened by its button: a line that is not a link is flagged and Ctrl+Enter explains it; a link with credentials is refused by the engine with its message; a good link with a typed folder that does not exist yet and a typed file name completes byte-exact (row, stage, toast); adding the same file again is refused and the file is not touched. |
| `pause_resume_remove` | Pause from the row: nothing more is written, the engine counts exactly the bytes on disk, row and stage show them; Resume continues every connection exactly where its saved bytes end (checked on the server's Range requests), progress never drops, file byte-exact. Remove an unfinished download from the menu: its partial files go, nothing else in the folder changes, it stops asking its server. Remove a finished one: the file stays. |
| `outage` | Shipped 15 s patience. The server stops mid-transfer: the job is parked as "Waiting for server" with a "Retry in N s" countdown, the stage shows the next try and "partial file is kept", the bytes stay on disk; the server returns: it resumes from the saved bytes and completes byte-exact. A 404 fails in seconds without waiting, the Failed tab appears. |
| `mirrors` | 3 s patience. A dead primary with a mirror from the Add dialog's More options: the mirror downloads it. A live primary that stops mid-transfer: the mirror takes over from the saved bytes, the details panel's Sources tab marks Mirror 1 "In use", file byte-exact. |
| `change_link` | 3 s patience. A 404 link is replaced through the row menu's "Change link or mirrors" dialog and completes. A waiting download moved to another server keeps its bytes (the dialog says so) and continues exactly from them. |
| `torrents` | A .torrent file dropped on the window opens the torrent card; one file is deselected; only the selected files are written (byte-exact) and the skipped one never appears; the job counts only selected bytes; the Files tab shows it as Skipped; with "Stop uploading" it never shows Seeding. A magnet link through the HTTP tracker fetches the metadata from the peer and completes; with "Share until I gave back as much as I got" (chosen in Settings) it shows Seeding, a leecher downloads every piece from Delta's incoming port (each verified), then Delta stops at exactly that amount and shows Completed; a second leecher gets nothing. |
| `keyboard` | Ctrl+N; the Add dialog entirely by keyboard (Tab and Shift+Tab order, typing over Save to, Enter on Add paused, Ctrl+Enter to add and start); in the list: ArrowDown/Up, Shift+ArrowDown, Ctrl+A, Escape, Space and Enter to resume/pause, Delete with the focus on Cancel (Escape and Enter keep the download, Tab+Enter removes it and its partial files); Ctrl+F filters and Escape clears; Ctrl+, opens Settings; focus returns to the opener after every dialog and after the row menu. |
| `drag_and_drop` | Dragging a link shows the "Drop to add" overlay; a dropped web link and dropped magnet text open Add pre-filled and complete byte-exact; a dropped .txt file is refused with a toast. (The .torrent file drop is in `torrents`.) |
| `settings` | A first run; in Settings: folder, theme Caramella, reduced motion, parallel downloads, connections, both limits, continue on start, retry limit, seeding choice, peers, port, incoming off, proxy. A bad proxy is refused and nothing changes; saving applies the theme and motion at once and the status bar shows the folder and limit; the engine holds every value; after a restart the theme is back and Settings shows every value; the Add dialog offers the new folder and a download lands there; the theme button switches to Midnight at once and that survives the next restart. |
| `persistence` | A finished, a paused and a waiting download survive a restart: Completed stays Completed (size, 100%); the paused and the waiting one come back Paused (by design, running and waiting transfers come back paused unless "Continue unfinished downloads" is on) with exactly the bytes and percentage they had; both resume from exactly those bytes and finish byte-exact. |
| `window_state` | Size and position set like a frame drag persist across a restart; a maximised window comes back maximised and restores to the remembered rectangle. Minimised for 5 s during a download (focus emulation off so the page really is hidden): after the restore the row is current within a second and shows the progress made meanwhile, and the window paints again. |
| `network_debian` | Only with `--network`, never by default: the public Debian netinst torrent (from `tests\runs\torrent-smoke\` or cdimage.debian.org), dropped on the window, 12 MiB verified from real peers, then paused and removed with its data. It runs with real (non-loopback) torrent sockets and incoming connections off; the DHT socket can still make Windows Firewall ask, so run it only with the owner present. |

## Bridge calls the suite makes (and why)

- Setup only: `setSettings` on a fresh state (default download folder into the case folder, incoming
  torrent connections off); in `torrents`, the incoming port and seeding goal before the first torrent.
  Each is followed by `getSettings` into the page's own settings copy (see above). Each case lists its
  setup commands under `bridge_setup` in the results.
- Observation only: `snapshot` and `getSettings`, to cross-check what the interface shows (job ids,
  engine byte counts, mirror index, uploaded bytes). Every action a case takes goes through the interface.
- The native "Open .torrent file" picker is not used by default because Windows remembers the last folder
  of that dialog per executable name, which would change the owner's own Delta dialog. Set
  `DELTA_APPTEST_NATIVE_PICKER=1` to drive it anyway (the suite types the path into the real dialog).

## Not covered

- Real keyboard focus. DevTools key events work without the window having the Windows focus, so the suite
  never takes the owner's focus; the price is that what happens when Tab leaves the page entirely (past the
  last control) is only seen in its synthetic form: the focus leaves the page for one press and the next Tab
  comes back at the top of the open dialog. With a real keyboard this hand-over goes through WebView2's
  MoveFocusRequested, which the host does not handle; check it by hand.
- The Windows OLE layer of drag and drop (dragging from Explorer or a browser into WebView2): DevTools drag
  events reach the page directly. A drag that leaves the window cannot be sent either.
- The copied-link offer (needs the system clipboard), taskbar progress and flashing, high DPI changes,
  native folder pickers, the title-bar colour (DWM does not report it back).
- Windows 10 without the WebView2 Runtime.

## Troubleshooting

- "DevTools port 9331 is still taken": an earlier instance is still running. The suite waits 20 s for it;
  check `tasklist /fi "imagename eq msedgewebview2.exe"` and the APPTEST window.
- A failing case's detail includes page health (how regularly the page applied engine snapshots and ran
  its timers) and how long one snapshot request took; `failure.png` shows the window at that moment.
- A case that runs longer than 300 s writes every thread's stack to `stacks.txt` in its folder.
- Run it from a console, or redirect with `cmd /c "python tests\run_app.py > app.log 2>&1"`. One run that
  was started as a background job with PowerShell's `>` redirection stopped in the middle of a line of
  output (most likely the job stopped draining the pipe, so the next `print` blocked); the per-case
  `case.log` files are written directly and are the reliable record.
