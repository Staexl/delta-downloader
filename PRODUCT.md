# Delta Downloader
<!-- impeccable:product-schema 1 -->

## Platform
web. The interface is a web UI (HTML, CSS, JavaScript) shown in a WebView2 window on Windows. The engine and window host are native C.

## Users and purpose
The owner wants a personal download manager named Delta Downloader that reproduces IDM's practical workflow. It must download real files and offer a polished, clean experience. The user explicitly selected a modern, clean Windows layout.

## Capabilities and constraints
Reference: installed Internet Download Manager 6.42 at C:/Program Files (x86)/Internet Download Manager/IDMan.exe. Inspect through REA. Use original C implementation and original branding. Prioritize segmented HTTP/HTTPS transfer, persistent pause/resume, queue, scheduling, speed control, categories, browser handoff and useful progress details. Exact equivalence remains unverified until compared through execution; never claim it from strings or resources alone.

## Evidence
REA identifies a PE32 x86 executable with SHA-256 45a0dc655c87706dd6ab8ddf016fc7b2192d1a4c045b9df3fe54c2bcdb124b02. Native decompilation is unavailable because no configured Ghidra/IDA provider exists. Portable PE resource analysis is available. Evidence is kept under evidence/.

## Principles
Make file operations explicit. Preserve partial downloads. Display real state. Keep controls familiar and keyboard accessible. Document actual validation and gaps.

## Selected interface
Version 2.0 shows the interface as a web UI in a WebView2 window with two themes, Midnight and Caramella; the engine stays native C. The notes below describe the earlier native interface. The owner selected Nocturne's midnight-blue identity combined with Kinetic's expressive animation. Release 1.1.1 implements this direction with an isolated Direct2D scene and a 60 Hz animation scheduling target. The final declared real-transfer sample measured 60.00 application updates per second; its full interval distribution and limits are recorded in evidence/midnight-kinetic/performance-polish3.json. Physical display FPS was not measured. Preserve the working download engine and keep motion independent of download-state sampling.
