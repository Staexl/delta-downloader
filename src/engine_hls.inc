/* Native HLS jobs (docs\GRABBERS_2.1.md section 4.1) and what both stream kinds share. Included at the end of
 * engine.c after engine_media.inc. hls_run runs on the job's worker thread; hls.c starts the segment workers and
 * reaches the network only through hls_fetch, which sends every request the way the job's other requests go
 * (job_request: the browser's cookies, referrer and user agent on every hop). */
#include "hls.h"

/* <state>\parts\job-<id>: a stream's segments (HLS) or yt-dlp's temporary files (page videos). */
static void stream_dir(const InternalJob *job, wchar_t *out) {
    wchar_t name[48], path[DD_PATH_LEN];
    swprintf(name, 48, L"job-%lu", (unsigned long)job->pub.id);
    join_path(path, DD_PATH_LEN, g_parts, name);
    DWORD length = GetFullPathNameW(path, DD_PATH_LEN, out, NULL);
    if (!length || length >= DD_PATH_LEN) copy_text(out, DD_PATH_LEN, path);
}
static void stream_discard(InternalJob *job) {
    wchar_t folder[DD_PATH_LEN];
    stream_dir(job, folder);
    if (job->pub.kind == DD_KIND_HLS) hls_parts_clear(folder);
    else ytdlp_clear_temp(folder);
}
/* A paused stream after a restart: the bytes and segments already on disk. Called by load_state. */
static void stream_loaded(InternalJob *job) {
    wchar_t folder[DD_PATH_LEN];
    HlsPartsState state;
    if (job->pub.kind != DD_KIND_HLS) return;
    stream_dir(job, folder);
    if (!hls_parts_scan(folder, &state)) return;
    job->pub.downloaded = state.bytes_done;
    job->pub.segment_done[0] = (uint64_t)state.segments_done;
    job->pub.segment_size[0] = (uint64_t)state.segments_total;
}

/* One request for hls.c: a playlist, a key, an init section or a segment. */
static int hls_fetch(void *context, const HlsRequest *request, HlsSink *sink, HlsResponse *response) {
    InternalJob *job = context;
    wchar_t headers[DD_HEADER_LEN], final[DD_URL_LEN];
    HttpRequest req;
    DWORD code = 0;
    if (request->has_range) swprintf(headers, DD_HEADER_LEN, L"Range: bytes=%llu-%llu\r\nAccept-Encoding: identity\r\n",
        (unsigned long long)request->offset, (unsigned long long)(request->offset + request->length - 1));
    else copy_text(headers, DD_HEADER_LEN, L"Accept-Encoding: identity\r\n");
    final[0] = 0;
    if (!job_request(job, request->url, L"GET", headers, &req, &code, request->attempt, final)) {
        windows_error(response->message, HLS_MESSAGE_LEN, L"Could not connect to the stream server", code);
        response->failure = transient_winhttp(code) ? HLS_FAIL_NETWORK : HLS_FAIL_SOURCE;
        return 0;
    }
    response->status = (int)req.status;
    if (final[0] && wcscmp(final, request->url)) copy_text(response->final_url, HLS_URL_LEN, final);
    if (req.status < 200 || req.status > 299) {
        response->failure = transient_status(req.status) ? HLS_FAIL_NETWORK : HLS_FAIL_SOURCE;
        swprintf(response->message, HLS_MESSAGE_LEN, L"The stream server answered HTTP %lu.", (unsigned long)req.status);
        close_http(&req);
        return 0;
    }
    if (!identity_encoding(&req)) {
        response->failure = HLS_FAIL_SOURCE;
        copy_text(response->message, HLS_MESSAGE_LEN, L"The server returned an unsupported content encoding.");
        close_http(&req);
        return 0;
    }
    if (request->has_range) {
        uint64_t first, last, total;
        if (req.status != 206 || !parse_range(&req, &first, &last, &total) || first != request->offset
            || last != request->offset + request->length - 1) {
            response->failure = HLS_FAIL_SOURCE;
            copy_text(response->message, HLS_MESSAGE_LEN, L"The server did not send the requested part of the stream.");
            close_http(&req);
            return 0;
        }
    }
    unsigned char *buffer = malloc(DD_BUFFER_SIZE);
    int ok = buffer != NULL;
    if (!ok) {
        response->failure = HLS_FAIL_NETWORK;
        copy_text(response->message, HLS_MESSAGE_LEN, L"Could not allocate the download connection buffer.");
    }
    while (ok) {
        DWORD available = 0, received = 0;
        /* A synchronous WinHttpReadData waits for a full buffer; ask what has arrived so bytes count as they come. */
        if (!WinHttpQueryDataAvailable(req.request, &available)
            || (available && !WinHttpReadData(req.request, buffer, available < DD_BUFFER_SIZE ? available : DD_BUFFER_SIZE, &received))) {
            windows_error(response->message, HLS_MESSAGE_LEN, L"The connection stopped before the stream part arrived", GetLastError());
            response->failure = HLS_FAIL_NETWORK;
            ok = 0;
            break;
        }
        if (!received) break;
        if (!throttle(job, received) || !hls_sink_write(sink, buffer, received)) { ok = 0; break; }
        InterlockedExchange64(&job->progress_time, (LONG64)GetTickCount64());
    }
    free(buffer);
    close_http(&req);
    return ok;
}
static int hls_job_cancelled(void *context) {
    return cancelled((InternalJob *)context);
}
static void hls_job_progress(void *context, const HlsProgress *progress) {
    InternalJob *job = context;
    EnterCriticalSection(&g_lock);
    job->pub.downloaded = progress->bytes;
    job->pub.total = progress->estimate;
    job->pub.segment_done[0] = (uint64_t)progress->segments_done;
    job->pub.segment_size[0] = (uint64_t)progress->segments_total;
    if (job->pub.status == DD_DOWNLOADING)
        swprintf(job->pub.detail, DD_DETAIL_LEN, L"Segment %d of %d", progress->segments_done, progress->segments_total);
    LeaveCriticalSection(&g_lock);
}
/* Another download already uses this path (the assembled file then takes "name (2).ext"). */
static int hls_name_taken(void *context, const wchar_t *path) {
    EnterCriticalSection(&g_lock);
    int taken = destination_in_use(path, (const InternalJob *)context);
    LeaveCriticalSection(&g_lock);
    return taken;
}
/* Gives the job's file the extension the stream needs (.mp4 for fMP4) before anything is assembled. */
static void hls_fix_extension(InternalJob *job, const wchar_t *extension) {
    wchar_t path[DD_PATH_LEN];
    EnterCriticalSection(&g_lock);
    copy_text(path, DD_PATH_LEN, job->pub.path);
    wchar_t *slash = wcsrchr(path, L'\\'), *dot = wcsrchr(slash ? slash : path, L'.');
    if (!dot || _wcsicmp(dot, extension)) {
        if (dot) *dot = 0;
        if (wcslen(path) + wcslen(extension) < DD_PATH_LEN - 100) {
            wcscat(path, extension);
            if (claim_destination(path, job, 1)) set_destination(job, path);
        }
    }
    LeaveCriticalSection(&g_lock);
}
/* Returns 1 when the stream was handed over to yt-dlp (the job is a page video job now). */
static int hls_run(InternalJob *job) {
    wchar_t folder[DD_PATH_LEN], url[DD_URL_LEN], destination[DD_PATH_LEN], final[DD_PATH_LEN];
    HlsPlaylist media;
    HlsResult result;
    uint64_t size = 0;
    stream_dir(job, folder);
    EnterCriticalSection(&g_lock);
    copy_text(url, DD_URL_LEN, job->pub.url);
    int workers = job->pub.requested_connections ? job->pub.requested_connections : g_settings.connections;
    copy_text(job->pub.detail, DD_DETAIL_LEN, L"Reading the stream playlist");
    LeaveCriticalSection(&g_lock);
    /* job->request never changes while the job exists, so it is read without the lock. */
    HlsRunOptions options = { hls_fetch, job, hls_job_cancelled, hls_job_progress, job, workers, 0,
        job->request ? request_format_height(job->request->format) : 0 };
    int code = hls_prepare(url, &options, &media, &result);
    if (code == HLS_ERR_SEPARATE_AUDIO && !cancelled(job)) {
        wchar_t tool[DD_PATH_LEN];
        if (ytdlp_find(YT_TOOL_YTDLP, tool, DD_PATH_LEN)) {
            /* Every variant keeps its sound separately: yt-dlp joins them (same link, same browser options). */
            hls_parts_clear(folder);
            EnterCriticalSection(&g_lock);
            job->pub.kind = DD_KIND_MEDIA;
            job->pub.segment_done[0] = job->pub.segment_size[0] = 0;
            job->pub.downloaded = job->pub.total = 0;
            job->pub.connections = 1;
            copy_text(job->pub.detail, DD_DETAIL_LEN, L"This stream keeps its sound separately. yt-dlp saves it.");
            LeaveCriticalSection(&g_lock);
            debug_event(L"stream handed to yt-dlp", job->pub.id, 0);
            return 1;
        }
    }
    if (code == HLS_OK) {
        hls_fix_extension(job, hls_output_extension(&media));
        EnterCriticalSection(&g_lock);
        job->pub.segment_size[0] = (uint64_t)media.segment_count;
        job->pub.connections = workers;
        job->pub.status = DD_DOWNLOADING;
        job->sample_time = GetTickCount64();
        job->sample_bytes = job->pub.downloaded;
        job->attempt_started = 1;
        job->attempt_bytes = job->pub.downloaded;
        job->pub.detail[0] = 0;
        InterlockedExchange64(&job->progress_time, (LONG64)job->sample_time);
        LeaveCriticalSection(&g_lock);
        dd_save();
        code = hls_download(&media, folder, &options, &result);
        if (code == HLS_OK) {
            EnterCriticalSection(&g_lock);
            copy_text(destination, DD_PATH_LEN, job->pub.path);
            copy_text(job->pub.detail, DD_DETAIL_LEN, L"Joining the segments");
            LeaveCriticalSection(&g_lock);
            HlsAssembleOptions assemble = { 1, hls_name_taken, hls_job_cancelled, job };
            code = hls_assemble(folder, &media, destination, &assemble, final, DD_PATH_LEN, &size, &result);
        }
        if (code == HLS_OK) {
            EnterCriticalSection(&g_lock);
            set_destination(job, final);
            job->pub.total = job->pub.downloaded = size;
            job->size_known = 1;
            job->pub.segment_done[0] = job->pub.segment_size[0] = (uint64_t)media.segment_count;
            job->pub.status = DD_COMPLETED;
            job->pub.error[0] = 0;
            job->pub.detail[0] = 0;
            LeaveCriticalSection(&g_lock);
            hls_parts_clear(folder);
            debug_event(L"stream completed", job->pub.id, 0);
        }
        hls_free(&media);
    }
    if (code != HLS_OK && code != HLS_ERR_CANCELLED && !cancelled(job)) {
        LONG kind = DD_FAIL_SOURCE;
        if (code == HLS_ERR_LOCAL || (code == HLS_ERR_FETCH && result.failure == HLS_FAIL_LOCAL)) kind = DD_FAIL_LOCAL;
        else if (code == HLS_ERR_FETCH && result.failure == HLS_FAIL_NETWORK) kind = DD_FAIL_NETWORK;
        note_failure(job, kind);
        set_error(job, result.message[0] ? result.message : hls_error_text(code));
    }
    return 0;
}

/* The worker thread of an HLS or page video job: the same end states as job_worker (completed, paused or queued,
   or settle_failure, which parks a stream whose server is not answering). */
static DWORD WINAPI stream_worker(void *argument) {
    InternalJob *job = argument;
    int handed_over = 0;
    if (job->pub.kind == DD_KIND_MEDIA) media_run(job);
    else handed_over = hls_run(job);
    EnterCriticalSection(&g_lock);
    if (job->pub.status == DD_COMPLETED) {
        job->pub.retries = 0; job->sources_failed = 0; job->outage_started = 0; job->pub.detail[0] = 0;
    } else if (job->cancel) {
        job->pub.status = job->requeue ? DD_QUEUED : DD_PAUSED;
        if (!handed_over) job->pub.detail[0] = 0;
    } else if (handed_over) {
        job->pub.status = DD_QUEUED;
    } else {
        settle_failure(job);
    }
    job->pub.speed = 0;
    LeaveCriticalSection(&g_lock);
    dd_save();
    return 0;
}

int dd_add_stream(const wchar_t *url, int kind, const wchar_t *directory, int start_now, const DDAddOptions *options,
        wchar_t *error, size_t error_count) {
    wchar_t name[DD_NAME_LEN], stem[DD_NAME_LEN] = L"", path[DD_PATH_LEN], absolute[DD_PATH_LEN], pending[DD_PATH_LEN] = L"";
    if (error && error_count) error[0] = 0;
    if (!g_initialized || !valid_url(url)) { copy_text(error, error_count, L"Enter a complete http:// or https:// URL without embedded credentials."); return 0; }
    if (kind != DD_KIND_HLS && kind != DD_KIND_MEDIA) { copy_text(error, error_count, L"Choose a stream playlist or a video page."); return 0; }
    if (options && !options_valid(options)) { copy_text(error, error_count, L"The browser details of this download are not valid."); return 0; }
    /* The sound alone as an MP3 is yt-dlp's work (with ffmpeg), for a stream playlist too. */
    int mp3 = options && options->format == DD_FORMAT_MP3;
    if (mp3) kind = DD_KIND_MEDIA;
    /* The browser's title names the output; without one its file name (minus the extension), then the link. */
    const wchar_t *title = options && options->title && options->title[0] ? options->title : NULL;
    if (!title && options && options->filename) {
        const wchar_t *slash = wcsrchr(options->filename, L'/'), *backslash = wcsrchr(options->filename, L'\\');
        if (backslash && (!slash || backslash > slash)) slash = backslash;
        copy_text(stem, DD_NAME_LEN, slash ? slash + 1 : options->filename);
        wchar_t *dot = wcsrchr(stem, L'.');
        if (dot && dot != stem) *dot = 0;
        if (stem[0]) title = stem;
    }
    if (kind == DD_KIND_HLS) hls_output_name(title, url, L".ts", name, DD_NAME_LEN);
    else if (title) hls_output_name(title, NULL, L"", name, DD_NAME_LEN);
    else copy_text(name, DD_NAME_LEN, mp3 ? L"Page audio" : L"Page video");
    int failed;
    JobRequest *request = copy_request(options, &failed);
    if (failed || (request && !write_request_file(request, pending))) {
        free_request(request);
        copy_text(error, error_count, L"The browser details of this download could not be saved."); return 0;
    }
    EnterCriticalSection(&g_lock);
    const wchar_t *target = directory && *directory ? directory : g_settings.download_dir;
    int good = wcslen(target) + wcslen(name) + 2 < DD_PATH_LEN - 100 && join_path(path, DD_PATH_LEN, target, name);
    if (good) { DWORD count = GetFullPathNameW(path, DD_PATH_LEN, absolute, NULL); good = count > 0 && count < DD_PATH_LEN - 100; }
    /* A stream never refuses a taken name: the output becomes "name (2).ext". */
    if (good) good = claim_destination(absolute, NULL, 1);
    InternalJob *job = NULL;
    if (good) for (int i = 0; i < DD_MAX_JOBS && !job; ++i) if (!g_jobs[i].used) job = &g_jobs[i];
    if (!good || !job || g_stopping) {
        LeaveCriticalSection(&g_lock);
        if (pending[0]) DeleteFileW(pending);
        free_request(request);
        copy_text(error, error_count, !job && good ? L"The download list is full (256 items). Remove an item first." : L"The destination folder is too long or invalid."); return 0;
    }
    ZeroMemory(job, sizeof(*job));
    job->used = 1;
    job->pub.id = g_next_id++;
    if (!request) delete_request_file(job->pub.id);
    else if (!commit_request_file(pending, job->pub.id)) {
        job->used = 0;
        LeaveCriticalSection(&g_lock);
        DeleteFileW(pending);
        free_request(request);
        copy_text(error, error_count, L"The browser details of this download could not be saved."); return 0;
    }
    job->request = request;
    job->pub.kind = kind;
    copy_text(job->pub.url, DD_URL_LEN, url);
    set_destination(job, absolute);
    copy_text(job->pub.category, 32, mp3 ? L"Music" : L"Videos");
    job->pub.status = start_now ? DD_QUEUED : DD_PAUSED;
    job->pub.connections = kind == DD_KIND_HLS ? g_settings.connections : 1;
    if (options) job->pub.requested_connections = options->connections;
    FILETIME now;
    GetSystemTimeAsFileTime(&now);
    job->pub.added = ((uint64_t)now.dwHighDateTime << 32) | now.dwLowDateTime;
    rebuild_job_index();
    int id = (int)job->pub.id;
    LeaveCriticalSection(&g_lock);
    dd_save();
    dd_tick();
    return id;
}
int dd_job_format(uint32_t id) {
    int format = DD_FORMAT_BEST;
    if (!g_initialized) return format;
    EnterCriticalSection(&g_lock);
    InternalJob *job = find_job(id);
    if (job && job->request) format = job->request->format;
    LeaveCriticalSection(&g_lock);
    return format;
}
int dd_job_page(uint32_t id, wchar_t *page, size_t count) {
    if (page && count) page[0] = 0;
    if (!g_initialized) return 0;
    EnterCriticalSection(&g_lock);
    InternalJob *job = find_job(id);
    if (job && job->request && job->request->page) copy_text(page, count, job->request->page);
    LeaveCriticalSection(&g_lock);
    return job != NULL;
}
