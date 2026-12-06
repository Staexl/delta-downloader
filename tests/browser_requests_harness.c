/* Line-driven engine shell for tests\run_browser_requests.py: browser requests (docs\GRABBERS_2.1.md section 3)
 * without any window. It includes the engine itself (as review_engine_test.c does) so it can also ask the cookie
 * and redirect rules directly. Every stdin line is one tab-separated command answered with one line ("status"
 * answers with JOB lines and END). Text is UTF-8. Usage: browser-requests-harness STATE_DIR DOWNLOAD_DIR
 *
 *   request <json> [paused]     validate like the window does, then add with the browser options
 *   add <url> [destination]     a plain 2.0 add (no options)
 *   status | wait <id> <Status> <ms> | start <id> | pause <id> | remove <id> | seturl <id> <url>
 *   mirrors <id> <a|b|c> | set <name> <value> | cookies <json> <url> | resolve <base> <location> | quit */
#include "../src/engine.c"
#include <fcntl.h>
#include <io.h>
#include <stdarg.h>

#define LINE_BYTES (1024 * 1024)
#define MAX_ARGUMENTS 4

static volatile LONG g_stop;
static DDJob *g_list;

static DWORD WINAPI ticker(void *unused) {
    (void)unused;
    while (!InterlockedCompareExchange(&g_stop, 0, 0)) {
        dd_tick();
        Sleep(40);
    }
    return 0;
}

static void say(const wchar_t *format, ...) {
    static wchar_t wide[65536];
    static char utf8[65536 * 3];
    va_list arguments;
    va_start(arguments, format);
    vswprintf(wide, 65536, format, arguments);
    va_end(arguments);
    int length = WideCharToMultiByte(CP_UTF8, 0, wide, -1, utf8, (int)sizeof(utf8) - 2, NULL, NULL);
    if (length <= 0) length = 1;
    utf8[length - 1] = '\n';
    fwrite(utf8, 1, (size_t)length, stdout);
    fflush(stdout);
}

static void command_status(void) {
    int count = dd_snapshot(g_list, DD_MAX_JOBS);
    for (int i = 0; i < count; ++i) {
        const DDJob *job = &g_list[i];
        say(L"JOB\t%lu\t%ls\t%llu\t%llu\t%ls\t%ls\t%ls", (unsigned long)job->id, dd_status_name(job->status),
            (unsigned long long)job->downloaded, (unsigned long long)job->total, job->name, job->path, job->error);
    }
    say(L"END");
}

static void command_wait(uint32_t id, const wchar_t *wanted, DWORD timeout) {
    static DDJob job;
    ULONGLONG started = GetTickCount64();
    for (;;) {
        if (!dd_get_job(id, &job)) { say(L"MISSING"); return; }
        const wchar_t *current = dd_status_name(job.status);
        if (!wcscmp(current, wanted)) { say(L"REACHED\t%ls\t%ls", current, job.name); return; }
        if (job.status == DD_ERROR) { say(L"FAILED\t%ls\t%ls", current, job.error); return; }
        if (GetTickCount64() - started >= timeout) { say(L"TIMEOUT\t%ls\t%ls", current, job.error); return; }
        Sleep(25);
    }
}

/* The window's path for one browser request (bridge_external_request), minus magnets and streams. */
static void command_request(const wchar_t *json, int start) {
    DDRequest request;
    wchar_t error[DD_ERROR_LEN] = L"";
    if (!request_parse(json, &request) || request.action != DD_ACTION_ADD) { request_free(&request); say(L"INVALID"); return; }
    if (request.kind != DD_REQUEST_AUTO || !_wcsnicmp(request.url, L"magnet:", 7)) { request_free(&request); say(L"ERROR\tnot an http request"); return; }
    DDAddOptions options;
    request_add_options(&request, &options);
    int id = dd_add_ex(request.url, NULL, start, request.version >= 2 ? &options : NULL, error, DD_ERROR_LEN);
    request_free(&request);
    if (id > 0) say(L"ADDED\t%d", id);
    else say(L"ERROR\t%ls", error);
}

/* The Cookie header a job with the request's cookies would send to url. */
static void command_cookies(const wchar_t *json, const wchar_t *url) {
    DDRequest request;
    if (!request_parse(json, &request)) { say(L"INVALID"); return; }
    DDAddOptions options;
    request_add_options(&request, &options);
    int failed;
    JobRequest *copy = copy_request(&options, &failed);
    request_free(&request);
    wchar_t *header = NULL;
    if (!copy || !cookie_header(copy, url, &header)) say(L"ERROR");
    else if (!header) say(L"NONE");
    else {
        size_t length = wcslen(header);
        if (length >= 2) header[length - 2] = 0;   /* without CR LF */
        say(L"HEADER\t%ls", wcsncmp(header, L"Cookie: ", 8) ? header : header + 8);
    }
    free(header);
    free_request(copy);
}

static void command_set(const wchar_t *name, int value) {
    DDSettings settings;
    dd_get_settings(&settings);
    if (!wcscmp(name, L"connections")) settings.connections = value;
    else if (!wcscmp(name, L"max_parallel")) settings.max_parallel = value;
    else if (!wcscmp(name, L"auto_retry")) settings.auto_retry = value;
    else { say(L"ERROR\tunknown setting"); return; }
    dd_set_settings(&settings);
    say(L"OK");
}

int wmain(int argc, wchar_t **argv) {
    if (argc < 3) return 2;
    _setmode(_fileno(stdin), _O_BINARY);
    _setmode(_fileno(stdout), _O_BINARY);
    if (!dd_init(argv[1])) { say(L"ERROR\tcould not open the state folder"); return 2; }
    g_list = calloc(DD_MAX_JOBS, sizeof(DDJob));
    char *line = malloc(LINE_BYTES);
    wchar_t *wide = malloc(LINE_BYTES * sizeof(wchar_t));
    if (!g_list || !line || !wide) return 2;
    DDSettings settings;
    dd_get_settings(&settings);
    settings.schedule_enabled = 0;
    settings.auto_retry = 0;
    settings.connections = 2;
    copy_text(settings.download_dir, DD_PATH_LEN, argv[2]);
    dd_set_settings(&settings);
    HANDLE thread = CreateThread(NULL, 0, ticker, NULL, 0, NULL);
    say(L"READY");
    while (fgets(line, LINE_BYTES, stdin)) {
        size_t length = strlen(line);
        while (length && (line[length - 1] == '\n' || line[length - 1] == '\r')) line[--length] = 0;
        if (!MultiByteToWideChar(CP_UTF8, 0, line, -1, wide, LINE_BYTES)) { say(L"ERROR\tbad text"); continue; }
        wchar_t *arguments[MAX_ARGUMENTS] = {0};
        int count = 0;
        for (wchar_t *cursor = wide; cursor && count < MAX_ARGUMENTS; ) {
            arguments[count++] = cursor;
            cursor = wcschr(cursor, L'\t');
            if (cursor) *cursor++ = 0;
        }
        const wchar_t *command = arguments[0] ? arguments[0] : L"";
        wchar_t error[DD_ERROR_LEN] = L"";
        uint32_t id = count > 1 ? (uint32_t)_wtoi(arguments[1]) : 0;
        if (!wcscmp(command, L"quit")) break;
        if (!wcscmp(command, L"request") && count >= 2) command_request(arguments[1], !(count > 2 && !wcscmp(arguments[2], L"paused")));
        else if (!wcscmp(command, L"add") && count >= 2) {
            int added = dd_add(arguments[1], count > 2 ? arguments[2] : NULL, 1, error, DD_ERROR_LEN);
            if (added > 0) say(L"ADDED\t%d", added);
            else say(L"ERROR\t%ls", error);
        } else if (!wcscmp(command, L"status")) command_status();
        else if (!wcscmp(command, L"wait") && count >= 4) command_wait(id, arguments[2], (DWORD)_wtoi(arguments[3]));
        else if (!wcscmp(command, L"start")) { dd_start(id); say(L"OK"); }
        else if (!wcscmp(command, L"pause")) { dd_pause(id); say(L"OK"); }
        else if (!wcscmp(command, L"remove")) { dd_remove(id); say(L"OK"); }
        else if (!wcscmp(command, L"seturl") && count >= 3) {
            if (dd_set_url(id, arguments[2], error, DD_ERROR_LEN)) say(L"OK");
            else say(L"ERROR\t%ls", error);
        } else if (!wcscmp(command, L"mirrors") && count >= 3) {
            for (wchar_t *c = arguments[2]; *c; ++c) if (*c == L'|') *c = L'\n';
            if (dd_set_mirrors(id, arguments[2], error, DD_ERROR_LEN)) say(L"OK");
            else say(L"ERROR\t%ls", error);
        } else if (!wcscmp(command, L"set") && count >= 3) command_set(arguments[1], _wtoi(arguments[2]));
        else if (!wcscmp(command, L"cookies") && count >= 3) command_cookies(arguments[1], arguments[2]);
        else if (!wcscmp(command, L"resolve") && count >= 3) {
            wchar_t resolved[DD_URL_LEN];
            if (resolve_location(arguments[1], arguments[2], resolved)) say(L"RESOLVED\t%ls", resolved);
            else say(L"FAILED");
        } else say(L"ERROR\tunknown command");
    }
    InterlockedExchange(&g_stop, 1);
    if (thread) { WaitForSingleObject(thread, INFINITE); CloseHandle(thread); }
    dd_shutdown();
    say(L"BYE");
    return 0;
}
