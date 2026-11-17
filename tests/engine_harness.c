#include "../src/delta.h"
#include <stdio.h>
#include <stdlib.h>
#include <wchar.h>

int wmain(int argc, wchar_t **argv) {
    if (argc < 3) {
        fwprintf(stderr, L"Usage: engine_harness STATE_DIR URL [DESTINATION] [pause-after-ms] [connections] [speed-limit-KBps]\n       engine_harness STATE_DIR --resume\n       engine_harness STATE_DIR --queue-test URL DESTINATION\n       engine_harness STATE_DIR --schedule-test URL DESTINATION\n");
        return 2;
    }
    if (!dd_init(argv[1])) { fwprintf(stderr, L"Could not initialize state directory.\n"); return 2; }
    DDSettings settings; dd_get_settings(&settings);
    settings.schedule_enabled = 0;
    /* The classic suites expect an unreachable server to end in an error, so automatic
       retry stays off here unless a test asks for it. */
    wchar_t retry[8];
    settings.auto_retry = GetEnvironmentVariableW(L"DD_HARNESS_AUTO_RETRY", retry, 8) > 0 && retry[0] == L'1';
    int queue_test = !wcscmp(argv[2], L"--queue-test");
    int schedule_test = !wcscmp(argv[2], L"--schedule-test");
    if ((queue_test || schedule_test) && argc < 5) { dd_shutdown(); return 2; }
    if (queue_test) settings.max_parallel = 1;
    if (schedule_test) {
        SYSTEMTIME now; GetLocalTime(&now); int minute = now.wHour * 60 + now.wMinute;
        settings.schedule_enabled = 1;
        settings.schedule_start_minute = (minute + 60) % 1440;
        settings.schedule_end_minute = (minute + 120) % 1440;
    }
    if (argc > 5) settings.connections = _wtoi(argv[5]);
    if (argc > 6) settings.speed_limit_kbps = _wtoi(argv[6]);
    dd_set_settings(&settings);
    wchar_t error[DD_ERROR_LEN];
    if (queue_test || schedule_test) {
        if (!dd_add(argv[3], argv[4], 1, error, DD_ERROR_LEN)) {
            fwprintf(stderr, L"ADD_ERROR %ls\n", error); dd_shutdown(); return 2;
        }
        if (queue_test) {
            wchar_t second[DD_PATH_LEN]; swprintf(second, DD_PATH_LEN, L"%ls.second", argv[4]);
            if (!dd_add(argv[3], second, 1, error, DD_ERROR_LEN)) {
                fwprintf(stderr, L"ADD_ERROR %ls\n", error); dd_shutdown(); return 2;
            }
        }
    } else if (!wcscmp(argv[2], L"--resume")) dd_start_all();
    else if (!dd_add(argv[2], argc > 3 ? argv[3] : NULL, 1, error, DD_ERROR_LEN)) {
        fwprintf(stderr, L"ADD_ERROR %ls\n", error); dd_shutdown(); return 2;
    }
    DWORD pause_after = !queue_test && !schedule_test && argc > 4 ? (DWORD)_wtoi(argv[4]) : 0;
    wchar_t pause_text[32]; DWORD pause_len = GetEnvironmentVariableW(L"DD_HARNESS_PAUSE_BYTES", pause_text, 32);
    unsigned long long pause_bytes = pause_len > 0 && pause_len < 32 ? _wcstoui64(pause_text, NULL, 10) : 0;
    ULONGLONG started = GetTickCount64(), last = 0; int result = 0;
    DDJob *jobs = calloc(DD_MAX_JOBS, sizeof(DDJob));
    if (!jobs) { dd_shutdown(); return 2; }
    for (;;) {
        dd_tick(); int n = dd_snapshot(jobs, DD_MAX_JOBS), active = 0, running = 0;
        ULONGLONG now = GetTickCount64(), received = 0;
        for (int i = 0; i < n; ++i) received += jobs[i].downloaded;
        for (int i = 0; i < n; ++i) {
            if (now - last > 500 || jobs[i].status == DD_ERROR || jobs[i].status == DD_COMPLETED)
                wprintf(L"%lu %ls %llu/%llu connections=%d resumable=%d speed=%.0f path=%ls error=%ls\n",
                    (unsigned long)jobs[i].id, dd_status_name(jobs[i].status), (unsigned long long)jobs[i].downloaded,
                    (unsigned long long)jobs[i].total, jobs[i].connections, jobs[i].resumable, jobs[i].speed, jobs[i].path, jobs[i].error);
            if (jobs[i].status == DD_QUEUED || jobs[i].status == DD_CONNECTING || jobs[i].status == DD_DOWNLOADING || jobs[i].status == DD_WAITING) active = 1;
            if (jobs[i].status == DD_CONNECTING || jobs[i].status == DD_DOWNLOADING) ++running;
            if (jobs[i].status == DD_ERROR) result = 1;
        }
        if (queue_test && running > 1) { wprintf(L"QUEUE_FAILED\n"); result = 1; break; }
        if (schedule_test && settings.schedule_start_minute != settings.schedule_end_minute && now - started < 600 && running) {
            wprintf(L"SCHEDULE_FAILED\n"); result = 1; break;
        }
        if (schedule_test && now - started >= 600 && settings.schedule_start_minute != settings.schedule_end_minute) {
            wprintf(L"SCHEDULE_HOLD_OK\n");
            settings.schedule_start_minute = settings.schedule_end_minute = 0;
            dd_set_settings(&settings);
        }
        if (now - last > 500) { last = now; fflush(stdout); }
        if (!active) break;
        /* With DD_HARNESS_PAUSE_BYTES the pause follows the byte count and pause-after-ms is only a safety cap. */
        if (pause_after && (pause_bytes ? received >= pause_bytes || now - started >= pause_after : now - started >= pause_after)) { dd_pause_all(); wprintf(L"PAUSED\n"); break; }
        if (now - started > 180000) { dd_pause_all(); result = 3; break; }
        Sleep(50);
    }
    if (!result && queue_test) wprintf(L"QUEUE_OK\n");
    if (!result && schedule_test) wprintf(L"SCHEDULE_OK\n");
    free(jobs); dd_shutdown(); return result;
}
