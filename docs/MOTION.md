# Delta Downloader motion

The selected direction combines Nocturne's midnight-blue native workspace with Kinetic's expressive transfer sculpture. File names, download progress, destination and recovery controls remain task controls. Decorative movement is a separate rendering concern and does not manufacture download progress.

This document describes the frozen 1.1.1 native release. It separates the final application measurement from renderer-module and historical candidate evidence.

## Native renderer

`src/motion.c` implements a Win32 child window using Direct2D. It creates a hardware HWND render target first and falls back to a software Direct2D target if hardware creation fails. Three path geometries and a solid-color brush are retained across frames. `ensure_target` recreates target resources when needed; `release_target` releases resources tied to the target. `D2DERR_RECREATE_TARGET` causes the target to be discarded and recreated on a later render.

`dd_motion_create` owns initialization. `dd_motion_window` exposes the child window. `dd_motion_timer` exposes the waitable timer only when the worker-dispatch path is unavailable, preserving a message-wait fallback. `dd_motion_set_state` accepts real selected-job progress, the connection count, transfer activity and reduced-motion state. The sculpture renders up to four channel markers. `dd_motion_set_background` lets the child surface match its surrounding native panel. `dd_motion_destroy` stops and joins the worker, cancels the clock and releases the window, Direct2D resources, trace file and allocation.

Line strokes and small filled markers have a minimum physical size as the scene scales down. The source clamps the transformed width rather than letting compact layouts turn the geometry into arbitrarily thin hairlines. The final main-window capture documents the visible assembly; stroke sizing does not establish display frame timing.

## Timing and state

The target is 60 updates per second: 1000 / 60 = 16.667 milliseconds per nominal frame. `QueryPerformanceCounter` supplies the clock. A high-resolution waitable timer is requested; an ordinary waitable timer is the fallback. `arm_timer` schedules the next absolute deadline. `dd_motion_step` derives the next frame index from an epoch rather than adding the last frame's draw duration to the next deadline. Late slots are skipped instead of producing an unbounded catch-up burst.

In the 1.1.1 source, a worker waits for the timer and posts a private frame message to the child window. An atomic queued flag permits at most one outstanding frame request. The UI thread clears the flag and performs `dd_motion_step`; Direct2D resources remain owned by that thread. This gives native move/resize message loops ordinary window messages to dispatch instead of relying solely on the application's outer wait loop. The final application cadence is measured below. The trace does not claim that every submitted frame was physically displayed during a native move or resize.

The visual phase is time-based. Pointer response approaches its target with an exponential time-step expression. The ordinary download data model remains separate from this clock. A selected transfer that is not active does not emit transfer-packet activity merely because the ambient sculpture is visible.

`dd_motion_set_paused`, reduced-motion state, hidden state or a zero-size surface stop the render clock. The phase is retained so resuming does not jump to an unrelated pose. A pending timer signal is cleared when stopping. An occluded Direct2D target is checked at approximately four times per second rather than being rendered at the full target rate. Failed drawing also backs off. A successful visible resume resets the scheduling epoch.

Pausing decorative motion and pausing a download are distinct operations. The renderer API does not call the network engine's pause function. The final release notes describe the native controls that invoke each operation.

The main UI now owns a separate engine-tick worker with a 250 ms wait. Ordinary snapshot refresh and rendering remain separate. Modal UI activity therefore does not supply the transfer engine's scheduling clock. Stop events and worker joins are part of application shutdown. A separate concurrent tick/snapshot regression and the final native-host transfer checks passed.

## Trace fields and interpretation

Set `DELTA_ANIMATION_TRACE` to a writable CSV path before starting a measurement run. The trace contains elapsed seconds, the interval between render-step starts, render-call duration, skipped deadlines for that step, transfer activity, the selected renderer path and a hexadecimal drawing result. The file is buffered and flushed periodically and when the renderer is destroyed. `dd_motion_stats` supplies cumulative frame and deadline counters plus the latest and average render duration.

The CSV column named `present_hresult` contains the result of `ID2D1HwndRenderTarget_EndDraw`. It indicates draw completion or failure; it is not a measurement of physical monitor presentation. `render_ms` covers the application render call and submission/present work performed by Direct2D, rather than a GPU timing query. The interval between render-step starts measures application cadence. The desktop compositor owns final presentation.

## Worker renderer and engine-thread evidence

The worker-renderer lifecycle result is `evidence/midnight-kinetic/motion-worker-lifecycle-result.json`. The ten-second harness alternated active and stopped states; it recorded stopped frames for pause, reduced motion and hiding. Its aggregate frame count and missed deadlines include those transitions and are not a steady active-transfer benchmark. The corresponding trace is `motion-worker-lifecycle.csv` in the same folder.

`motion-worker-resource-result.json` records 100 create/destroy cycles. Process handles remained 107, GDI objects remained 0 and USER objects remained 1 before and after the run. This bounded resource check is separate from the complete application's timing and is not an unlimited-duration leak proof.

`evidence/ui-polish/thread-validation.json` records 130 engine-worker ticks and 260 concurrent snapshots. Pause, resume, settings, completion, removal, persistence and exact fixture bytes passed. Its 25 ms test worker stresses overlap more frequently than the production 250 ms loop. It did not manipulate native controls or measure rendering.

## Final integrated measurement

The final executable SHA-256 is `487b8d81157a2dbdbae1ff28724883ebf22d888f4fec70c133ffb1fd66a45a99`. The capture plan was declared before analysis in `evidence/midnight-kinetic/polish3-capture-plan.json`. The immutable trace is `polish3-final-window.csv`, its identity is `polish3-capture-identity.json`, and its summary is `performance-polish3.json` in the same folder.

The declared window is **993.0 ≤ seconds < 1023.0**. Every one of its 1800 samples is retained, including slow frames. All selected rows report active transfer, hardware rendering and successful EndDraw, with no resume or occlusion boundary. Percentiles use the nearest-rank convention.

The cadence was **60.0000527 application updates/s** against the 60 Hz target. Mean interval was **16.666428 ms**, median **16.66135 ms**, p95 **17.7805 ms**, p99 **25.8715 ms** and maximum **29.0434 ms**. There were **23 intervals above 25 ms**, none above 33.34 ms, zero missed deadlines and zero failed draws. Mean EndDraw wall time was **1.260306 ms**, with p95 **1.8231 ms**.

The trace SHA-256 is `bdd3ef9de8344033106387c0f55e42d98221ee7f1095a6d88e89388246771ae5`. The full PNG and vector PDF plot under `reports/midnight-kinetic/figures/Final_Motion_Trace` includes every selected point. Its upper panel shows scheduling variation and its lower panel shows EndDraw wall time. Mean cadence near 60 does not erase the slower intervals. Application submissions, compositor presentations and GPU execution are different measurements; only the first and EndDraw wall time were recorded here.

## Native interaction scope

`evidence/midnight-kinetic/polish3-ui-qa.json` records actual normal and compact main-window and form interactions. At the virtual 800 × 520 minimum, the inspector and footer were reachable, and Ctrl+F returned Search without retaining old control graphics in the file rows. Settings and Add rendered at full and short heights. Their fixed actions remained visible as the body scrolled. Ctrl+Enter saved Settings and started a real download from Add. That final-build transfer committed exactly 33,554,463 bytes with the expected SHA-256.

Mixed-DPI monitor moves and an exhaustive keyboard or screen-reader audit were not exercised. Compressed screenshots document the observed layout rather than physical-display timing. Older 1.1.0 and intermediate candidate traces are preserved as historical evidence. Their figures must not be substituted for the frozen final-build measurement above; retained original notes are under `reports/midnight-kinetic/support/baseline-1.1.0/`.
