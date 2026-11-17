/* Line-driven engine shell used by tests/run_recovery.py.
 * Each stdin line is one tab-separated command; every command answers with one line
 * ("status" answers with one JOB line per download followed by END). Text is UTF-8. */
#include "../src/delta.h"
#include <fcntl.h>
#include <io.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <wchar.h>

#define LINE_BYTES 32768
#define MAX_ARGUMENTS 6

static volatile LONG g_stop;
static DDJob *g_jobs;

static DWORD WINAPI ticker(void *unused) {
    (void)unused;
    while (!InterlockedCompareExchange(&g_stop, 0, 0)) {
        dd_tick();
        Sleep(40);
    }
    return 0;
}

static void say(const wchar_t *format, ...) {
    wchar_t wide[8192];
    char utf8[8192 * 3];
    va_list arguments;
    va_start(arguments, format);
    vswprintf(wide, 8192, format, arguments);
    va_end(arguments);
    int length = WideCharToMultiByte(CP_UTF8, 0, wide, -1, utf8, (int)sizeof(utf8) - 2, NULL, NULL);
    if (length <= 0) length = 1;
    utf8[length - 1] = '\n';
    fwrite(utf8, 1, (size_t)length, stdout);
    fflush(stdout);
}

static int find(uint32_t id, DDJob *out) {
    return dd_get_job(id, out);
}

static void command_status(void) {
    int count = dd_snapshot(g_jobs, DD_MAX_JOBS);
    for (int i = 0; i < count; ++i) {
        const DDJob *job = &g_jobs[i];
        say(L"JOB\t%lu\t%ls\t%llu\t%llu\t%d\t%d\t%d\t%ls\t%ls", (unsigned long)job->id, dd_status_name(job->status),
            (unsigned long long)job->downloaded, (unsigned long long)job->total, job->mirror_index, job->retries,
            job->resumable, job->detail, job->error);
    }
    say(L"END");
}

/* wait <id> <Status> <timeout-ms>: also returns early when the job fails while another status is awaited. */
static void command_wait(uint32_t id, const wchar_t *wanted, DWORD timeout) {
    static DDJob job;
    ULONGLONG started = GetTickCount64();
    for (;;) {
        if (!find(id, &job)) { say(L"MISSING"); return; }
        const wchar_t *current = dd_status_name(job.status);
        if (!wcscmp(current, wanted)) { say(L"REACHED\t%ls\t%llu", current, (unsigned long long)job.downloaded); return; }
        if (job.status == DD_ERROR) { say(L"FAILED\t%ls\t%llu\t%ls", current, (unsigned long long)job.downloaded, job.error); return; }
        if (GetTickCount64() - started >= timeout) { say(L"TIMEOUT\t%ls\t%llu\t%ls", current, (unsigned long long)job.downloaded, job.error); return; }
        Sleep(25);
    }
}

static void command_wait_bytes(uint32_t id, uint64_t minimum, DWORD timeout) {
    static DDJob job;
    ULONGLONG started = GetTickCount64();
    for (;;) {
        if (!find(id, &job)) { say(L"MISSING"); return; }
        if (job.downloaded >= minimum) { say(L"REACHED\t%ls\t%llu", dd_status_name(job.status), (unsigned long long)job.downloaded); return; }
        if (job.status == DD_ERROR || job.status == DD_COMPLETED || GetTickCount64() - started >= timeout) {
            say(L"TIMEOUT\t%ls\t%llu\t%ls", dd_status_name(job.status), (unsigned long long)job.downloaded, job.error);
            return;
        }
        Sleep(15);
    }
}

static void command_set(const wchar_t *name, int value) {
    DDSettings settings;
    dd_get_settings(&settings);
    if (!wcscmp(name, L"auto_retry")) settings.auto_retry = value;
    else if (!wcscmp(name, L"retry_limit_minutes")) settings.retry_limit_minutes = value;
    else if (!wcscmp(name, L"connections")) settings.connections = value;
    else if (!wcscmp(name, L"max_parallel")) settings.max_parallel = value;
    else if (!wcscmp(name, L"speed_limit")) settings.speed_limit_kbps = value;
    else if (!wcscmp(name, L"resume_on_start")) settings.resume_on_start = value;
    else { say(L"ERROR\tunknown setting"); return; }
    dd_set_settings(&settings);
    say(L"OK");
}

int wmain(int argc, wchar_t **argv) {
    if (argc < 2) return 2;
    _setmode(_fileno(stdin), _O_BINARY);
    _setmode(_fileno(stdout), _O_BINARY);
    if (!dd_init(argv[1])) { say(L"ERROR\tcould not open the state folder"); return 2; }
    g_jobs = calloc(DD_MAX_JOBS, sizeof(DDJob));
    char *line = malloc(LINE_BYTES);
    wchar_t *wide = malloc(LINE_BYTES * sizeof(wchar_t));
    if (!g_jobs || !line || !wide) return 2;
    DDSettings settings;
    dd_get_settings(&settings);
    settings.schedule_enabled = 0;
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
        if ((!wcscmp(command, L"add") || !wcscmp(command, L"addpaused")) && count >= 3) {
            DDAddOptions options;
            ZeroMemory(&options, sizeof(options));
            if (count > 3) {
                for (wchar_t *c = arguments[3]; *c; ++c) if (*c == L'|') *c = L'\n';
                options.mirrors = arguments[3];
            }
            int added = dd_add_ex(arguments[1], arguments[2], !wcscmp(command, L"add"), &options, error, DD_ERROR_LEN);
            if (added > 0) say(L"ADDED\t%d", added);
            else say(L"ERROR\t%ls", error);
        } else if (!wcscmp(command, L"start")) { dd_start(id); say(L"OK"); }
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
        else if (!wcscmp(command, L"status")) command_status();
        else if (!wcscmp(command, L"wait") && count >= 4) command_wait(id, arguments[2], (DWORD)_wtoi(arguments[3]));
        else if (!wcscmp(command, L"waitbytes") && count >= 4) command_wait_bytes(id, _wcstoui64(arguments[2], NULL, 10), (DWORD)_wtoi(arguments[3]));
        else if (!wcscmp(command, L"sleep") && count >= 2) { Sleep((DWORD)_wtoi(arguments[1])); say(L"OK"); }
        else say(L"ERROR\tunknown command");
    }
    InterlockedExchange(&g_stop, 1);
    if (thread) { WaitForSingleObject(thread, INFINITE); CloseHandle(thread); }
    dd_shutdown();
    say(L"BYE");
    return 0;
}
