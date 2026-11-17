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
