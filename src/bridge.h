/* Interface bridge: JSON commands from the web interface are translated into engine calls. */
#ifndef DD_BRIDGE_H
#define DD_BRIDGE_H
#include "delta.h"
#include "request.h"

/* Handles one JSON request from the interface on the UI thread.
 * Returns a heap JSON reply (release with free) or NULL when no reply is due. */
wchar_t *bridge_handle(HWND window, const wchar_t *request);

/* Adds a web link, magnet URI or .torrent file path and starts it. Returns the job id, or 0
 * with the reason in error. Needs no window. */
int bridge_add_text(const wchar_t *text, wchar_t *error, size_t error_count);

/* The same for text that arrived from a second instance (--add, --open); also tells
 * the page what happened. Returns 1 when a download was added. */
int bridge_external_add(HWND window, const wchar_t *text);

/* A browser request handed over by the native-messaging host (WM_COPYDATA 'DDLR', UTF-16 JSON). It is
 * validated again here, added, and the page is told. Returns DD_REQUEST_ADDED, _REFUSED, _INVALID or
 * _NEEDS_TOOL (request.h). */
int bridge_external_request(HWND window, const wchar_t *json);

/* Stream requests (kind "hls" or "page"). Returns a DD_REQUEST_* outcome and the new job id in *job. */
int bridge_add_stream(const DDRequest *request, int *job, wchar_t *error, size_t error_count);

/* Called after the clipboard changed. Returns a heap JSON event for the page, or NULL. */
wchar_t *bridge_clipboard_event(HWND window);

/* Services implemented by host.c. */
void host_post_event(wchar_t *json);    /* takes ownership of the heap string; callable from any thread */
void host_set_caption(COLORREF caption, COLORREF text, int dark);
void host_open_devtools(void);
int host_run(HINSTANCE instance, int show, const wchar_t *state_dir, const wchar_t *class_name);

#endif
