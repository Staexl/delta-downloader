/* A stand-in for yt-dlp.exe in tests (yt-dlp itself is not installed here, and tests stay offline).
 *
 * --version: prints DELTA_STUB_VERSION (default 2099.01.01) and appends one byte to the file named
 * by DELTA_STUB_COUNTER, if set. Otherwise it follows the script named by DELTA_STUB_SCRIPT (UTF-8),
 * one command per line; {dir}, {temp}, {url} and {pid} are replaced by the -P folder, the -P temp:
 * folder, the address after "--" and the process id:
 *   out TEXT / err TEXT   print a line on stdout / stderr (UTF-8)
 *   raw TEXT              print without a line end; \r \n \t \\ are escapes
 *   sleep MS
 *   file NAME BYTES       create {dir}\NAME with BYTES bytes (tempfile: in {temp}, like yt-dlp's .part files)
 *   args PATH             write the received arguments (UTF-16LE, each followed by a NUL)
 *   cookies PATH          copy the --cookies file
 *   spawn PATH            start a copy of this program that waits forever, write its process id
 *   spawnpipe PATH        the same, but the copy inherits stdout and stderr
 *   pid PATH              write this process id
 *   close                 close stdout and stderr
 *   flood N               print N [delta] progress lines
 *   long N                print one line of N characters
 *   hang                  wait forever
 *   exit CODE             stop with CODE
 * Without a script it exits with 0. "--stub-hang" waits forever (used by spawn). */
#include <windows.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <wchar.h>

static HANDLE g_out, g_err;
static wchar_t g_dir[1024], g_temp[1024], g_url[4096], g_cookies[1024];

static void put_bytes(HANDLE handle, const char *data, size_t size) {
    DWORD written;
    if (handle && handle != INVALID_HANDLE_VALUE && size) WriteFile(handle, data, (DWORD)size, &written, NULL);
}
static void put_text(HANDLE handle, const wchar_t *text, int newline) {
    int n = WideCharToMultiByte(CP_UTF8, 0, text, -1, NULL, 0, NULL, NULL);
    char *buffer = malloc((size_t)n + 2);
    if (!buffer) return;
    WideCharToMultiByte(CP_UTF8, 0, text, -1, buffer, n, NULL, NULL);
    size_t length = strlen(buffer);
    if (newline) buffer[length++] = '\n';
    put_bytes(handle, buffer, length);
    free(buffer);
}
static void expand(const wchar_t *in, wchar_t *out, size_t count) {
    size_t used = 0;
    wchar_t pid[16];
    swprintf(pid, 16, L"%lu", (unsigned long)GetCurrentProcessId());
    while (*in && used + 1 < count) {
        const wchar_t *value = NULL;
        size_t skip = 0;
        if (!wcsncmp(in, L"{dir}", 5)) { value = g_dir; skip = 5; }
        else if (!wcsncmp(in, L"{temp}", 6)) { value = g_temp; skip = 6; }
        else if (!wcsncmp(in, L"{url}", 5)) { value = g_url; skip = 5; }
        else if (!wcsncmp(in, L"{pid}", 5)) { value = pid; skip = 5; }
        if (value) {
            for (; *value && used + 1 < count; ++value) out[used++] = *value;
            in += skip;
        } else out[used++] = *in++;
    }
    out[used] = 0;
}
static void write_number(const wchar_t *path, unsigned long value) {
    char text[32];
    int n = snprintf(text, sizeof(text), "%lu", value);
    HANDLE file = CreateFileW(path, GENERIC_WRITE, 0, NULL, CREATE_ALWAYS, 0, NULL);
    if (file == INVALID_HANDLE_VALUE) return;
    put_bytes(file, text, (size_t)n);
    CloseHandle(file);
}
static void spawn(const wchar_t *pid_path, int inherit) {
    wchar_t self[MAX_PATH], command[MAX_PATH + 32];
    STARTUPINFOW startup;
    PROCESS_INFORMATION process;
    GetModuleFileNameW(NULL, self, MAX_PATH);
    swprintf(command, MAX_PATH + 32, L"\"%ls\" --stub-hang", self);
    memset(&startup, 0, sizeof(startup));
    startup.cb = sizeof(startup);
    if (inherit) {
        startup.dwFlags = STARTF_USESTDHANDLES;
        startup.hStdOutput = g_out;
        startup.hStdError = g_err;
        startup.hStdInput = GetStdHandle(STD_INPUT_HANDLE);
    }
    if (CreateProcessW(self, command, NULL, NULL, inherit, CREATE_NO_WINDOW, NULL, NULL, &startup, &process)) {
        write_number(pid_path, process.dwProcessId);
        CloseHandle(process.hThread);
        CloseHandle(process.hProcess);
    }
}
/* Escapes first, then the {dir} style names: expanded paths keep their backslashes. */
static void raw(const wchar_t *text) {
    wchar_t *copy = malloc((wcslen(text) + 1) * sizeof(wchar_t)), expanded[8192];
    size_t used = 0;
    if (!copy) return;
    for (const wchar_t *p = text; *p; ++p) {
        if (*p == L'\\' && p[1]) {
            ++p;
            copy[used++] = *p == L'r' ? L'\r' : *p == L'n' ? L'\n' : *p == L't' ? L'\t' : *p;
        } else copy[used++] = *p;
    }
    copy[used] = 0;
    expand(copy, expanded, 8192);
    put_text(g_out, expanded, 0);
    free(copy);
}
static void run_command(const wchar_t *line, int argc, wchar_t **argv) {
    wchar_t text[8192], word[32];
    size_t n = 0;
    while (line[n] && line[n] != L' ' && n < 31) { word[n] = line[n]; ++n; }
    word[n] = 0;
    const wchar_t *rest = line[n] == L' ' ? line + n + 1 : line + n;
    expand(rest, text, 8192);
    if (!wcscmp(word, L"out")) put_text(g_out, text, 1);
    else if (!wcscmp(word, L"err")) put_text(g_err, text, 1);
    else if (!wcscmp(word, L"raw")) raw(rest);
    else if (!wcscmp(word, L"sleep")) Sleep((DWORD)_wtoi(text));
    else if (!wcscmp(word, L"file") || !wcscmp(word, L"tempfile")) {
        wchar_t *space = wcsrchr(text, L' '), path[2048];
        if (!space) return;
        *space = 0;
        long bytes = _wtol(space + 1);
        swprintf(path, 2048, L"%ls\\%ls", word[0] == L't' ? g_temp : g_dir, text);
        HANDLE file = CreateFileW(path, GENERIC_WRITE, 0, NULL, CREATE_ALWAYS, 0, NULL);
        if (file == INVALID_HANDLE_VALUE) return;
        char block[4096];
        memset(block, 'v', sizeof(block));
        while (bytes > 0) {
            size_t part = bytes > (long)sizeof(block) ? sizeof(block) : (size_t)bytes;
            put_bytes(file, block, part);
            bytes -= (long)part;
        }
        CloseHandle(file);
    } else if (!wcscmp(word, L"args")) {
        HANDLE file = CreateFileW(text, GENERIC_WRITE, 0, NULL, CREATE_ALWAYS, 0, NULL);
        if (file == INVALID_HANDLE_VALUE) return;
        for (int i = 1; i < argc; ++i) put_bytes(file, (const char *)argv[i], (wcslen(argv[i]) + 1) * sizeof(wchar_t));
        CloseHandle(file);
    } else if (!wcscmp(word, L"cookies")) CopyFileW(g_cookies, text, FALSE);
    else if (!wcscmp(word, L"spawn")) spawn(text, 0);
    else if (!wcscmp(word, L"spawnpipe")) spawn(text, 1);
    else if (!wcscmp(word, L"pid")) write_number(text, GetCurrentProcessId());
    else if (!wcscmp(word, L"close")) {
        CloseHandle(g_out);
        CloseHandle(g_err);
        g_out = g_err = NULL;
        SetStdHandle(STD_OUTPUT_HANDLE, NULL);
        SetStdHandle(STD_ERROR_HANDLE, NULL);
    } else if (!wcscmp(word, L"flood")) {
        int count = _wtoi(text);
        char row[128];
        for (int i = 0; i < count; ++i) {
            int length = snprintf(row, sizeof(row), "[delta] downloading|%d|%d|NA|1000.0|1\n", i, count);
            put_bytes(g_out, row, (size_t)length);
        }
    } else if (!wcscmp(word, L"long")) {
        int count = _wtoi(text);
        char *row = malloc((size_t)count + 1);
        if (!row) return;
        memset(row, 'x', (size_t)count);
        row[count] = '\n';
        put_bytes(g_out, row, (size_t)count + 1);
        free(row);
    } else if (!wcscmp(word, L"hang")) Sleep(INFINITE);
    else if (!wcscmp(word, L"exit")) ExitProcess((UINT)_wtoi(text));
}
int wmain(int argc, wchar_t **argv) {
    wchar_t value[1024];
    g_out = GetStdHandle(STD_OUTPUT_HANDLE);
    g_err = GetStdHandle(STD_ERROR_HANDLE);
    if (argc == 2 && !wcscmp(argv[1], L"--stub-hang")) Sleep(INFINITE);
    for (int i = 1; i < argc; ++i) {
        if (!wcscmp(argv[i], L"--version")) {
            DWORD n = GetEnvironmentVariableW(L"DELTA_STUB_VERSION", value, 1024);
            put_text(g_out, n && n < 1024 ? value : L"2099.01.01", 1);
            if ((n = GetEnvironmentVariableW(L"DELTA_STUB_COUNTER", value, 1024)) && n < 1024) {
                HANDLE file = CreateFileW(value, FILE_APPEND_DATA, FILE_SHARE_READ, NULL, OPEN_ALWAYS, 0, NULL);
                if (file != INVALID_HANDLE_VALUE) { put_bytes(file, "x", 1); CloseHandle(file); }
            }
            return 0;
        }
        if (!wcscmp(argv[i], L"-P") && i + 1 < argc) {
            ++i;
            if (!wcsncmp(argv[i], L"temp:", 5)) wcsncpy(g_temp, argv[i] + 5, 1023);
            else wcsncpy(g_dir, argv[i], 1023);
        } else if (!wcscmp(argv[i], L"--cookies") && i + 1 < argc) wcsncpy(g_cookies, argv[++i], 1023);
        else if (!wcscmp(argv[i], L"--") && i + 1 < argc) { wcsncpy(g_url, argv[++i], 4095); break; }
    }
    DWORD n = GetEnvironmentVariableW(L"DELTA_STUB_SCRIPT", value, 1024);
    if (!n || n >= 1024) return 0;
    HANDLE file = CreateFileW(value, GENERIC_READ, FILE_SHARE_READ, NULL, OPEN_EXISTING, 0, NULL);
    if (file == INVALID_HANDLE_VALUE) return 90;
    DWORD size = GetFileSize(file, NULL), got = 0;
    char *bytes = malloc((size_t)size + 1);
    if (!bytes || !ReadFile(file, bytes, size, &got, NULL)) return 91;
    CloseHandle(file);
    bytes[got] = 0;
    int wide_length = MultiByteToWideChar(CP_UTF8, 0, bytes, (int)got + 1, NULL, 0);
    wchar_t *script = malloc((size_t)wide_length * sizeof(wchar_t));
    if (!script) return 92;
    MultiByteToWideChar(CP_UTF8, 0, bytes, (int)got + 1, script, wide_length);
    for (wchar_t *line = script; line && *line; ) {
        wchar_t *end = wcspbrk(line, L"\r\n"), *next = NULL;
        if (end) {
            next = end + 1;
            if (*end == L'\r' && *next == L'\n') ++next;
            *end = 0;
        }
        if (*line) run_command(line, argc, argv);
        line = next;
    }
    return 0;
}
