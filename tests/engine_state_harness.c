#include "../src/delta.h"
#include <stdio.h>
#include <stdlib.h>
#include <wchar.h>

static DDJob jobs[DD_MAX_JOBS];

int wmain(int argc, wchar_t **argv) {
    if (argc < 4 || !dd_init(argv[1])) return 2;
    DDSettings settings;
    dd_get_settings(&settings);
    int result = 0;
    if (!wcscmp(argv[2], L"settings-write")) {
        wcsncpy(settings.download_dir, argv[3], DD_PATH_LEN - 1);
        settings.max_parallel = 5;
        settings.connections = 7;
        settings.speed_limit_kbps = 512;
        settings.schedule_enabled = 1;
        settings.schedule_start_minute = 1320;
        settings.schedule_end_minute = 360;
        dd_set_settings(&settings);
        puts("SETTINGS_WRITTEN");
    } else if (!wcscmp(argv[2], L"settings-read")) {
        result = wcscmp(settings.download_dir, argv[3]) || settings.max_parallel != 5
            || settings.connections != 7 || settings.speed_limit_kbps != 512
            || settings.schedule_enabled != 1 || settings.schedule_start_minute != 1320
            || settings.schedule_end_minute != 360;
        puts(result ? "SETTINGS_FAILED" : "SETTINGS_PERSISTED");
    } else if (argc == 5 && (!wcscmp(argv[2], L"remove-paused") || !wcscmp(argv[2], L"remove-completed"))) {
        int complete = !wcscmp(argv[2], L"remove-completed");
        settings.schedule_enabled = 0;
        settings.speed_limit_kbps = 0;
        settings.connections = 4;
        dd_set_settings(&settings);
        wchar_t error[DD_ERROR_LEN];
        int id = dd_add(argv[3], argv[4], 1, error, DD_ERROR_LEN);
        if (id <= 0) { fwprintf(stderr, L"ADD_ERROR %ls\n", error); result = 1; }
        ULONGLONG deadline = GetTickCount64() + 15000;
        int ready = 0;
        while (!result && GetTickCount64() < deadline) {
            dd_tick();
            int count = dd_snapshot(jobs, DD_MAX_JOBS);
            if (count != 1 || jobs[0].status == DD_ERROR) { result = 1; break; }
            if (complete ? jobs[0].status == DD_COMPLETED : (jobs[0].downloaded > 0 && jobs[0].downloaded < jobs[0].total)) {
                ready = 1;
                if (!complete) dd_pause((uint32_t)id);
                break;
            }
            Sleep(20);
        }
        if (!ready) result = 1;
        if (!result) {
            dd_remove((uint32_t)id);
            result = dd_snapshot(jobs, DD_MAX_JOBS) != 0;
        }
        dd_shutdown();
        if (!result && dd_init(argv[1])) {
            result = dd_snapshot(jobs, DD_MAX_JOBS) != 0;
        } else result = 1;
        puts(result ? "REMOVE_FAILED" : complete ? "COMPLETED_HISTORY_REMOVED" : "PAUSED_HISTORY_REMOVED");
    } else result = 2;
    dd_shutdown();
    return result;
}
