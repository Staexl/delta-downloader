#include "bridge.h"
#include <shellapi.h>
#include <stdio.h>
#include <stdlib.h>
#include <wchar.h>
#include <io.h>
#include <fcntl.h>
#include <string.h>

static int send_to_running(const wchar_t *text);

/* Window class and single-instance mutex names. Test runs set DELTA_INSTANCE_TAG so their
   instance can never be mistaken for, or hand links to, the owner's running Delta. */
static wchar_t g_window_class[80] = L"DeltaDownloaderWindow";
static wchar_t g_mutex_name[96] = L"Local\\DeltaDownloader.Instance.v1";

static void name_instance(void) {
    wchar_t tag[24];
    DWORD length = GetEnvironmentVariableW(L"DELTA_INSTANCE_TAG", tag, 24);
    if (!length || length >= 24) return;
    for (wchar_t *c = tag; *c; ++c) {
        int plain = (*c >= L'0' && *c <= L'9') || (*c >= L'A' && *c <= L'Z') || (*c >= L'a' && *c <= L'z');
        if (!plain) *c = L'_';
    }
    swprintf(g_window_class, 80, L"DeltaDownloaderWindow.%ls", tag);
    swprintf(g_mutex_name, 96, L"Local\\DeltaDownloader.Instance.v1.%ls", tag);
}

#include "open_argument.h"
#include "request.h"
#include "ytdlp.h"

/* Chrome/Edge native messaging host (protocol v2, docs\GRABBERS_2.1.md sections 1 and 2): one framed JSON request
   on stdin, one reply on stdout. Chrome starts it with only the extension origin (and --parent-window); tests may
   add "--state <folder>", which is passed on to an instance this host has to start, so it never touches the
   owner's real data. Links and cookies never go on a command line: a running Delta gets the request through
   WM_COPYDATA, and a Delta this host starts gets it the same way once its window is up. */
enum { HOST_INVALID, HOST_ADDED, HOST_STARTED, HOST_PONG, HOST_REFUSED, HOST_NEEDS_TOOL, HOST_NEEDS_FFMPEG, HOST_UNRESPONSIVE, HOST_NOT_STARTED };

static const struct { const char *code, *message; } HOST_REPLIES[] = {
    [HOST_INVALID] = { "invalid", "Delta can't use this link." },
    [HOST_ADDED] = { "added", "Sent to Delta." },
    [HOST_STARTED] = { "started", "Delta opened with your download." },
    [HOST_PONG] = { "pong", "Delta " DD_VERSION_TEXT },
    [HOST_REFUSED] = { "refused", "Delta could not add this download." },
    [HOST_NEEDS_TOOL] = { "needs-tool", "Video pages need yt-dlp. Install it with: winget install yt-dlp.yt-dlp" },
    [HOST_NEEDS_FFMPEG] = { "needs-tool", "MP3 needs ffmpeg. Install it with: winget install Gyan.FFmpeg" },
    [HOST_UNRESPONSIVE] = { "unresponsive", "Delta is open but not answering. Try again in a moment." },
    [HOST_NOT_STARTED] = { "not-started", "Delta could not be started. Open it once from its own folder." },
};

/* Whether yt-dlp and ffmpeg are installed, for the ping reply (docs\GRABBERS_2.1.md section 4.2). Lookups only:
   the ping never starts a program. */
static void ping_tools(int *ytdlp, int *ffmpeg) {
    YtTools tools;
    ytdlp_tools(&tools, 0);
    *ytdlp = tools.ytdlp_found;
    *ffmpeg = tools.ffmpeg_found;
}

static int state_argument_ok(const wchar_t *state) {
    size_t length = wcslen(state);
    return length && length < DD_PATH_LEN && !wcschr(state, L'"') && state[length - 1] != L'\\';
}

/* Starts Delta with no link on its command line (only the test's --state) and waits up to 20 s for its window. */
static HWND start_delta(const wchar_t *state) {
    wchar_t exe[DD_PATH_LEN], command[2 * DD_PATH_LEN + 32];
    DWORD length = GetModuleFileNameW(NULL, exe, DD_PATH_LEN);
    if (!length || length >= DD_PATH_LEN) return NULL;
    /* state holds no quote and does not end in a backslash, so it cannot end the quoted argument early. */
    int written = state ? swprintf(command, sizeof(command) / sizeof(*command), L"\"%ls\" --state \"%ls\"", exe, state)
        : swprintf(command, sizeof(command) / sizeof(*command), L"\"%ls\"", exe);
    STARTUPINFOW si = { .cb = sizeof(si) };
    PROCESS_INFORMATION pi = {0};
    if (written <= 0 || !CreateProcessW(exe, command, NULL, NULL, FALSE, CREATE_NO_WINDOW, NULL, NULL, &si, &pi)) return NULL;
    CloseHandle(pi.hThread);
    AllowSetForegroundWindow(pi.dwProcessId);
    HWND window = NULL;
    for (int i = 0; i < 200 && !window; ++i) {
        window = FindWindowW(g_window_class, NULL);
        /* The new process quits early when another Delta got there first; that one's window then counts. */
        if (!window && WaitForSingleObject(pi.hProcess, 100) == WAIT_OBJECT_0) { window = FindWindowW(g_window_class, NULL); break; }
    }
    CloseHandle(pi.hProcess);
    return window;
}

/* Hands a validated request to the running Delta, or starts one first. */
static int deliver_request(const DDRequest *request, const wchar_t *state) {
    wchar_t *payload = request_serialize(request);
    if (!payload) return HOST_REFUSED;
    size_t bytes = (wcslen(payload) + 1) * sizeof(wchar_t);
    if (bytes > DD_REQUEST_COPY_MAX) { free(payload); return HOST_INVALID; }
    HWND window = FindWindowW(g_window_class, NULL);
    int started = !window;
    if (started && !(window = start_delta(state))) { free(payload); return HOST_NOT_STARTED; }
    COPYDATASTRUCT data = { .dwData = DD_REQUEST_COPYDATA, .cbData = (DWORD)bytes, .lpData = payload };
    DWORD_PTR result = 0;
    int outcome;
    if (!SendMessageTimeoutW(window, WM_COPYDATA, 0, (LPARAM)&data, SMTO_ABORTIFHUNG, 5000, &result)) outcome = HOST_UNRESPONSIVE;
    else if (result == DD_REQUEST_ADDED) outcome = started ? HOST_STARTED : HOST_ADDED;
    else if (result == DD_REQUEST_INVALID) outcome = HOST_INVALID;
    else if (result == DD_REQUEST_NEEDS_TOOL) outcome = HOST_NEEDS_TOOL;
    else if (result == DD_REQUEST_NEEDS_FFMPEG) outcome = HOST_NEEDS_FFMPEG;
    else outcome = HOST_REFUSED;   /* 2, or 0 from a build that does not know this hand-off */
    free(payload);
    /* A download Chrome handed over by itself must not pull Delta in front of the page, except a torrent:
       it waits for the user to choose its files. */
    int torrent = request->kind == DD_REQUEST_TORRENT_FILE || !_wcsnicmp(request->url, L"magnet:", 7);
    if ((outcome == HOST_ADDED || outcome == HOST_STARTED) && (request->source != DD_SOURCE_CAPTURE || torrent)) {
        if (IsIconic(window)) ShowWindow(window, SW_RESTORE);
        SetForegroundWindow(window);
    }
    return outcome;
}

static void write_reply(const char *text) {
    uint32_t length = (uint32_t)strlen(text);
    fwrite(&length, 1, 4, stdout);
    fwrite(text, 1, length, stdout);
    fflush(stdout);
}

static int native_host(int argc, wchar_t **argv) {
    uint32_t length = 0;
    char *data = NULL;
    const wchar_t *state = NULL;
    int outcome = HOST_INVALID, state_ok = 1;
    DDRequest request;
    ZeroMemory(&request, sizeof(request));
    _setmode(_fileno(stdin), _O_BINARY);
    _setmode(_fileno(stdout), _O_BINARY);
    for (int i = 1; i < argc; ++i) if (!wcscmp(argv[i], L"--state")) { state = i + 1 < argc ? argv[i + 1] : L""; state_ok = state_argument_ok(state); }
    /* A bad frame length is answered too (without reading the body) so the extension shows a reason. */
    if (fread(&length, 1, 4, stdin) == 4 && length && length <= DD_REQUEST_FRAME_MAX && state_ok && (data = malloc(length)) != NULL
        && fread(data, 1, length, stdin) == length && request_parse_utf8(data, length, &request)) {
        outcome = request.action == DD_ACTION_PING ? HOST_PONG : deliver_request(&request, state);
    }
    free(data);
    char reply[512];
    if (outcome == HOST_PONG) {
        int ytdlp, ffmpeg;
        ping_tools(&ytdlp, &ffmpeg);
        snprintf(reply, sizeof(reply), "{\"ok\":true,\"code\":\"pong\",\"message\":\"%s\",\"version\":\"" DD_VERSION_TEXT "\","
            "\"running\":%s,\"tools\":{\"ytdlp\":%s,\"ffmpeg\":%s}}", HOST_REPLIES[HOST_PONG].message,
            FindWindowW(g_window_class, NULL) ? "true" : "false", ytdlp ? "true" : "false", ffmpeg ? "true" : "false");
    } else {
        int ok = outcome == HOST_ADDED || outcome == HOST_STARTED;
        snprintf(reply, sizeof(reply), "{\"ok\":%s,\"code\":\"%s\",\"message\":\"%s\"}", ok ? "true" : "false",
            HOST_REPLIES[outcome].code, HOST_REPLIES[outcome].message);
    }
    request_free(&request);
    write_reply(reply);
    return outcome == HOST_ADDED || outcome == HOST_STARTED || outcome == HOST_PONG ? 0 : 1;
}

/* Hands a link to the running instance. Returns 0 when there is none, 1 on success, 2 when it refused the link,
   -1 when a window exists but did not take the message (busy or hung). */
static int send_to_running(const wchar_t *text) {
    HWND window = FindWindowW(g_window_class, NULL);
    if (!window) return 0;
    if (text) {
        COPYDATASTRUCT data = { .dwData = 0x44444c54, .cbData = (DWORD)((wcslen(text) + 1) * sizeof(wchar_t)), .lpData = (void *)text };
        DWORD_PTR result;
        if (!SendMessageTimeoutW(window, WM_COPYDATA, 0, (LPARAM)&data, SMTO_ABORTIFHUNG, 5000, &result) || !result) return -1;
        if (result == 2) return 2;
    }
    ShowWindow(window, SW_RESTORE);
    SetForegroundWindow(window);
    return 1;
}

/* What the command line asks to download: "--add X", or a bare link / magnet / .torrent path
 * (the form Windows uses when Delta is the handler for magnet links or torrent files). */
static const wchar_t *download_target(const wchar_t *text, wchar_t *absolute);
static const wchar_t *requested_download(int argc, wchar_t **argv, wchar_t *absolute) {
    const wchar_t *text = NULL;
    if (argc > 2 && !wcscmp(argv[1], L"--add")) text = argv[2];
    else if (argc > 1 && wcsncmp(argv[1], L"--", 2)) text = argv[1];
    return download_target(text, absolute);
}

/* The text to add: a .torrent path becomes a full path, anything else is passed as it is. */
static const wchar_t *download_target(const wchar_t *text, wchar_t *absolute) {
    if (!text || !*text || wcslen(text) >= DD_URL_LEN) return NULL;
    size_t length = wcslen(text);
    int torrent_file = length > 8 && !_wcsicmp(text + length - 8, L".torrent") && _wcsnicmp(text, L"http", 4);
    if (torrent_file) {
        /* The running instance may have another working folder, so pass a full path. */
        DWORD written = GetFullPathNameW(text, DD_PATH_LEN, absolute, NULL);
        if (written && written < DD_PATH_LEN) return absolute;
    }
    return text;
}

int wmain(int argc, wchar_t **argv) {
    wchar_t state_dir[DD_PATH_LEN], error[DD_ERROR_LEN], absolute[DD_PATH_LEN];
    HANDLE mutex;
    int result;
    name_instance();
    if (argc > 1 && (!wcscmp(argv[1], L"--native-host") || !wcsncmp(argv[1], L"chrome-extension://", 19))) return native_host(argc, argv);
    if (argc > 1 && !wcscmp(argv[1], L"--version")) {
        puts("Delta Downloader " DD_VERSION_TEXT " | Native C engine with HTTP, mirrors and BitTorrent | WebView2 interface");
        return 0;
    }
    /* "--open <link>": protocol/file handler mode. The link comes from the raw command line and nothing else
       in it is parsed as an option (see open_argument.h), so the default state folder is always used. */
    int open_mode = argc > 1 && !wcscmp(argv[1], L"--open");
    wchar_t opened[DD_URL_LEN];
    const wchar_t *download;
    if (open_mode) {
        if (!open_argument_parse(GetCommandLineW(), opened, DD_URL_LEN)) return 1;
        download = download_target(opened, absolute);
        if (!download) return 1;
    } else download = requested_download(argc, argv, absolute);
    if (send_to_running(download) > 0) return 0;
    mutex = CreateMutexW(NULL, TRUE, g_mutex_name);
    if (mutex && GetLastError() == ERROR_ALREADY_EXISTS) {
        for (int i = 0; i < 40; ++i) { Sleep(100); if (send_to_running(download) > 0) { CloseHandle(mutex); return 0; } }
        MessageBoxW(NULL, L"Delta Downloader is starting or busy. Please try again in a moment.", L"Delta Downloader", MB_OK | MB_ICONINFORMATION);
        CloseHandle(mutex); return 1;
    }
    DWORD n = GetEnvironmentVariableW(L"LOCALAPPDATA", state_dir, DD_PATH_LEN);
    if (!n || n + 18 >= DD_PATH_LEN) { if (mutex) CloseHandle(mutex); return 1; }
    wcscat(state_dir, L"\\DeltaDownloader");
    for (int i = 1; !open_mode && i + 1 < argc; ++i) if (!wcscmp(argv[i], L"--state")) { wcsncpy(state_dir, argv[i + 1], DD_PATH_LEN - 1); state_dir[DD_PATH_LEN - 1] = 0; }
    if (!dd_init(state_dir)) {
        MessageBoxW(NULL, L"Unable to open the download database. Check the state folder is writable.", L"Delta Downloader", MB_OK | MB_ICONERROR);
        if (mutex) CloseHandle(mutex);
        return 1;
    }
    if (download && !bridge_add_text(download, error, DD_ERROR_LEN)) MessageBoxW(NULL, error, L"Could not add download", MB_OK | MB_ICONWARNING);
    result = host_run(GetModuleHandleW(NULL), SW_SHOWDEFAULT, state_dir, g_window_class);
    dd_shutdown();
    if (mutex) { ReleaseMutex(mutex); CloseHandle(mutex); }
    return result;
}
