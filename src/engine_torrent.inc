/* Torrent jobs. This file is included at the end of engine.c so it can use the engine's
 * private state. Unless a comment says otherwise, functions expect g_lock to be held.
 *
 * Locking rule: the engine may call tor_* while holding g_lock, so torrent worker threads
 * must never take g_lock. The only engine code they run are the two rate-limit hooks below,
 * which use g_rate_lock. */
#ifndef DD_NO_TORRENT
#include "torrent/torrent.h"

static int g_torrent_ready;
static volatile LONG g_torrent_closers;

static int torrent_take_download(void *context, int wanted) {
    (void)context;
    EnterCriticalSection(&g_rate_lock);
    int grant = grant_tokens(&g_tokens, &g_token_time, g_down_limit_kbps, wanted);
    if (g_down_limit_kbps > 0) g_tokens -= grant;
    LeaveCriticalSection(&g_rate_lock);
    return grant;
}

static int torrent_take_upload(void *context, int wanted) {
    (void)context;
    EnterCriticalSection(&g_rate_lock);
    int grant = grant_tokens(&g_up_tokens, &g_up_token_time, g_up_limit_kbps, wanted);
    if (g_up_limit_kbps > 0) g_up_tokens -= grant;
    LeaveCriticalSection(&g_rate_lock);
    return grant;
}

/* Opens the stored session of a job when it is not open yet. */
static int torrent_open(InternalJob *job, wchar_t *error, size_t error_count) {
    if (job->tor) return 1;
    if (!g_torrent_ready) g_torrent_ready = tor_global_init();
    if (!g_torrent_ready) {
        copy_text(error, error_count, L"Windows networking could not be started for torrents.");
        return 0;
    }
    wchar_t save_dir[DD_PATH_LEN];
    parent_path(job->pub.path, save_dir);
    TorConfig config;
    ZeroMemory(&config, sizeof(config));
    config.state_dir = g_parts;
    config.job_id = job->pub.id;
    config.save_dir = save_dir;
    config.magnet = !_wcsnicmp(job->pub.url, L"magnet:", 7) ? job->pub.url : NULL;
    config.listen_port = g_settings.torrent_incoming ? g_settings.torrent_port : 0;
    config.max_peers = g_settings.torrent_max_peers;
    config.seed_ratio_percent = g_settings.seed_ratio_percent;
    config.host.take_download = torrent_take_download;
    config.host.take_upload = torrent_take_upload;
    job->tor = tor_open(&config, error, error_count);
    return job->tor != NULL;
}

typedef struct {
    TorSession *session;
    int purge, delete_partial;
} CloseTask;

static DWORD WINAPI torrent_close_worker(void *argument) {
    CloseTask *task = argument;
    if (task->purge) tor_close_and_purge(task->session, task->delete_partial);
    else tor_close(task->session);
    free(task);
    InterlockedDecrement(&g_torrent_closers);
    return 0;
}

/* Closing joins the session's worker (it announces "stopped" first), which can take a couple
 * of seconds. Do it away from the caller, who usually holds the engine lock. */
static void torrent_close_async(TorSession *session, int purge, int delete_partial) {
    CloseTask *task = malloc(sizeof(*task));
    if (task) {
        task->session = session;
        task->purge = purge;
        task->delete_partial = delete_partial;
        InterlockedIncrement(&g_torrent_closers);
        HANDLE thread = CreateThread(NULL, 0, torrent_close_worker, task, 0, NULL);
        if (thread) { CloseHandle(thread); return; }
        InterlockedDecrement(&g_torrent_closers);
        free(task);
    }
    if (purge) tor_close_and_purge(session, delete_partial);
    else tor_close(session);
}

static void torrent_delete_state_files(uint32_t id) {
    static const wchar_t *extensions[] = { L"torrent", L"resume", L"skip" };
    for (int i = 0; i < 3; ++i) {
        wchar_t name[80], path[DD_PATH_LEN];
        swprintf(name, 80, L"job-%lu.%ls", (unsigned long)id, extensions[i]);
        join_path(path, DD_PATH_LEN, g_parts, name);
        DeleteFileW(path);
    }
}

static int torrent_begin(InternalJob *job) {
    wchar_t error[DD_ERROR_LEN] = L"";
    /* A worker that is still winding down after a pause must finish before the next start. */
    if (job->tor && !tor_wait_stopped(job->tor, 0)) return 0;
    if (!torrent_open(job, error, DD_ERROR_LEN)) {
        job->pub.status = DD_ERROR;
        copy_text(job->pub.error, DD_ERROR_LEN, error[0] ? error : L"The torrent could not be opened.");
        return 0;
    }
    tor_set_limits(job->tor, g_settings.torrent_max_peers, g_settings.seed_ratio_percent);
    if (!tor_start(job->tor)) {
        job->pub.status = DD_ERROR;
        copy_text(job->pub.error, DD_ERROR_LEN, L"The torrent worker could not be started.");
        return 0;
    }
    job->tor_running = 1;
    job->tor_started_at = GetTickCount64();
    job->pub.status = DD_CONNECTING;
    job->pub.error[0] = 0;
    copy_text(job->pub.detail, DD_DETAIL_LEN, L"Starting torrent");
    return 1;
}

static void torrent_halt(InternalJob *job) {
    if (job->tor && job->tor_running) tor_stop(job->tor);
    job->tor_running = 0;
    job->pub.speed = 0;
    job->pub.upload_speed = 0;
    job->pub.peers = job->pub.seeds = 0;
}

/* Copies the live torrent state into the public job record. */
static void torrent_tick(InternalJob *job, ULONGLONG now) {
    if (!job->tor) return;
    TorStats stats;
    tor_get_stats(job->tor, &stats);
    if (stats.have_metadata) {
        if (stats.name[0]) copy_text(job->pub.name, DD_NAME_LEN, stats.name);
        if (stats.root[0]) copy_text(job->pub.path, DD_PATH_LEN, stats.root);
        /* A finished job keeps its recorded size if a reopened session has nothing better to say. */
        if (stats.total_wanted > 0 || job->tor_running) {
            job->pub.total = stats.total_wanted;
            job->pub.downloaded = stats.done_wanted;
        }
        job->pub.file_count = stats.file_count;
        copy_text(job->pub.category, 32, stats.file_count == 1 ? category(job->pub.name) : L"Other");
    }
    job->pub.uploaded = stats.uploaded;
    if (!job->tor_running) return;
    if (job->choosing && stats.have_metadata && stats.state != TOR_FAILED) {
        torrent_halt(job);
        job->pub.status = DD_PAUSED;
        job->pub.error[0] = 0;
        copy_text(job->pub.detail, DD_DETAIL_LEN, L"Choose the files to download");
        return;
    }
    job->pub.speed = stats.down_rate;
    job->pub.upload_speed = stats.up_rate;
    job->pub.peers = stats.peers_connected;
    job->pub.seeds = stats.seeds_connected;
    job->pub.connections = stats.peers_connected;
    switch (stats.state) {
    case TOR_CHECKING:
        job->pub.status = DD_CONNECTING;
        swprintf(job->pub.detail, DD_DETAIL_LEN, L"Checking existing data (%d%%)", stats.checking_percent);
        break;
    case TOR_METADATA:
        job->pub.status = DD_CONNECTING;
        if (stats.peers_connected) swprintf(job->pub.detail, DD_DETAIL_LEN, L"Getting torrent details from %d peer%ls", stats.peers_connected, stats.peers_connected == 1 ? L"" : L"s");
        else copy_text(job->pub.detail, DD_DETAIL_LEN, L"Looking for peers through trackers and DHT");
        break;
    case TOR_DOWNLOADING:
        job->pub.status = DD_DOWNLOADING;
        if (stats.total_wanted > 0 && stats.done_wanted >= stats.total_wanted) {
            /* Every wanted byte is verified and the session is signing off from its trackers
               (up to a few seconds). The last published rate is stale by now. */
            job->pub.speed = 0;
            copy_text(job->pub.detail, DD_DETAIL_LEN, L"Finishing up");
        } else copy_text(job->pub.detail, DD_DETAIL_LEN, stats.error);
        break;
    case TOR_SEEDING:
        job->pub.status = DD_SEEDING;
        job->pub.detail[0] = 0;
        break;
    case TOR_FINISHED: {
        TorSession *session = job->tor;
        job->tor = NULL;
        torrent_halt(job);
        job->pub.status = DD_COMPLETED;
        job->pub.detail[0] = 0;
        job->pub.error[0] = 0;
        torrent_close_async(session, 0, 0);
        break;
    }
    case TOR_FAILED:
        torrent_halt(job);
        job->pub.status = DD_ERROR;
        job->pub.detail[0] = 0;
        copy_text(job->pub.error, DD_ERROR_LEN, stats.error[0] ? stats.error : L"The torrent could not continue.");
        break;
    case TOR_STOPPED:
        /* Right after tor_start the worker may not have published its first state yet. */
        if (now - job->tor_started_at > 3000) {
            torrent_halt(job);
            job->pub.status = DD_PAUSED;
            job->pub.detail[0] = 0;
        }
        break;
    }
}

/* Removes the job's session and stored torrent state; optionally its unfinished data. */
static void torrent_discard(InternalJob *job, int delete_partial) {
    wchar_t error[DD_ERROR_LEN];
    if (!job->tor && delete_partial) torrent_open(job, error, DD_ERROR_LEN);
    TorSession *session = job->tor;
    job->tor = NULL;
    job->tor_running = 0;
    if (session) torrent_close_async(session, 1, delete_partial);
    else torrent_delete_state_files(job->pub.id);
}

static void torrent_settings_changed(void) {
    for (int i = 0; i < DD_MAX_JOBS; ++i) {
        if (g_jobs[i].used && g_jobs[i].tor) tor_set_limits(g_jobs[i].tor, g_settings.torrent_max_peers, g_settings.seed_ratio_percent);
    }
}

/* Called without the engine lock, after the tick worker has stopped. */
static void torrent_shutdown_all(void) {
    EnterCriticalSection(&g_lock);
    ULONGLONG now = GetTickCount64();
    for (int i = 0; i < DD_MAX_JOBS; ++i) {
        if (g_jobs[i].used && g_jobs[i].tor) { torrent_tick(&g_jobs[i], now); }
    }
    /* Ask every session to stop first so their "stopped" announces overlap. */
    for (int i = 0; i < DD_MAX_JOBS; ++i) if (g_jobs[i].tor) tor_stop(g_jobs[i].tor);
    LeaveCriticalSection(&g_lock);
    for (int i = 0; i < DD_MAX_JOBS; ++i) {
        if (!g_jobs[i].tor) continue;
        tor_close(g_jobs[i].tor);
        g_jobs[i].tor = NULL;
        g_jobs[i].tor_running = 0;
    }
    for (int waited = 0; InterlockedCompareExchange(&g_torrent_closers, 0, 0) > 0 && waited < 15000; waited += 20) Sleep(20);
    /* The shared listener and DHT may only go once every session is closed. If a background
       close is still stuck in a tracker call, leave them for the process exit instead. */
    if (g_torrent_ready && InterlockedCompareExchange(&g_torrent_closers, 0, 0) == 0) { tor_global_shutdown(); g_torrent_ready = 0; }
}

static int add_torrent(const unsigned char *torrent, size_t size, const wchar_t *magnet, const wchar_t *directory,
        int start_now, int choose, const int *skip, int skip_count, wchar_t *error, size_t error_count) {
    if (error && error_count) error[0] = 0;
    if (!g_initialized) return 0;
    if (!g_torrent_ready) g_torrent_ready = tor_global_init();
    if (!g_torrent_ready) {
        copy_text(error, error_count, L"Windows networking could not be started for torrents.");
        return 0;
    }
    TorStats summary;
    ZeroMemory(&summary, sizeof(summary));
    if (!tor_inspect(torrent, size, magnet, &summary, NULL, NULL, error, error_count)) {
        if (error && error_count && !error[0]) copy_text(error, error_count, L"This is not a valid torrent file or magnet link.");
        return 0;
    }
    EnterCriticalSection(&g_lock);
    InternalJob *job = NULL;
    int duplicate = 0;
    for (int i = 0; i < DD_MAX_JOBS; ++i) {
        if (!g_jobs[i].used) { if (!job) job = &g_jobs[i]; continue; }
        if (!g_jobs[i].removed && g_jobs[i].pub.kind == DD_KIND_TORRENT
            && !memcmp(g_jobs[i].pub.info_hash, summary.info_hash, 20)) duplicate = 1;
    }
    const wchar_t *target = directory && *directory ? directory : g_settings.download_dir;
    wchar_t folder[DD_PATH_LEN], root[DD_PATH_LEN];
    DWORD length = GetFullPathNameW(target, DD_PATH_LEN, folder, NULL);
    int good = length > 0 && length < DD_PATH_LEN - 100 && summary.name[0]
        && length + wcslen(summary.name) + 2 < DD_PATH_LEN - 100 && join_path(root, DD_PATH_LEN, folder, summary.name);
    const wchar_t *problem = NULL;
    if (g_stopping) problem = L"Delta is closing.";
    else if (duplicate) problem = L"This torrent is already in the list.";
    else if (!job) problem = L"The download list is full (256 items). Remove an item first.";
    else if (!good) problem = L"The destination folder path is too long or invalid.";
    else if (destination_in_use(root, NULL) || GetFileAttributesW(root) != INVALID_FILE_ATTRIBUTES)
        problem = L"The destination already exists or is used by another download. Choose another folder; existing files are never overwritten.";
    if (problem) {
        LeaveCriticalSection(&g_lock);
        copy_text(error, error_count, problem);
        return 0;
    }
    ZeroMemory(job, sizeof(*job));
    job->used = 1;
    job->pub.id = g_next_id++;
    job->pub.kind = DD_KIND_TORRENT;
    if (magnet && *magnet) copy_text(job->pub.url, DD_URL_LEN, magnet);
    else swprintf(job->pub.url, DD_URL_LEN, L"torrent:%ls", summary.name);
    copy_text(job->pub.path, DD_PATH_LEN, root);
    copy_text(job->pub.name, DD_NAME_LEN, summary.name);
    copy_text(job->pub.category, 32, summary.file_count == 1 ? category(summary.name) : L"Other");
    memcpy(job->pub.info_hash, summary.info_hash, 20);
    job->pub.total = summary.total_size;
    job->pub.file_count = summary.file_count;
    job->pub.status = start_now ? DD_QUEUED : DD_PAUSED;
    job->choosing = choose;
    if (choose) {
        /* A .torrent already holds its file list; a magnet has to fetch it from peers first. */
        job->pub.status = magnet && *magnet ? DD_QUEUED : DD_PAUSED;
        copy_text(job->pub.detail, DD_DETAIL_LEN, magnet && *magnet ? L"Getting the file list" : L"Choose the files to download");
    }
    FILETIME now;
    GetSystemTimeAsFileTime(&now);
    job->pub.added = ((uint64_t)now.dwHighDateTime << 32) | now.dwLowDateTime;
    /* Open the session now: this stores the torrent metadata in the state folder, so the job
       survives a restart even when it was added paused. */
    TorConfig config;
    ZeroMemory(&config, sizeof(config));
    config.state_dir = g_parts;
    config.job_id = job->pub.id;
    config.save_dir = folder;
    config.magnet = magnet && *magnet ? magnet : NULL;
    config.torrent = torrent;
    config.torrent_size = size;
    config.listen_port = g_settings.torrent_incoming ? g_settings.torrent_port : 0;
    config.max_peers = g_settings.torrent_max_peers;
    config.seed_ratio_percent = g_settings.seed_ratio_percent;
    config.host.take_download = torrent_take_download;
    config.host.take_upload = torrent_take_upload;
    config.hold_after_metadata = choose;
    job->tor = tor_open(&config, error, error_count);
    if (!job->tor) {
        if (error && error_count && !error[0]) copy_text(error, error_count, L"The torrent could not be opened.");
        ZeroMemory(job, sizeof(*job));
        LeaveCriticalSection(&g_lock);
        return 0;
    }
    for (int i = 0; skip && i < skip_count; ++i) tor_set_file_wanted(job->tor, skip[i], 0);
    rebuild_job_index();
    int id = (int)job->pub.id;
    LeaveCriticalSection(&g_lock);
    dd_save();
    dd_tick();
    return id;
}

int dd_add_torrent(const unsigned char *torrent, size_t size, const wchar_t *magnet, const wchar_t *directory,
        int start_now, const int *skip, int skip_count, wchar_t *error, size_t error_count) {
    return add_torrent(torrent, size, magnet, directory, start_now, 0, skip, skip_count, error, error_count);
}

int dd_add_torrent_choose(const unsigned char *torrent, size_t size, const wchar_t *magnet, const wchar_t *directory,
        wchar_t *error, size_t error_count) {
    return add_torrent(torrent, size, magnet, directory, 1, 1, NULL, 0, error, error_count);
}

/* Ends the wait for a choice (g_lock held): whatever is selected now will be downloaded. */
static void release_choice(InternalJob *job) {
    job->choosing = 0;
    if (job->tor) tor_set_hold(job->tor, 0);
}

int dd_torrent_choosing(uint32_t id) {
    EnterCriticalSection(&g_lock);
    InternalJob *job = find_job(id);
    int choosing = job && job->choosing;
    LeaveCriticalSection(&g_lock);
    return choosing;
}

int dd_torrent_choose(uint32_t id, const int *skip, int skip_count, int start_now) {
    EnterCriticalSection(&g_lock);
    InternalJob *job = find_job(id);
    if (!job || !job->choosing) {
        LeaveCriticalSection(&g_lock);
        return 0;
    }
    release_choice(job);
    TorStats stats;
    ZeroMemory(&stats, sizeof(stats));
    if (job->tor) tor_get_stats(job->tor, &stats);
    if (stats.have_metadata) {
        for (int i = 0; skip && i < skip_count; ++i) tor_set_file_wanted(job->tor, skip[i], 0);
        tor_get_stats(job->tor, &stats);
        job->pub.total = stats.total_wanted;
        job->pub.downloaded = stats.done_wanted;
    }
    job->pub.detail[0] = 0;
    if (!start_now) {
        torrent_halt(job);
        job->pub.status = DD_PAUSED;
    } else if (!job->tor_running) {
        job->requeue = 1;
        job->pub.status = DD_QUEUED;
    }
    LeaveCriticalSection(&g_lock);
    dd_save();
    dd_tick();
    return 1;
}

int dd_torrent_files(uint32_t id, void *files, int capacity) {
    int count = 0;
    wchar_t error[DD_ERROR_LEN];
    EnterCriticalSection(&g_lock);
    InternalJob *job = find_job(id);
    if (job && job->pub.kind == DD_KIND_TORRENT && torrent_open(job, error, DD_ERROR_LEN)) {
        count = tor_get_files(job->tor, files, capacity);
    }
    LeaveCriticalSection(&g_lock);
    return count;
}

int dd_torrent_peers(uint32_t id, void *peers, int capacity) {
    int count = 0;
    EnterCriticalSection(&g_lock);
    InternalJob *job = find_job(id);
    if (job && job->tor && job->tor_running) count = tor_get_peers(job->tor, peers, capacity);
    LeaveCriticalSection(&g_lock);
    return count;
}

int dd_torrent_trackers(uint32_t id, void *trackers, int capacity) {
    int count = 0;
    EnterCriticalSection(&g_lock);
    InternalJob *job = find_job(id);
    if (job && job->tor) count = tor_get_trackers(job->tor, trackers, capacity);
    LeaveCriticalSection(&g_lock);
    return count;
}

int dd_torrent_piece_map(uint32_t id, unsigned char *cells, int capacity) {
    int count = 0;
    EnterCriticalSection(&g_lock);
    InternalJob *job = find_job(id);
    if (job && job->tor) count = tor_get_piece_map(job->tor, cells, capacity);
    LeaveCriticalSection(&g_lock);
    return count;
}

int dd_torrent_set_wanted(uint32_t id, int file_index, int wanted) {
    int ok = 0;
    wchar_t error[DD_ERROR_LEN];
    EnterCriticalSection(&g_lock);
    InternalJob *job = find_job(id);
    if (job && job->pub.kind == DD_KIND_TORRENT && torrent_open(job, error, DD_ERROR_LEN)) {
        ok = tor_set_file_wanted(job->tor, file_index, wanted);
        if (ok) {
            TorStats stats;
            tor_get_stats(job->tor, &stats);
            job->pub.total = stats.total_wanted;
            job->pub.downloaded = stats.done_wanted;
            /* Selecting another file of a finished torrent gives it work again. */
            if (job->pub.status == DD_COMPLETED && stats.done_wanted < stats.total_wanted) job->pub.status = DD_PAUSED;
        }
    }
    LeaveCriticalSection(&g_lock);
    if (ok) dd_save();
    return ok;
}

#else   /* DD_NO_TORRENT: builds of the engine that leave the torrent module out (test harnesses) */

static void torrent_tick(InternalJob *job, ULONGLONG now) { (void)job; (void)now; }
static int torrent_begin(InternalJob *job) {
    job->pub.status = DD_ERROR;
    copy_text(job->pub.error, DD_ERROR_LEN, L"Torrent support is not included in this build.");
    return 0;
}
static void torrent_halt(InternalJob *job) { (void)job; }
static void torrent_discard(InternalJob *job, int delete_partial) { (void)job; (void)delete_partial; }
static void torrent_shutdown_all(void) {}
static void torrent_settings_changed(void) {}
static void release_choice(InternalJob *job) { job->choosing = 0; }
int dd_add_torrent_choose(const unsigned char *torrent, size_t size, const wchar_t *magnet, const wchar_t *directory,
        wchar_t *error, size_t error_count) {
    (void)torrent; (void)size; (void)magnet; (void)directory;
    copy_text(error, error_count, L"Torrent support is not included in this build.");
    return 0;
}
int dd_torrent_choosing(uint32_t id) { (void)id; return 0; }
int dd_torrent_choose(uint32_t id, const int *skip, int skip_count, int start_now) { (void)id; (void)skip; (void)skip_count; (void)start_now; return 0; }
int dd_add_torrent(const unsigned char *torrent, size_t size, const wchar_t *magnet, const wchar_t *directory,
        int start_now, const int *skip, int skip_count, wchar_t *error, size_t error_count) {
    (void)torrent; (void)size; (void)magnet; (void)directory; (void)start_now; (void)skip; (void)skip_count;
    copy_text(error, error_count, L"Torrent support is not included in this build.");
    return 0;
}
int dd_torrent_files(uint32_t id, void *files, int capacity) { (void)id; (void)files; (void)capacity; return 0; }
int dd_torrent_peers(uint32_t id, void *peers, int capacity) { (void)id; (void)peers; (void)capacity; return 0; }
int dd_torrent_trackers(uint32_t id, void *trackers, int capacity) { (void)id; (void)trackers; (void)capacity; return 0; }
int dd_torrent_piece_map(uint32_t id, unsigned char *cells, int capacity) { (void)id; (void)cells; (void)capacity; return 0; }
int dd_torrent_set_wanted(uint32_t id, int file_index, int wanted) { (void)id; (void)file_index; (void)wanted; return 0; }

#endif
