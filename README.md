# Delta Downloader 2.0

Delta is a download manager for Windows. It downloads files from HTTP and HTTPS links, and it downloads torrents from .torrent files and magnet links. It splits large files over several connections, keeps partial files so a download can resume, and handles servers that stop answering.

Version 2.0.0 was released on 17 November 2026. It replaces 1.3.0.

## What is new in 2.0

- **New interface.** The window is now a web interface shown in a WebView2 window. It has two themes, Midnight (navy) and Caramella (pink), and a reduced-motion option. Change them in Settings, or press the theme button in the header.
- **Outage handling.**
  - A download that receives nothing for about 15 seconds is parked. It keeps its partial file and tries again with growing pauses (3 s, then 6, 12, 24, 48, up to 60 s).
  - If a download has mirror links, Delta tries them first, before it waits.
  - You can replace the link of an unfinished download (**Change link or mirrors**) and continue from the same partial file.
  - A 404 (file not found) fails at once and is not retried.
  - Settings has a switch for automatic retrying and a limit in minutes after which Delta gives up (0 = never).
- **BitTorrent.** Add a .torrent file (choose it in the Add dialog or drop it on the window) or a magnet link. The Add dialog lists the files in the torrent so you can untick the ones you do not want. Delta supports HTTP and UDP trackers, DHT (IPv4), choosing which files to download, resume after a restart, and a seeding limit ("after a torrent finishes": stop, share to ratio 1 or 2, or keep sharing). See [docs/TORRENT.md](docs/TORRENT.md) for the details and the gaps.
- **Windows integration.**
  - The taskbar button shows overall progress and flashes when a download finishes.
  - Settings can register Delta as an option for magnet links and for .torrent files. It only adds Delta to the choices Windows offers. It never overwrites another program's registration.
- **Browser extension.** The Chrome/Edge extension also hands over magnet links, from the context menu and the popup. See [docs/BROWSER_SETUP.md](docs/BROWSER_SETUP.md).

Everything from 1.3.0 is still there: checksum checks (MD5 or SHA-256), server-supplied file names, 1 to 8 connections per file, a speed limit, a daily time window, an HTTP proxy, copied-link offers, and JSON or CSV export and import of the list.

## Requirements

- Windows 11, or Windows 10, 64-bit.
- The Microsoft Edge WebView2 Runtime. Windows 11 includes it. Windows 10 without the runtime has not been tested.

No installer, Python, Node.js or other runtime is needed. The build is unsigned, so Windows may show a warning on first run.

## Run

Delta is one portable file, `DeltaDownloader.exe`. Put it anywhere and start it. The web interface and the WebView2 loader are inside the exe.

1. Choose **Add download** (Ctrl+N). Paste one link per line (web links or magnet links), or choose a .torrent file. You can also drop a .torrent file on the window.
2. Choose a folder. For a single web link you can set the file name, the number of connections, a checksum to verify, and mirror links.
3. Choose **Download now** or **Add paused**.

Select a row to see its details. Pause, resume, open the folder, change the link, or remove it from the row buttons or the right-click menu. Removing a download asks first. Finished files stay on disk.

Keyboard shortcuts:

| Keys | Action |
| --- | --- |
| Ctrl+N | Add download |
| Ctrl+F | Search |
| Ctrl+, | Settings |
| Ctrl+A | Select all listed downloads |
| Up / Down | Move the selection (with Shift: extend it) |
| Space | Pause or resume the selected downloads |
| Enter | Open a finished download; pause or resume an unfinished one |
| Delete | Remove the selected downloads (asks first) |
| Esc | Close a menu or dialog, clear the search, or clear the selection |
| Ctrl+Enter | In the Add dialog, start the download |

Settings (Ctrl+,) has these pages: General (folder, theme, motion, copied-link offers), Transfers (simultaneous downloads, default 3; connections per file, default 4; download and upload limits in KiB/s, 0 = none; continue unfinished downloads when Delta starts, off by default), Recovery (automatic retry, on by default, and the give-up time), Torrents (what to do after a torrent finishes, peers per torrent, default 60; incoming port, default 51413, and whether to accept incoming connections, on by default; the magnet and .torrent registration switches), Schedule (download only between two times of day), Network (HTTP proxy; empty uses the Windows proxy settings), and About.

The default download folder is `Downloads\Delta Downloader` in your user profile.

Command line: `DeltaDownloader.exe --version` prints the version. `--state <folder>` uses another state folder (see below). `--add <link>` hands a link to the running Delta or starts it. Registered magnet and .torrent handlers start Delta in a safe `--open` mode.

## Where data lives

Delta keeps its data in `%LOCALAPPDATA%\DeltaDownloader`: `downloads.bin` (the list), the `parts` folder (partial files), `dht-nodes.dat` (the torrent DHT node cache) and the `webview` folder (the interface's WebView2 profile). Keep the folder to resume unfinished downloads. It contains the original links, including any tokens in them, so keep it private.

**Upgrading from 1.3.0.** Delta 2.0 uses the same folder. The list is migrated from state version 4 to version 5 the first time Delta saves. Before that, it keeps the old snapshot as `downloads-before-2.0-v4.bin`. After the migration, 1.3.0 cannot read the list.

## Build from source

You need PowerShell and a MinGW-w64 GCC toolchain with `gcc` and `windres` on PATH. The WebView2 SDK is in `third_party\webview2`.

```powershell
powershell -NoProfile -ExecutionPolicy Bypass -File build.ps1
```

This builds `build\DeltaDownloader-2.0.0.exe` and the console test harnesses. Switches:

- `-Dev`: do not embed the interface. The exe loads `ui\` from disk, so interface changes need no rebuild.
- `-OutputPath <file>`: where to write the exe.
- `-WorkDir <folder>`: where to put intermediate files and harnesses. Use a separate one for each build when you build in parallel.

Main sources: `src\main.c` (startup, single instance, command line, native messaging), `src\host.c` (WebView2 window), `src\bridge.c` and `src\json.c` (messages between the interface and the engine), `src\engine.c` (HTTP engine, state, queue), `src\torrent\` (BitTorrent), `src\associations.c` (magnet and .torrent registration), `ui\` (the interface). The old Win32 interface is kept in `src\legacy-native-ui\` for reference only.

## Run the tests

Run these from the project root. Use `PYTHONIOENCODING=utf-8` because the console code page is cp1256. All tests use loopback and their own folders under `tests\runs`.

```
powershell -NoProfile -ExecutionPolicy Bypass -File build.ps1
powershell -NoProfile -ExecutionPolicy Bypass -File tests\build_review_tests.ps1
powershell -NoProfile -ExecutionPolicy Bypass -File tests\build_torrent_tests.ps1
powershell -NoProfile -ExecutionPolicy Bypass -File tests\build_associations_test.ps1
set DD_VALIDATION_OUTPUT=E:\Ai\delta-downloader\evidence\release-2.0\validation.json
cd tests && python run_integration.py && python run_state_regression.py && python run_review_engine.py
python tests\run_recovery.py
python tests\run_torrent.py
build\torrent-fuzz.exe 1000000
build\associations-test.exe
build\native-json-test.exe
build\open-argument-test.exe
python tests\run_native_host.py --exe build\DeltaDownloader-2.0.0.exe
python tests\run_open_mode.py --exe build\DeltaDownloader-2.0.0.exe
python tests\run_app.py --exe build\DeltaDownloader-2.0.0.exe
```

The last three start the real app: Delta windows open and close for a few minutes, so run them when you are not using the PC. `tests\run_app.py` drives the interface through 12 scenarios (see `tests\app\README.md`); each test window uses its own state folder under `tests\runs` and never your real list.

Always set `DD_VALIDATION_OUTPUT` as shown. If it is unset, the integration run overwrites the frozen 1.3.0 evidence. Never point a test at `%LOCALAPPDATA%\DeltaDownloader`: pass `--state <folder under tests\runs>` and an explicit download folder.

A few environment variables exist for development and tests, never for normal use: `DELTA_TOR_LOOPBACK`, `DELTA_STALL_PATIENCE_MS`, `DELTA_UI_DIR`, `DELTA_DEVTOOLS`, `DELTA_INSTANCE_TAG`.

## Browser extension

The optional Chrome/Edge extension adds **Download with Delta Downloader** to the context menu of links and media, and a popup where you paste a link. It accepts web links and magnet links. Setup is in [docs/BROWSER_SETUP.md](docs/BROWSER_SETUP.md): load the `browser-extension` folder in the browser, then run `install-browser.ps1` with the extension ID. The extension does not intercept browser downloads automatically, does not use browser cookies or logins, and cannot download videos from watch pages or DRM streams.

## Known limits

- Not yet tested in the real app: the copied-link offer (needs the system clipboard), the native file pickers, taskbar progress, high DPI, and Windows 10 without the WebView2 Runtime. Drag and drop is covered by the automated app suite with simulated drags, not yet with a real mouse.
- Installing the extension in a real Chrome or Edge has never been tried.
- Caramella's rounded lettering uses the Arial Rounded MT Bold font, which comes with Microsoft Office, not with Windows. Without it, Caramella falls back to Segoe UI.
- Torrent gaps are listed in [docs/TORRENT.md](docs/TORRENT.md): HTTPS trackers are untested, Delta does not send peer exchange (PEX) messages, there is no IPv6, uTP or protocol encryption, and partial pieces are not kept across restarts.
- The incoming torrent port (51413) is on by default. Windows Firewall asks once.
- Not supported: FTP, SOCKS, a site grabber, cookie or login capture from the browser, watch-page video extraction, DRM streams.
- The state folder holds links as written, including tokens. Keep it private.

## Project files

- `src\`, `ui\`, `assets\`: source of the application and its interface.
- `browser-extension\`, `install-browser.ps1`: optional browser handoff.
- `docs\`: release notes, browser setup, torrent engine, the 2.0 handoff (`docs\HANDOFF_2.0.md`) and earlier release documents.
- `tests\`: test fixtures, harnesses and runners.
- `submission\`: the shipped 1.3.0 executable. Do not change it.
- `evidence\`: test and review records. Everything except `evidence\release-2.0\` is the frozen record of earlier releases.
