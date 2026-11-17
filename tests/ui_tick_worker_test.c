#include "../src/delta.h"
#include <stdio.h>
#include <stdlib.h>

static HANDLE stop_event;
static volatile LONG ticks;

static DWORD WINAPI tick_worker(void *argument) {
    (void)argument;
    for (;;) {
        dd_tick();
        InterlockedIncrement(&ticks);
        if (WaitForSingleObject(stop_event, 25) != WAIT_TIMEOUT) return 0;
    }
}

int wmain(int argc, wchar_t **argv) {
    if (argc != 4 || !dd_init(argv[1])) return 2;
    DDJob *jobs = calloc(DD_MAX_JOBS, sizeof(DDJob));
    if (!jobs) return 2;
    DDSettings settings;
    dd_get_settings(&settings);
    settings.schedule_enabled = 0;
    settings.connections = 4;
    settings.max_parallel = 1;
    settings.speed_limit_kbps = 256;
    dd_set_settings(&settings);
    stop_event = CreateEventW(NULL, TRUE, FALSE, NULL);
    HANDLE thread = stop_event ? CreateThread(NULL, 0, tick_worker, NULL, 0, NULL) : NULL;
    if (!thread) { free(jobs); dd_shutdown(); return 2; }
    wchar_t error[DD_ERROR_LEN];
    int id = dd_add(argv[2], argv[3], 1, error, DD_ERROR_LEN);
    int result = id > 0 ? 0 : 1, paused = 0, resumed = 0, completed = 0;
    unsigned snapshots = 0;
    ULONGLONG started = GetTickCount64(), paused_at = 0;
    while (!result && GetTickCount64() - started < 20000) {
        int count = dd_snapshot(jobs, DD_MAX_JOBS);
        ++snapshots;
        if (count != 1 || jobs[0].status == DD_ERROR) { result = 1; break; }
        dd_get_settings(&settings);
        if (!paused && jobs[0].downloaded > 0 && jobs[0].downloaded < jobs[0].total) {
            dd_pause((uint32_t)id);
            paused = dd_snapshot(jobs, DD_MAX_JOBS) == 1 && jobs[0].status == DD_PAUSED;
            if (!paused) { result = 1; break; }
            paused_at = GetTickCount64();
            dd_set_settings(&settings);
        }
        if (paused && !resumed && GetTickCount64() - paused_at >= 100) {
            dd_start((uint32_t)id);
            resumed = 1;
        }
        if (jobs[0].status == DD_COMPLETED) { completed = 1; break; }
        Sleep(1);
    }
    if (!completed || !paused || !resumed) result = 1;
    int removed = 0;
    if (!result) {
        dd_remove((uint32_t)id);
        removed = dd_snapshot(jobs, DD_MAX_JOBS) == 0;
        if (!removed) result = 1;
    }
    SetEvent(stop_event);
    if (WaitForSingleObject(thread, 5000) != WAIT_OBJECT_0) {
        puts("FAIL tick worker did not join before shutdown");
        ExitProcess(3);
    }
    CloseHandle(thread);
    CloseHandle(stop_event);
    dd_shutdown();
    int persisted = 0;
    if (dd_init(argv[1])) {
        dd_get_settings(&settings);
        persisted = dd_snapshot(jobs, DD_MAX_JOBS) == 0 && settings.speed_limit_kbps == 256;
        dd_shutdown();
    }
    if (!persisted) result = 1;
    printf("{\"passed\":%s,\"worker_ticks\":%ld,\"concurrent_snapshots\":%u,\"paused\":%s,\"resumed\":%s,\"completed\":%s,\"removed\":%s,\"persisted\":%s}\n",
           result ? "false" : "true", (long)ticks, snapshots, paused ? "true" : "false", resumed ? "true" : "false",
           completed ? "true" : "false", removed ? "true" : "false", persisted ? "true" : "false");
    free(jobs);
    return result;
}
