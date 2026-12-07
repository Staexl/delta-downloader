/* Page videos saved by yt-dlp (docs\GRABBERS_2.1.md section 4.2). Included at the end of engine.c, so it can use
 * the engine's private state. media_run runs on the job's worker thread; yt-dlp's output is read on that thread
 * too (ytdlp.c), and pause or remove ends the whole yt-dlp process tree through its Job object. */
#include "ytdlp.h"

static int media_cancelled(void *context) {
    return cancelled((InternalJob *)context);
}

/* Copies what one line of yt-dlp output changed into the job. */
static void media_update(void *context, const YtState *state, int kind) {
    InternalJob *job = context;
    EnterCriticalSection(&g_lock);
    if (kind == YT_LINE_PROGRESS) {
        job->pub.status = DD_DOWNLOADING;
        job->pub.downloaded = state->bytes;
        job->pub.total = state->size;
        if (!state->merging) job->pub.detail[0] = 0;
    } else if (kind == YT_LINE_MERGING) {
        /* ffmpeg is at work: turning the sound into an MP3, joining separate video and sound, or tidying one file. */
        copy_text(job->pub.detail, DD_DETAIL_LEN, job->request && job->request->format == DD_FORMAT_MP3 ? L"Converting to MP3"
            : state->joining ? L"Merging video and sound" : L"Finishing the video");
    } else if (kind == YT_LINE_TITLE && !state->file[0]) {
        /* The title names the job until yt-dlp reports the file itself. */
        wchar_t name[DD_NAME_LEN];
        copy_text(name, DD_NAME_LEN, state->title);
        sanitize_filename(name);
        copy_text(job->pub.name, DD_NAME_LEN, name);
    } else if (kind == YT_LINE_FILE && (state->file[1] == L':' || (state->file[0] == L'\\' && state->file[1] == L'\\'))) {
        set_destination(job, state->file);
    }
    LeaveCriticalSection(&g_lock);
    if (kind == YT_LINE_PROGRESS) InterlockedExchange64(&job->progress_time, (LONG64)GetTickCount64());
}

static void media_run(InternalJob *job) {
    wchar_t temp[DD_PATH_LEN], folder[DD_PATH_LEN];
    const JobRequest *request = job->request;
    YtCookie *cookies = NULL;
    int cookie_count = 0;
    stream_dir(job, temp);
    EnterCriticalSection(&g_lock);
    parent_path(job->pub.path, folder);
    copy_text(job->pub.detail, DD_DETAIL_LEN, L"Starting yt-dlp");
    job->attempt_started = 1;
    job->attempt_bytes = job->pub.downloaded;
    /* dd_tick's speed sample starts with this run. */
    job->sample_time = GetTickCount64();
    job->sample_bytes = job->pub.downloaded;
    LeaveCriticalSection(&g_lock);
    /* Cookies go to yt-dlp in a cookies.txt file (ytdlp_download writes and deletes it), never on its command line. */
    if (request && request->cookie_count > 0 && (cookies = calloc((size_t)request->cookie_count, sizeof(YtCookie))) != NULL) {
        for (int i = 0; i < request->cookie_count; ++i) {
            const JobCookie *from = &request->cookies[i];
            YtCookie *to = &cookies[cookie_count++];
            to->name = from->name; to->value = from->value; to->domain = from->domain; to->path = from->path;
            to->secure = from->secure; to->host_only = from->host_only; to->http_only = from->http_only;
            to->expires = from->expires;
        }
    }
    int format = request ? request->format : DD_FORMAT_BEST;
    YtJob run = { job->pub.url, folder, temp, request ? request->referrer : NULL, request ? request->user_agent : NULL,
        cookies, cookie_count, media_update, media_cancelled, job, request_format_height(format), format == DD_FORMAT_MP3 };
    YtOutcome outcome;
    int result = ytdlp_download(&run, &outcome);
    free(cookies);
    if (result == YT_DONE) {
        uint64_t size = file_size(outcome.file, NULL);
        EnterCriticalSection(&g_lock);
        set_destination(job, outcome.file);
        job->pub.total = job->pub.downloaded = size;
        job->size_known = 1;
        job->pub.status = DD_COMPLETED;
        job->pub.error[0] = 0;
        job->pub.detail[0] = 0;
        LeaveCriticalSection(&g_lock);
        ytdlp_clear_temp(temp);
        debug_event(L"page video completed", job->pub.id, 0);
    } else if (result != YT_CANCELLED && !cancelled(job)) {
        /* No automatic retry for page videos: Resume or Retry runs yt-dlp again. */
        note_failure(job, result == YT_NEEDS_TOOL ? DD_FAIL_LOCAL : DD_FAIL_SOURCE);
        set_error(job, outcome.message[0] ? outcome.message : L"yt-dlp could not save this video.");
    }
}
