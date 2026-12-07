# Delta Downloader 2.3.0 (7 December 2026)

Choose a torrent's files before downloading, and a movable, themed video button. Same requirements as 2.2.0. Comes with browser extension 1.5.0.

Torrents: a magnet link or .torrent file that comes from the browser, from Windows or from a pasted magnet now opens "Choose what to download": the folders and files as a checklist with sizes. Ticking a folder takes everything in it. A magnet first fetches the file list from peers and stops there; no content is downloaded until you answer. Download, Add paused, or Don't download; closing the window leaves the torrent waiting, and its row offers "Choose files". The Add dialog shows an opened .torrent file as the same folder tree. A torrent still waiting when Delta closes is listed as paused afterwards.

Video button (extension 1.5.0): drag it anywhere inside the video (the spot is remembered), "Triangle only" folds it to Delta's triangle until you point at it, and it has the app's four themes with their own animations.

Tested: every windowless suite, the new choose-files engine test (magnet and .torrent against a local seeder), the native host (86 of 86) and --open mode (19 of 19). The app window suite passed 8 of 12: three failures are checks written for the old behaviour (the dropped magnet now waits for a choice, the torrent list is a folder tree, the theme button cycles four themes) and one, a 404 that took 22 s to fail in the outage case, has not been investigated.

# Delta Downloader 2.2.0 (7 December 2026)

Formats for video and two animated themes. Same requirements as 2.1.0; MP3 needs ffmpeg (`winget install Gyan.FFmpeg`). Comes with browser extension 1.4.0.

Themes: Grid (white construction grid; the file type is built from cells that fill with the bytes, one front per connection, with pulses, a scrolling speed strip and a column per other download) and Ocean Drive (a deco hotel front at dusk; the file name lights as a neon sign, one car per active download, searchlights and reflections following the total speed, and a short burst when a download finishes). Every motion follows the real numbers; reduced motion draws still scenes. The theme button cycles Midnight, Caramella, Grid and Ocean Drive, and the window frame takes the theme's colours.

Video button: the button over videos now has an arrow that opens the choice of MP3 or a picture size; it shares the setting with the toolbar window.

Extension: the toolbar window has a "Video / MP3 audio" switch and a quality list (Best quality, 2160p, 1440p, 1080p, 720p, 480p, 360p) above the page's videos. The choice is remembered, shown on each listed video, and used by the toolbar window, the right-click menu and the button over videos, which names the choice ("Download MP3", "Download 720p").

Resolution: a cap takes the largest picture no taller than the choice, or the smallest one when every picture is taller. It works for video pages through yt-dlp and for HLS playlists Delta saves itself.

MP3: yt-dlp takes the best sound and ffmpeg turns it into an MP3 with the title, artist and the thumbnail as cover art, from video pages, stream playlists and direct video files. Without ffmpeg Delta refuses the request with the install command, and an MP3 job whose ffmpeg went missing fails with it.

Delta window: the Add dialog has a "Save as" list for video pages and stream playlists; details show the format; the last step of a page video shows as Merging, Converting or Finishing (yt-dlp is now asked to report it, because its own messages are silenced while Delta reads its progress). The format is kept with the download (`requests\job-<id>.json`), so a restart or a resume keeps it.

Tested: every 2.1 windowless suite plus the native-messaging validator, browser requests, HLS and yt-dlp units and streams through the engine, again on 7 December with the themes in. The window-opening suites passed on the 6 December build (formats only); on the final build only the extension's video-button checks were repeated in a separate Chrome (22 of 22). The two new themes were captured in 37 interface states each and checked in a browser preview. One real YouTube video was saved as MP3 with its cover art and tags.

# Delta Downloader 2.1.0 (6 December 2026)

Browser grabbers. Same requirements as 2.0.0. Optional, for video pages: yt-dlp and ffmpeg (`winget install yt-dlp.yt-dlp`, `winget install Gyan.FFmpeg`), and Deno or Node.js for signed-in YouTube downloads. Comes with browser extension 1.2.0.

Download catching: downloads started in Chrome or Edge go to Delta with the page's cookies, referrer and user agent. A download Delta refuses goes back to the browser. Alt-click or the switch in the extension's toolbar window keeps a download in the browser; form (POST), `blob:` and incognito downloads always stay there.

Cookies and names: browser cookies are sent only where a browser would send them (host, domain, path, Secure, expiry), on every request and every redirect hop, which Delta follows itself for these downloads. They are kept per download in `requests\job-<id>.json` in the state folder. File names come from the browser, or from the final address after a redirect; a name that is taken becomes "name (2).ext".

Video grabbing: the extension lists the media a page loads, shows a Download button over videos and adds "Download this video" and "Download the video on this page" to the right-click menu. Direct files download as before. HLS streams (`.m3u8`, plain, AES-128 or fMP4) are saved by Delta itself, segment by segment, and resume after a pause. Video pages (YouTube and similar) and streams that keep their sound separately go to yt-dlp, with ffmpeg joining video and sound. Delta passes Deno or Node.js to yt-dlp when one is installed; without one it leaves the browser's cookies out for YouTube, so public videos still download.

Magnets and torrents: magnet links clicked in the browser and `.torrent` downloads go to Delta.

Interface: rows and details for stream and video-page jobs (segments, merging), Settings > Browser and video (tool status with the winget commands to copy), and a "Video page (yt-dlp)" choice in the Add dialog.

Browser connection: native messaging protocol 2 (cookies, referrer, kind, a status ping); links and cookies never appear on a command line; the 2.0 extension's protocol still works. Chrome 158 and later need the host registered machine-wide for an unpacked extension: `install-browser.ps1 -MachineWide` as administrator (see `docs\BROWSER_SETUP.md`).

Not supported: live streams, DRM-protected streams (SAMPLE-AES), DASH without yt-dlp. Known limit: exporting and importing the list turns stream and video-page jobs into plain links.

Tested: every 2.0 suite, plus the native-messaging validator (283 checks), browser requests (18 cases), HLS and yt-dlp units (360 and 111 checks), streams through the engine (95 checks, 105 with the real yt-dlp and ffmpeg), the extension in a separate Chrome 158 (78 of 79, the last a test-environment limit), and a YouTube page video end to end in a real Chrome profile.

# Delta Downloader 2.0.0 (17 November 2026)

Windows 10 or 11, 64-bit, with the Microsoft Edge WebView2 Runtime (Windows 11 includes it; Windows 10 without it is untested). One portable executable with the interface and the WebView2 loader embedded. It replaces 1.3.0.

New interface: a web interface in a WebView2 window with two themes, Midnight and Caramella, and a reduced-motion option. The old native Win32 interface is archived in `src\legacy-native-ui\`.

Outage handling: a download that receives nothing for about 15 seconds is parked. It keeps its partial file and retries with growing pauses (3 s up to 60 s). Mirror links are tried before waiting. The link and mirrors of an unfinished download can be replaced. A 404 fails at once. Settings can turn automatic retry off or set a give-up time.

BitTorrent: .torrent files and magnet links, HTTP and UDP trackers, DHT (IPv4), file selection, resume, upload limit, and a seeding limit. Gaps are listed in `docs\TORRENT.md`: HTTPS trackers untested, no peer exchange sending, no IPv6, uTP or encryption, partial pieces not kept across restarts.

Windows integration: taskbar progress, a taskbar flash when a download finishes, and optional registration for magnet links and .torrent files that never overwrites another program's registration. Registered links start Delta in a safe `--open` mode.

Browser extension: magnet links can be handed over from the context menu and the popup.

State: the download list moves from state version 4 to 5 on the first save. The old snapshot is kept as `downloads-before-2.0-v4.bin`. Delta 1.3.0 cannot read the list afterwards.

Not yet tested in the real app: drag and drop, the copied-link offer, native file pickers, taskbar progress, high DPI, Windows 10 without the WebView2 Runtime, and installing the extension in a real browser.

# Delta Downloader 1.0.0

Native Windows C implementation with original Delta branding, built with MinGW-w64 GCC. The application requires Windows 10 or 11, 64-bit, and imports Windows system libraries only.

This release includes direct HTTP/HTTPS downloads, validator-gated segmented transfers, persistent pause/resume, queue concurrency, daily schedules, aggregate throttling, batch URL entry, editable single-file names, search, file-type filters, a connection inspector, retry controls and optional Chrome/Edge native link handoff.

The recorded validation suite contains 30 passing checks: 21 controlled HTTP checks, one independently verified public HTTPS transfer, and eight native-message/GUI-handoff checks. The main window, Add dialog and Settings dialog were visually reviewed. Full Chrome/Edge extension loading, high-DPI monitor changes and minimum-size rendering were not exercised.

The installed IDM reference was inspected with REA's portable PE resource analysis. Native decompilation was unavailable. Exact behavior or feature equivalence with IDM has not been established. Automatic browser interception, browser cookie/session capture, media watch-page extraction, DRM streams, FTP/SOCKS configuration, site crawling and IDM's proprietary dynamic segmentation are outside this release.

The native host reports whether a running application accepts a link. On a cold start its response confirms that Delta opened; inspect the application's list for any subsequent transfer error. Downloaded files are not opened automatically.
