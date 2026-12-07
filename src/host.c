/* Application window. Hosts the WebView2 interface and relays messages between
 * the page and the engine bridge. All WebView2 calls stay on this (STA) thread. */
#include "bridge.h"
#include "request.h"
#include "wv2.h"
#include <dwmapi.h>
#include <shellapi.h>
#include <shlwapi.h>
#include <shobjidl.h>
#include <stdio.h>
#include <stdlib.h>
#include <wchar.h>

#define WM_DD_COMMAND (WM_APP + 1)   /* lParam: heap JSON received from the page */
#define WM_DD_EVENT (WM_APP + 2)     /* lParam: heap JSON to deliver to the page */
#define WM_DD_ACTIVITY (WM_APP + 3)  /* wParam: overall progress in 1/1000 or NO_PROGRESS; lParam: ACTIVITY_* */
#define NO_PROGRESS 0xFFFF
#define ACTIVITY_STALLED 1           /* every running download is waiting for its server */
#define ACTIVITY_UNKNOWN_SIZE 2
#define ACTIVITY_FINISHED 4          /* a download completed since the last tick */
#define ACTIVITY_FAILED 8
#define UI_HOST L"delta.app"
#define UI_ORIGIN L"https://delta.app/"
#define RESOURCE_LOADER 250
#define RESOURCE_UI_MANIFEST 299
#define COPYDATA_ADD 0x44444c54      /* same tag the single-instance handoff has always used */

#ifndef DWMWA_USE_IMMERSIVE_DARK_MODE
#define DWMWA_USE_IMMERSIVE_DARK_MODE 20
#endif
#define DD_DWMWA_BORDER_COLOR 34
#define DD_DWMWA_CAPTION_COLOR 35
#define DD_DWMWA_TEXT_COLOR 36

typedef HRESULT (STDAPICALLTYPE *CreateEnvironmentFunction)(PCWSTR browser_folder, PCWSTR user_data_folder,
    ICoreWebView2EnvironmentOptions *options, ICoreWebView2CreateCoreWebView2EnvironmentCompletedHandler *handler);

static HWND g_window;
static HINSTANCE g_instance;
static ICoreWebView2Environment *g_environment;
static ICoreWebView2Controller *g_controller;
static ICoreWebView2 *g_view;
static wchar_t g_state_dir[DD_PATH_LEN];
static wchar_t g_ui_dir[DD_PATH_LEN];
static HANDLE g_tick_stop, g_tick_thread;
static HBRUSH g_background;
static int g_developer;              /* DELTA_DEVTOOLS=1: devtools, reload and context menus stay enabled */
static int g_page_ready;
static ITaskbarList3 *g_taskbar;

/* ------------------------------------------------------------ small helpers */

static void join(wchar_t *out, const wchar_t *base, const wchar_t *name) {
    size_t length = wcslen(base);
    swprintf(out, DD_PATH_LEN, L"%ls%ls%ls", base,
        length && base[length - 1] != L'\\' && base[length - 1] != L'/' ? L"\\" : L"", name);
}

static int directory_exists(const wchar_t *path) {
    DWORD attributes = GetFileAttributesW(path);
    return attributes != INVALID_FILE_ATTRIBUTES && (attributes & FILE_ATTRIBUTE_DIRECTORY);
}

static void make_directories(const wchar_t *path) {
    wchar_t partial[DD_PATH_LEN];
    wcsncpy(partial, path, DD_PATH_LEN - 1);
    partial[DD_PATH_LEN - 1] = 0;
    for (wchar_t *cursor = partial + 3; *cursor; ++cursor) {
        if (*cursor != L'\\' && *cursor != L'/') continue;
        wchar_t saved = *cursor;
        *cursor = 0;
        CreateDirectoryW(partial, NULL);
        *cursor = saved;
    }
    CreateDirectoryW(partial, NULL);
}

static const void *find_resource(int id, DWORD *size) {
    HRSRC found = FindResourceW(g_instance, MAKEINTRESOURCEW(id), (LPCWSTR)RT_RCDATA);
    if (!found) return NULL;
    HGLOBAL loaded = LoadResource(g_instance, found);
    if (!loaded) return NULL;
    *size = SizeofResource(g_instance, found);
    return LockResource(loaded);
}

static int write_file(const wchar_t *path, const void *data, DWORD size) {
    HANDLE file = CreateFileW(path, GENERIC_WRITE, 0, NULL, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, NULL);
    if (file == INVALID_HANDLE_VALUE) return 0;
    DWORD written = 0;
    int ok = WriteFile(file, data, size, &written, NULL) && written == size;
    CloseHandle(file);
    return ok;
}

/* ------------------------------------------------------------ embedded files */

/* The build embeds every interface file as RCDATA plus a manifest of "id<TAB>relative/path" lines.
 * They are unpacked into the state folder on every launch so the page always matches this executable. */
static int extract_interface(const wchar_t *target) {
    DWORD manifest_size = 0;
    const char *manifest = find_resource(RESOURCE_UI_MANIFEST, &manifest_size);
    if (!manifest) return 0;
    make_directories(target);
    const char *cursor = manifest, *end = manifest + manifest_size;
    int extracted = 0;
    while (cursor < end) {
        const char *line_end = memchr(cursor, '\n', (size_t)(end - cursor));
        if (!line_end) line_end = end;
        const char *tab = memchr(cursor, '\t', (size_t)(line_end - cursor));
        if (tab) {
            int id = atoi(cursor);
            char relative[260];
            size_t length = (size_t)(line_end - tab - 1);
            while (length && (tab[length] == '\r' || tab[length] == ' ')) --length;
            if (id > 0 && length > 0 && length < sizeof(relative)) {
                memcpy(relative, tab + 1, length);
                relative[length] = 0;
                /* Paths come from our own build; still refuse anything that could leave the folder. */
                if (!strstr(relative, "..") && !strchr(relative, ':') && relative[0] != '/' && relative[0] != '\\') {
                    wchar_t wide[260], path[DD_PATH_LEN], folder[DD_PATH_LEN];
                    MultiByteToWideChar(CP_UTF8, 0, relative, -1, wide, 260);
                    for (wchar_t *c = wide; *c; ++c) if (*c == L'/') *c = L'\\';
                    join(path, target, wide);
                    wcscpy(folder, path);
                    wchar_t *slash = wcsrchr(folder, L'\\');
                    if (slash) { *slash = 0; make_directories(folder); }
                    DWORD size = 0;
                    const void *data = find_resource(id, &size);
                    if (data && write_file(path, data, size)) ++extracted;
                }
            }
        }
        cursor = line_end + 1;
    }
    return extracted > 0;
}

static int locate_interface(void) {
    wchar_t candidate[DD_PATH_LEN];
    DWORD length = GetEnvironmentVariableW(L"DELTA_UI_DIR", candidate, DD_PATH_LEN);
    if (length && length < DD_PATH_LEN && directory_exists(candidate)) { wcscpy(g_ui_dir, candidate); return 1; }
    join(candidate, g_state_dir, L"ui");
    if (extract_interface(candidate)) { wcscpy(g_ui_dir, candidate); return 1; }
    /* Development builds without embedded files: use ui\ next to the executable or one level up. */
    wchar_t executable[DD_PATH_LEN];
    GetModuleFileNameW(NULL, executable, DD_PATH_LEN);
    wchar_t *slash = wcsrchr(executable, L'\\');
    if (!slash) return 0;
    *slash = 0;
    join(candidate, executable, L"ui");
    if (!directory_exists(candidate)) join(candidate, executable, L"..\\ui");
    if (!directory_exists(candidate)) return 0;
    GetFullPathNameW(candidate, DD_PATH_LEN, g_ui_dir, NULL);
    return 1;
}

static HMODULE load_webview_loader(void) {
    wchar_t path[DD_PATH_LEN], folder[DD_PATH_LEN];
    GetModuleFileNameW(NULL, path, DD_PATH_LEN);
    wchar_t *slash = wcsrchr(path, L'\\');
    if (slash) {
        wcscpy(slash + 1, L"WebView2Loader.dll");
        HMODULE beside = LoadLibraryW(path);
        if (beside) return beside;
    }
    DWORD size = 0;
    const void *data = find_resource(RESOURCE_LOADER, &size);
    if (!data) return NULL;
    join(folder, g_state_dir, L"runtime");
    make_directories(folder);
    join(path, folder, L"WebView2Loader.dll");
    WIN32_FILE_ATTRIBUTE_DATA existing;
    int current = GetFileAttributesExW(path, GetFileExInfoStandard, &existing) && existing.nFileSizeLow == size;
    if (!current && !write_file(path, data, size)) return NULL;
    return LoadLibraryW(path);
}

/* ------------------------------------------------------------ page messaging */

void host_post_event(wchar_t *json) {
    if (!json) return;
    if (!g_window || !PostMessageW(g_window, WM_DD_EVENT, 0, (LPARAM)json)) free(json);
}

void host_open_devtools(void) {
    if (g_view) ICoreWebView2_OpenDevToolsWindow(g_view);
}

void host_set_caption(COLORREF caption, COLORREF text, int dark) {
    if (!g_window) return;
    BOOL dark_mode = dark ? TRUE : FALSE;
    DwmSetWindowAttribute(g_window, DWMWA_USE_IMMERSIVE_DARK_MODE, &dark_mode, sizeof(dark_mode));
    DwmSetWindowAttribute(g_window, DD_DWMWA_CAPTION_COLOR, &caption, sizeof(caption));
    DwmSetWindowAttribute(g_window, DD_DWMWA_TEXT_COLOR, &text, sizeof(text));
    DwmSetWindowAttribute(g_window, DD_DWMWA_BORDER_COLOR, &caption, sizeof(caption));
    HBRUSH brush = CreateSolidBrush(caption);
    if (brush) {
        HBRUSH previous = g_background;
        g_background = brush;
        SetClassLongPtrW(g_window, GCLP_HBRBACKGROUND, (LONG_PTR)brush);
        if (previous) DeleteObject(previous);
    }
    if (g_controller) {
        ICoreWebView2Controller2 *controller2 = NULL;
        if (SUCCEEDED(ICoreWebView2Controller_QueryInterface(g_controller, &IID_ICoreWebView2Controller2, (void **)&controller2)) && controller2) {
            COREWEBVIEW2_COLOR color = { 255, GetRValue(caption), GetGValue(caption), GetBValue(caption) };
            ICoreWebView2Controller2_put_DefaultBackgroundColor(controller2, color);
            ICoreWebView2Controller2_Release(controller2);
        }
    }
}

static void resize_view(void) {
    if (!g_controller) return;
    RECT bounds;
    GetClientRect(g_window, &bounds);
    ICoreWebView2Controller_put_Bounds(g_controller, bounds);
}

static void open_external(const wchar_t *uri) {
    if (!_wcsnicmp(uri, L"http://", 7) || !_wcsnicmp(uri, L"https://", 8)) {
        ShellExecuteW(g_window, L"open", uri, NULL, NULL, SW_SHOWNORMAL);
    }
}

/* ------------------------------------------------------------ COM callbacks
 * Each handler is a static object: reference counting is a no-op because the
 * objects live for the whole process. QueryInterface answers only for IUnknown
 * and the handler's own interface. */

#define DEFINE_HANDLER_BASE(Interface, tag) \
    static HRESULT STDMETHODCALLTYPE tag##_query(Interface *self, REFIID riid, void **object) { \
        if (!object) return E_POINTER; \
        if (IsEqualIID(riid, &IID_IUnknown) || IsEqualIID(riid, &IID_##Interface)) { *object = self; return S_OK; } \
        *object = NULL; \
        return E_NOINTERFACE; \
    } \
    static ULONG STDMETHODCALLTYPE tag##_add_ref(Interface *self) { return 2; } \
    static ULONG STDMETHODCALLTYPE tag##_release(Interface *self) { return 1; }

DEFINE_HANDLER_BASE(ICoreWebView2WebMessageReceivedEventHandler, message)
static HRESULT STDMETHODCALLTYPE message_invoke(ICoreWebView2WebMessageReceivedEventHandler *self,
        ICoreWebView2 *sender, ICoreWebView2WebMessageReceivedEventArgs *arguments) {
    LPWSTR json = NULL;
    if (FAILED(ICoreWebView2WebMessageReceivedEventArgs_get_WebMessageAsJson(arguments, &json)) || !json) return S_OK;
    /* Commands may open modal dialogs, which must not run inside a WebView2 callback. Defer them. */
    wchar_t *copy = _wcsdup(json);
    CoTaskMemFree(json);
    if (copy && !PostMessageW(g_window, WM_DD_COMMAND, 0, (LPARAM)copy)) free(copy);
    return S_OK;
}
static ICoreWebView2WebMessageReceivedEventHandlerVtbl message_table = {
    message_query, message_add_ref, message_release, message_invoke };
static ICoreWebView2WebMessageReceivedEventHandler message_handler = { &message_table };

DEFINE_HANDLER_BASE(ICoreWebView2NavigationStartingEventHandler, navigation)
static HRESULT STDMETHODCALLTYPE navigation_invoke(ICoreWebView2NavigationStartingEventHandler *self,
        ICoreWebView2 *sender, ICoreWebView2NavigationStartingEventArgs *arguments) {
    LPWSTR uri = NULL;
    if (FAILED(ICoreWebView2NavigationStartingEventArgs_get_Uri(arguments, &uri)) || !uri) return S_OK;
    if (_wcsnicmp(uri, UI_ORIGIN, wcslen(UI_ORIGIN))) {
        /* The interface never leaves its own origin; real links open in the default browser. */
        ICoreWebView2NavigationStartingEventArgs_put_Cancel(arguments, TRUE);
        open_external(uri);
    }
    CoTaskMemFree(uri);
    return S_OK;
}
static ICoreWebView2NavigationStartingEventHandlerVtbl navigation_table = {
    navigation_query, navigation_add_ref, navigation_release, navigation_invoke };
static ICoreWebView2NavigationStartingEventHandler navigation_handler = { &navigation_table };

DEFINE_HANDLER_BASE(ICoreWebView2NewWindowRequestedEventHandler, popup)
static HRESULT STDMETHODCALLTYPE popup_invoke(ICoreWebView2NewWindowRequestedEventHandler *self,
        ICoreWebView2 *sender, ICoreWebView2NewWindowRequestedEventArgs *arguments) {
    LPWSTR uri = NULL;
    ICoreWebView2NewWindowRequestedEventArgs_put_Handled(arguments, TRUE);
    if (SUCCEEDED(ICoreWebView2NewWindowRequestedEventArgs_get_Uri(arguments, &uri)) && uri) {
        open_external(uri);
        CoTaskMemFree(uri);
    }
    return S_OK;
}
static ICoreWebView2NewWindowRequestedEventHandlerVtbl popup_table = {
    popup_query, popup_add_ref, popup_release, popup_invoke };
static ICoreWebView2NewWindowRequestedEventHandler popup_handler = { &popup_table };

static void configure_view(void) {
    ICoreWebView2Settings *settings = NULL;
    if (SUCCEEDED(ICoreWebView2_get_Settings(g_view, &settings)) && settings) {
        ICoreWebView2Settings_put_AreDevToolsEnabled(settings, g_developer);
        ICoreWebView2Settings_put_AreDefaultContextMenusEnabled(settings, g_developer);
        ICoreWebView2Settings_put_IsStatusBarEnabled(settings, FALSE);
        ICoreWebView2Settings_put_IsZoomControlEnabled(settings, FALSE);
        ICoreWebView2Settings3 *settings3 = NULL;
        if (SUCCEEDED(ICoreWebView2Settings_QueryInterface(settings, &IID_ICoreWebView2Settings3, (void **)&settings3)) && settings3) {
            ICoreWebView2Settings3_put_AreBrowserAcceleratorKeysEnabled(settings3, g_developer);
            ICoreWebView2Settings3_Release(settings3);
        }
        ICoreWebView2Settings4 *settings4 = NULL;
        if (SUCCEEDED(ICoreWebView2Settings_QueryInterface(settings, &IID_ICoreWebView2Settings4, (void **)&settings4)) && settings4) {
            ICoreWebView2Settings4_put_IsGeneralAutofillEnabled(settings4, FALSE);
            ICoreWebView2Settings4_Release(settings4);
        }
        ICoreWebView2Settings5 *settings5 = NULL;
        if (SUCCEEDED(ICoreWebView2Settings_QueryInterface(settings, &IID_ICoreWebView2Settings5, (void **)&settings5)) && settings5) {
            ICoreWebView2Settings5_put_IsPinchZoomEnabled(settings5, FALSE);
            ICoreWebView2Settings5_Release(settings5);
        }
        ICoreWebView2Settings6 *settings6 = NULL;
        if (SUCCEEDED(ICoreWebView2Settings_QueryInterface(settings, &IID_ICoreWebView2Settings6, (void **)&settings6)) && settings6) {
            ICoreWebView2Settings6_put_IsSwipeNavigationEnabled(settings6, FALSE);
            ICoreWebView2Settings6_Release(settings6);
        }
        ICoreWebView2Settings_Release(settings);
    }
    EventRegistrationToken token;
    ICoreWebView2_add_WebMessageReceived(g_view, &message_handler, &token);
    ICoreWebView2_add_NavigationStarting(g_view, &navigation_handler, &token);
    ICoreWebView2_add_NewWindowRequested(g_view, &popup_handler, &token);
    ICoreWebView2_3 *view3 = NULL;
    if (SUCCEEDED(ICoreWebView2_QueryInterface(g_view, &IID_ICoreWebView2_3, (void **)&view3)) && view3) {
        ICoreWebView2_3_SetVirtualHostNameToFolderMapping(view3, UI_HOST, g_ui_dir,
            COREWEBVIEW2_HOST_RESOURCE_ACCESS_KIND_DENY_CORS);
        ICoreWebView2_3_Release(view3);
    }
}

DEFINE_HANDLER_BASE(ICoreWebView2CreateCoreWebView2ControllerCompletedHandler, controller)
static HRESULT STDMETHODCALLTYPE controller_invoke(ICoreWebView2CreateCoreWebView2ControllerCompletedHandler *self,
        HRESULT result, ICoreWebView2Controller *created) {
    if (FAILED(result) || !created) {
        MessageBoxW(g_window, L"The interface could not be created. Restart Delta Downloader; if the problem "
            L"continues, repair the Microsoft Edge WebView2 Runtime from Windows Settings > Apps.",
            L"Delta Downloader", MB_OK | MB_ICONERROR);
        DestroyWindow(g_window);
        return S_OK;
    }
    g_controller = created;
    ICoreWebView2Controller_AddRef(g_controller);
    if (FAILED(ICoreWebView2Controller_get_CoreWebView2(g_controller, &g_view)) || !g_view) {
        DestroyWindow(g_window);
        return S_OK;
    }
    configure_view();
    /* The interface is unpacked fresh on every launch; never let a cached copy of an older
       build's script answer instead. */
    ICoreWebView2_CallDevToolsProtocolMethod(g_view, L"Network.enable", L"{}", NULL);
    ICoreWebView2_CallDevToolsProtocolMethod(g_view, L"Network.setCacheDisabled", L"{\"cacheDisabled\":true}", NULL);
    resize_view();
    ICoreWebView2Controller_put_IsVisible(g_controller, TRUE);
    ICoreWebView2_Navigate(g_view, UI_ORIGIN L"index.html");
    g_page_ready = 1;
    if (GetForegroundWindow() == g_window) {
        ICoreWebView2Controller_MoveFocus(g_controller, COREWEBVIEW2_MOVE_FOCUS_REASON_PROGRAMMATIC);
    }
    return S_OK;
}
static ICoreWebView2CreateCoreWebView2ControllerCompletedHandlerVtbl controller_table = {
    controller_query, controller_add_ref, controller_release, controller_invoke };
static ICoreWebView2CreateCoreWebView2ControllerCompletedHandler controller_handler = { &controller_table };

DEFINE_HANDLER_BASE(ICoreWebView2CreateCoreWebView2EnvironmentCompletedHandler, environment)
static HRESULT STDMETHODCALLTYPE environment_invoke(ICoreWebView2CreateCoreWebView2EnvironmentCompletedHandler *self,
        HRESULT result, ICoreWebView2Environment *created) {
    if (FAILED(result) || !created) {
        MessageBoxW(g_window, L"Delta Downloader needs the Microsoft Edge WebView2 Runtime to draw its interface.\n\n"
            L"It is part of Windows 11. On Windows 10, install \"WebView2 Runtime\" from Microsoft and start Delta again.",
            L"Delta Downloader", MB_OK | MB_ICONERROR);
        DestroyWindow(g_window);
        return S_OK;
    }
    g_environment = created;
    ICoreWebView2Environment_AddRef(g_environment);
    ICoreWebView2Environment_CreateCoreWebView2Controller(g_environment, g_window, &controller_handler);
    return S_OK;
}
static ICoreWebView2CreateCoreWebView2EnvironmentCompletedHandlerVtbl environment_table = {
    environment_query, environment_add_ref, environment_release, environment_invoke };
static ICoreWebView2CreateCoreWebView2EnvironmentCompletedHandler environment_handler = { &environment_table };

static int start_webview(void) {
    HMODULE loader = load_webview_loader();
    if (!loader) return 0;
    CreateEnvironmentFunction create = (CreateEnvironmentFunction)(void *)GetProcAddress(loader, "CreateCoreWebView2EnvironmentWithOptions");
    if (!create) return 0;
    wchar_t user_data[DD_PATH_LEN];
    join(user_data, g_state_dir, L"webview");
    return SUCCEEDED(create(NULL, user_data, NULL, &environment_handler));
}

/* ------------------------------------------------------------ window */

static void save_placement(void) {
    WINDOWPLACEMENT placement = { .length = sizeof(placement) };
    if (!GetWindowPlacement(g_window, &placement)) return;
    wchar_t path[DD_PATH_LEN];
    join(path, g_state_dir, L"window.dat");
    write_file(path, &placement, sizeof(placement));
}

static int load_placement(WINDOWPLACEMENT *placement) {
    wchar_t path[DD_PATH_LEN];
    join(path, g_state_dir, L"window.dat");
    HANDLE file = CreateFileW(path, GENERIC_READ, FILE_SHARE_READ, NULL, OPEN_EXISTING, 0, NULL);
    if (file == INVALID_HANDLE_VALUE) return 0;
    DWORD received = 0;
    int ok = ReadFile(file, placement, sizeof(*placement), &received, NULL) && received == sizeof(*placement)
        && placement->length == sizeof(*placement);
    CloseHandle(file);
    if (!ok) return 0;
    /* Ignore a saved position that is no longer on any monitor. */
    if (!MonitorFromRect(&placement->rcNormalPosition, MONITOR_DEFAULTTONULL)) return 0;
    if (placement->showCmd == SW_SHOWMINIMIZED) placement->showCmd = SW_SHOWNORMAL;
    return 1;
}

/* Drives the engine and reports overall progress to the UI thread for the taskbar button. */
static DWORD WINAPI tick_worker(void *unused) {
    DDCounts previous;
    ZeroMemory(&previous, sizeof(previous));
    int primed = 0;
    LPARAM last_report = -1;
    while (WaitForSingleObject(g_tick_stop, 250) == WAIT_TIMEOUT) {
        dd_tick();
        DDCounts counts;
        dd_get_counts(&counts);
        WPARAM progress = NO_PROGRESS;
        LPARAM flags = 0;
        if (counts.active) {
            if (counts.active_total > 0) progress = (WPARAM)(counts.active_done * 1000 / counts.active_total);
            else flags |= ACTIVITY_UNKNOWN_SIZE;
            if (counts.waiting == counts.active) flags |= ACTIVITY_STALLED;
        }
        LPARAM report = (LPARAM)((progress << 4) | (WPARAM)flags);
        if (primed && counts.completed > previous.completed) flags |= ACTIVITY_FINISHED;
        if (primed && counts.failed > previous.failed) flags |= ACTIVITY_FAILED;
        if (report != last_report || (flags & (ACTIVITY_FINISHED | ACTIVITY_FAILED))) {
            last_report = report;
            if (g_window) PostMessageW(g_window, WM_DD_ACTIVITY, progress, flags);
        }
        previous = counts;
        primed = 1;
    }
    return 0;
}

/* Shows overall progress on the taskbar button and flashes it when something finished or
   failed while the window is in the background. */
static void show_activity(WPARAM progress, LPARAM flags) {
    if (!g_taskbar) {
        if (FAILED(CoCreateInstance(&CLSID_TaskbarList, NULL, CLSCTX_INPROC_SERVER, &IID_ITaskbarList3, (void **)&g_taskbar)) || !g_taskbar) return;
        ITaskbarList3_HrInit(g_taskbar);
    }
    if (flags & ACTIVITY_UNKNOWN_SIZE) ITaskbarList3_SetProgressState(g_taskbar, g_window, TBPF_INDETERMINATE);
    else if (progress == NO_PROGRESS) ITaskbarList3_SetProgressState(g_taskbar, g_window, TBPF_NOPROGRESS);
    else {
        ITaskbarList3_SetProgressState(g_taskbar, g_window, (flags & ACTIVITY_STALLED) ? TBPF_PAUSED : TBPF_NORMAL);
        ITaskbarList3_SetProgressValue(g_taskbar, g_window, (ULONGLONG)progress, 1000);
    }
    if (flags & (ACTIVITY_FINISHED | ACTIVITY_FAILED)) {
        /* A minimised page polls slowly; tell it now so the list is current when it returns. */
        host_post_event(_wcsdup(L"{\"event\":\"refresh\"}"));
        if (GetForegroundWindow() != g_window) {
            FLASHWINFO flash = { sizeof(flash), g_window, FLASHW_TRAY | FLASHW_TIMERNOFG, 3, 0 };
            FlashWindowEx(&flash);
        }
    }
}

static LRESULT CALLBACK window_procedure(HWND window, UINT message, WPARAM wparam, LPARAM lparam) {
    switch (message) {
    case WM_SIZE:
        if (g_controller) {
            ICoreWebView2Controller_put_IsVisible(g_controller, wparam != SIZE_MINIMIZED);
            if (wparam != SIZE_MINIMIZED) resize_view();
        }
        return 0;
    case WM_MOVE:
    case WM_MOVING:
        if (g_controller) ICoreWebView2Controller_NotifyParentWindowPositionChanged(g_controller);
        break;
    case WM_SETFOCUS:
        if (g_controller) ICoreWebView2Controller_MoveFocus(g_controller, COREWEBVIEW2_MOVE_FOCUS_REASON_PROGRAMMATIC);
        return 0;
    case WM_GETMINMAXINFO: {
        MINMAXINFO *limits = (MINMAXINFO *)lparam;
        UINT dpi = GetDpiForWindow(window);
        limits->ptMinTrackSize.x = MulDiv(900, (int)dpi, 96);
        limits->ptMinTrackSize.y = MulDiv(600, (int)dpi, 96);
        return 0;
    }
    case WM_DPICHANGED: {
        const RECT *suggested = (const RECT *)lparam;
        SetWindowPos(window, NULL, suggested->left, suggested->top, suggested->right - suggested->left,
            suggested->bottom - suggested->top, SWP_NOZORDER | SWP_NOACTIVATE);
        return 0;
    }
    case WM_DD_COMMAND: {
        wchar_t *request = (wchar_t *)lparam;
        wchar_t *reply = bridge_handle(window, request);
        free(request);
        if (reply && g_view) ICoreWebView2_PostWebMessageAsJson(g_view, reply);
        free(reply);
        return 0;
    }
    case WM_DD_EVENT: {
        wchar_t *event = (wchar_t *)lparam;
        if (event && g_view && g_page_ready) ICoreWebView2_PostWebMessageAsJson(g_view, event);
        free(event);
        return 0;
    }
    case WM_DD_ACTIVITY:
        show_activity(wparam, lparam);
        return 0;
    case WM_COPYDATA: {
        const COPYDATASTRUCT *data = (const COPYDATASTRUCT *)lparam;
        if (data && data->dwData == DD_REQUEST_COPYDATA) {
            /* A browser request from the native-messaging host: NUL-terminated UTF-16 JSON, validated again by
               the bridge. Any process can send this message, so nothing in it is trusted. */
            if (!data->lpData || data->cbData < 2 * sizeof(wchar_t) || data->cbData > DD_REQUEST_COPY_MAX
                || data->cbData % sizeof(wchar_t)) return DD_REQUEST_INVALID;
            size_t count = data->cbData / sizeof(wchar_t);
            const wchar_t *source = data->lpData;
            if (source[count - 1] || wmemchr(source, 0, count - 1)) return DD_REQUEST_INVALID;
            wchar_t *text = malloc(data->cbData);
            if (!text) return DD_REQUEST_REFUSED;
            wmemcpy(text, source, count);
            LRESULT outcome = bridge_external_request(window, text);
            free(text);
            return outcome;
        }
        if (!data || data->dwData != COPYDATA_ADD || !data->lpData || data->cbData < sizeof(wchar_t)
            || data->cbData > DD_URL_LEN * sizeof(wchar_t)) return 0;
        wchar_t text[DD_URL_LEN];
        size_t count = data->cbData / sizeof(wchar_t);
        wmemcpy(text, data->lpData, count);
        text[count - 1] = 0;
        return bridge_external_add(window, text) ? 1 : 2;
    }
    case WM_CLIPBOARDUPDATE:
        host_post_event(bridge_clipboard_event(window));
        return 0;
    case WM_CLOSE:
        save_placement();
        DestroyWindow(window);
        return 0;
    case WM_DESTROY:
        RemoveClipboardFormatListener(window);
        if (g_controller) {
            ICoreWebView2Controller_Close(g_controller);
            if (g_view) { ICoreWebView2_Release(g_view); g_view = NULL; }
            ICoreWebView2Controller_Release(g_controller);
            g_controller = NULL;
        }
        if (g_environment) { ICoreWebView2Environment_Release(g_environment); g_environment = NULL; }
        if (g_taskbar) { ITaskbarList3_Release(g_taskbar); g_taskbar = NULL; }
        g_window = NULL;
        PostQuitMessage(0);
        return 0;
    }
    return DefWindowProcW(window, message, wparam, lparam);
}

int host_run(HINSTANCE instance, int show, const wchar_t *state_dir, const wchar_t *class_name) {
    g_instance = instance;
    wcsncpy(g_state_dir, state_dir, DD_PATH_LEN - 1);
    wchar_t developer[8];
    g_developer = GetEnvironmentVariableW(L"DELTA_DEVTOOLS", developer, 8) > 0 && developer[0] != L'0';
    if (FAILED(CoInitializeEx(NULL, COINIT_APARTMENTTHREADED))) return 1;
    if (!locate_interface()) {
        MessageBoxW(NULL, L"The interface files are missing from this build.", L"Delta Downloader", MB_OK | MB_ICONERROR);
        CoUninitialize();
        return 1;
    }
    DDSettings settings;
    dd_get_settings(&settings);
    /* The window frame wears the theme's own colours (the same values as THEMES in the interface script). */
    COLORREF canvas = RGB(0x07, 0x14, 0x26), caption_text = RGB(0xE4, 0xEE, 0xFC);
    if (!wcscmp(settings.theme, L"caramella")) { canvas = RGB(0xFF, 0xE2, 0xF7); caption_text = RGB(0x35, 0x11, 0x49); }
    else if (!wcscmp(settings.theme, L"grid")) { canvas = RGB(0xFF, 0xFF, 0xFF); caption_text = RGB(0x0B, 0x0B, 0x0C); }
    else if (!wcscmp(settings.theme, L"ocean")) { canvas = RGB(0x18, 0x11, 0x1D); caption_text = RGB(0xFB, 0xEE, 0xF6); }
    int light = canvas == RGB(0xFF, 0xE2, 0xF7) || canvas == RGB(0xFF, 0xFF, 0xFF);
    g_background = CreateSolidBrush(canvas);
    WNDCLASSEXW window_class = { .cbSize = sizeof(window_class), .lpfnWndProc = window_procedure, .hInstance = instance,
        .hIcon = LoadIconW(instance, MAKEINTRESOURCEW(1)), .hIconSm = LoadIconW(instance, MAKEINTRESOURCEW(1)),
        .hCursor = LoadCursorW(NULL, (LPCWSTR)IDC_ARROW), .hbrBackground = g_background,
        .lpszClassName = class_name };
    if (!RegisterClassExW(&window_class)) { CoUninitialize(); return 1; }
    g_window = CreateWindowExW(0, window_class.lpszClassName, L"Delta Downloader", WS_OVERLAPPEDWINDOW | WS_CLIPCHILDREN,
        CW_USEDEFAULT, CW_USEDEFAULT, 1280, 820, NULL, NULL, instance, NULL);
    if (!g_window) { CoUninitialize(); return 1; }
    host_set_caption(canvas, caption_text, !light);
    WINDOWPLACEMENT placement;
    if (load_placement(&placement)) SetWindowPlacement(g_window, &placement);
    else {
        UINT dpi = GetDpiForWindow(g_window);
        MONITORINFO monitor = { .cbSize = sizeof(monitor) };
        GetMonitorInfoW(MonitorFromWindow(g_window, MONITOR_DEFAULTTOPRIMARY), &monitor);
        int width = MulDiv(1280, (int)dpi, 96), height = MulDiv(820, (int)dpi, 96);
        int work_width = monitor.rcWork.right - monitor.rcWork.left, work_height = monitor.rcWork.bottom - monitor.rcWork.top;
        if (width > work_width) width = work_width;
        if (height > work_height) height = work_height;
        SetWindowPos(g_window, NULL, monitor.rcWork.left + (work_width - width) / 2,
            monitor.rcWork.top + (work_height - height) / 2, width, height, SWP_NOZORDER | SWP_NOACTIVATE);
        ShowWindow(g_window, show);
    }
    UpdateWindow(g_window);
    AddClipboardFormatListener(g_window);
    if (!start_webview()) {
        MessageBoxW(g_window, L"Delta Downloader could not load its interface runtime (WebView2Loader.dll).",
            L"Delta Downloader", MB_OK | MB_ICONERROR);
        DestroyWindow(g_window);
    }
    g_tick_stop = CreateEventW(NULL, TRUE, FALSE, NULL);
    g_tick_thread = g_tick_stop ? CreateThread(NULL, 0, tick_worker, NULL, 0, NULL) : NULL;
    MSG message;
    while (GetMessageW(&message, NULL, 0, 0) > 0) {
        TranslateMessage(&message);
        DispatchMessageW(&message);
    }
    if (g_tick_stop) SetEvent(g_tick_stop);
    if (g_tick_thread) { WaitForSingleObject(g_tick_thread, INFINITE); CloseHandle(g_tick_thread); }
    if (g_tick_stop) CloseHandle(g_tick_stop);
    if (g_background) DeleteObject(g_background);
    CoUninitialize();
    return (int)message.wParam;
}
