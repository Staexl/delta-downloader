# Delta Downloader 2.3

Delta is a download manager for Windows. It downloads files from HTTP and HTTPS links, and it downloads torrents from .torrent files and magnet links. It splits large files over several connections, keeps partial files so a download can resume, and handles servers that stop answering. With its browser extension it also takes over downloads, videos and magnet links from Chrome and Edge.

Version 2.3.0 was released on 7 December 2026. It builds on 2.2.0 (7 December 2026), 2.1.0 (6 December 2026) and 2.0.0 (17 November 2026), which replaced 1.3.0. Downloads are on the [releases page](https://github.com/Staexl/delta-downloader/releases).

## What is new in 2.3

- **Choose a torrent's files first.** A magnet link or `.torrent` file from the browser or from Windows opens a window with its folders and files as a checklist. Nothing is downloaded until you press Download.
- **The video button is yours to place and style.** Drag it anywhere inside the video, fold it down to just the triangle, and give it any of the four themes with their animations.

## What is new in 2.2

- **Two new animated themes.** **Grid** draws the file type in giant cells that fill as the bytes arrive. **Ocean Drive** lights the file name as a neon sign on a deco hotel front, with cars, searchlights and reflections that follow the real speeds. The theme button cycles all four themes; Settings has a card for each. Reduced motion draws still scenes.
- **Choose MP3 or a size on the video itself.** The **Download** button over videos has a small arrow that opens the same MP3 and quality choice.
- **MP3 and resolution.** The extension's toolbar window has a **Video / MP3 audio** switch and a quality list (Best, or a cap from 2160p to 360p). A cap takes the largest picture that fits, for video pages (yt-dlp) and for HLS streams Delta saves itself. **MP3 audio** saves the sound with the title, artist and cover art (needs ffmpeg). The Add dialog has the same choice under **Save as**.
- **Clearer last step.** A video page's last step now shows as Merging, Converting (to MP3) or Finishing.

## What is new in 2.1

- **Browser downloads go to Delta.** With the extension, a download you start in Chrome or Edge is handed to Delta together with the page's cookies, referrer and user agent, so sign-in links and hotlink-protected files work. If Delta refuses one, the browser keeps it. Alt-click a link, or use the switch in the extension's toolbar window, to let the browser keep a download.
- **Video grabbing.** The extension lists the media a page loads, shows a **Download** button over videos and adds **Download this video** and **Download the video on this page** to the right-click menu.
  - Direct video files download like any file.
  - HLS streams (`.m3u8`: plain, AES-128 or fMP4) are saved by Delta itself, segment by segment, and resume after a pause.
  - Video pages (YouTube and similar) and streams that keep their sound separately go to [yt-dlp](https://github.com/yt-dlp/yt-dlp), with ffmpeg joining video and sound.
- **Magnets and torrents from the browser.** Clicking a magnet link or downloading a `.torrent` file in the browser hands it to Delta.
- **Better names.** File names come from the browser, or from the final address after a redirect; a name that is taken becomes `name (2).ext`.
- **Interface.** Rows and details for stream and video-page jobs (segments, merging), **Settings > Browser and video** (yt-dlp and ffmpeg status with the install commands), and a **Video page (yt-dlp)** choice in the Add dialog.

## What came in 2.0

- **Web interface** in a WebView2 window, with two themes, Midnight (navy) and Caramella (pink), and a reduced-motion option.
- **Outage handling.** A download that receives nothing for about 15 seconds is parked, keeps its partial file and retries with growing pauses (3 s up to 60 s). Mirror links are tried first. The link of an unfinished download can be replaced (**Change link or mirrors**). A 404 fails at once.
- **BitTorrent.** .torrent files and magnet links, HTTP and UDP trackers, DHT (IPv4), file selection, resume after a restart and a seeding limit. See [docs/TORRENT.md](docs/TORRENT.md).
- **Windows integration.** Taskbar progress and a flash when a download finishes; optional registration for magnet links and .torrent files that never overwrites another program's registration.

Still there from 1.x: checksum checks (MD5 or SHA-256), server-supplied file names, 1 to 8 connections per file, a speed limit, a daily time window, an HTTP proxy, copied-link offers, and JSON or CSV export and import of the list.

## Requirements

- Windows 11, or Windows 10, 64-bit.
- The Microsoft Edge WebView2 Runtime. Windows 11 includes it. Windows 10 without the runtime has not been tested.
- Optional, for video pages: yt-dlp and ffmpeg, and Deno or Node.js for signed-in YouTube downloads.

  ```
  winget install yt-dlp.yt-dlp
  winget install Gyan.FFmpeg
  ```

No installer is needed. The build is unsigned, so Windows may show a warning on first run.

## Run

Delta is one portable file, `DeltaDownloader.exe` (in the release zip). Put it anywhere and start it. The web interface and the WebView2 loader are inside the exe.

1. Choose **Add download** (Ctrl+N). Paste one link per line (web links or magnet links), or choose a .torrent file. You can also drop a .torrent file on the window. For a single web link you can choose **Video page (yt-dlp)**; `.m3u8` links are recognised as streams. For video pages and streams, **Save as** picks the best video, a resolution cap, or MP3 audio.
2. Choose a folder. For a single web link you can set the file name, the number of connections, a checksum to verify, and mirror links.
3. Choose **Download now** or **Add paused**.

Select a row to see its details. Pause, resume, open the folder, change the link, or remove it from the row buttons or the right-click menu. Removing a download asks first. Finished files stay on disk.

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

Settings (Ctrl+,) has these pages: General (folder, theme, motion, copied-link offers), Transfers (simultaneous downloads, connections per file, download and upload limits, continue unfinished downloads at start), Recovery (automatic retry and the give-up time), Torrents (after a torrent finishes, peers per torrent, incoming port, the magnet and .torrent registration switches), Schedule, Network (HTTP proxy; empty uses the Windows proxy settings), Browser and video (yt-dlp and ffmpeg) and About.

The default download folder is `Downloads\Delta Downloader` in your user profile.

Command line: `DeltaDownloader.exe --version` prints the version. `--state <folder>` uses another state folder. `--add <link>` hands a link to the running Delta or starts it. Registered magnet and .torrent handlers start Delta in a safe `--open` mode.

## Browser extension

The Chrome/Edge extension (version 1.6.0, in `browser-extension`) is optional. Setup takes about two minutes and is described in [docs/BROWSER_SETUP.md](docs/BROWSER_SETUP.md):

1. Load the `browser-extension` folder with **Load unpacked** (Developer mode) and copy its ID.
2. Run `install-browser.ps1 -ExtensionId <ID>`. It registers Delta's native messaging host for the current user.
3. **Chrome 158 and later:** run it once more as administrator with `-MachineWide`. Chrome no longer finds a per-user host for an unpacked extension.

The extension sends a link, the page's cookies and its referrer to Delta through native messaging. Links and cookies never appear on a command line. If another download manager integrates with the browser (Internet Download Manager, for example), switch its browser integration off, or it takes downloads before the extension sees them.

## Where data lives

Delta keeps its data in `%LOCALAPPDATA%\DeltaDownloader`: `downloads.bin` (the list), `requests\` (the cookies, referrer and user agent of downloads that came from the browser), the `parts` folder (partial files and stream segments), `dht-nodes.dat` (the torrent DHT node cache) and the `webview` folder (the interface's WebView2 profile). Keep the folder to resume unfinished downloads. It contains the original links and browser cookies, so keep it private.

**Upgrading.** 2.1 reads the 2.0 list as it is. Upgrading from 1.3.0, the list moves from state version 4 to version 5 on the first save; the old snapshot is kept as `downloads-before-2.0-v4.bin`, and 1.3.0 cannot read the list afterwards.

## Build from source

You need PowerShell and a MinGW-w64 GCC toolchain with `gcc` and `windres` on PATH. The part of the WebView2 SDK needed to build is in `third_party\webview2` (with its licence).

```powershell
powershell -NoProfile -ExecutionPolicy Bypass -File build.ps1
```

This builds `build\DeltaDownloader-2.1.0.exe` and the console test harnesses. Switches: `-Dev` (load `ui\` from disk instead of embedding it), `-OutputPath <file>`, `-WorkDir <folder>` (separate intermediates for parallel builds).

Main sources: `src\main.c` (startup, single instance, command line, native messaging host), `src\request.c` (validation of browser requests), `src\host.c` (WebView2 window), `src\bridge.c` and `src\json.c` (messages between the interface and the engine), `src\engine.c` (HTTP engine, browser request options, state, queue), `src\hls.c` and `src\engine_hls.inc` (HLS streams), `src\ytdlp.c` and `src\engine_media.inc` (video pages through yt-dlp), `src\torrent\` (BitTorrent), `src\associations.c` (magnet and .torrent registration), `ui\` (the interface), `browser-extension\` (the extension). The old Win32 interface is kept in `src\legacy-native-ui\` for reference only.

## Run the tests

Run these from the project root, with `PYTHONIOENCODING=utf-8` if your console code page is not UTF-8. All tests use loopback and their own folders under `tests\runs`.

```
powershell -NoProfile -ExecutionPolicy Bypass -File build.ps1
powershell -NoProfile -ExecutionPolicy Bypass -File tests\build_review_tests.ps1
powershell -NoProfile -ExecutionPolicy Bypass -File tests\build_torrent_tests.ps1
powershell -NoProfile -ExecutionPolicy Bypass -File tests\build_associations_test.ps1
powershell -NoProfile -ExecutionPolicy Bypass -File tests\build_media_tests.ps1 -Run
set DD_VALIDATION_OUTPUT=%CD%\build\validation.json
cd tests && python run_integration.py && python run_state_regression.py && python run_review_engine.py && cd ..
python tests\run_recovery.py
python tests\run_torrent.py
python tests\run_torrent_choose.py
python tests\run_browser_requests.py --bin build
copy build\streams-harness.exe build\grab-media\ && python tests\run_streams.py --bin build\grab-media
build\torrent-fuzz.exe 1000000
build\associations-test.exe
build\native-json-test.exe
build\open-argument-test.exe
python tests\run_native_host.py --exe build\DeltaDownloader-2.1.0.exe
python tests\run_open_mode.py --exe build\DeltaDownloader-2.1.0.exe
python tests\run_app.py --exe build\DeltaDownloader-2.1.0.exe
node tests\browser\run.mjs
```

The last four open real windows (Delta windows, and a separate off-screen Chrome for the extension), so run them when you are not using the PC. `run_streams.py --real-ytdlp` also runs the stream cases through the real yt-dlp and ffmpeg (loopback only). Always set `DD_VALIDATION_OUTPUT`; never point a test at `%LOCALAPPDATA%\DeltaDownloader`.

Environment variables for development and tests only: `DELTA_TOR_LOOPBACK`, `DELTA_STALL_PATIENCE_MS`, `DELTA_UI_DIR`, `DELTA_DEVTOOLS`, `DELTA_INSTANCE_TAG`, `DELTA_YTDLP`, `DELTA_FFMPEG`, `DELTA_DENO`, `DELTA_NODE`.

## Known limits

- Not supported: FTP, SOCKS, a site grabber, live streams, DRM-protected streams (SAMPLE-AES), DASH without yt-dlp.
- Exporting and importing the list turns stream and video-page jobs into plain links.
- Not yet tested in the real app: the copied-link offer, the native file pickers, taskbar progress, high DPI, and Windows 10 without the WebView2 Runtime.
- Caramella's rounded lettering uses Arial Rounded MT Bold, which comes with Microsoft Office, not with Windows. Without it, Caramella falls back to Segoe UI.
- Torrent gaps are listed in [docs/TORRENT.md](docs/TORRENT.md): HTTPS trackers are untested, no peer exchange (PEX) sending, no IPv6, uTP or protocol encryption, and partial pieces are not kept across restarts.
- The incoming torrent port (51413) is on by default. Windows Firewall asks once.

## Project files

- `src\`, `ui\`, `assets\`: the application and its interface.
- `browser-extension\`, `install-browser.ps1`: the browser extension and its host registration.
- `docs\`: release notes, browser setup, the torrent engine and the motion guide.
- `tests\`: fixtures, harnesses and runners.
- `evidence\`: screenshots and records of each release.
- `DESIGN.md`, `PRODUCT.md`: the design system and the product brief.
