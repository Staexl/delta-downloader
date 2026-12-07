/* "Choose files first" through the engine: a torrent is added, nothing is downloaded until the choice, then only
 * the chosen files are. Usage: torrent-choose-test STATE_DIR SAVE_DIR <magnet-uri | file.torrent>
 * Skips the last listed file. Driven by run_torrent_choose.py, which seeds locally and checks the disk. */
#include "../src/delta.h"
#include "../src/torrent/torrent.h"
#include <stdio.h>
#include <stdlib.h>
#include <wchar.h>

static int failed;
static void check(int ok, const char *what) {
    printf("%s %s\n", ok ? "PASS" : "FAIL", what);
    if (!ok) failed = 1;
}

static int status_of(uint32_t id) {
    static DDJob job;
    return dd_get_job(id, &job) ? (int)job.status : -1;
}

/* Ticks the engine until the job reaches one of two statuses. */
static int wait_for(uint32_t id, int one, int other, int milliseconds) {
    for (int spent = 0; spent < milliseconds; spent += 100) {
        dd_tick();
        int status = status_of(id);
        if (status == one || status == other) return 1;
        Sleep(100);
    }
    static DDJob job;
    if (dd_get_job(id, &job)) printf("  status=%d detail=%ls error=%ls done=%llu total=%llu peers=%d\n", (int)job.status, job.detail, job.error,
        (unsigned long long)job.downloaded, (unsigned long long)job.total, job.peers);
    return 0;
}

int wmain(int argc, wchar_t **argv) {
    if (argc < 4) return 2;
    if (!dd_init(argv[1])) { printf("FAIL init\n"); return 2; }
    const wchar_t *source = argv[3];
    int magnet = !_wcsnicmp(source, L"magnet:", 7);
    unsigned char *data = NULL;
    size_t size = 0;
    if (!magnet) {
        FILE *file = _wfopen(source, L"rb");
        if (!file) return 2;
        data = malloc(1 << 20);
        size = fread(data, 1, 1 << 20, file);
        fclose(file);
    }
    wchar_t error[DD_ERROR_LEN] = L"";
    int id = dd_add_torrent_choose(data, size, magnet ? source : NULL, argv[2], error, DD_ERROR_LEN);
    check(id > 0, "added");
    if (id <= 0) { printf("%ls\n", error); dd_shutdown(); return 1; }
    check(dd_torrent_choosing(id), "waiting for a choice");
    check(wait_for(id, DD_PAUSED, DD_PAUSED, 20000), "parks once the file list is known");

    static TorFileInfo files[64];
    int count = dd_torrent_files(id, files, 64);
    check(count == 3, "lists the three files");
    /* Neither time nor "resume all" may start it. */
    dd_start_all();
    for (int i = 0; i < 20; ++i) { dd_tick(); Sleep(100); }
    static DDJob job;
    dd_get_job(id, &job);
    check(job.status == DD_PAUSED && job.downloaded == 0 && dd_torrent_choosing(id), "downloads nothing while waiting");
    printf("BEFORE\n");
    fflush(stdout);
    getchar();   /* the runner looks at the save folder now */

    int skip[1] = { count - 1 };
    check(dd_torrent_choose(id, skip, 1, 1), "choice accepted");
    check(!dd_torrent_choosing(id), "no longer waiting");
    check(wait_for(id, DD_COMPLETED, DD_SEEDING, 30000), "the chosen files finish");
    dd_get_job(id, &job);
    uint64_t chosen = 0;
    for (int i = 0; i < count - 1; ++i) chosen += files[i].size;
    check(job.total == chosen, "the job's size is the chosen files");
    count = dd_torrent_files(id, files, 64);
    check(count == 3 && files[0].wanted && files[1].wanted && !files[2].wanted, "the last file stays unselected");
    check(!dd_torrent_choose(id, NULL, 0, 1), "a second choice is refused");
    dd_pause(id);
    free(data);
    dd_shutdown();
    printf(failed ? "RESULT FAIL\n" : "RESULT PASS\n");
    return failed;
}
