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

#include "native_json.h"
#include "open_argument.h"

/* Chrome/Edge native messaging host: one framed JSON request {"url":"..."} on stdin, one reply on stdout.
   Chrome starts it with only the extension origin (and --parent-window); tests may add "--state <folder>",
   which is passed on to an instance this host has to start, so it never touches the owner's real data. */
enum { HOST_INVALID, HOST_DELIVERED, HOST_REFUSED, HOST_STARTED, HOST_UNRESPONSIVE, HOST_NOT_STARTED };

static int state_argument_ok(const wchar_t *state) {
    size_t length = wcslen(state);
    return length && length < DD_PATH_LEN && !wcschr(state, L'"') && state[length - 1] != L'\\';
}

static int native_host(int argc, wchar_t **argv) {
    uint32_t length = 0;
    char *data = NULL;
    wchar_t url[DD_URL_LEN], exe[DD_PATH_LEN], command[DD_URL_LEN + 2 * DD_PATH_LEN + 96];
    const wchar_t *state = NULL;
    int outcome = HOST_INVALID, state_ok = 1;
    _setmode(_fileno(stdin), _O_BINARY);
    _setmode(_fileno(stdout), _O_BINARY);
    for (int i = 1; i < argc; ++i) if (!wcscmp(argv[i], L"--state")) { state = i + 1 < argc ? argv[i + 1] : L""; state_ok = state_argument_ok(state); }
    /* A bad frame length is answered too (without reading the body) so the extension shows a reason. */
    if (fread(&length, 1, 4, stdin) == 4 && length && length <= 65536 && state_ok && (data = calloc((size_t)length + 1, 1)) != NULL) {
        if (fread(data, 1, length, stdin) == length && !memchr(data, 0, length) && json_url(data, url, DD_URL_LEN)) {
            int delivery = send_to_running(url);
            if (delivery > 0) {
                outcome = delivery == 1 ? HOST_DELIVERED : HOST_REFUSED;
            } else if (delivery < 0) {
                outcome = HOST_UNRESPONSIVE;   /* a window exists but did not answer: do not start a second app */
            } else {
                STARTUPINFOW si = { .cb = sizeof(si) };
                PROCESS_INFORMATION pi = {0};
                int written;
                GetModuleFileNameW(NULL, exe, DD_PATH_LEN);
                /* url and state hold no quote and no backslash at the end, so neither can end the quoted argument early. */
                if (state) written = swprintf(command, sizeof(command) / sizeof(*command), L"\"%ls\" --add \"%ls\" --state \"%ls\"", exe, url, state);
                else written = swprintf(command, sizeof(command) / sizeof(*command), L"\"%ls\" --add \"%ls\"", exe, url);
                if (written > 0 && CreateProcessW(exe, command, NULL, NULL, FALSE, CREATE_NO_WINDOW, NULL, NULL, &si, &pi)) {
                    CloseHandle(pi.hThread);
                    CloseHandle(pi.hProcess);
                    outcome = HOST_STARTED;
                } else outcome = HOST_NOT_STARTED;
            }
        }
    }
    free(data);
    const char *reply = outcome == HOST_DELIVERED ? "{\"ok\":true,\"message\":\"Sent to Delta.\"}"
        : outcome == HOST_STARTED ? "{\"ok\":true,\"message\":\"Starting Delta. The link will be added when it opens.\"}"
        : outcome == HOST_REFUSED ? "{\"ok\":false,\"message\":\"Delta did not add this link. It may already be in the list.\"}"
        : outcome == HOST_NOT_STARTED ? "{\"ok\":false,\"message\":\"Delta could not be started. Open it once from its own folder.\"}"
        : outcome == HOST_UNRESPONSIVE ? "{\"ok\":false,\"message\":\"Delta is open but not answering. Try again in a moment.\"}"
        : "{\"ok\":false,\"message\":\"Use a valid HTTP, HTTPS or magnet link.\"}";
    length = (uint32_t)strlen(reply);
    fwrite(&length, 1, 4, stdout);
    fwrite(reply, 1, length, stdout);
    fflush(stdout);
    return outcome == HOST_DELIVERED || outcome == HOST_STARTED ? 0 : 1;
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
