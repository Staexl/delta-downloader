/* Line-driven shell for tests\run_streams.py: stream jobs (docs\GRABBERS_2.1.md section 4) without any window.
 * It includes the engine itself (as browser_requests_harness.c does) and is linked with the real bridge (bridge.c,
 * associations.c, features.c), so browser requests and interface commands run the code the app runs; the host's
 * page messages are collected here instead of reaching a page. Every stdin line is one tab-separated command
 * answered with one line ("status" answers with JOB lines and END, "events" with EVENT lines and END). Text is
 * UTF-8. Usage: streams-harness STATE_DIR DOWNLOAD_DIR
 *
 *   external <json>                      a browser request as the window receives it (bridge_external_request)
 *   bridge <json>                        one interface command (bridge_handle), e.g. {"id":1,"cmd":"addStream",...}
 *   events                               page messages posted since the last call (replies sent later, toasts)
 *   status | wait <id> <Status> <ms> | waitfor <id> <detail|kind|name|path> <text> <ms> | idle <id> <ms>
 *   start <id> | pause <id> | remove <id>
 *   set <connections|max_parallel|auto_retry|speed_limit> <value> | env <NAME> [value] | quit */
#include "../src/engine.c"
#include "../src/bridge.h"
#include <fcntl.h>
#include <io.h>
#include <stdarg.h>

#define LINE_BYTES (1024 * 1024)
#define MAX_ARGUMENTS 6
#define MAX_EVENTS 256

static volatile LONG g_stop;
static DDJob *g_list;
static CRITICAL_SECTION g_say_lock, g_event_lock;
static wchar_t *g_events[MAX_EVENTS];
static int g_event_count;

/* ---- the host services bridge.c uses ---- */
void host_post_event(wchar_t *json) {
    if (!json) return;
    EnterCriticalSection(&g_event_lock);
    if (g_event_count < MAX_EVENTS) g_events[g_event_count++] = json;
    else free(json);
    LeaveCriticalSection(&g_event_lock);
}
void host_set_caption(COLORREF caption, COLORREF text, int dark) { (void)caption; (void)text; (void)dark; }
void host_open_devtools(void) {}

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
    EnterCriticalSection(&g_say_lock);
    va_list arguments;
    va_start(arguments, format);
    vswprintf(wide, 65536, format, arguments);
    va_end(arguments);
    int length = WideCharToMultiByte(CP_UTF8, 0, wide, -1, utf8, (int)sizeof(utf8) - 2, NULL, NULL);
    if (length <= 0) length = 1;
    utf8[length - 1] = '\n';
    fwrite(utf8, 1, (size_t)length, stdout);
    fflush(stdout);
    LeaveCriticalSection(&g_say_lock);
}

static const wchar_t *kind_name(int kind) {
    return kind == DD_KIND_TORRENT ? L"torrent" : kind == DD_KIND_HLS ? L"hls" : kind == DD_KIND_MEDIA ? L"media" : L"http";
}

static void command_status(void) {
    static wchar_t page[DD_URL_LEN];
    int count = dd_snapshot(g_list, DD_MAX_JOBS);
    for (int i = 0; i < count; ++i) {
        const DDJob *job = &g_list[i];
        dd_job_page(job->id, page, DD_URL_LEN);
        say(L"JOB\t%lu\t%ls\t%ls\t%llu\t%llu\t%ls\t%ls\t%ls\t%ls\t%llu\t%llu\t%ls", (unsigned long)job->id, kind_name(job->kind),
            dd_status_name(job->status), (unsigned long long)job->downloaded, (unsigned long long)job->total, job->name, job->path,
            job->error, job->detail, (unsigned long long)job->segment_done[0], (unsigned long long)job->segment_size[0], page);
    }
    say(L"END");
}

static void command_events(void) {
    EnterCriticalSection(&g_event_lock);
    for (int i = 0; i < g_event_count; ++i) {
        say(L"EVENT\t%ls", g_events[i]);
        free(g_events[i]);
    }
    g_event_count = 0;
    LeaveCriticalSection(&g_event_lock);
    say(L"END");
}

static void command_wait(uint32_t id, const wchar_t *wanted, DWORD timeout) {
    static DDJob job;
    ULONGLONG started = GetTickCount64();
    for (;;) {
        if (!dd_get_job(id, &job)) { say(L"MISSING"); return; }
        const wchar_t *current = dd_status_name(job.status);
        if (!wcscmp(current, wanted)) { say(L"REACHED\t%ls\t%ls", current, job.name); return; }
        if (job.status == DD_ERROR && wcscmp(wanted, L"Error")) { say(L"FAILED\t%ls\t%ls", current, job.error); return; }
        if (GetTickCount64() - started >= timeout) { say(L"TIMEOUT\t%ls\t%ls", current, job.error); return; }
        Sleep(20);
    }
}

/* Waits until the job's worker thread has ended (a pause marks the job at once; its workers stop a moment later). */
static void command_idle(uint32_t id, DWORD timeout) {
    ULONGLONG started = GetTickCount64();
    for (;;) {
        EnterCriticalSection(&g_lock);
        InternalJob *job = find_job(id);
        int busy = job && job->thread != NULL;
        LeaveCriticalSection(&g_lock);
        if (!job) { say(L"MISSING"); return; }
        if (!busy) { say(L"IDLE"); return; }
        if (GetTickCount64() - started >= timeout) { say(L"TIMEOUT"); return; }
        Sleep(10);
    }
}

/* Waits until a text field of the job contains text. */
static void command_wait_for(uint32_t id, const wchar_t *field, const wchar_t *text, DWORD timeout) {
    static DDJob job;
    ULONGLONG started = GetTickCount64();
    for (;;) {
        if (!dd_get_job(id, &job)) { say(L"MISSING"); return; }
        const wchar_t *value = !wcscmp(field, L"detail") ? job.detail : !wcscmp(field, L"kind") ? kind_name(job.kind)
            : !wcscmp(field, L"name") ? job.name : job.path;
        if (wcsstr(value, text)) { say(L"REACHED\t%ls\t%ls", dd_status_name(job.status), value); return; }
        if (GetTickCount64() - started >= timeout) { say(L"TIMEOUT\t%ls\t%ls", dd_status_name(job.status), value); return; }
        Sleep(10);
    }
}

static void command_set(const wchar_t *name, int value) {
    DDSettings settings;
    dd_get_settings(&settings);
    if (!wcscmp(name, L"connections")) settings.connections = value;
    else if (!wcscmp(name, L"max_parallel")) settings.max_parallel = value;
    else if (!wcscmp(name, L"auto_retry")) settings.auto_retry = value;
    else if (!wcscmp(name, L"speed_limit")) settings.speed_limit_kbps = value;
    else { say(L"ERROR\tunknown setting"); return; }
    dd_set_settings(&settings);
    say(L"OK");
}

int wmain(int argc, wchar_t **argv) {
    if (argc < 3) return 2;
    _setmode(_fileno(stdin), _O_BINARY);
    _setmode(_fileno(stdout), _O_BINARY);
    InitializeCriticalSection(&g_say_lock);
    InitializeCriticalSection(&g_event_lock);
    if (!dd_init(argv[1])) { say(L"ERROR\tcould not open the state folder"); return 2; }
    g_list = calloc(DD_MAX_JOBS, sizeof(DDJob));
    char *line = malloc(LINE_BYTES);
    wchar_t *wide = malloc(LINE_BYTES * sizeof(wchar_t));
    if (!g_list || !line || !wide) return 2;
    DDSettings settings;
    dd_get_settings(&settings);
    settings.schedule_enabled = 0;
    settings.auto_retry = 0;
    settings.connections = 4;
    settings.max_parallel = 4;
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
        uint32_t id = count > 1 ? (uint32_t)_wtoi(arguments[1]) : 0;
        if (!wcscmp(command, L"quit")) break;
        if (!wcscmp(command, L"external") && count >= 2) say(L"RESULT\t%d", bridge_external_request(NULL, arguments[1]));
        else if (!wcscmp(command, L"bridge") && count >= 2) {
            wchar_t *reply = bridge_handle(NULL, arguments[1]);
            say(L"REPLY\t%ls", reply ? reply : L"(later)");
            free(reply);
        } else if (!wcscmp(command, L"events")) command_events();
        else if (!wcscmp(command, L"status")) command_status();
        else if (!wcscmp(command, L"wait") && count >= 4) command_wait(id, arguments[2], (DWORD)_wtoi(arguments[3]));
        else if (!wcscmp(command, L"waitfor") && count >= 5) command_wait_for(id, arguments[2], arguments[3], (DWORD)_wtoi(arguments[4]));
        else if (!wcscmp(command, L"idle") && count >= 3) command_idle(id, (DWORD)_wtoi(arguments[2]));
        else if (!wcscmp(command, L"start")) { dd_start(id); say(L"OK"); }
        else if (!wcscmp(command, L"pause")) { dd_pause(id); say(L"OK"); }
        else if (!wcscmp(command, L"remove")) { dd_remove(id); say(L"OK"); }
        else if (!wcscmp(command, L"set") && count >= 3) command_set(arguments[1], _wtoi(arguments[2]));
        else if (!wcscmp(command, L"env") && count >= 2) {
            SetEnvironmentVariableW(arguments[1], count > 2 && arguments[2][0] ? arguments[2] : NULL);
            say(L"OK");
        } else say(L"ERROR\tunknown command");
    }
    InterlockedExchange(&g_stop, 1);
    if (thread) { WaitForSingleObject(thread, INFINITE); CloseHandle(thread); }
    dd_shutdown();
    say(L"BYE");
    return 0;
}
