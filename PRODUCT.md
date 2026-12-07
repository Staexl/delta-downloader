# Delta Downloader

<!-- impeccable:product-schema 1 -->

## Platform

web

## Users and purpose

The owner wants a personal download manager named Delta Downloader that reproduces IDM's practical workflow. It must download real files and offer a polished, clean experience. The user explicitly selected a modern, clean Windows layout.

## Positioning

Confirmed by the owner (2026-12-06):

- **Built by its owner, and honest.** An original C engine written for Delta, and a window that only ever shows real engine state.
- **One place for everything the browser hands off.** Segmented HTTP and HTTPS files, video pages through yt-dlp (MP3 and a resolution cap since 2.2), .m3u8 streams and torrents, all sent from Chrome by the Delta extension.
- **Lively but honest.** Animated themes in which every motion follows a real number.
- **Free and open source.** Public on GitHub, with no license keys, unlike IDM.

## Operating Context

Confirmed by the owner (2026-12-06):

- The owner's own Windows PC, every day, with the Chrome extension handing off files, videos, lecture recordings and music.
- Other people install it from the GitHub releases.
- The interface is a web UI (HTML, CSS, JavaScript) in a WebView2 window on Windows; the engine and the window host are native C.

## Capabilities and constraints

Reference: installed Internet Download Manager 6.42 at C:/Program Files (x86)/Internet Download Manager/IDMan.exe. Inspect through REA. Use original C implementation and original branding. Prioritize segmented HTTP/HTTPS transfer, persistent pause/resume, queue, scheduling, speed control, categories, browser handoff and useful progress details. Exact equivalence remains unverified until compared through execution; never claim it from strings or resources alone.

## Evidence on Hand

REA identifies a PE32 x86 executable with SHA-256 45a0dc655c87706dd6ab8ddf016fc7b2192d1a4c045b9df3fe54c2bcdb124b02. Native decompilation is unavailable because no configured Ghidra/IDA provider exists. Portable PE resource analysis is available. Evidence is kept under evidence/.

- Test suites and their logs: `tests\`, with the release runs in `build\manager-2.1\` and `build\manager-2.2\`.
- Interface captures from the mock engine: `evidence\release-2.0\ui\` (frozen 2.0 record) and `build\formats\grab-ui\` (2.2).
- Release reports: `submission\*.pdf`.
- Absent, never to be claimed: a measured speed or behaviour comparison with IDM, user testimonials, download or user counts.

## Product Principles

Make file operations explicit. Preserve partial downloads. Display real state. Keep controls familiar and keyboard accessible. Document actual validation and gaps.

## Selected interface

Version 2.0 shows the interface as a web UI in a WebView2 window with two themes, Midnight and Caramella; the engine stays native C. The notes below describe the earlier native interface. The owner selected Nocturne's midnight-blue identity combined with Kinetic's expressive animation. Release 1.1.1 implements this direction with an isolated Direct2D scene and a 60 Hz animation scheduling target. The final declared real-transfer sample measured 60.00 application updates per second; its full interval distribution and limits are recorded in evidence/midnight-kinetic/performance-polish3.json. Physical display FPS was not measured. Preserve the working download engine and keep motion independent of download-state sampling.
