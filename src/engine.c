#ifndef _WIN32_WINNT
#define _WIN32_WINNT 0x0602
#endif
#include "delta.h"
#include "json.h"
#include "request.h"
#include <winhttp.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <wchar.h>
#include <wctype.h>
#include <errno.h>
#include <bcrypt.h>
#include <stddef.h>

#define DD_USER_AGENT L"DeltaDownloader/2.2"
#define DD_MAX_REDIRECTS 10
#define DD_REQUEST_FILE_MAX (4u * 1024u * 1024u)   /* a saved browser-options file larger than this is ignored */
#define DD_STATE_VERSION 5
#define DD_BUFFER_SIZE 65536
#define DD_RETRIES 3
/* A connection that hits a network failure keeps retrying for as long as the job as a whole
   received data within this window. After that the job is parked and retried with backoff. */
#define DD_STALL_PATIENCE_MS 15000
#define DD_MAX_MIRRORS 16
/* Why a transfer attempt stopped. The highest value wins when connections disagree. */
#define DD_FAIL_NETWORK 1   /* outage: timeouts, resets, DNS, HTTP 5xx/429 — retry later, try mirrors */
#define DD_FAIL_SOURCE 2    /* this address is wrong for good: HTTP 4xx, changed file — try mirrors */
#define DD_FAIL_LOCAL 3     /* disk, checksum, destination — needs the user */
#define DD_HEADER_LEN 1024
#define DD_HOST_LEN 512
#define DD_INDEX_SIZE 1024
typedef struct InternalJob InternalJob;
typedef struct { InternalJob *job; int index; } SegmentTask;
/* Browser options of a job (docs\GRABBERS_2.1.md section 3), kept in <state>\requests\job-<id>.json. Set when the
   job is added or loaded and never changed afterwards; freed only when the job's slot is cleared after its worker
   ended, so workers read it without the lock. */
typedef struct {
    wchar_t *name, *value, *domain, *path;
    int secure, host_only, http_only;
    double expires;
} JobCookie;
typedef struct {
    wchar_t *referrer, *user_agent, *title, *page;
    JobCookie *cookies;
    int cookie_count, rename_if_exists;
    int format;                      /* DD_FORMAT_* a stream or page video is saved as (2.2) */
} JobRequest;
struct InternalJob {
    DDJob pub;
    HANDLE thread;
    volatile LONG cancel, failed;
    int used, removed, size_known, requeue, allow_server_name;
    wchar_t etag[DD_ETAG_LEN], modified[DD_MODIFIED_LEN];
    ULONGLONG sample_time;
    uint64_t sample_bytes;
    /* --- outage handling --- */
    wchar_t source[DD_URL_LEN];      /* address used by the running attempt (url or a mirror) */
    int validator_source;            /* source index the stored ETag/Last-Modified came from; -1 = unknown */
    volatile LONG failure_kind;      /* DD_FAIL_* of the running attempt */
    volatile LONG64 progress_time;   /* GetTickCount64 when the job last received data */
    ULONGLONG outage_started;        /* first failure of the current outage; 0 while healthy */
    int sources_failed;              /* sources tried without progress in the current round */
    int attempt_started;
    uint64_t attempt_bytes;          /* downloaded when the running attempt began transferring */
    /* --- torrents --- */
    struct TorSession *tor;
    int tor_running;
    ULONGLONG tor_started_at;
    int choosing;                    /* waiting for the user to pick files (not saved: after a restart it is just paused) */
    /* --- browser requests: NULL for a job without options (it behaves exactly as in 2.0) --- */
    JobRequest *request;
};
typedef struct { DDJob pub; int size_known; wchar_t etag[DD_ETAG_LEN], modified[DD_MODIFIED_LEN]; int validator_source; } DiskJob;
/* State version 4 layouts (releases 1.2.0 to 1.3.0), kept for migration. */
typedef struct {
    uint32_t id;
    wchar_t url[DD_URL_LEN], path[DD_PATH_LEN], name[DD_NAME_LEN];
    wchar_t error[DD_ERROR_LEN], category[32];
    DDStatus status;
    uint64_t total, downloaded, segment_done[DD_MAX_SEGMENTS], segment_size[DD_MAX_SEGMENTS];
    double speed;
    int connections, resumable;
    uint64_t added;
    wchar_t expected_hash[DD_HASH_LEN];
    int requested_connections, hash_verified;
} V4Job;
typedef struct {
    wchar_t download_dir[DD_PATH_LEN];
    int max_parallel, connections, speed_limit_kbps;
    int schedule_enabled, schedule_start_minute, schedule_end_minute;
    wchar_t proxy[DD_PROXY_LEN];
    int clipboard_monitor;
} V4Settings;
typedef struct { V4Job pub; int size_known; wchar_t etag[DD_ETAG_LEN], modified[DD_MODIFIED_LEN]; } V4DiskJob;
typedef struct { char magic[8]; uint32_t version, item_size, count, next_id; V4Settings settings; uint64_t checksum; } V4DiskHeader;
_Static_assert(offsetof(DDJob, hash_verified) == offsetof(V4Job, hash_verified) && offsetof(DDJob, kind) <= sizeof(V4Job), "Version 4 job layout changed");
_Static_assert(offsetof(DDSettings, clipboard_monitor) == offsetof(V4Settings, clipboard_monitor), "Version 4 settings layout changed");
typedef struct {
    uint32_t id;
    wchar_t url[DD_URL_LEN], path[DD_PATH_LEN], name[DD_NAME_LEN];
    wchar_t error[DD_ERROR_LEN], category[32];
    DDStatus status;
    uint64_t total, downloaded, segment_done[DD_MAX_SEGMENTS], segment_size[DD_MAX_SEGMENTS];
    double speed;
    int connections, resumable;
    uint64_t added;
} LegacyJob;
typedef struct {
    wchar_t download_dir[DD_PATH_LEN];
    int max_parallel, connections, speed_limit_kbps;
    int schedule_enabled, schedule_start_minute, schedule_end_minute;
} LegacySettings;
typedef struct { LegacyJob pub; int size_known; wchar_t etag[DD_ETAG_LEN], modified[DD_MODIFIED_LEN]; } LegacyDiskJob;
typedef struct {
    char magic[8];
    uint32_t version, item_size, count, next_id;
    LegacySettings settings;
    uint64_t checksum;
} LegacyDiskHeader;
_Static_assert(offsetof(DDJob, expected_hash) == sizeof(LegacyJob), "Legacy job layout changed");
_Static_assert(offsetof(DDSettings, proxy) == sizeof(LegacySettings), "Legacy settings layout changed");
typedef struct {
    char magic[8]; uint32_t version, item_size, count, next_id;
    DDSettings settings; uint64_t checksum;
} DiskHeader;
typedef struct { HINTERNET connect, request; DWORD status; } HttpRequest;
typedef struct {
    uint64_t total; int known, ranges; wchar_t etag[DD_ETAG_LEN], modified[DD_MODIFIED_LEN];
    wchar_t cd_name[DD_NAME_LEN];
    wchar_t redirect_name[DD_NAME_LEN];  /* file name of the final address when a redirect led there and it has an extension */
} Metadata;

static HINTERNET g_session;
static WINHTTP_CURRENT_USER_IE_PROXY_CONFIG g_system_proxy;
static CRITICAL_SECTION g_lock, g_save_lock;
static InternalJob g_jobs[DD_MAX_JOBS];
static InternalJob *g_job_index[DD_INDEX_SIZE];
static DDSettings g_settings;
static wchar_t g_state[DD_PATH_LEN], g_parts[DD_PATH_LEN];
static uint32_t g_next_id = 1;
static int g_initialized, g_stopping;
static ULONGLONG g_save_time, g_token_time;
static double g_tokens;
static int g_debug;
static DWORD g_stall_patience = DD_STALL_PATIENCE_MS;
static uint32_t g_loaded_version;   /* state version found on disk at startup */
/* The rate limiter has its own lock so torrent workers can use it without touching g_lock. */
static CRITICAL_SECTION g_rate_lock;
static int g_down_limit_kbps, g_up_limit_kbps;
static double g_up_tokens;
static ULONGLONG g_up_token_time;

/* Torrent jobs are implemented in engine_torrent.inc, included at the end of this file. */
static void torrent_tick(InternalJob *job, ULONGLONG now);
static int torrent_begin(InternalJob *job);
static void torrent_halt(InternalJob *job);
static void torrent_discard(InternalJob *job, int delete_partial);
static void torrent_shutdown_all(void);
static void torrent_settings_changed(void);
static void release_choice(InternalJob *job);
/* Stream jobs (HLS and page videos) are implemented in engine_media.inc and engine_hls.inc, included at the end. */
static DWORD WINAPI stream_worker(void *argument);
static void stream_dir(const InternalJob *job, wchar_t *out);
static void stream_discard(InternalJob *job);
static void stream_loaded(InternalJob *job);

static void debug_event(const wchar_t *event, uint32_t id, DWORD code) {
    if (!g_debug) return;
    wchar_t line[256];
    swprintf(line, 256, L"Delta Downloader: %ls; job=%lu; code=%lu\n", event,
        (unsigned long)id, (unsigned long)code);
    OutputDebugStringW(line);
}
static int hex_value(wchar_t c);
static int valid_url(const wchar_t *url);
static void sanitize_filename(wchar_t *name);
static void url_filename(const wchar_t *url, wchar_t *name);
static const wchar_t *category(const wchar_t *name);
static int valid_hash(const wchar_t *hash) {
    size_t length = wcslen(hash);
    if (!length) return 1;
    if (length != 32 && length != 64) return 0;
    for (size_t i = 0; i < length; ++i) if (hex_value(hash[i]) < 0) return 0;
    return 1;
}

static void copy_text(wchar_t *dst, size_t capacity, const wchar_t *src) {
    if (!capacity || !dst) return;
    wcsncpy(dst, src ? src : L"", capacity - 1); dst[capacity - 1] = 0;
}
static int join_path(wchar_t *dst, size_t capacity, const wchar_t *base, const wchar_t *name) {
    size_t n = wcslen(base);
    return swprintf(dst, capacity, L"%ls%ls%ls", base,
        n && base[n - 1] != L'\\' && base[n - 1] != L'/' ? L"\\" : L"", name) > 0;
}
static int make_directory(const wchar_t *path) {
    wchar_t temp[DD_PATH_LEN]; size_t n;
    if (!path || !*path || wcslen(path) >= DD_PATH_LEN) return 0;
    copy_text(temp, DD_PATH_LEN, path); n = wcslen(temp);
    size_t first = 3;
    if (n > 2 && temp[0] == L'\\' && temp[1] == L'\\') {
        wchar_t *server_end = wcschr(temp + 2, L'\\');
        wchar_t *share_end = server_end ? wcschr(server_end + 1, L'\\') : NULL;
        first = share_end ? (size_t)(share_end - temp + 1) : n;
    }
    for (size_t i = first; i < n; ++i) if (temp[i] == L'\\' || temp[i] == L'/') {
        wchar_t old = temp[i]; temp[i] = 0;
        if (!CreateDirectoryW(temp, NULL) && GetLastError() != ERROR_ALREADY_EXISTS) return 0;
        temp[i] = old;
    }
    if (CreateDirectoryW(temp, NULL)) return 1;
    return GetLastError() == ERROR_ALREADY_EXISTS && (GetFileAttributesW(temp) & FILE_ATTRIBUTE_DIRECTORY);
}
static void parent_path(const wchar_t *path, wchar_t *out) {
    copy_text(out, DD_PATH_LEN, path); wchar_t *last = wcsrchr(out, L'\\');
    wchar_t *other = wcsrchr(out, L'/'); if (other && (!last || other > last)) last = other;
    if (last) { if (last == out + 2 && out[1] == L':') last[1] = 0; else *last = 0; }
    else copy_text(out, DD_PATH_LEN, L".");
}
static int canonical_destination(const wchar_t *path, wchar_t *out) {
    wchar_t absolute[DD_PATH_LEN], parent[DD_PATH_LEN], resolved[DD_PATH_LEN];
    DWORD length = GetFullPathNameW(path, DD_PATH_LEN, absolute, NULL);
    if (!length || length >= DD_PATH_LEN) return 0;
    copy_text(parent, DD_PATH_LEN, absolute);
    size_t cut = wcslen(parent);
    for (;;) {
        HANDLE directory = CreateFileW(parent, 0, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
            NULL, OPEN_EXISTING, FILE_FLAG_BACKUP_SEMANTICS, NULL);
        if (directory != INVALID_HANDLE_VALUE) {
            DWORD count = GetFinalPathNameByHandleW(directory, resolved, DD_PATH_LEN,
                FILE_NAME_NORMALIZED | VOLUME_NAME_DOS);
            CloseHandle(directory);
            if (count && count < DD_PATH_LEN && count + wcslen(absolute + cut) < DD_PATH_LEN) {
                copy_text(out, DD_PATH_LEN, resolved);
                wcscat(out, absolute + cut);
                return 1;
            }
            break;
        }
        wchar_t *slash = wcsrchr(parent, L'\\');
        if (!slash || slash == parent || (slash == parent + 2 && parent[1] == L':')) break;
        cut = (size_t)(slash - parent);
        *slash = 0;
    }
    const wchar_t *plain = absolute;
    if (!wcsncmp(plain, L"\\\\?\\UNC\\", 8)) {
        swprintf(out, DD_PATH_LEN, L"\\\\%ls", plain + 8);
    } else {
        if (!wcsncmp(plain, L"\\\\?\\", 4)) plain += 4;
        copy_text(out, DD_PATH_LEN, plain);
    }
    return 1;
}
static int destination_in_use(const wchar_t *path, const InternalJob *exclude) {
    wchar_t candidate[DD_PATH_LEN], existing[DD_PATH_LEN];
    if (!canonical_destination(path, candidate)) return 1;
    for (int i = 0; i < DD_MAX_JOBS; ++i) {
        InternalJob *job = &g_jobs[i];
        if (!job->used || job->removed || job == exclude) continue;
        if (canonical_destination(job->pub.path, existing)
            && CompareStringOrdinal(existing, -1, candidate, -1, TRUE) == CSTR_EQUAL) return 1;
    }
    return 0;
}
/* "C:\x\name.ext" -> "C:\x\name (n).ext", keeping the file name within 255 characters. */
static int numbered_path(const wchar_t *path, int number, wchar_t *out) {
    const wchar_t *slash = wcsrchr(path, L'\\'), *other = wcsrchr(path, L'/');
    if (other && (!slash || other > slash)) slash = other;
    const wchar_t *file = slash ? slash + 1 : path, *dot = wcsrchr(file, L'.');
    if (!dot || dot == file) dot = file + wcslen(file);
    wchar_t suffix[16];
    swprintf(suffix, 16, L" (%d)", number);
    size_t folder = (size_t)(file - path), stem = (size_t)(dot - file), extra = wcslen(suffix), tail = wcslen(dot);
    if (extra + tail >= 255) return 0;
    if (stem + extra + tail > 255) stem = 255 - extra - tail;
    if (stem && file[stem - 1] >= 0xD800 && file[stem - 1] <= 0xDBFF) --stem;   /* never split a surrogate pair */
    if (folder + stem + extra + tail >= DD_PATH_LEN - 100) return 0;
    swprintf(out, DD_PATH_LEN, L"%.*ls%ls%ls", (int)(folder + stem), path, suffix, dot);
    return 1;
}
/* Whether path is free for job (no file there, no other download using it). With numbered set, the first free
   "name (2).ext", "name (3).ext", ... replaces path instead of a refusal. Call with the engine lock held. */
static int claim_destination(wchar_t *path, const InternalJob *job, int numbered) {
    if (GetFileAttributesW(path) == INVALID_FILE_ATTRIBUTES && !destination_in_use(path, job)) return 1;
    wchar_t candidate[DD_PATH_LEN];
    for (int number = 2; numbered && number < 1000; ++number) {
        if (!numbered_path(path, number, candidate)) return 0;
        if (GetFileAttributesW(candidate) == INVALID_FILE_ATTRIBUTES && !destination_in_use(candidate, job)) {
            copy_text(path, DD_PATH_LEN, candidate);
            return 1;
        }
    }
    return 0;
}
static void set_destination(InternalJob *job, const wchar_t *path) {
    const wchar_t *base = wcsrchr(path, L'\\');
    copy_text(job->pub.path, DD_PATH_LEN, path);
    copy_text(job->pub.name, DD_NAME_LEN, base ? base + 1 : path);
    copy_text(job->pub.category, 32, category(job->pub.name));
}
static void part_path(const InternalJob *job, int index, wchar_t *out) {
    wchar_t name[80]; swprintf(name, 80, L"job-%lu.part-%d", (unsigned long)job->pub.id, index);
    join_path(out, DD_PATH_LEN, g_parts, name);
}
static uint64_t file_size(const wchar_t *path, int *exists) {
    WIN32_FILE_ATTRIBUTE_DATA data; int ok = GetFileAttributesExW(path, GetFileExInfoStandard, &data)
        && !(data.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY);
    if (exists) *exists = ok;
    return ok ? ((uint64_t)data.nFileSizeHigh << 32) | data.nFileSizeLow : 0;
}
static void delete_parts(InternalJob *job) {
    wchar_t path[DD_PATH_LEN];
    for (int i = 0; i < DD_MAX_SEGMENTS; ++i) { part_path(job, i, path); DeleteFileW(path); }
}
static int stream_kind(const InternalJob *job) {
    return job->pub.kind == DD_KIND_HLS || job->pub.kind == DD_KIND_MEDIA;
}
/* Partial data of a job that is removed: HTTP part files, or a stream's parts\job-<id> folder. */
static void delete_job_data(InternalJob *job) {
    delete_parts(job);
    if (stream_kind(job)) stream_discard(job);
}
static InternalJob *find_job(uint32_t id) {
    size_t slot = id % DD_INDEX_SIZE;
    for (size_t i = 0; i < DD_INDEX_SIZE; ++i) {
        InternalJob *job = g_job_index[(slot + i) % DD_INDEX_SIZE];
        if (!job) return NULL;
        if (job->used && !job->removed && job->pub.id == id) return job;
    }
    return NULL;
}
static void rebuild_job_index(void) {
    ZeroMemory(g_job_index, sizeof(g_job_index));
    for (int i = 0; i < DD_MAX_JOBS; ++i) {
        InternalJob *job = &g_jobs[i];
        if (!job->used || job->removed) continue;
        size_t slot = job->pub.id % DD_INDEX_SIZE;
        while (g_job_index[slot]) slot = (slot + 1) % DD_INDEX_SIZE;
        g_job_index[slot] = job;
    }
}
static int cancelled(InternalJob *job) {
    return InterlockedCompareExchange(&job->cancel, 0, 0) || InterlockedCompareExchange(&job->failed, 0, 0);
}
static void set_error(InternalJob *job, const wchar_t *message) {
    debug_event(L"transfer failed", job->pub.id, 0);
    EnterCriticalSection(&g_lock);
    if (!job->pub.error[0]) copy_text(job->pub.error, DD_ERROR_LEN, message);
    LeaveCriticalSection(&g_lock); InterlockedExchange(&job->failed, 1);
}
/* Records why the running attempt is failing. The most serious reason wins. */
static void note_failure(InternalJob *job, LONG kind) {
    for (;;) {
        LONG current = InterlockedCompareExchange(&job->failure_kind, 0, 0);
        if (current >= kind) return;
        if (InterlockedCompareExchange(&job->failure_kind, kind, current) == current) return;
    }
}
/* WinHTTP errors that describe an outage rather than a wrong address. */
static int transient_winhttp(DWORD code) {
    switch (code) {
    case ERROR_WINHTTP_UNRECOGNIZED_SCHEME:
    case ERROR_WINHTTP_INVALID_URL:
    case ERROR_WINHTTP_REDIRECT_FAILED:
    case ERROR_WINHTTP_LOGIN_FAILURE:
    case ERROR_WINHTTP_SECURE_FAILURE:
    case ERROR_WINHTTP_CLIENT_AUTH_CERT_NEEDED:
    case ERROR_INVALID_PARAMETER:
        return 0;
    default:
        return 1;
    }
}
static int transient_status(DWORD status) {
    return status == 408 || status == 425 || status == 429 || (status >= 500 && status <= 599);
}
/* Mirrors are stored one URL per line. */
static int mirror_count(const wchar_t *mirrors) {
    int count = 0;
    for (const wchar_t *cursor = mirrors; *cursor; ) {
        const wchar_t *end = wcschr(cursor, L'\n');
        size_t length = end ? (size_t)(end - cursor) : wcslen(cursor);
        if (length) ++count;
        cursor += length + (end ? 1 : 0);
    }
    return count;
}
/* Address of source `index`: 0 is the job's own URL, n is the nth mirror. */
static int source_url(const InternalJob *job, int index, wchar_t *out) {
    if (index <= 0) { copy_text(out, DD_URL_LEN, job->pub.url); return index == 0; }
    int seen = 0;
    for (const wchar_t *cursor = job->pub.mirrors; *cursor; ) {
        const wchar_t *end = wcschr(cursor, L'\n');
        size_t length = end ? (size_t)(end - cursor) : wcslen(cursor);
        if (length && ++seen == index) {
            if (length >= DD_URL_LEN) return 0;
            wmemcpy(out, cursor, length); out[length] = 0;
            return 1;
        }
        cursor += length + (end ? 1 : 0);
    }
    return 0;
}
/* Validates a user-supplied mirror list and rewrites it as one clean URL per line. */
static int clean_mirrors(const wchar_t *input, wchar_t *out, wchar_t *error, size_t error_count) {
    size_t used = 0; int count = 0;
    out[0] = 0;
    for (const wchar_t *cursor = input ? input : L""; *cursor; ) {
        size_t length = wcscspn(cursor, L"\r\n");
        const wchar_t *start = cursor, *stop = cursor + length;
        while (start < stop && iswspace(*start)) ++start;
        while (stop > start && iswspace(stop[-1])) --stop;
        size_t size = (size_t)(stop - start);
        if (size) {
            wchar_t url[DD_URL_LEN];
            if (size >= DD_URL_LEN || used + size + 2 > DD_MIRRORS_LEN || ++count > DD_MAX_MIRRORS) {
                copy_text(error, error_count, L"Too many or too long mirror links. Use at most 16 short links.");
                return 0;
            }
            wmemcpy(url, start, size); url[size] = 0;
            if (!valid_url(url)) {
                copy_text(error, error_count, L"Every mirror must be a complete http:// or https:// link.");
                return 0;
            }
            if (used) out[used++] = L'\n';
            wmemcpy(out + used, url, size); used += size; out[used] = 0;
        }
        cursor += length;
        while (*cursor == L'\r' || *cursor == L'\n') ++cursor;
    }
    return 1;
}
static void windows_error(wchar_t *out, size_t n, const wchar_t *action, DWORD code) {
    debug_event(action, 0, code);
    wchar_t detail[256] = L"";
    FormatMessageW(FORMAT_MESSAGE_FROM_SYSTEM | FORMAT_MESSAGE_IGNORE_INSERTS, NULL, code, 0, detail, 256, NULL);
    for (size_t i = wcslen(detail); i && iswspace(detail[i - 1]); --i) detail[i - 1] = 0;
    swprintf(out, n, L"%ls (Windows error %lu)%ls%ls", action, (unsigned long)code,
        detail[0] ? L": " : L"", detail);
}
static int wait_cancel(InternalJob *job, DWORD milliseconds) {
    for (DWORD elapsed = 0; elapsed < milliseconds; elapsed += 50) {
        if (cancelled(job)) return 0;
        Sleep(milliseconds - elapsed < 50 ? milliseconds - elapsed : 50);
    } return !cancelled(job);
}
static void close_http(HttpRequest *req) {
    if (req->request) WinHttpCloseHandle(req->request);
    if (req->connect) WinHttpCloseHandle(req->connect);
    ZeroMemory(req, sizeof(*req));
}
static int configure_proxy(HttpRequest *req, const wchar_t *url, const wchar_t *proxy, int loopback) {
    if (loopback) return 1;
    WINHTTP_PROXY_INFO information;
    ZeroMemory(&information, sizeof(information));
    if (proxy[0]) {
        information.dwAccessType = WINHTTP_ACCESS_TYPE_NAMED_PROXY;
        information.lpszProxy = (wchar_t *)proxy;
        return WinHttpSetOption(req->request, WINHTTP_OPTION_PROXY, &information, sizeof(information));
    }
    if (g_system_proxy.fAutoDetect || g_system_proxy.lpszAutoConfigUrl) {
        WINHTTP_AUTOPROXY_OPTIONS options;
        ZeroMemory(&options, sizeof(options));
        if (g_system_proxy.fAutoDetect) {
            options.dwFlags |= WINHTTP_AUTOPROXY_AUTO_DETECT;
            options.dwAutoDetectFlags = WINHTTP_AUTO_DETECT_TYPE_DHCP | WINHTTP_AUTO_DETECT_TYPE_DNS_A;
        }
        if (g_system_proxy.lpszAutoConfigUrl) {
            options.dwFlags |= WINHTTP_AUTOPROXY_CONFIG_URL;
            options.lpszAutoConfigUrl = g_system_proxy.lpszAutoConfigUrl;
        }
        if (WinHttpGetProxyForUrl(g_session, url, &options, &information)) {
            int ok = WinHttpSetOption(req->request, WINHTTP_OPTION_PROXY, &information, sizeof(information));
            if (information.lpszProxy) GlobalFree(information.lpszProxy);
            if (information.lpszProxyBypass) GlobalFree(information.lpszProxyBypass);
            return ok;
        }
        debug_event(L"automatic proxy lookup failed; using fixed proxy or direct connection", 0, GetLastError());
    }
    if (g_system_proxy.lpszProxy) {
        information.dwAccessType = WINHTTP_ACCESS_TYPE_NAMED_PROXY;
        information.lpszProxy = g_system_proxy.lpszProxy;
        information.lpszProxyBypass = g_system_proxy.lpszProxyBypass;
        return WinHttpSetOption(req->request, WINHTTP_OPTION_PROXY, &information, sizeof(information));
    }
    return 1;
}
static int loopback_host(const wchar_t *host) {
    if (CompareStringOrdinal(host, -1, L"localhost", -1, TRUE) == CSTR_EQUAL
        || !wcscmp(host, L"::1") || !wcscmp(host, L"[::1]")) return 1;
    const wchar_t *cursor = host;
    unsigned int first = 0;
    for (int part = 0; part < 4; ++part) {
        unsigned int value = 0, digits = 0;
        while (*cursor >= L'0' && *cursor <= L'9') {
            value = value * 10 + (unsigned int)(*cursor++ - L'0');
            if (++digits > 3 || value > 255) return 0;
        }
        if (!digits) return 0;
        if (!part) first = value;
        if (part < 3) {
            if (*cursor++ != L'.') return 0;
        } else if (*cursor) return 0;
    }
    return first == 127;
}
/* ---- browser options on the wire (docs\GRABBERS_2.1.md section 3) ----
   Header values stay printable ASCII: WinHTTP converts wide header text with the ANSI code page, which changes
   other characters and fails the whole request on characters that code page lacks. */
static int printable_ascii(const wchar_t *text) {
    for (; *text; ++text) if (*text < 0x20 || *text > 0x7E) return 0;
    return 1;
}
static double unix_now(void) {
    FILETIME now; GetSystemTimeAsFileTime(&now);
    uint64_t ticks = ((uint64_t)now.dwHighDateTime << 32) | now.dwLowDateTime;
    return ticks > 116444736000000000ULL ? (double)(ticks - 116444736000000000ULL) / 10000000.0 : 0;
}
static int ip_literal(const wchar_t *host) {
    if (host[0] == L'[' || wcschr(host, L':')) return 1;
    for (const wchar_t *c = host; *c; ++c) if ((*c < L'0' || *c > L'9') && *c != L'.') return 0;
    return 1;
}
/* RFC 6265 section 5.4: does the cookie go with a request to host and path? */
static int cookie_applies(const JobCookie *cookie, const wchar_t *host, const wchar_t *path, int https, double now) {
    if (cookie->expires > 0 && cookie->expires <= now) return 0;
    if (cookie->secure && !https) return 0;
    const wchar_t *domain = cookie->domain[0] == L'.' ? cookie->domain + 1 : cookie->domain;
    if (CompareStringOrdinal(host, -1, domain, -1, TRUE) != CSTR_EQUAL) {
        /* A domain cookie also reaches subdomains, but an IP address never matches by suffix (section 5.1.3). */
        size_t host_length = wcslen(host), domain_length = wcslen(domain);
        if (cookie->host_only || ip_literal(host) || host_length <= domain_length + 1
            || host[host_length - domain_length - 1] != L'.'
            || CompareStringOrdinal(host + host_length - domain_length, -1, domain, -1, TRUE) != CSTR_EQUAL) return 0;
    }
    /* Path match, section 5.1.4. */
    size_t length = wcslen(cookie->path);
    if (wcsncmp(cookie->path, path, length)) return 0;
    return !path[length] || cookie->path[length - 1] == L'/' || path[length] == L'/';
}
/* "Cookie: a=1; b=2\r\n" with the job's cookies that match url, longest paths first; *header is NULL when none
   match. Returns 0 only when memory ran out. A cookie that is not printable ASCII is left out (see above). */
static int cookie_header(const JobRequest *request, const wchar_t *url, wchar_t **header) {
    *header = NULL;
    if (!request || !request->cookie_count) return 1;
    wchar_t host[DD_HOST_LEN], path[DD_URL_LEN];
    URL_COMPONENTS parts; ZeroMemory(&parts, sizeof(parts)); parts.dwStructSize = sizeof(parts);
    parts.lpszHostName = host; parts.dwHostNameLength = DD_HOST_LEN;
    parts.dwUrlPathLength = (DWORD)-1; parts.dwExtraInfoLength = (DWORD)-1;
    if (!WinHttpCrackUrl(url, 0, 0, &parts)) return 1;
    host[parts.dwHostNameLength < DD_HOST_LEN ? parts.dwHostNameLength : DD_HOST_LEN - 1] = 0;
    if (parts.dwUrlPathLength && parts.lpszUrlPath[0] == L'/' && parts.dwUrlPathLength < DD_URL_LEN) {
        wmemcpy(path, parts.lpszUrlPath, parts.dwUrlPathLength); path[parts.dwUrlPathLength] = 0;
    } else copy_text(path, DD_URL_LEN, L"/");
    int https = parts.nScheme == INTERNET_SCHEME_HTTPS, *order = malloc(sizeof(int) * (size_t)request->cookie_count), matched = 0;
    if (!order) return 0;
    double now = unix_now();
    size_t length = 16;
    for (int i = 0; i < request->cookie_count; ++i) {
        const JobCookie *cookie = &request->cookies[i];
        if (!cookie_applies(cookie, host, path, https, now) || !printable_ascii(cookie->name) || !printable_ascii(cookie->value)) continue;
        /* Longer paths first; cookies with equal paths keep the browser's order. */
        int at = matched++;
        while (at > 0 && wcslen(request->cookies[order[at - 1]].path) < wcslen(cookie->path)) { order[at] = order[at - 1]; --at; }
        order[at] = i;
        length += wcslen(cookie->name) + wcslen(cookie->value) + 3;
    }
    if (matched) {
        *header = malloc(length * sizeof(wchar_t));
        if (!*header) { free(order); return 0; }
        wcscpy(*header, L"Cookie: ");
        for (int i = 0; i < matched; ++i) {
            if (i) wcscat(*header, L"; ");
            wcscat(*header, request->cookies[order[i]].name);
            wcscat(*header, L"=");
            wcscat(*header, request->cookies[order[i]].value);
        }
        wcscat(*header, L"\r\n");
    }
    free(order);
    return 1;
}
/* "Referer: ...\r\n", with anything outside printable ASCII percent-encoded as UTF-8 the way browsers send it. */
static wchar_t *referer_header(const wchar_t *referrer) {
    size_t length = wcslen(referrer), used = 9;
    wchar_t *header = malloc((length * 9 + 16) * sizeof(wchar_t));
    if (!header) return NULL;
    wcscpy(header, L"Referer: ");
    for (size_t i = 0; i < length; ++i) {
        if (referrer[i] > 0x20 && referrer[i] < 0x7F) { header[used++] = referrer[i]; continue; }
        int units = referrer[i] >= 0xD800 && referrer[i] <= 0xDBFF && referrer[i + 1] ? 2 : 1;
        char bytes[8];
        int count = WideCharToMultiByte(CP_UTF8, 0, referrer + i, units, bytes, (int)sizeof(bytes), NULL, NULL);
        for (int k = 0; k < count; ++k) used += (size_t)swprintf(header + used, 4, L"%%%02X", (unsigned)(unsigned char)bytes[k]);
        i += (size_t)units - 1;
    }
    wcscpy(header + used, L"\r\n");
    return header;
}
/* The caller's headers plus the job's Referer and the cookies for this address (heap; NULL when memory ran out). */
static wchar_t *browser_headers(const JobRequest *request, const wchar_t *url, const wchar_t *headers) {
    wchar_t *referer = request->referrer ? referer_header(request->referrer) : NULL, *cookies = NULL, *all = NULL;
    if ((!request->referrer || referer) && cookie_header(request, url, &cookies)) {
        size_t length = (headers ? wcslen(headers) : 0) + (referer ? wcslen(referer) : 0) + (cookies ? wcslen(cookies) : 0);
        all = malloc((length + 1) * sizeof(wchar_t));
        if (all) {
            all[0] = 0;
            if (headers) wcscat(all, headers);
            if (referer) wcscat(all, referer);
            if (cookies) wcscat(all, cookies);
        }
    }
    free(referer);
    free(cookies);
    return all;
}
/* Appends text to a DD_URL_LEN buffer. */
static int append_text(wchar_t *out, size_t *used, const wchar_t *text, size_t length) {
    if (*used + length >= DD_URL_LEN) return 0;
    wmemcpy(out + *used, text, length);
    *used += length;
    out[*used] = 0;
    return 1;
}
/* RFC 3986 section 5.2.4 for a path without query or fragment. */
static int remove_dot_segments(const wchar_t *in, wchar_t *out) {
    size_t used = 0;
    out[0] = 0;
    while (*in) {
        if (!wcsncmp(in, L"../", 3)) in += 3;
        else if (!wcsncmp(in, L"./", 2)) in += 2;
        else if (!wcsncmp(in, L"/./", 3)) in += 2;
        else if (!wcscmp(in, L"/.")) in = L"/";
        else if (!wcsncmp(in, L"/../", 4) || !wcscmp(in, L"/..")) {
            in = in[3] ? in + 3 : L"/";
            wchar_t *slash = wcsrchr(out, L'/');
            used = slash ? (size_t)(slash - out) : 0;
            out[used] = 0;
        } else if (!wcscmp(in, L".") || !wcscmp(in, L"..")) break;
        else {
            size_t segment = (*in == L'/') + wcscspn(in + (*in == L'/'), L"/");
            if (!append_text(out, &used, in, segment)) return 0;
            in += segment;
        }
    }
    return 1;
}
/* Resolves a Location value against the address that answered with it (RFC 3986 section 5.2). */
static int resolve_location(const wchar_t *base, const wchar_t *location, wchar_t *out) {
    wchar_t reference[DD_URL_LEN], target[DD_URL_LEN], path[DD_URL_LEN], clean[DD_URL_LEN];
    while (*location == L' ' || *location == L'\t') ++location;
    size_t length = wcslen(location), used = 0;
    while (length && (location[length - 1] == L' ' || location[length - 1] == L'\t')) --length;
    if (length >= DD_URL_LEN) return 0;
    wmemcpy(reference, location, length); reference[length] = 0;
    wchar_t *fragment = wcschr(reference, L'#'); if (fragment) *fragment = 0;
    const wchar_t *authority = wcsstr(base, L"://");
    if (!authority) return 0;
    size_t origin = (size_t)(authority + 3 - base) + wcscspn(authority + 3, L"/?#");
    size_t base_path = wcscspn(base + origin, L"?#"), base_query = wcscspn(base + origin + base_path, L"#");
    size_t scheme = 0;
    if ((reference[0] | 0x20) >= L'a' && (reference[0] | 0x20) <= L'z') {
        /* scheme = letter *( letter / digit / "+" / "-" / "." ) ":" */
        scheme = 1;
        while ((reference[scheme] < 0x80 && iswalnum(reference[scheme])) || reference[scheme] == L'+'
            || reference[scheme] == L'-' || reference[scheme] == L'.') ++scheme;
        if (reference[scheme] != L':') scheme = 0;
    }
    target[0] = 0;
    int ok;
    if (scheme) ok = append_text(target, &used, reference, wcslen(reference));
    else if (reference[0] == L'/' && reference[1] == L'/') ok = append_text(target, &used, base, (size_t)(authority + 1 - base)) && append_text(target, &used, reference, wcslen(reference));
    else if (reference[0] == L'/') ok = append_text(target, &used, base, origin) && append_text(target, &used, reference, wcslen(reference));
    else if (reference[0] == L'?') ok = append_text(target, &used, base, origin + base_path) && append_text(target, &used, reference, wcslen(reference));
    else if (!reference[0]) ok = append_text(target, &used, base, origin + base_path + base_query);
    else {
        /* A relative path replaces the last segment of the base path. */
        size_t directory = base_path;
        while (directory && base[origin + directory - 1] != L'/') --directory;
        ok = append_text(target, &used, base, origin) && (directory ? append_text(target, &used, base + origin, directory) : append_text(target, &used, L"/", 1))
            && append_text(target, &used, reference, wcslen(reference));
    }
    if (!ok) return 0;
    /* Normalize the path part: scheme://authority, then the path without dot segments, then the query. */
    authority = wcsstr(target, L"://");
    if (!authority) return 0;
    origin = (size_t)(authority + 3 - target) + wcscspn(authority + 3, L"/?");
    size_t path_length = wcscspn(target + origin, L"?");
    wmemcpy(path, target + origin, path_length); path[path_length] = 0;
    if (!remove_dot_segments(path, clean)) return 0;
    used = 0; out[0] = 0;
    return append_text(out, &used, target, origin) && append_text(out, &used, clean, wcslen(clean))
        && append_text(out, &used, target + origin + path_length, wcslen(target + origin + path_length));
}
/* One HTTP request. options carries the job's browser options (NULL: Delta's own plain request). */
static int send_request(const wchar_t *url, const wchar_t *method, const wchar_t *headers, const JobRequest *options,
        HttpRequest *req, DWORD *error, int attempt) {
    wchar_t host[DD_HOST_LEN], resource[DD_URL_LEN]; URL_COMPONENTS parts;
    ZeroMemory(req, sizeof(*req)); ZeroMemory(&parts, sizeof(parts)); parts.dwStructSize = sizeof(parts);
    parts.lpszHostName = host; parts.dwHostNameLength = DD_HOST_LEN;
    parts.dwUrlPathLength = (DWORD)-1; parts.dwExtraInfoLength = (DWORD)-1;
    if (!WinHttpCrackUrl(url, 0, 0, &parts)) { *error = GetLastError(); return 0; }
    host[parts.dwHostNameLength < DD_HOST_LEN ? parts.dwHostNameLength : DD_HOST_LEN - 1] = 0;
    size_t path_len = parts.dwUrlPathLength, extra_len = parts.dwExtraInfoLength;
    if (path_len + extra_len + 2 >= DD_URL_LEN) { *error = ERROR_INVALID_PARAMETER; return 0; }
    if (path_len) { wmemcpy(resource, parts.lpszUrlPath, path_len); resource[path_len] = 0; }
    else { resource[0] = L'/'; resource[1] = 0; path_len = 1; }
    if (extra_len) { wmemcpy(resource + path_len, parts.lpszExtraInfo, extra_len); resource[path_len + extra_len] = 0; }
    wchar_t *fragment = wcschr(resource, L'#'); if (fragment) *fragment = 0;
    int loopback = loopback_host(host);
    req->connect = WinHttpConnect(g_session, host, parts.nPort, 0);
    if (!req->connect) goto fail;
    req->request = WinHttpOpenRequest(req->connect, method, resource, NULL, WINHTTP_NO_REFERER,
        WINHTTP_DEFAULT_ACCEPT_TYPES, parts.nScheme == INTERNET_SCHEME_HTTPS ? WINHTTP_FLAG_SECURE : 0);
    if (!req->request) goto fail;
    wchar_t proxy[DD_PROXY_LEN];
    EnterCriticalSection(&g_lock);
    copy_text(proxy, DD_PROXY_LEN, g_settings.proxy);
    LeaveCriticalSection(&g_lock);
    if (!configure_proxy(req, url, proxy, loopback)) goto fail;
    int exponent = attempt < 0 ? 0 : attempt > 2 ? 2 : attempt;
    DWORD receive_timeout = 5000U << exponent;
    if (!WinHttpSetOption(req->request, WINHTTP_OPTION_RECEIVE_TIMEOUT, &receive_timeout, sizeof(receive_timeout))) goto fail;
    if (options && options->cookie_count) {
        /* Delta follows this job's redirects itself (job_request) and sends exactly the cookies it computed for
           each address, without WinHTTP's own cookie store. */
        DWORD policy = WINHTTP_OPTION_REDIRECT_POLICY_NEVER, feature = WINHTTP_DISABLE_COOKIES;
        if (!WinHttpSetOption(req->request, WINHTTP_OPTION_REDIRECT_POLICY, &policy, sizeof(policy))
            || !WinHttpSetOption(req->request, WINHTTP_OPTION_DISABLE_FEATURE, &feature, sizeof(feature))) goto fail;
    } else {
        DWORD redirect_limit = DD_MAX_REDIRECTS;
        WinHttpSetOption(req->request, WINHTTP_OPTION_MAX_HTTP_AUTOMATIC_REDIRECTS, &redirect_limit, sizeof(redirect_limit));
    }
    wchar_t *extra = NULL;
    if (options) {
        if (options->user_agent) {
            /* Replaces the session's agent for this request: exactly one User-Agent goes out. */
            wchar_t agent[1100];
            swprintf(agent, 1100, L"User-Agent: %ls\r\n", options->user_agent);
            if (!WinHttpAddRequestHeaders(req->request, agent, (DWORD)-1, WINHTTP_ADDREQ_FLAG_ADD | WINHTTP_ADDREQ_FLAG_REPLACE)) goto fail;
        }
        extra = browser_headers(options, url, headers);
        if (!extra) { SetLastError(ERROR_NOT_ENOUGH_MEMORY); goto fail; }
    }
    const wchar_t *sent = extra && *extra ? extra : headers;
    int sent_ok = WinHttpSendRequest(req->request, sent, sent ? (DWORD)-1 : 0, WINHTTP_NO_REQUEST_DATA, 0, 0, 0)
        && WinHttpReceiveResponse(req->request, NULL);
    DWORD failure = sent_ok ? 0 : GetLastError();
    free(extra);
    if (!sent_ok) { SetLastError(failure); goto fail; }
    DWORD bytes = sizeof(req->status);
    if (!WinHttpQueryHeaders(req->request, WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER,
        WINHTTP_HEADER_NAME_BY_INDEX, &req->status, &bytes, WINHTTP_NO_HEADER_INDEX)) goto fail;
    return 1;
fail:
    *error = GetLastError();
    debug_event(L"HTTP request failed", 0, *error);
    close_http(req);
    return 0;
}
/* Delta's own request (2.0 behaviour); tests\review_engine_test.c calls it by this name. */
#define request_http(url, method, headers, req, error, attempt) send_request(url, method, headers, NULL, req, error, attempt)
/* One request of a job. A job with cookies follows redirects itself (at most DD_MAX_REDIRECTS, a relative
   Location resolved against the address that sent it) and computes the Cookie header again for every hop, so a
   cookie never reaches a host the browser would not send it to. Every other job keeps WinHTTP's automatic
   redirects. final, when given, receives the address that answered. */
static int job_request(const InternalJob *job, const wchar_t *url, const wchar_t *method, const wchar_t *headers,
        HttpRequest *req, DWORD *error, int attempt, wchar_t *final) {
    const JobRequest *options = job->request;
    if (!options || !options->cookie_count) {
        if (!send_request(url, method, headers, options, req, error, attempt)) return 0;
        if (final) {
            DWORD bytes = DD_URL_LEN * sizeof(wchar_t);
            if (!WinHttpQueryOption(req->request, WINHTTP_OPTION_URL, final, &bytes)) copy_text(final, DD_URL_LEN, url);
            final[DD_URL_LEN - 1] = 0;
        }
        return 1;
    }
    wchar_t *current = malloc(3 * DD_URL_LEN * sizeof(wchar_t));
    if (!current) { ZeroMemory(req, sizeof(*req)); *error = ERROR_NOT_ENOUGH_MEMORY; return 0; }
    wchar_t *location = current + DD_URL_LEN, *next = location + DD_URL_LEN;
    copy_text(current, DD_URL_LEN, url);
    int ok = 0;
    for (int hop = 0; ; ++hop) {
        if (!send_request(current, method, headers, options, req, error, attempt)) break;
        DWORD status = req->status, bytes = DD_URL_LEN * sizeof(wchar_t);
        if (status != 301 && status != 302 && status != 303 && status != 307 && status != 308) { ok = 1; break; }
        if (!WinHttpQueryHeaders(req->request, WINHTTP_QUERY_LOCATION, WINHTTP_HEADER_NAME_BY_INDEX, location, &bytes, WINHTTP_NO_HEADER_INDEX)) {
            if (GetLastError() == ERROR_WINHTTP_HEADER_NOT_FOUND) { ok = 1; break; }   /* a redirect without a target is the answer */
            location[0] = 0;
        }
        if (!location[0] || hop >= DD_MAX_REDIRECTS || !resolve_location(current, location, next) || !valid_url(next)) {
            debug_event(L"redirect refused", job->pub.id, status);
            close_http(req); *error = ERROR_WINHTTP_REDIRECT_FAILED; break;
        }
        /* The policy WinHTTP applies to every other job: never from HTTPS down to HTTP; the 3xx is the answer. */
        if (!_wcsnicmp(current, L"https:", 6) && _wcsnicmp(next, L"https:", 6)) { ok = 1; break; }
        close_http(req);
        copy_text(current, DD_URL_LEN, next);
    }
    if (ok && final) copy_text(final, DD_URL_LEN, current);
    free(current);
    return ok;
}
static int query_header(HttpRequest *req, DWORD which, const wchar_t *name, wchar_t *out, size_t count) {
    DWORD bytes = (DWORD)(count * sizeof(wchar_t)); out[0] = 0;
    if (!WinHttpQueryHeaders(req->request, which, name, out, &bytes, WINHTTP_NO_HEADER_INDEX)) { out[0] = 0; return 0; }
    out[count - 1] = 0; return 1;
}
static int number_header(HttpRequest *req, DWORD which, uint64_t *value) {
    wchar_t text[80], *end; if (!query_header(req, which, WINHTTP_HEADER_NAME_BY_INDEX, text, 80)) return 0;
    errno = 0; unsigned long long v = wcstoull(text, &end, 10);
    if (!text[0] || *end || errno || text[0] == L'-') return 0;
    *value = (uint64_t)v; return 1;
}
static int parse_range(HttpRequest *req, uint64_t *start, uint64_t *end, uint64_t *total) {
    wchar_t text[160], extra; unsigned long long a, b, c;
    if (!query_header(req, WINHTTP_QUERY_CONTENT_RANGE, WINHTTP_HEADER_NAME_BY_INDEX, text, 160)) return 0;
    if (swscanf(text, L"bytes %llu-%llu/%llu%lc", &a, &b, &c, &extra) != 3 || a > b || b >= c) return 0;
    *start = a; *end = b; *total = c; return 1;
}
static int identity_encoding(HttpRequest *req) {
    wchar_t encoding[80]; return !query_header(req, WINHTTP_QUERY_CONTENT_ENCODING,
        WINHTTP_HEADER_NAME_BY_INDEX, encoding, 80) || !_wcsicmp(encoding, L"identity");
}
static void get_validators(HttpRequest *req, Metadata *meta) {
    query_header(req, WINHTTP_QUERY_ETAG, WINHTTP_HEADER_NAME_BY_INDEX, meta->etag, DD_ETAG_LEN);
    if (meta->etag[0] && (!wcsncmp(meta->etag, L"W/", 2) || wcschr(meta->etag, L'\r') || wcschr(meta->etag, L'\n'))) meta->etag[0] = 0;
    query_header(req, WINHTTP_QUERY_LAST_MODIFIED, WINHTTP_HEADER_NAME_BY_INDEX, meta->modified, DD_MODIFIED_LEN);
    if (wcschr(meta->modified, L'\r') || wcschr(meta->modified, L'\n')) meta->modified[0] = 0;
}
static int decode_extended_filename(const wchar_t *value, wchar_t *out, size_t count) {
    if (_wcsnicmp(value, L"UTF-8'", 6)) return 0;
    const wchar_t *start = wcschr(value + 6, L'\'');
    if (!start) return 0;
    ++start;
    char bytes[DD_HEADER_LEN];
    int used = 0;
    while (*start) {
        if (used >= (int)sizeof(bytes) - 1) return 0;
        if (*start == L'%') {
            if (!start[1] || !start[2]) return 0;
            int high = hex_value(start[1]), low = hex_value(start[2]);
            if (high < 0 || low < 0 || !(high || low)) return 0;
            bytes[used++] = (char)(high * 16 + low);
            start += 3;
        } else {
            if (*start < 32 || *start > 126) return 0;
            bytes[used++] = (char)*start++;
        }
    }
    bytes[used] = 0;
    int converted = used && MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, bytes, -1, out, (int)count);
    if (!converted) out[0] = 0;
    return converted;
}
static void content_disposition_filename(const wchar_t *header, wchar_t *name, size_t count) {
    wchar_t fallback[DD_NAME_LEN] = L"", extended[DD_NAME_LEN] = L"";
    const wchar_t *cursor = wcschr(header, L';');
    name[0] = 0;
    while (cursor && *cursor) {
        ++cursor;
        while (*cursor == L' ' || *cursor == L'\t') ++cursor;
        const wchar_t *key = cursor;
        while (*cursor && *cursor != L'=' && *cursor != L';' && !iswspace(*cursor)) ++cursor;
        size_t key_length = (size_t)(cursor - key);
        while (*cursor == L' ' || *cursor == L'\t') ++cursor;
        if (*cursor != L'=') {
            cursor = wcschr(cursor, L';');
            continue;
        }
        ++cursor;
        while (*cursor == L' ' || *cursor == L'\t') ++cursor;
        wchar_t value[DD_HEADER_LEN];
        size_t used = 0;
        int quoted = *cursor == L'"', valid = 1;
        if (quoted) ++cursor;
        while (*cursor && (quoted ? *cursor != L'"' : *cursor != L';')) {
            wchar_t character = *cursor++;
            if (quoted && character == L'\\') {
                if (!*cursor) { valid = 0; break; }
                character = *cursor++;
            }
            if (used + 1 >= DD_HEADER_LEN || character < 32) { valid = 0; break; }
            value[used++] = character;
        }
        if (quoted && *cursor != L'"') valid = 0;
        if (!quoted) while (used && iswspace(value[used - 1])) --used;
        value[used] = 0;
        if (valid && used) {
            if (key_length == 8 && !_wcsnicmp(key, L"filename", 8) && used < DD_NAME_LEN) {
                copy_text(fallback, DD_NAME_LEN, value);
            } else if (key_length == 9 && !_wcsnicmp(key, L"filename*", 9)) {
                decode_extended_filename(value, extended, DD_NAME_LEN);
            }
        }
        cursor = wcschr(cursor, L';');
    }
    copy_text(name, count, extended[0] ? extended : fallback);
    if (!name[0]) return;
    wchar_t *slash = wcsrchr(name, L'/');
    wchar_t *backslash = wcsrchr(name, L'\\');
    if (backslash && (!slash || backslash > slash)) slash = backslash;
    if (slash) wmemmove(name, slash + 1, wcslen(slash + 1) + 1);
    sanitize_filename(name);
}
static void parse_content_disposition(HttpRequest *req, wchar_t *name, size_t count) {
    wchar_t header[DD_HEADER_LEN];
    name[0] = 0;
    if (query_header(req, WINHTTP_QUERY_CONTENT_DISPOSITION, WINHTTP_HEADER_NAME_BY_INDEX, header, DD_HEADER_LEN)) {
        content_disposition_filename(header, name, count);
    }
}
/* Inspects the remote file. Returns 1 and fills meta; on failure returns 0 with the reason in
   error and its class recorded through note_failure. */
static int name_has_extension(const wchar_t *name) {
    const wchar_t *dot = wcsrchr(name, L'.');
    return dot && dot != name && dot[1];
}
/* The file name of the final address when a redirect led there and that name has an extension. */
static void redirected_name(const wchar_t *requested, const wchar_t *final, wchar_t *name) {
    name[0] = 0;
    size_t length = wcscspn(final, L"#");
    if (!length || (length == wcscspn(requested, L"#") && !wcsncmp(requested, final, length))) return;
    wchar_t candidate[DD_NAME_LEN];
    url_filename(final, candidate);
    if (name_has_extension(candidate)) copy_text(name, DD_NAME_LEN, candidate);
}
static int probe(InternalJob *job, Metadata *meta, wchar_t *error, int attempt) {
    HttpRequest req; DWORD code = 0; ZeroMemory(meta, sizeof(*meta));
    wchar_t final[DD_URL_LEN];
    if (job_request(job, job->source, L"HEAD", L"Accept-Encoding: identity\r\n", &req, &code, attempt, NULL)) {
        if (req.status >= 200 && req.status < 300 && identity_encoding(&req)) {
            meta->known = number_header(&req, WINHTTP_QUERY_CONTENT_LENGTH, &meta->total);
            get_validators(&req, meta);
            parse_content_disposition(&req, meta->cd_name, DD_NAME_LEN);
        } close_http(&req);
    }
    if (cancelled(job)) return 0;
    if (!job_request(job, job->source, L"GET", L"Range: bytes=0-0\r\nAccept-Encoding: identity\r\n", &req, &code, attempt, final)) {
        windows_error(error, DD_ERROR_LEN, L"Could not connect to the download server", code);
        note_failure(job, transient_winhttp(code) ? DD_FAIL_NETWORK : DD_FAIL_SOURCE);
        return 0;
    }
    if (!identity_encoding(&req)) {
        copy_text(error, DD_ERROR_LEN, L"The server returned an unsupported content encoding.");
        note_failure(job, DD_FAIL_SOURCE); close_http(&req); return 0;
    }
    uint64_t first, last, total; Metadata current; ZeroMemory(&current, sizeof(current));
    get_validators(&req, &current);
    if (!meta->cd_name[0]) parse_content_disposition(&req, meta->cd_name, DD_NAME_LEN);
    if (req.status == 206 && parse_range(&req, &first, &last, &total) && first == 0 && last == 0) {
        meta->known = 1; meta->total = total; meta->ranges = 1;
    } else if (req.status == 200) {
        meta->known = number_header(&req, WINHTTP_QUERY_CONTENT_LENGTH, &meta->total); meta->ranges = 0;
    } else if (req.status == 416) {
        wchar_t range[80]; query_header(&req, WINHTTP_QUERY_CONTENT_RANGE, WINHTTP_HEADER_NAME_BY_INDEX, range, 80);
        if (!wcscmp(range, L"bytes */0")) { meta->known = 1; meta->total = 0; meta->ranges = 0; }
        else {
            swprintf(error, DD_ERROR_LEN, L"The server rejected the range probe (HTTP %lu).", (unsigned long)req.status);
            note_failure(job, DD_FAIL_SOURCE); close_http(&req); return 0;
        }
    } else if (transient_status(req.status)) {
        swprintf(error, DD_ERROR_LEN, L"The server is busy or temporarily unavailable (HTTP %lu).", (unsigned long)req.status);
        note_failure(job, DD_FAIL_NETWORK); close_http(&req); return 0;
    } else {
        swprintf(error, DD_ERROR_LEN, L"The server did not provide a valid download response (HTTP %lu).", (unsigned long)req.status);
        note_failure(job, DD_FAIL_SOURCE); close_http(&req); return 0;
    }
    copy_text(meta->etag, DD_ETAG_LEN, current.etag); copy_text(meta->modified, DD_MODIFIED_LEN, current.modified);
    redirected_name(job->source, final, meta->redirect_name);
    close_http(&req); return 1;
}
/* Shared token bucket. Returns how many of `wanted` bytes may pass right now. */
static int grant_tokens(double *tokens, ULONGLONG *stamp, int limit_kbps, int wanted) {
    if (limit_kbps <= 0) return wanted;
    ULONGLONG now = GetTickCount64();
    double rate = limit_kbps * 1024.0, maximum = rate > DD_BUFFER_SIZE ? rate : DD_BUFFER_SIZE;
    *tokens += (now - *stamp) * rate / 1000.0; *stamp = now;
    if (*tokens > maximum) *tokens = maximum;
    return *tokens >= wanted ? wanted : (*tokens > 0 ? (int)*tokens : 0);
}
static int throttle(InternalJob *job, DWORD bytes) {
    for (;;) {
        if (cancelled(job)) return 0;
        EnterCriticalSection(&g_rate_lock);
        /* HTTP connections take a whole buffer or nothing, so partial grants are not consumed. */
        int grant = grant_tokens(&g_tokens, &g_token_time, g_down_limit_kbps, (int)bytes);
        if (grant == (int)bytes) { if (g_down_limit_kbps > 0) g_tokens -= bytes; LeaveCriticalSection(&g_rate_lock); return 1; }
        LeaveCriticalSection(&g_rate_lock); if (!wait_cancel(job, 50)) return 0;
    }
}
static int matching_validator(InternalJob *job, HttpRequest *req) {
    Metadata current; ZeroMemory(&current, sizeof(current)); get_validators(req, &current);
    if (job->etag[0] && current.etag[0] && wcscmp(job->etag, current.etag)) return 0;
    if (!job->etag[0] && job->modified[0] && current.modified[0] && wcscmp(job->modified, current.modified)) return 0;
    return 1;
}
/* Tells a failed connection whether to try again. Every failure gets the classic three quick
   attempts. A network failure then keeps retrying for as long as the job as a whole received
   data recently, so one refused connection does not stop a transfer whose other connections
   are healthy. When nothing arrives for DD_STALL_PATIENCE_MS the job is parked instead. */
static int connection_should_retry(InternalJob *job, int attempt, int network_failure) {
    if (attempt + 1 < DD_RETRIES) return 1;
    if (!network_failure) return 0;
    ULONGLONG last = (ULONGLONG)InterlockedCompareExchange64(&job->progress_time, 0, 0);
    return GetTickCount64() - last < g_stall_patience;
}
static DWORD retry_delay(int attempt) {
    DWORD delay = 400u * (DWORD)(attempt + 1);
    return delay > 4000 ? 4000 : delay;
}
static void show_reconnecting(InternalJob *job) {
    EnterCriticalSection(&g_lock);
    copy_text(job->pub.detail, DD_DETAIL_LEN, L"Connection lost. Reconnecting.");
    LeaveCriticalSection(&g_lock);
}
static DWORD WINAPI segment_worker(void *argument) {
    SegmentTask *task = argument; InternalJob *job = task->job; int index = task->index;
    wchar_t path[DD_PATH_LEN], error[DD_ERROR_LEN] = L""; part_path(job, index, path);
    HANDLE file = CreateFileW(path, GENERIC_WRITE, FILE_SHARE_READ, NULL, OPEN_ALWAYS, FILE_ATTRIBUTE_NORMAL, NULL);
    if (file == INVALID_HANDLE_VALUE) {
        windows_error(error, DD_ERROR_LEN, L"Could not open the partial file", GetLastError());
        note_failure(job, DD_FAIL_LOCAL); set_error(job, error); return 0;
    }
    unsigned char *buffer = malloc(DD_BUFFER_SIZE);
    if (!buffer) {
        CloseHandle(file);
        note_failure(job, DD_FAIL_LOCAL);
        set_error(job, L"Could not allocate the download connection buffer.");
        return 0;
    }
    uint64_t base = 0; for (int i = 0; i < index; ++i) base += job->pub.segment_size[i];
    int success = 0; LONG failure = DD_FAIL_LOCAL;
    for (int attempt = 0; !cancelled(job); ++attempt) {
        uint64_t done; EnterCriticalSection(&g_lock); done = job->pub.segment_done[index]; LeaveCriticalSection(&g_lock);
        if (job->pub.resumable && done == job->pub.segment_size[index]) { success = 1; break; }
        if (!job->pub.resumable && done) {
            EnterCriticalSection(&g_lock); job->pub.downloaded -= done; job->pub.segment_done[index] = 0; LeaveCriticalSection(&g_lock); done = 0;
        }
        LARGE_INTEGER offset; offset.QuadPart = (LONGLONG)done;
        if (!SetFilePointerEx(file, offset, NULL, FILE_BEGIN) || (!done && !SetEndOfFile(file))) {
            windows_error(error, DD_ERROR_LEN, L"Could not position the partial file", GetLastError()); failure = DD_FAIL_LOCAL; break;
        }
        wchar_t headers[DD_HEADER_LEN];
        if (job->pub.resumable) swprintf(headers, DD_HEADER_LEN,
            L"Range: bytes=%llu-%llu\r\nIf-Range: %ls\r\nAccept-Encoding: identity\r\n",
            (unsigned long long)(base + done), (unsigned long long)(base + job->pub.segment_size[index] - 1), job->etag[0] ? job->etag : job->modified);
        else copy_text(headers, DD_HEADER_LEN, L"Accept-Encoding: identity\r\n");
        HttpRequest req; DWORD code;
        if (!job_request(job, job->source, L"GET", headers, &req, &code, attempt, NULL)) {
            windows_error(error, DD_ERROR_LEN, L"Download connection failed", code);
            failure = transient_winhttp(code) ? DD_FAIL_NETWORK : DD_FAIL_SOURCE;
            if (failure == DD_FAIL_NETWORK) show_reconnecting(job);
            if (connection_should_retry(job, attempt, failure == DD_FAIL_NETWORK) && wait_cancel(job, retry_delay(attempt))) continue;
            break;
        }
        uint64_t first, last, total, length; int valid = identity_encoding(&req) && matching_validator(job, &req);
        if (job->pub.resumable) valid = valid && req.status == 206 && parse_range(&req, &first, &last, &total)
            && first == base + done && last == base + job->pub.segment_size[index] - 1 && total == job->pub.total
            && (!number_header(&req, WINHTTP_QUERY_CONTENT_LENGTH, &length) || length == job->pub.segment_size[index] - done);
        else valid = valid && req.status == 200 && (!job->size_known || !number_header(&req, WINHTTP_QUERY_CONTENT_LENGTH, &length) || length == job->pub.total);
        if (!valid) {
            DWORD status = req.status;
            close_http(&req);
            if (transient_status(status)) {
                /* Busy or briefly broken server (also what connection-limited servers answer). */
                swprintf(error, DD_ERROR_LEN, L"The server is busy or temporarily unavailable (HTTP %lu).", (unsigned long)status);
                failure = DD_FAIL_NETWORK; show_reconnecting(job);
                if (connection_should_retry(job, attempt, 1) && wait_cancel(job, retry_delay(attempt))) continue;
                break;
            }
            swprintf(error, DD_ERROR_LEN, L"The server changed the file or returned an invalid range (HTTP %lu). Restart this download to retry safely.", (unsigned long)status);
            failure = DD_FAIL_SOURCE; break;
        }
        int body_ok = 1;
        while (!cancelled(job)) {
            DWORD received = 0, available = 0;
            /* A synchronous WinHttpReadData waits for a full buffer; ask what has arrived so bytes are saved as they come. */
            if (!WinHttpQueryDataAvailable(req.request, &available) ||
                (available && !WinHttpReadData(req.request, buffer, available < DD_BUFFER_SIZE ? available : DD_BUFFER_SIZE, &received))) {
                windows_error(error, DD_ERROR_LEN, L"The connection stopped before the download finished", GetLastError());
                body_ok = 0; failure = DD_FAIL_NETWORK; break;
            }
            if (!received) break;
            uint64_t expected = job->pub.resumable ? job->pub.segment_size[index] : job->pub.total;
            if (job->size_known && (done > expected || received > expected - done)) {
                copy_text(error, DD_ERROR_LEN, L"The server sent more data than the advertised file size."); body_ok = 0; failure = DD_FAIL_SOURCE; break;
            }
            if (!throttle(job, received) && !cancelled(job)) { body_ok = 0; break; } /* cancelled: keep the bytes in hand, no tokens were taken */
            DWORD written = 0;
            if (!WriteFile(file, buffer, received, &written, NULL) || written != received) {
                windows_error(error, DD_ERROR_LEN, L"Could not save the download (check available disk space)", GetLastError());
                body_ok = 0; failure = DD_FAIL_LOCAL; break;
            }
            done += received;
            EnterCriticalSection(&g_lock);
            job->pub.segment_done[index] = done; job->pub.downloaded += written; job->pub.detail[0] = 0;
            LeaveCriticalSection(&g_lock);
            InterlockedExchange64(&job->progress_time, (LONG64)GetTickCount64());
        }
        close_http(&req);
        if (cancelled(job)) break;
        uint64_t expected = job->pub.resumable ? job->pub.segment_size[index] : job->pub.total;
        if (body_ok && (!job->size_known || done == expected)) { success = 1; break; }
        if (body_ok) { copy_text(error, DD_ERROR_LEN, L"The connection ended before all advertised bytes arrived."); failure = DD_FAIL_NETWORK; }
        if (failure == DD_FAIL_NETWORK) show_reconnecting(job);
        if (!connection_should_retry(job, attempt, failure == DD_FAIL_NETWORK) || !wait_cancel(job, retry_delay(attempt))) break;
    }
    if (!FlushFileBuffers(file) && success) {
        windows_error(error, DD_ERROR_LEN, L"Could not flush the partial download to disk", GetLastError()); success = 0; failure = DD_FAIL_LOCAL;
    }
    CloseHandle(file);
    free(buffer);
    if (!success && !cancelled(job)) {
        note_failure(job, failure);
        set_error(job, error[0] ? error : L"The download could not be completed.");
    }
    return 0;
}
static int verify_checksum(InternalJob *job, HANDLE file, unsigned char *buffer, wchar_t *error) {
    if (!job->pub.expected_hash[0]) return 1;
    BCRYPT_ALG_HANDLE algorithm = NULL;
    BCRYPT_HASH_HANDLE hash = NULL;
    unsigned char *object = NULL, digest[32];
    DWORD object_size = 0, received = 0;
    int sha256 = wcslen(job->pub.expected_hash) == 64;
    DWORD digest_size = sha256 ? 32 : 16;
    int ok = BCryptOpenAlgorithmProvider(&algorithm, sha256 ? BCRYPT_SHA256_ALGORITHM : BCRYPT_MD5_ALGORITHM, NULL, 0) >= 0;
    if (ok) ok = BCryptGetProperty(algorithm, BCRYPT_OBJECT_LENGTH, (PUCHAR)&object_size, sizeof(object_size), &received, 0) >= 0;
    if (ok) {
        object = malloc(object_size);
        ok = object != NULL;
    }
    if (ok) ok = BCryptCreateHash(algorithm, &hash, object, object_size, NULL, 0, 0) >= 0;
    LARGE_INTEGER start;
    start.QuadPart = 0;
    if (ok) ok = SetFilePointerEx(file, start, NULL, FILE_BEGIN);
    while (ok && !cancelled(job)) {
        if (!ReadFile(file, buffer, DD_BUFFER_SIZE, &received, NULL)) { ok = 0; break; }
        if (!received) break;
        ok = BCryptHashData(hash, buffer, received, 0) >= 0;
    }
    if (ok && !cancelled(job)) ok = BCryptFinishHash(hash, digest, digest_size, 0) >= 0;
    if (hash) BCryptDestroyHash(hash);
    if (algorithm) BCryptCloseAlgorithmProvider(algorithm, 0);
    free(object);
    if (cancelled(job)) return 0;
    if (!ok) {
        copy_text(error, DD_ERROR_LEN, L"Could not calculate the requested file checksum.");
        return 0;
    }
    wchar_t actual[DD_HASH_LEN];
    static const wchar_t digits[] = L"0123456789abcdef";
    for (DWORD i = 0; i < digest_size; ++i) {
        actual[i * 2] = digits[digest[i] >> 4];
        actual[i * 2 + 1] = digits[digest[i] & 15];
    }
    actual[digest_size * 2] = 0;
    if (_wcsicmp(actual, job->pub.expected_hash)) {
        copy_text(error, DD_ERROR_LEN, L"Checksum mismatch. The downloaded file was not committed; check the expected hash and source.");
        debug_event(L"checksum mismatch", job->pub.id, ERROR_CRC);
        return 0;
    }
    debug_event(L"checksum verified", job->pub.id, 0);
    return 1;
}
static int assemble(InternalJob *job, wchar_t *error) {
    wchar_t temporary[DD_PATH_LEN], directory[DD_PATH_LEN]; parent_path(job->pub.path, directory);
    if (!make_directory(directory)) { windows_error(error, DD_ERROR_LEN, L"Could not create the destination folder", GetLastError()); return 0; }
    if (GetFileAttributesW(job->pub.path) != INVALID_FILE_ATTRIBUTES) {
        /* A file of that name appeared while the download ran. Browser downloads take "name (2).ext". */
        int renamed = 0;
        if (job->request && job->request->rename_if_exists) {
            wchar_t path[DD_PATH_LEN];
            EnterCriticalSection(&g_lock);
            copy_text(path, DD_PATH_LEN, job->pub.path);
            if (claim_destination(path, job, 1)) { set_destination(job, path); renamed = 1; }
            LeaveCriticalSection(&g_lock);
        }
        if (!renamed) { copy_text(error, DD_ERROR_LEN, L"The destination already exists. Choose another file name; existing files are never overwritten."); return 0; }
    }
    if (swprintf(temporary, DD_PATH_LEN, L"%ls.delta-%lu-%lu-%llu.tmp", job->pub.path, (unsigned long)job->pub.id,
        (unsigned long)GetCurrentProcessId(), (unsigned long long)GetTickCount64()) < 0) { copy_text(error, DD_ERROR_LEN, L"The destination path is too long."); return 0; }
    HANDLE output = CreateFileW(temporary, GENERIC_READ | GENERIC_WRITE, 0, NULL, CREATE_NEW, FILE_ATTRIBUTE_NORMAL, NULL);
    if (output == INVALID_HANDLE_VALUE) { windows_error(error, DD_ERROR_LEN, L"Could not create the final download", GetLastError()); return 0; }
    unsigned char *buffer = malloc(DD_BUFFER_SIZE);
    int ok = buffer != NULL;
    if (!ok) copy_text(error, DD_ERROR_LEN, L"Could not allocate the file assembly buffer.");
    for (int i = 0; i < job->pub.connections && ok; ++i) {
        wchar_t path[DD_PATH_LEN]; part_path(job, i, path);
        HANDLE input = CreateFileW(path, GENERIC_READ, FILE_SHARE_READ, NULL, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, NULL);
        if (input == INVALID_HANDLE_VALUE) { windows_error(error, DD_ERROR_LEN, L"A partial download file is missing", GetLastError()); ok = 0; break; }
        uint64_t copied = 0; DWORD received;
        while (ok && !cancelled(job)) {
            if (!ReadFile(input, buffer, DD_BUFFER_SIZE, &received, NULL)) { windows_error(error, DD_ERROR_LEN, L"Could not read a partial file", GetLastError()); ok = 0; break; }
            if (!received) break;
            DWORD written; if (!WriteFile(output, buffer, received, &written, NULL) || written != received) {
                windows_error(error, DD_ERROR_LEN, L"Could not assemble the download", GetLastError()); ok = 0; break;
            } copied += received;
        }
        if (copied != job->pub.segment_done[i]) { copy_text(error, DD_ERROR_LEN, L"A partial file failed its size validation."); ok = 0; }
        CloseHandle(input);
    }
    if (cancelled(job)) ok = 0;
    if (ok) ok = verify_checksum(job, output, buffer, error);
    if (ok && !FlushFileBuffers(output)) { windows_error(error, DD_ERROR_LEN, L"Could not flush the final file to disk", GetLastError()); ok = 0; }
    CloseHandle(output);
    free(buffer);
    if (ok && !MoveFileExW(temporary, job->pub.path, MOVEFILE_WRITE_THROUGH)) {
        windows_error(error, DD_ERROR_LEN, L"Could not commit the final download (an existing destination is never replaced)", GetLastError()); ok = 0;
    }
    if (!ok) DeleteFileW(temporary);
    return ok;
}
/* Decides what happens after an attempt failed: switch to another source, park the job and
   retry by itself, or stop with an error. Called with the engine lock held. */
static void settle_failure(InternalJob *job) {
    ULONGLONG now = GetTickCount64();
    LONG kind = job->failure_kind ? job->failure_kind : DD_FAIL_SOURCE;
    int sources = 1 + mirror_count(job->pub.mirrors);
    if (job->attempt_started && job->pub.downloaded > job->attempt_bytes) {
        /* Data arrived before this failure, so it starts a new outage instead of continuing one. */
        job->pub.retries = 0; job->sources_failed = 0; job->outage_started = 0;
    }
    if (!job->outage_started) job->outage_started = now;
    ++job->sources_failed;
    if (kind != DD_FAIL_LOCAL && sources > 1 && job->sources_failed < sources) {
        job->pub.mirror_index = (job->pub.mirror_index + 1) % sources;
        copy_text(job->pub.detail, DD_DETAIL_LEN, job->pub.mirror_index
            ? L"This source is not answering. Switching to a mirror." : L"Mirror is not answering. Switching back to the original link.");
        job->pub.status = DD_QUEUED;
        return;
    }
    int limit = g_settings.retry_limit_minutes;
    int within_limit = !limit || now - job->outage_started < (ULONGLONG)limit * 60000ULL;
    if (kind == DD_FAIL_NETWORK && g_settings.auto_retry && within_limit) {
        static const DWORD backoff[] = { 3000, 6000, 12000, 24000, 48000, 60000 };
        int step = job->pub.retries < 5 ? job->pub.retries : 5;
        ++job->pub.retries;
        job->sources_failed = 0;
        if (sources > 1) job->pub.mirror_index = (job->pub.mirror_index + 1) % sources;
        job->pub.retry_at = now + backoff[step];
        copy_text(job->pub.detail, DD_DETAIL_LEN, L"The server is not answering. Your partial file is kept and Delta retries by itself.");
        job->pub.status = DD_WAITING;
        return;
    }
    job->pub.detail[0] = 0;
    job->pub.status = DD_ERROR;
}
static DWORD WINAPI job_worker(void *argument) {
    InternalJob *job = argument; Metadata meta; wchar_t error[DD_ERROR_LEN] = L"";
    int prepared = 0;
    for (int attempt = 0; attempt < DD_RETRIES && !cancelled(job); ++attempt) {
        if (probe(job, &meta, error, attempt)) { prepared = 1; break; }
        if (attempt + 1 < DD_RETRIES && !wait_cancel(job, 400 * (attempt + 1))) break;
    }
    if (prepared && !cancelled(job)) {
        InterlockedExchange(&job->failure_kind, 0);
        /* The server's name for a job named after its link: Content-Disposition first, then the last segment of
           the address a redirect led to, when that has an extension and the link's name has none
           (".../latest/download" -> "real-name.zip"). A name from the browser is never replaced (no
           allow_server_name). */
        const wchar_t *server_name = meta.cd_name[0] ? meta.cd_name
            : meta.redirect_name[0] && !name_has_extension(job->pub.name) ? meta.redirect_name : NULL;
        if (server_name && job->allow_server_name && !job->pub.downloaded) {
            wchar_t new_path[DD_PATH_LEN], directory[DD_PATH_LEN], absolute[DD_PATH_LEN];
            parent_path(job->pub.path, directory);
            if (join_path(new_path, DD_PATH_LEN, directory, server_name)) {
                DWORD pn = GetFullPathNameW(new_path, DD_PATH_LEN, absolute, NULL);
                if (pn > 0 && pn < DD_PATH_LEN - 100) {
                    EnterCriticalSection(&g_lock);
                    if (claim_destination(absolute, job, job->request && job->request->rename_if_exists)) set_destination(job, absolute);
                    LeaveCriticalSection(&g_lock);
                }
            }
        }
        EnterCriticalSection(&g_lock);
        job->allow_server_name = 0;
        LeaveCriticalSection(&g_lock);
        int safe = meta.ranges && meta.known && meta.total > 0 && (meta.etag[0] || meta.modified[0]);
        int same_file = meta.etag[0] ? !wcscmp(meta.etag, job->etag) : !job->etag[0] && !wcscmp(meta.modified, job->modified);
        /* Validators only compare on the server that issued them. After a switch to a mirror or a
           refreshed link, an identical size is the evidence that the partial data still fits. */
        int source_changed = job->validator_source != job->pub.mirror_index;
        int reuse = safe && job->pub.resumable && job->size_known && job->pub.total == meta.total && (same_file || source_changed);
        uint64_t sum = 0, recovered[DD_MAX_SEGMENTS] = {0};
        if (reuse) for (int i = 0; i < job->pub.connections; ++i) {
            wchar_t path[DD_PATH_LEN]; part_path(job, i, path); int exists; uint64_t n = file_size(path, &exists);
            if ((!exists && job->pub.segment_done[i]) || n > job->pub.segment_size[i]) reuse = 0;
            recovered[i] = n; sum += job->pub.segment_size[i];
        }
        if (sum != meta.total) reuse = 0;
        if (!reuse) delete_parts(job);
        EnterCriticalSection(&g_lock);
        if (!reuse) {
            ZeroMemory(job->pub.segment_done, sizeof(job->pub.segment_done)); ZeroMemory(job->pub.segment_size, sizeof(job->pub.segment_size));
            job->pub.downloaded = 0;
            int connections = job->pub.requested_connections ? job->pub.requested_connections : g_settings.connections;
            job->pub.connections = safe ? connections : 1;
            if (meta.known && meta.total > 0 && (uint64_t)job->pub.connections > meta.total) job->pub.connections = (int)meta.total;
            for (int i = 0; i < job->pub.connections; ++i)
                job->pub.segment_size[i] = meta.total / job->pub.connections + ((uint64_t)i < meta.total % job->pub.connections ? 1 : 0);
        } else {
            memcpy(job->pub.segment_done, recovered, sizeof(recovered));
            job->pub.downloaded = 0; for (int i = 0; i < job->pub.connections; ++i) job->pub.downloaded += job->pub.segment_done[i];
        }
        job->pub.total = meta.total; job->size_known = meta.known; job->pub.resumable = safe;
        copy_text(job->etag, DD_ETAG_LEN, meta.etag); copy_text(job->modified, DD_MODIFIED_LEN, meta.modified);
        job->validator_source = job->pub.mirror_index;
        job->pub.status = DD_DOWNLOADING; job->sample_time = GetTickCount64(); job->sample_bytes = job->pub.downloaded;
        job->attempt_started = 1; job->attempt_bytes = job->pub.downloaded; job->pub.detail[0] = 0;
        InterlockedExchange64(&job->progress_time, (LONG64)job->sample_time);
        LeaveCriticalSection(&g_lock); dd_save();
        HANDLE threads[DD_MAX_SEGMENTS] = {0}; SegmentTask tasks[DD_MAX_SEGMENTS];
        for (int i = 0; i < job->pub.connections && !cancelled(job); ++i) {
            tasks[i].job = job; tasks[i].index = i;
            threads[i] = CreateThread(NULL, 0, segment_worker, &tasks[i], 0, NULL);
            if (!threads[i]) {
                windows_error(error, DD_ERROR_LEN, L"Could not start a download connection", GetLastError());
                note_failure(job, DD_FAIL_LOCAL); set_error(job, error); break;
            }
        }
        for (int i = 0; i < DD_MAX_SEGMENTS; ++i) if (threads[i]) { WaitForSingleObject(threads[i], INFINITE); CloseHandle(threads[i]); }
        if (!cancelled(job)) {
            if (assemble(job, error)) {
                EnterCriticalSection(&g_lock); job->pub.total = job->pub.downloaded; job->size_known = 1;
                if (job->pub.connections == 1) job->pub.segment_size[0] = job->pub.downloaded;
                job->pub.status = DD_COMPLETED;
                job->pub.hash_verified = job->pub.expected_hash[0] != 0;
                job->pub.error[0] = 0;
                LeaveCriticalSection(&g_lock);
                delete_parts(job);
                debug_event(L"transfer completed", job->pub.id, 0);
            } else if (!cancelled(job)) { note_failure(job, DD_FAIL_LOCAL); set_error(job, error); }
        }
    } else if (!cancelled(job)) set_error(job, error[0] ? error : L"Could not inspect the remote file.");
    EnterCriticalSection(&g_lock);
    if (job->pub.status == DD_COMPLETED) {
        job->pub.retries = 0; job->sources_failed = 0; job->outage_started = 0; job->pub.detail[0] = 0;
    } else if (job->cancel) {
        job->pub.status = job->requeue ? DD_QUEUED : DD_PAUSED;
    } else {
        settle_failure(job);
    }
    job->pub.speed = 0; LeaveCriticalSection(&g_lock); dd_save(); return 0;
}
/* ---- browser options of a job: memory, and <state>\requests\job-<id>.json (UTF-8 JSON) ---- */
static void free_request(JobRequest *request) {
    if (!request) return;
    for (int i = 0; i < request->cookie_count; ++i) {
        free(request->cookies[i].name); free(request->cookies[i].value);
        free(request->cookies[i].domain); free(request->cookies[i].path);
    }
    free(request->cookies);
    free(request->referrer); free(request->user_agent); free(request->title); free(request->page);
    free(request);
}
/* Clears a job slot; the job's browser options go with it. */
static void release_job(InternalJob *job) {
    free_request(job->request);
    ZeroMemory(job, sizeof(*job));
}
static int copy_optional(wchar_t **target, const wchar_t *source) {
    *target = source ? _wcsdup(source) : NULL;
    return !source || *target;
}
/* The browser options of an add follow the protocol's rules (request.c), or the add is refused. */
static int options_valid(const DDAddOptions *options) {
    if ((options->referrer && !request_web_url(options->referrer)) || (options->page && !request_web_url(options->page))
        || (options->user_agent && !request_user_agent_ok(options->user_agent))
        || (options->filename && (!options->filename[0] || wcslen(options->filename) > 255))
        || (options->title && wcslen(options->title) > 300)
        || options->cookie_count < 0 || options->cookie_count > DD_REQUEST_MAX_COOKIES || (options->cookie_count && !options->cookies)
        || options->format < DD_FORMAT_BEST || options->format >= DD_FORMAT_COUNT) return 0;
    for (int i = 0; i < options->cookie_count; ++i) if (!request_cookie_ok(&options->cookies[i])) return 0;
    return 1;
}
/* What a job keeps of its options (a deep copy). NULL with *failed clear when there is nothing to keep: such a
   job has no file and behaves exactly as in 2.0. */
static JobRequest *copy_request(const DDAddOptions *options, int *failed) {
    *failed = 0;
    if (!options || !(options->referrer || options->user_agent || options->title || options->page
        || options->cookie_count > 0 || options->rename_if_exists || options->format)) return NULL;
    JobRequest *request = calloc(1, sizeof(*request));
    int ok = request != NULL;
    if (ok) {
        request->rename_if_exists = !!options->rename_if_exists;
        request->format = options->format > DD_FORMAT_BEST && options->format < DD_FORMAT_COUNT ? options->format : DD_FORMAT_BEST;
        ok = copy_optional(&request->referrer, options->referrer) && copy_optional(&request->user_agent, options->user_agent)
            && copy_optional(&request->title, options->title) && copy_optional(&request->page, options->page);
    }
    if (ok && options->cookie_count > 0) {
        request->cookies = calloc((size_t)options->cookie_count, sizeof(JobCookie));
        ok = request->cookies != NULL;
        for (int i = 0; ok && i < options->cookie_count; ++i) {
            const DDCookie *from = &options->cookies[i];
            JobCookie *to = &request->cookies[i];
            request->cookie_count = i + 1;
            ok = copy_optional(&to->name, from->name) && copy_optional(&to->value, from->value)
                && copy_optional(&to->domain, from->domain) && copy_optional(&to->path, from->path);
            to->secure = !!from->secure; to->host_only = !!from->host_only; to->http_only = !!from->http_only;
            to->expires = from->expires;
        }
    }
    if (!ok) { free_request(request); *failed = 1; return NULL; }
    return request;
}
static void request_file(uint32_t id, wchar_t *out) {
    wchar_t name[48];
    swprintf(name, 48, L"requests\\job-%lu.json", (unsigned long)id);
    join_path(out, DD_PATH_LEN, g_state, name);
}
static void delete_request_file(uint32_t id) {
    wchar_t path[DD_PATH_LEN];
    request_file(id, path);
    DeleteFileW(path);
}
/* Writes the options to a new temporary file in <state>\requests and returns its path in pending (written before
   the job has its number; commit_request_file then renames it, so the saved file is always complete). */
static int write_request_file(const JobRequest *request, wchar_t *pending) {
    static volatile LONG counter;
    JsonOut out;
    jo_init(&out);
    jo_begin_object(&out);
    jo_kint(&out, L"version", 1);
    if (request->referrer) jo_kstring(&out, L"referrer", request->referrer);
    if (request->user_agent) jo_kstring(&out, L"userAgent", request->user_agent);
    if (request->title) jo_kstring(&out, L"title", request->title);
    if (request->page) jo_kstring(&out, L"page", request->page);
    if (request->format > DD_FORMAT_BEST) jo_kstring(&out, L"format", request_format_name(request->format));
    jo_kbool(&out, L"renameIfExists", request->rename_if_exists);
    jo_key(&out, L"cookies");
    jo_begin_array(&out);
    for (int i = 0; i < request->cookie_count; ++i) {
        const JobCookie *cookie = &request->cookies[i];
        jo_begin_object(&out);
        jo_kstring(&out, L"name", cookie->name);
        jo_kstring(&out, L"value", cookie->value);
        jo_kstring(&out, L"domain", cookie->domain);
        jo_kstring(&out, L"path", cookie->path);
        jo_kbool(&out, L"secure", cookie->secure);
        jo_kbool(&out, L"hostOnly", cookie->host_only);
        jo_kbool(&out, L"httpOnly", cookie->http_only);
        jo_knumber(&out, L"expires", cookie->expires);
        jo_end_object(&out);
    }
    jo_end_array(&out);
    jo_end_object(&out);
    wchar_t *text = jo_take(&out), folder[DD_PATH_LEN], name[80];
    int bytes = text ? WideCharToMultiByte(CP_UTF8, 0, text, -1, NULL, 0, NULL, NULL) : 0;
    char *utf8 = bytes > 1 ? malloc((size_t)bytes) : NULL;
    int ok = utf8 && WideCharToMultiByte(CP_UTF8, 0, text, -1, utf8, bytes, NULL, NULL) == bytes;
    free(text);
    pending[0] = 0;
    join_path(folder, DD_PATH_LEN, g_state, L"requests");
    swprintf(name, 80, L"pending-%lu-%ld.tmp", (unsigned long)GetCurrentProcessId(), (long)InterlockedIncrement(&counter));
    if (ok) ok = make_directory(folder) && join_path(pending, DD_PATH_LEN, folder, name);
    if (ok) {
        HANDLE file = CreateFileW(pending, GENERIC_WRITE, 0, NULL, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, NULL);
        DWORD written = 0;
        ok = file != INVALID_HANDLE_VALUE;
        if (ok) {
            ok = WriteFile(file, utf8, (DWORD)(bytes - 1), &written, NULL) && written == (DWORD)(bytes - 1) && FlushFileBuffers(file);
            CloseHandle(file);
        }
        if (!ok) { DeleteFileW(pending); pending[0] = 0; }
    }
    free(utf8);
    return ok;
}
static int commit_request_file(const wchar_t *pending, uint32_t id) {
    wchar_t path[DD_PATH_LEN];
    request_file(id, path);
    return MoveFileExW(pending, path, MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH);
}
/* A job's saved options; values that do not follow the protocol's rules are left out. */
static JobRequest *read_request_file(uint32_t id) {
    wchar_t path[DD_PATH_LEN];
    request_file(id, path);
    HANDLE file = CreateFileW(path, GENERIC_READ, FILE_SHARE_READ, NULL, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, NULL);
    if (file == INVALID_HANDLE_VALUE) return NULL;
    LARGE_INTEGER size;
    char *bytes = NULL;
    DWORD received = 0;
    if (GetFileSizeEx(file, &size) && size.QuadPart > 0 && size.QuadPart <= DD_REQUEST_FILE_MAX && (bytes = malloc((size_t)size.QuadPart)) != NULL
        && (!ReadFile(file, bytes, (DWORD)size.QuadPart, &received, NULL) || received != (DWORD)size.QuadPart)) { free(bytes); bytes = NULL; }
    CloseHandle(file);
    if (!bytes) return NULL;
    int units = MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, bytes, (int)received, NULL, 0);
    wchar_t *text = units > 0 ? malloc(((size_t)units + 1) * sizeof(wchar_t)) : NULL;
    if (text) { MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, bytes, (int)received, text, units); text[units] = 0; }
    free(bytes);
    JsonValue *root = text ? json_parse(text) : NULL;
    free(text);
    JobRequest *request = NULL;
    if (root && root->type == JSON_OBJECT) {
        DDAddOptions options;
        ZeroMemory(&options, sizeof(options));
        options.referrer = json_text(root, L"referrer", NULL);
        if (options.referrer && !request_web_url(options.referrer)) options.referrer = NULL;
        options.user_agent = json_text(root, L"userAgent", NULL);
        if (options.user_agent && !request_user_agent_ok(options.user_agent)) options.user_agent = NULL;
        options.title = json_text(root, L"title", NULL);
        if (options.title && wcslen(options.title) > 300) options.title = NULL;
        options.page = json_text(root, L"page", NULL);
        if (options.page && !request_web_url(options.page)) options.page = NULL;
        options.rename_if_exists = json_flag(root, L"renameIfExists", 0);
        /* A format this version does not know (a file from a newer Delta) falls back to the best picture. */
        const wchar_t *format = json_text(root, L"format", NULL);
        options.format = format ? request_format_parse(format) : DD_FORMAT_BEST;
        if (options.format < DD_FORMAT_BEST) options.format = DD_FORMAT_BEST;
        const JsonValue *cookies = json_member(root, L"cookies");
        DDCookie *list = cookies && cookies->type == JSON_ARRAY && cookies->count ? calloc((size_t)cookies->count, sizeof(DDCookie)) : NULL;
        for (const JsonValue *item = list ? cookies->child : NULL; item && options.cookie_count < DD_REQUEST_MAX_COOKIES; item = item->next) {
            DDCookie *cookie = &list[options.cookie_count];
            cookie->name = json_text(item, L"name", NULL);
            cookie->value = json_text(item, L"value", NULL);
            cookie->domain = json_text(item, L"domain", NULL);
            cookie->path = json_text(item, L"path", L"/");
            cookie->secure = json_flag(item, L"secure", 0);
            cookie->host_only = json_flag(item, L"hostOnly", 1);
            cookie->http_only = json_flag(item, L"httpOnly", 0);
            cookie->expires = json_number(item, L"expires", 0);
            if (request_cookie_ok(cookie)) ++options.cookie_count;
        }
        options.cookies = list;
        int failed;
        request = copy_request(&options, &failed);
        free(list);
    }
    json_free(root);
    return request;
}
/* Removes saved options whose job is gone and temporary files an interrupted add left behind. */
static void clean_request_files(void) {
    wchar_t folder[DD_PATH_LEN], pattern[DD_PATH_LEN], path[DD_PATH_LEN];
    join_path(folder, DD_PATH_LEN, g_state, L"requests");
    join_path(pattern, DD_PATH_LEN, folder, L"*");
    WIN32_FIND_DATAW found;
    HANDLE search = FindFirstFileW(pattern, &found);
    if (search == INVALID_HANDLE_VALUE) return;
    do {
        if (found.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) continue;
        const wchar_t *name = found.cFileName;
        int stale = !wcsncmp(name, L"pending-", 8);
        if (!wcsncmp(name, L"job-", 4)) {
            wchar_t *end = NULL;
            unsigned long id = wcstoul(name + 4, &end, 10);
            if (end != name + 4 && !wcscmp(end, L".json")) stale = !find_job((uint32_t)id);
        }
        if (stale && join_path(path, DD_PATH_LEN, folder, name)) DeleteFileW(path);
    } while (FindNextFileW(search, &found));
    FindClose(search);
}
static uint64_t checksum(const void *data, size_t n, uint64_t hash) {
    /* FNV detects accidental snapshot corruption; it does not authenticate state. */
    const unsigned char *bytes = data; for (size_t i = 0; i < n; ++i) { hash ^= bytes[i]; hash *= 1099511628211ULL; } return hash;
}
void dd_save(void) {
    if (!g_initialized) return;
    EnterCriticalSection(&g_save_lock);
    DiskHeader header; ZeroMemory(&header, sizeof(header)); memcpy(header.magic, "DELTADL", 7);
    header.version = DD_STATE_VERSION; header.item_size = sizeof(DiskJob);
    DiskJob *items = calloc(DD_MAX_JOBS, sizeof(DiskJob));
    if (!items) { LeaveCriticalSection(&g_save_lock); return; }
    EnterCriticalSection(&g_lock); header.settings = g_settings; header.next_id = g_next_id;
    for (int i = 0; i < DD_MAX_JOBS; ++i) if (g_jobs[i].used && !g_jobs[i].removed) {
        DiskJob *entry = &items[header.count++];
        entry->pub = g_jobs[i].pub;
        entry->size_known = g_jobs[i].size_known | (g_jobs[i].allow_server_name ? 2 : 0);
        entry->validator_source = g_jobs[i].validator_source;
        copy_text(entry->etag, DD_ETAG_LEN, g_jobs[i].etag); copy_text(entry->modified, DD_MODIFIED_LEN, g_jobs[i].modified);
    } LeaveCriticalSection(&g_lock);
    header.checksum = checksum(&header.settings, sizeof(header.settings), 1469598103934665603ULL);
    header.checksum = checksum(items, header.count * sizeof(DiskJob), header.checksum);
    wchar_t destination[DD_PATH_LEN], temporary[DD_PATH_LEN];
    join_path(destination, DD_PATH_LEN, g_state, L"downloads.bin"); join_path(temporary, DD_PATH_LEN, g_state, L"downloads.bin.tmp");
    HANDLE file = CreateFileW(temporary, GENERIC_WRITE, 0, NULL, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, NULL);
    if (file != INVALID_HANDLE_VALUE) {
        DWORD written; int ok = WriteFile(file, &header, sizeof(header), &written, NULL) && written == sizeof(header);
        DWORD bytes = header.count * sizeof(DiskJob);
        if (ok && bytes) ok = WriteFile(file, items, bytes, &written, NULL) && written == bytes;
        if (ok) ok = FlushFileBuffers(file);
        CloseHandle(file);
        if (ok) MoveFileExW(temporary, destination, MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH);
        else DeleteFileW(temporary);
    }
    free(items); LeaveCriticalSection(&g_save_lock);
}
int dd_proxy_valid(const wchar_t *proxy) {
    if (!proxy || !*proxy) return 1;
    if (wcslen(proxy) >= DD_PROXY_LEN) return 0;
    const wchar_t *host = !_wcsnicmp(proxy, L"http://", 7) ? proxy + 7 : proxy;
    if (!*host) return 0;
    for (const wchar_t *p = host; *p; ++p) {
        if (iswspace(*p) || *p < 32 || wcschr(L"/@;?#\\", *p)) return 0;
    }
    wchar_t url[DD_PROXY_LEN + 8];
    swprintf(url, DD_PROXY_LEN + 8, L"http://%ls", host);
    URL_COMPONENTS parts;
    ZeroMemory(&parts, sizeof(parts));
    parts.dwStructSize = sizeof(parts);
    parts.dwHostNameLength = parts.dwUserNameLength = parts.dwPasswordLength = (DWORD)-1;
    return WinHttpCrackUrl(url, 0, 0, &parts) && parts.dwHostNameLength && parts.nPort
        && !parts.dwUserNameLength && !parts.dwPasswordLength;
}
static void sanitize_settings(DDSettings *settings) {
    settings->download_dir[DD_PATH_LEN - 1] = 0;
    settings->proxy[DD_PROXY_LEN - 1] = 0;
    if (!dd_proxy_valid(settings->proxy)) settings->proxy[0] = 0;
    if (!_wcsnicmp(settings->proxy, L"http://", 7)) {
        wmemmove(settings->proxy, settings->proxy + 7, wcslen(settings->proxy + 7) + 1);
    }
    settings->clipboard_monitor = !!settings->clipboard_monitor;
    settings->auto_retry = !!settings->auto_retry;
    if (settings->retry_limit_minutes < 0 || settings->retry_limit_minutes > 10080) settings->retry_limit_minutes = 0;
    settings->resume_on_start = !!settings->resume_on_start;
    if (settings->upload_limit_kbps < 0 || settings->upload_limit_kbps > 10000000) settings->upload_limit_kbps = 0;
    if (settings->torrent_port < 1024 || settings->torrent_port > 65535) settings->torrent_port = 51413;
    settings->torrent_incoming = !!settings->torrent_incoming;
    if (settings->torrent_max_peers < 5 || settings->torrent_max_peers > 300) settings->torrent_max_peers = 60;
    if (settings->seed_ratio_percent < 0) settings->seed_ratio_percent = -1;
    if (settings->seed_ratio_percent > 10000) settings->seed_ratio_percent = 10000;
    settings->theme[DD_THEME_LEN - 1] = 0;
    if (wcscmp(settings->theme, L"midnight") && wcscmp(settings->theme, L"caramella") && wcscmp(settings->theme, L"grid") && wcscmp(settings->theme, L"ocean"))
        copy_text(settings->theme, DD_THEME_LEN, L"midnight");
    if (settings->max_parallel < 1) settings->max_parallel = 1;
    if (settings->max_parallel > 16) settings->max_parallel = 16;
    if (settings->connections < 1) settings->connections = 1;
    if (settings->connections > DD_MAX_SEGMENTS) settings->connections = DD_MAX_SEGMENTS;
    if (settings->speed_limit_kbps < 0) settings->speed_limit_kbps = 0;
    if (settings->speed_limit_kbps > 10000000) settings->speed_limit_kbps = 10000000;
    settings->schedule_enabled = !!settings->schedule_enabled;
    if (settings->schedule_start_minute < 0 || settings->schedule_start_minute > 1439) settings->schedule_start_minute = 0;
    if (settings->schedule_end_minute < 0 || settings->schedule_end_minute > 1439) settings->schedule_end_minute = 0;
}
/* Values for the settings introduced by state version 5. */
static void default_new_settings(DDSettings *settings, const wchar_t *theme) {
    settings->auto_retry = 1;
    settings->retry_limit_minutes = 0;
    settings->resume_on_start = 0;
    settings->upload_limit_kbps = 0;
    settings->torrent_port = 51413;
    settings->torrent_incoming = 1;
    settings->torrent_max_peers = 60;
    settings->seed_ratio_percent = 0;
    copy_text(settings->theme, DD_THEME_LEN, theme);
}
#define V4_JOB_BYTES (offsetof(V4Job, hash_verified) + sizeof(int))
#define V4_SETTINGS_BYTES (offsetof(V4Settings, clipboard_monitor) + sizeof(int))
static int read_state(FILE *file, DiskHeader *header, DiskJob **result) {
    unsigned char prefix[12];
    if (fread(prefix, sizeof(prefix), 1, file) != 1 || memcmp(prefix, "DELTADL", 7)) return 0;
    uint32_t version;
    memcpy(&version, prefix + 8, sizeof(version));
    g_loaded_version = version;
    rewind(file);
    if (version == 3) {
        LegacyDiskHeader old;
        if (fread(&old, sizeof(old), 1, file) != 1 || old.item_size != sizeof(LegacyDiskJob)
            || old.count > DD_MAX_JOBS) return 0;
        LegacyDiskJob *items = calloc(old.count ? old.count : 1, sizeof(*items));
        if (!items) return 0;
        int ok = (!old.count || fread(items, sizeof(*items), old.count, file) == old.count) && fgetc(file) == EOF;
        uint64_t hash = checksum(&old.settings, sizeof(old.settings), 1469598103934665603ULL);
        if (ok) ok = checksum(items, old.count * sizeof(*items), hash) == old.checksum;
        DiskJob *converted = ok ? calloc(old.count ? old.count : 1, sizeof(*converted)) : NULL;
        if (!converted) ok = 0;
        if (ok) {
            ZeroMemory(header, sizeof(*header));
            header->version = DD_STATE_VERSION;
            header->count = old.count;
            header->next_id = old.next_id;
            memcpy(&header->settings, &old.settings, sizeof(old.settings));
            default_new_settings(&header->settings, L"midnight");
            for (uint32_t i = 0; i < old.count; ++i) {
                memcpy(&converted[i].pub, &items[i].pub, sizeof(items[i].pub));
                converted[i].size_known = !!items[i].size_known;
                copy_text(converted[i].etag, DD_ETAG_LEN, items[i].etag);
                copy_text(converted[i].modified, DD_MODIFIED_LEN, items[i].modified);
            }
            *result = converted;
            debug_event(L"migrated version 3 snapshot", 0, 0);
        } else {
            free(converted);
        }
        free(items);
        return ok;
    }
    if (version == 4) {
        V4DiskHeader old;
        if (fread(&old, sizeof(old), 1, file) != 1 || old.item_size != sizeof(V4DiskJob)
            || old.count > DD_MAX_JOBS) return 0;
        V4DiskJob *items = calloc(old.count ? old.count : 1, sizeof(*items));
        if (!items) return 0;
        int ok = (!old.count || fread(items, sizeof(*items), old.count, file) == old.count) && fgetc(file) == EOF;
        uint64_t hash = checksum(&old.settings, sizeof(old.settings), 1469598103934665603ULL);
        if (ok) ok = checksum(items, old.count * sizeof(*items), hash) == old.checksum;
        DiskJob *converted = ok ? calloc(old.count ? old.count : 1, sizeof(*converted)) : NULL;
        if (!converted) ok = 0;
        if (ok) {
            ZeroMemory(header, sizeof(*header));
            header->version = DD_STATE_VERSION;
            header->count = old.count;
            header->next_id = old.next_id;
            memcpy(&header->settings, &old.settings, V4_SETTINGS_BYTES);
            /* Releases that wrote version 4 used the Caramella interface; keep the owner's look. */
            default_new_settings(&header->settings, L"caramella");
            for (uint32_t i = 0; i < old.count; ++i) {
                memcpy(&converted[i].pub, &items[i].pub, V4_JOB_BYTES);
                converted[i].size_known = items[i].size_known;
                copy_text(converted[i].etag, DD_ETAG_LEN, items[i].etag);
                copy_text(converted[i].modified, DD_MODIFIED_LEN, items[i].modified);
            }
            *result = converted;
            debug_event(L"migrated version 4 snapshot", 0, 0);
        } else {
            free(converted);
        }
        free(items);
        return ok;
    }
    if (version != DD_STATE_VERSION || fread(header, sizeof(*header), 1, file) != 1
        || header->item_size != sizeof(DiskJob) || header->count > DD_MAX_JOBS) return 0;
    DiskJob *items = calloc(header->count ? header->count : 1, sizeof(*items));
    if (!items) return 0;
    int ok = (!header->count || fread(items, sizeof(*items), header->count, file) == header->count)
        && fgetc(file) == EOF;
    uint64_t hash = checksum(&header->settings, sizeof(header->settings), 1469598103934665603ULL);
    if (ok) ok = checksum(items, header->count * sizeof(*items), hash) == header->checksum;
    if (ok) *result = items;
    else free(items);
    return ok;
}
static void load_state(void) {
    wchar_t path[DD_PATH_LEN];
    join_path(path, DD_PATH_LEN, g_state, L"downloads.bin");
    FILE *file = _wfopen(path, L"rb");
    if (!file) {
        if (errno == ENOENT) clean_request_files();
        return;
    }
    DiskHeader header;
    DiskJob *items = NULL;
    int ok = read_state(file, &header, &items);
    fclose(file);
    if (ok) {
        if (g_loaded_version != DD_STATE_VERSION) {
            /* Older releases cannot read the new format, so keep their snapshot beside it. */
            wchar_t backup[DD_PATH_LEN], name[64];
            swprintf(name, 64, L"downloads-before-2.0-v%lu.bin", (unsigned long)g_loaded_version);
            join_path(backup, DD_PATH_LEN, g_state, name);
            CopyFileW(path, backup, TRUE);
        }
        g_settings = header.settings;
        sanitize_settings(&g_settings);
        g_next_id = header.next_id ? header.next_id : 1;
        for (uint32_t i = 0; i < header.count; ++i) {
            InternalJob *job = &g_jobs[i];
            job->used = 1;
            job->pub = items[i].pub;
            job->size_known = !!(items[i].size_known & 1);
            job->allow_server_name = !!(items[i].size_known & 2);
            job->validator_source = items[i].validator_source;
            job->pub.url[DD_URL_LEN - 1] = 0;
            job->pub.path[DD_PATH_LEN - 1] = 0;
            job->pub.name[DD_NAME_LEN - 1] = 0;
            job->pub.error[DD_ERROR_LEN - 1] = 0;
            job->pub.expected_hash[DD_HASH_LEN - 1] = 0;
            job->pub.category[31] = 0;
            job->pub.mirrors[DD_MIRRORS_LEN - 1] = 0;
            job->pub.detail[0] = 0;
            job->pub.speed = 0;
            job->pub.upload_speed = 0;
            job->pub.peers = job->pub.seeds = 0;
            job->pub.retries = 0;
            job->pub.retry_at = 0;
            if (job->pub.kind < DD_KIND_HTTP || job->pub.kind > DD_KIND_MEDIA) job->pub.kind = DD_KIND_HTTP;
            if (job->pub.mirror_index < 0 || job->pub.mirror_index > mirror_count(job->pub.mirrors)) job->pub.mirror_index = 0;
            if (!valid_hash(job->pub.expected_hash)) {
                job->pub.status = DD_ERROR;
                copy_text(job->pub.error, DD_ERROR_LEN, L"The saved expected checksum is invalid.");
            }
            if (job->pub.requested_connections < 0 || job->pub.requested_connections > DD_MAX_SEGMENTS) job->pub.requested_connections = 0;
            job->pub.hash_verified = job->pub.status == DD_COMPLETED && job->pub.expected_hash[0] && !!job->pub.hash_verified;
            copy_text(job->etag, DD_ETAG_LEN, items[i].etag);
            copy_text(job->modified, DD_MODIFIED_LEN, items[i].modified);
            if (job->pub.connections < 1 || job->pub.connections > DD_MAX_SEGMENTS) job->pub.connections = 1;
            if (job->pub.status < DD_QUEUED || job->pub.status > DD_SEEDING) job->pub.status = DD_PAUSED;
            if (job->pub.status == DD_SEEDING) job->pub.status = DD_COMPLETED;
            /* Transfers that were running when the app closed come back paused, or queued when
               the owner asked for automatic continuation. */
            if (job->pub.status == DD_CONNECTING || job->pub.status == DD_DOWNLOADING || job->pub.status == DD_WAITING)
                job->pub.status = g_settings.resume_on_start ? DD_QUEUED : DD_PAUSED;
            if (job->pub.kind == DD_KIND_HTTP && job->pub.status != DD_COMPLETED) {
                job->pub.downloaded = 0;
                for (int part = 0; part < job->pub.connections; ++part) {
                    wchar_t partial[DD_PATH_LEN];
                    part_path(job, part, partial);
                    uint64_t bytes = file_size(partial, NULL);
                    if (job->size_known && bytes > job->pub.segment_size[part]) {
                        job->pub.resumable = 0;
                        copy_text(job->pub.error, DD_ERROR_LEN, L"A partial file has an unexpected size. Resuming will restart this download safely.");
                        bytes = job->pub.segment_size[part];
                    }
                    job->pub.segment_done[part] = bytes;
                    job->pub.downloaded += bytes;
                }
            }
            if (stream_kind(job) && job->pub.status != DD_COMPLETED) stream_loaded(job);
            if (job->pub.id >= g_next_id) g_next_id = job->pub.id + 1;
        }
        rebuild_job_index();
        /* Browser options live beside the list (requests\job-<id>.json); the list format stays version 5. */
        for (uint32_t i = 0; i < header.count; ++i) g_jobs[i].request = read_request_file(g_jobs[i].pub.id);
        clean_request_files();
    } else {
        wchar_t corrupt[DD_PATH_LEN], name[100];
        swprintf(name, 100, L"downloads-corrupt-%llu.bin", (unsigned long long)GetTickCount64());
        join_path(corrupt, DD_PATH_LEN, g_state, name);
        MoveFileExW(path, corrupt, MOVEFILE_WRITE_THROUGH);
        debug_event(L"invalid snapshot preserved", 0, ERROR_FILE_CORRUPT);
    }
    free(items);
}
int dd_init(const wchar_t *state_dir) {
    if (g_initialized) return 1;
    if (!state_dir || !*state_dir || wcslen(state_dir) + 100 >= DD_PATH_LEN) return 0;
    copy_text(g_state, DD_PATH_LEN, state_dir); if (!make_directory(g_state)) return 0;
    join_path(g_parts, DD_PATH_LEN, g_state, L"parts"); if (!make_directory(g_parts)) return 0;
    InitializeCriticalSection(&g_lock); InitializeCriticalSection(&g_save_lock); InitializeCriticalSection(&g_rate_lock);
    wchar_t logging[16];
    DWORD logging_length = GetEnvironmentVariableW(L"DELTA_DEBUG_LOG", logging, 16);
    g_debug = logging_length > 0 && logging_length < 16 && wcscmp(logging, L"0");
    /* Test knob: how long a job tolerates receiving nothing before it is parked. */
    wchar_t patience[16];
    DWORD patience_length = GetEnvironmentVariableW(L"DELTA_STALL_PATIENCE_MS", patience, 16);
    g_stall_patience = DD_STALL_PATIENCE_MS;
    if (patience_length > 0 && patience_length < 16) {
        int value = _wtoi(patience);
        if (value >= 500 && value <= 120000) g_stall_patience = (DWORD)value;
    }
    g_session = WinHttpOpen(DD_USER_AGENT, WINHTTP_ACCESS_TYPE_NO_PROXY,
        WINHTTP_NO_PROXY_NAME, WINHTTP_NO_PROXY_BYPASS, 0);
    if (!g_session) { DeleteCriticalSection(&g_rate_lock); DeleteCriticalSection(&g_save_lock); DeleteCriticalSection(&g_lock); return 0; }
    if (!WinHttpSetTimeouts(g_session, 5000, 8000, 8000, 5000)) {
        WinHttpCloseHandle(g_session);
        g_session = NULL;
        DeleteCriticalSection(&g_rate_lock);
        DeleteCriticalSection(&g_save_lock);
        DeleteCriticalSection(&g_lock);
        return 0;
    }
    DWORD connections = DD_MAX_SEGMENTS * 16;
    WinHttpSetOption(g_session, WINHTTP_OPTION_MAX_CONNS_PER_SERVER, &connections, sizeof(connections));
    WinHttpSetOption(g_session, WINHTTP_OPTION_MAX_CONNS_PER_1_0_SERVER, &connections, sizeof(connections));
    ZeroMemory(&g_system_proxy, sizeof(g_system_proxy));
    if (!WinHttpGetIEProxyConfigForCurrentUser(&g_system_proxy)) {
        WINHTTP_PROXY_INFO fallback;
        ZeroMemory(&fallback, sizeof(fallback));
        if (WinHttpGetDefaultProxyConfiguration(&fallback)) {
            g_system_proxy.lpszProxy = fallback.lpszProxy;
            g_system_proxy.lpszProxyBypass = fallback.lpszProxyBypass;
        }
    }
    ZeroMemory(g_jobs, sizeof(g_jobs));
    ZeroMemory(g_job_index, sizeof(g_job_index));
    ZeroMemory(&g_settings, sizeof(g_settings));
    g_stopping = 0;
    wchar_t profile[DD_PATH_LEN];
    if (GetEnvironmentVariableW(L"USERPROFILE", profile, DD_PATH_LEN)) join_path(g_settings.download_dir, DD_PATH_LEN, profile, L"Downloads\\Delta Downloader");
    else join_path(g_settings.download_dir, DD_PATH_LEN, g_state, L"downloads");
    g_settings.max_parallel = 3; g_settings.connections = 4; g_next_id = 1;
    default_new_settings(&g_settings, L"midnight");
    load_state();
    g_token_time = g_up_token_time = g_save_time = GetTickCount64();
    g_tokens = g_up_tokens = 0;
    g_down_limit_kbps = g_settings.speed_limit_kbps;
    g_up_limit_kbps = g_settings.upload_limit_kbps;
    g_initialized = 1;
    debug_event(L"shared HTTP session opened", 0, 0);
    return 1;
}
static int valid_url(const wchar_t *url) {
    if (!url || wcslen(url) >= DD_URL_LEN || wcschr(url, L'\r') || wcschr(url, L'\n')) return 0;
    URL_COMPONENTS parts; ZeroMemory(&parts, sizeof(parts)); parts.dwStructSize = sizeof(parts);
    parts.dwHostNameLength = parts.dwUserNameLength = parts.dwPasswordLength = (DWORD)-1;
    return WinHttpCrackUrl(url, 0, 0, &parts) && parts.dwHostNameLength > 0
        && (parts.nScheme == INTERNET_SCHEME_HTTP || parts.nScheme == INTERNET_SCHEME_HTTPS)
        && !parts.dwUserNameLength && !parts.dwPasswordLength;
}
static int hex_value(wchar_t c) {
    if (c >= L'0' && c <= L'9') return c - L'0';
    if (c >= L'a' && c <= L'f') return c - L'a' + 10;
    if (c >= L'A' && c <= L'F') return c - L'A' + 10;
    return -1;
}
static void sanitize_filename(wchar_t *name) {
    for (size_t i = 0; name[i]; ++i) {
        if (name[i] < 32 || wcschr(L"<>:\"/\\|?*", name[i])) name[i] = L'_';
    }
    size_t length = wcslen(name);
    while (length && (name[length - 1] == L'.' || name[length - 1] == L' ')) name[--length] = 0;
    if (!name[0] || !wcscmp(name, L".") || !wcscmp(name, L"..")) copy_text(name, DD_NAME_LEN, L"download");
    wchar_t stem[DD_NAME_LEN];
    copy_text(stem, DD_NAME_LEN, name);
    wchar_t *dot = wcschr(stem, L'.');
    if (dot) *dot = 0;
    if (!_wcsicmp(stem, L"CON") || !_wcsicmp(stem, L"PRN") || !_wcsicmp(stem, L"AUX") || !_wcsicmp(stem, L"NUL")
        || (wcslen(stem) == 4 && (!_wcsnicmp(stem, L"COM", 3) || !_wcsnicmp(stem, L"LPT", 3)) && stem[3] >= L'1' && stem[3] <= L'9')) {
        wchar_t safe[DD_NAME_LEN];
        swprintf(safe, DD_NAME_LEN, L"_%ls", name);
        copy_text(name, DD_NAME_LEN, safe);
    }
}
static void url_filename(const wchar_t *url, wchar_t *name) {
    URL_COMPONENTS parts; ZeroMemory(&parts, sizeof(parts)); parts.dwStructSize = sizeof(parts);
    parts.dwUrlPathLength = parts.dwExtraInfoLength = (DWORD)-1;
    WinHttpCrackUrl(url, 0, 0, &parts); const wchar_t *start = parts.lpszUrlPath; DWORD n = parts.dwUrlPathLength;
    for (DWORD i = 0; i < parts.dwUrlPathLength; ++i) if (parts.lpszUrlPath[i] == L'/') { start = parts.lpszUrlPath + i + 1; n = parts.dwUrlPathLength - i - 1; }
    char utf8[2048]; int used = 0;
    for (DWORD i = 0; i < n && used < (int)sizeof(utf8) - 5; ++i) {
        if (start[i] == L'%' && i + 2 < n && hex_value(start[i + 1]) >= 0 && hex_value(start[i + 2]) >= 0) {
            int value = hex_value(start[i + 1]) * 16 + hex_value(start[i + 2]); utf8[used++] = value ? (char)value : '_'; i += 2;
        } else if (start[i] < 128) utf8[used++] = (char)start[i];
        else used += WideCharToMultiByte(CP_UTF8, 0, start + i, 1, utf8 + used, sizeof(utf8) - used, NULL, NULL);
    }
    utf8[used] = 0;
    if (!used || !MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, utf8, -1, name, DD_NAME_LEN)) copy_text(name, DD_NAME_LEN, L"download");
    sanitize_filename(name);
}
static const wchar_t *category(const wchar_t *name) {
    const wchar_t *extension = wcsrchr(name, L'.'); if (!extension) return L"Other";
    wchar_t ext[32]; copy_text(ext, 32, extension); for (int i = 0; ext[i]; ++i) ext[i] = towlower(ext[i]);
    wchar_t match[40]; swprintf(match, 40, L"%ls;", ext);
    if (wcsstr(L".zip;.rar;.7z;.gz;.tar;.bz2;.xz;", match)) return L"Archives";
    if (wcsstr(L".exe;.msi;.msix;.appx;", match)) return L"Programs";
    if (wcsstr(L".pdf;.doc;.docx;.txt;.rtf;.ppt;.pptx;.xls;.xlsx;.csv;", match)) return L"Documents";
    if (wcsstr(L".mp3;.wav;.flac;.aac;.ogg;.m4a;.wma;", match)) return L"Music";
    if (wcsstr(L".mp4;.mkv;.avi;.mov;.webm;.wmv;.m4v;.ts;", match)) return L"Videos";
    if (wcsstr(L".png;.jpg;.jpeg;.gif;.webp;.bmp;.svg;.tiff;", match)) return L"Images";
    return L"Other";
}
int dd_add(const wchar_t *url, const wchar_t *destination, int start_now, wchar_t *error, size_t error_count) {
    return dd_add_ex(url, destination, start_now, NULL, error, error_count);
}
int dd_add_ex(const wchar_t *url, const wchar_t *destination, int start_now, const DDAddOptions *options, wchar_t *error, size_t error_count) {
    if (error && error_count) error[0] = 0;
    if (!g_initialized || !valid_url(url)) { copy_text(error, error_count, L"Enter a complete http:// or https:// URL without embedded credentials."); return 0; }
    if (options && (options->connections < 0 || options->connections > DD_MAX_SEGMENTS
        || !wmemchr(options->expected_hash, 0, DD_HASH_LEN) || !valid_hash(options->expected_hash))) {
        copy_text(error, error_count, L"Choose 0 to 8 connections and an optional 32 digit MD5 or 64 digit SHA-256 hexadecimal checksum.");
        return 0;
    }
    if (options && !options_valid(options)) {
        copy_text(error, error_count, L"The browser details of this download are not valid."); return 0;
    }
    wchar_t mirrors[DD_MIRRORS_LEN] = L"";
    if (options && options->mirrors && !clean_mirrors(options->mirrors, mirrors, error, error_count)) return 0;
    wchar_t name[DD_NAME_LEN], path[DD_PATH_LEN], absolute[DD_PATH_LEN], pending[DD_PATH_LEN] = L"";
    if (options && options->filename) {
        /* The browser's name (Chrome already applied Content-Disposition): its last component, made safe. */
        const wchar_t *slash = wcsrchr(options->filename, L'/'), *backslash = wcsrchr(options->filename, L'\\');
        if (backslash && (!slash || backslash > slash)) slash = backslash;
        copy_text(name, DD_NAME_LEN, slash ? slash + 1 : options->filename);
        sanitize_filename(name);
    } else url_filename(url, name);
    int failed;
    JobRequest *request = copy_request(options, &failed);
    if (failed || (request && !write_request_file(request, pending))) {
        free_request(request);
        copy_text(error, error_count, L"The browser details of this download could not be saved."); return 0;
    }
    EnterCriticalSection(&g_lock);
    const wchar_t *target = destination && *destination ? destination : g_settings.download_dir;
    size_t n = wcslen(target); DWORD attr = GetFileAttributesW(target);
    int folder = !destination || !*destination || (n && (target[n - 1] == L'/' || target[n - 1] == L'\\'))
        || (attr != INVALID_FILE_ATTRIBUTES && (attr & FILE_ATTRIBUTE_DIRECTORY));
    int good = n + (folder ? wcslen(name) + 2 : 1) < DD_PATH_LEN - 100;
    if (good) { if (folder) good = join_path(path, DD_PATH_LEN, target, name); else copy_text(path, DD_PATH_LEN, target); }
    if (good) { DWORD count = GetFullPathNameW(path, DD_PATH_LEN, absolute, NULL); good = count > 0 && count < DD_PATH_LEN - 100; }
    InternalJob *job = NULL;
    /* Taken by a file or another download: refused, or "name (2).ext" for a browser download. */
    if (good) good = claim_destination(absolute, NULL, request && request->rename_if_exists);
    if (good) for (int i = 0; i < DD_MAX_JOBS; ++i) {
        if (!g_jobs[i].used && !job) job = &g_jobs[i];
    }
    if (!good || !job || g_stopping) {
        LeaveCriticalSection(&g_lock);
        if (pending[0]) DeleteFileW(pending);
        free_request(request);
        copy_text(error, error_count, !job && good ? L"The download list is full (256 items). Remove an item first." : L"The destination is too long, invalid, already exists, or is already used by another download."); return 0;
    }
    ZeroMemory(job, sizeof(*job));
    job->used = 1;
    job->pub.id = g_next_id++;
    /* The options file takes the job's number; a job without options must not inherit a file an interrupted
       add left under that number. */
    if (!request) delete_request_file(job->pub.id);
    else if (!commit_request_file(pending, job->pub.id)) {
        job->used = 0;
        LeaveCriticalSection(&g_lock);
        DeleteFileW(pending);
        free_request(request);
        copy_text(error, error_count, L"The browser details of this download could not be saved."); return 0;
    }
    job->request = request;
    /* A name from the browser is final; a name taken from the link may still give way to the server's. */
    job->allow_server_name = folder && !(options && options->filename);
    copy_text(job->pub.mirrors, DD_MIRRORS_LEN, mirrors);
    if (options) {
        job->pub.requested_connections = options->connections;
        copy_text(job->pub.expected_hash, DD_HASH_LEN, options->expected_hash);
    }
    copy_text(job->pub.url, DD_URL_LEN, url); set_destination(job, absolute);
    job->pub.status = start_now ? DD_QUEUED : DD_PAUSED;
    job->pub.connections = g_settings.connections; FILETIME now; GetSystemTimeAsFileTime(&now);
    job->pub.added = ((uint64_t)now.dwHighDateTime << 32) | now.dwLowDateTime;
    rebuild_job_index();
    int id = (int)job->pub.id; LeaveCriticalSection(&g_lock); dd_save(); dd_tick(); return id;
}
static int schedule_open(void) {
    if (!g_settings.schedule_enabled || g_settings.schedule_start_minute == g_settings.schedule_end_minute) return 1;
    SYSTEMTIME now; GetLocalTime(&now); int minute = now.wHour * 60 + now.wMinute;
    int start = g_settings.schedule_start_minute, end = g_settings.schedule_end_minute;
    return start < end ? minute >= start && minute < end : minute >= start || minute < end;
}
static int job_is_idle(const InternalJob *job) {
    if (job->pub.kind == DD_KIND_TORRENT) return !job->tor_running;
    /* A worker that ended by itself wrote its final status (error or waiting) under the lock;
       only its thread handle is still waiting for the next tick to collect it. Treating that
       job as busy would silently drop a Retry pressed in that short window. */
    return !job->thread || job->cancel || job->pub.status == DD_ERROR || job->pub.status == DD_WAITING;
}
static void clear_outage(InternalJob *job) {
    job->pub.retries = 0; job->sources_failed = 0; job->outage_started = 0; job->pub.retry_at = 0;
}
void dd_tick(void) {
    if (!g_initialized) return;
    int save_needed = 0; EnterCriticalSection(&g_lock); ULONGLONG now = GetTickCount64();
    for (int i = 0; i < DD_MAX_JOBS; ++i) {
        InternalJob *job = &g_jobs[i]; if (!job->used) continue;
        if (job->pub.kind == DD_KIND_TORRENT) { if (!job->removed) torrent_tick(job, now); continue; }
        if (job->thread && WaitForSingleObject(job->thread, 0) == WAIT_OBJECT_0) {
            CloseHandle(job->thread); job->thread = NULL;
            if (job->removed) { delete_job_data(job); release_job(job); continue; }
        }
        if (job->pub.status == DD_DOWNLOADING && now - job->sample_time >= 500) {
            job->pub.speed = job->pub.downloaded >= job->sample_bytes ?
                (job->pub.downloaded - job->sample_bytes) * 1000.0 / (now - job->sample_time) : 0;
            job->sample_time = now; job->sample_bytes = job->pub.downloaded;
        }
        /* A parked job joins the queue again when its retry time has come. */
        if (job->pub.status == DD_WAITING && !job->thread && !job->removed && now >= job->pub.retry_at) {
            job->pub.status = DD_QUEUED; save_needed = 1;
        }
    }
    int open = schedule_open();
    if (!open) for (int i = 0; i < DD_MAX_JOBS; ++i) {
        InternalJob *job = &g_jobs[i];
        if (!job->used || job->removed || (job->pub.status != DD_CONNECTING && job->pub.status != DD_DOWNLOADING)) continue;
        if (job->pub.kind == DD_KIND_TORRENT) {
            if (job->tor_running) { torrent_halt(job); job->pub.status = DD_QUEUED; save_needed = 1; }
        } else if (job->thread && !job->cancel) {
            job->requeue = 1; InterlockedExchange(&job->cancel, 1); job->pub.status = DD_QUEUED; save_needed = 1;
        }
    }
    int active = 0;
    for (int i = 0; i < DD_MAX_JOBS; ++i) {
        /* A torrent that only seeds does not occupy a download slot. */
        if (g_jobs[i].thread || (g_jobs[i].tor_running && g_jobs[i].pub.status != DD_SEEDING)) ++active;
    }
    if (open && !g_stopping) for (int i = 0; i < DD_MAX_JOBS && active < g_settings.max_parallel; ++i) {
        InternalJob *job = &g_jobs[i]; if (!job->used || job->removed || job->pub.status != DD_QUEUED) continue;
        if (job->pub.kind == DD_KIND_TORRENT) {
            if (torrent_begin(job)) ++active;
            if (job->pub.status != DD_QUEUED) save_needed = 1;
            continue;
        }
        if (job->thread) continue;
        job->requeue = 0; InterlockedExchange(&job->cancel, 0); InterlockedExchange(&job->failed, 0);
        InterlockedExchange(&job->failure_kind, 0); job->attempt_started = 0;
        job->pub.error[0] = 0; job->pub.status = DD_CONNECTING;
        if (!source_url(job, job->pub.mirror_index, job->source)) { job->pub.mirror_index = 0; copy_text(job->source, DD_URL_LEN, job->pub.url); }
        if (job->pub.retries) swprintf(job->pub.detail, DD_DETAIL_LEN, L"Trying the server again (attempt %d)", job->pub.retries + 1);
        job->thread = CreateThread(NULL, 0, stream_kind(job) ? stream_worker : job_worker, job, 0, NULL);
        if (job->thread) ++active; else { job->pub.status = DD_ERROR; copy_text(job->pub.error, DD_ERROR_LEN, L"Could not create the download worker."); }
        save_needed = 1;
    }
    if (now - g_save_time >= 2000) { g_save_time = now; save_needed = 1; }
    LeaveCriticalSection(&g_lock); if (save_needed) dd_save();
}
void dd_start(uint32_t id) {
    EnterCriticalSection(&g_lock); InternalJob *job = find_job(id);
    if (job && job->pub.status != DD_COMPLETED && job->pub.status != DD_SEEDING && job_is_idle(job)) {
        job->requeue = 1; job->pub.status = DD_QUEUED; job->pub.error[0] = 0; job->pub.detail[0] = 0;
        clear_outage(job);
    }
    /* Resuming a torrent that was waiting for a choice downloads all of it. */
    if (job && job->choosing) release_choice(job);
    LeaveCriticalSection(&g_lock); dd_tick(); dd_save();
}
static void pause_job(InternalJob *job) {
    if (job->pub.kind == DD_KIND_TORRENT) {
        int finished = job->pub.status == DD_SEEDING;
        torrent_halt(job);
        job->pub.status = finished ? DD_COMPLETED : DD_PAUSED;
    } else {
        job->requeue = 0; InterlockedExchange(&job->cancel, 1); job->pub.status = DD_PAUSED;
    }
    job->pub.speed = 0; job->pub.detail[0] = 0;
    clear_outage(job);
}
void dd_pause(uint32_t id) {
    EnterCriticalSection(&g_lock); InternalJob *job = find_job(id);
    if (job && job->pub.status != DD_COMPLETED) pause_job(job);
    LeaveCriticalSection(&g_lock); dd_save();
}
void dd_remove(uint32_t id) {
    EnterCriticalSection(&g_lock); InternalJob *job = find_job(id);
    int found = job != NULL;
    if (job && job->pub.kind == DD_KIND_TORRENT) {
        torrent_discard(job, job->pub.status != DD_COMPLETED && job->pub.status != DD_SEEDING);
        release_job(job);
    } else if (job) {
        job->removed = 1; InterlockedExchange(&job->cancel, 1);
        if (!job->thread) { delete_job_data(job); release_job(job); }
    }
    rebuild_job_index();
    LeaveCriticalSection(&g_lock); dd_save();
    /* After the list is saved: an interruption in between leaves at worst an unused file, removed at the next start. */
    if (found) delete_request_file(id);
}
void dd_start_all(void) {
    EnterCriticalSection(&g_lock);
    for (int i = 0; i < DD_MAX_JOBS; ++i) {
        InternalJob *job = &g_jobs[i];
        if (!job->used || job->removed || job->choosing || job->pub.status == DD_COMPLETED || job->pub.status == DD_SEEDING || !job_is_idle(job)) continue;
        job->requeue = 1; job->pub.status = DD_QUEUED;
        clear_outage(job);
    }
    LeaveCriticalSection(&g_lock); dd_tick(); dd_save();
}
void dd_pause_all(void) {
    EnterCriticalSection(&g_lock);
    for (int i = 0; i < DD_MAX_JOBS; ++i) {
        /* A torrent still fetching its file list moves no content, so it is left to finish asking. */
        if (g_jobs[i].used && !g_jobs[i].removed && !g_jobs[i].choosing && g_jobs[i].pub.status != DD_COMPLETED) pause_job(&g_jobs[i]);
    }
    LeaveCriticalSection(&g_lock); dd_save();
}
void dd_get_counts(DDCounts *out) {
    ZeroMemory(out, sizeof(*out));
    if (!g_initialized) return;
    EnterCriticalSection(&g_lock);
    for (int i = 0; i < DD_MAX_JOBS; ++i) {
        const InternalJob *job = &g_jobs[i];
        if (!job->used || job->removed) continue;
        DDStatus status = job->pub.status;
        if (status == DD_COMPLETED || status == DD_SEEDING) ++out->completed;
        else if (status == DD_ERROR) ++out->failed;
        else if (status == DD_DOWNLOADING || status == DD_CONNECTING || status == DD_WAITING) {
            ++out->active;
            if (status == DD_WAITING) ++out->waiting;
            if (job->pub.total > 0) { out->active_total += job->pub.total; out->active_done += job->pub.downloaded; }
            else ++out->unknown_size;
        }
    }
    LeaveCriticalSection(&g_lock);
}
int dd_get_job(uint32_t id, DDJob *out) {
    if (!g_initialized || !out) return 0;
    EnterCriticalSection(&g_lock); InternalJob *job = find_job(id);
    if (job) *out = job->pub;
    LeaveCriticalSection(&g_lock); return job != NULL;
}
int dd_set_url(uint32_t id, const wchar_t *url, wchar_t *error, size_t error_count) {
    if (error && error_count) error[0] = 0;
    if (!g_initialized || !valid_url(url)) {
        copy_text(error, error_count, L"Enter a complete http:// or https:// URL without embedded credentials."); return 0;
    }
    int ok = 0;
    EnterCriticalSection(&g_lock); InternalJob *job = find_job(id);
    if (!job || job->pub.kind != DD_KIND_HTTP) copy_text(error, error_count, L"This download cannot take a new link.");
    else if (job->pub.status == DD_COMPLETED) copy_text(error, error_count, L"This download is already complete.");
    else if (job->thread) copy_text(error, error_count, L"Pause the download before changing its link.");
    else {
        copy_text(job->pub.url, DD_URL_LEN, url);
        /* Unknown validator source: the next attempt resumes when the new address reports the same size. */
        job->pub.mirror_index = 0; job->validator_source = -1;
        job->pub.error[0] = 0; job->pub.detail[0] = 0;
        clear_outage(job);
        if (job->pub.status == DD_ERROR || job->pub.status == DD_WAITING) job->pub.status = DD_PAUSED;
        ok = 1;
    }
    LeaveCriticalSection(&g_lock); if (ok) dd_save(); return ok;
}
int dd_set_mirrors(uint32_t id, const wchar_t *mirrors, wchar_t *error, size_t error_count) {
    if (error && error_count) error[0] = 0;
    wchar_t clean[DD_MIRRORS_LEN];
    if (!g_initialized || !clean_mirrors(mirrors, clean, error, error_count)) return 0;
    int ok = 0;
    EnterCriticalSection(&g_lock); InternalJob *job = find_job(id);
    if (!job || job->pub.kind != DD_KIND_HTTP) copy_text(error, error_count, L"Mirrors apply to direct downloads only.");
    else {
        copy_text(job->pub.mirrors, DD_MIRRORS_LEN, clean);
        /* Source numbers changed meaning, so stored validators no longer identify a source. */
        if (job->pub.mirror_index) { job->pub.mirror_index = 0; job->validator_source = -1; }
        ok = 1;
    }
    LeaveCriticalSection(&g_lock); if (ok) dd_save(); return ok;
}
int dd_snapshot(DDJob *out, int capacity) {
    if (!g_initialized || !out || capacity <= 0) return 0;
    int count = 0; EnterCriticalSection(&g_lock);
    for (int i = 0; i < DD_MAX_JOBS && count < capacity; ++i) if (g_jobs[i].used && !g_jobs[i].removed) out[count++] = g_jobs[i].pub;
    LeaveCriticalSection(&g_lock); return count;
}
void dd_get_settings(DDSettings *out) {
    if (!out) return;
    EnterCriticalSection(&g_lock); *out = g_settings; LeaveCriticalSection(&g_lock);
}
void dd_set_settings(const DDSettings *settings) {
    if (!settings) return;
    DDSettings updated = *settings;
    sanitize_settings(&updated);
    EnterCriticalSection(&g_lock);
    int speed_changed = g_settings.speed_limit_kbps != updated.speed_limit_kbps;
    int upload_changed = g_settings.upload_limit_kbps != updated.upload_limit_kbps;
    g_settings = updated;
    if (!g_settings.download_dir[0]) join_path(g_settings.download_dir, DD_PATH_LEN, g_state, L"downloads");
    EnterCriticalSection(&g_rate_lock);
    g_down_limit_kbps = g_settings.speed_limit_kbps; g_up_limit_kbps = g_settings.upload_limit_kbps;
    if (speed_changed) { g_tokens = 0; g_token_time = GetTickCount64(); }
    if (upload_changed) { g_up_tokens = 0; g_up_token_time = GetTickCount64(); }
    LeaveCriticalSection(&g_rate_lock);
    torrent_settings_changed();
    LeaveCriticalSection(&g_lock); dd_save(); dd_tick();
}
void dd_shutdown(void) {
    if (!g_initialized) return;
    EnterCriticalSection(&g_lock); g_stopping = 1;
    for (int i = 0; i < DD_MAX_JOBS; ++i) if (g_jobs[i].used && g_jobs[i].thread) {
        g_jobs[i].requeue = 0; InterlockedExchange(&g_jobs[i].cancel, 1);
    }
    LeaveCriticalSection(&g_lock);
    torrent_shutdown_all();
    for (int i = 0; i < DD_MAX_JOBS; ++i) if (g_jobs[i].thread) {
        WaitForSingleObject(g_jobs[i].thread, INFINITE); CloseHandle(g_jobs[i].thread); g_jobs[i].thread = NULL;
        if (g_jobs[i].removed) { delete_job_data(&g_jobs[i]); release_job(&g_jobs[i]); }
    }
    dd_save(); g_initialized = 0;
    for (int i = 0; i < DD_MAX_JOBS; ++i) { free_request(g_jobs[i].request); g_jobs[i].request = NULL; }
    if (g_session) { WinHttpCloseHandle(g_session); g_session = NULL; }
    if (g_system_proxy.lpszAutoConfigUrl) GlobalFree(g_system_proxy.lpszAutoConfigUrl);
    if (g_system_proxy.lpszProxy) GlobalFree(g_system_proxy.lpszProxy);
    if (g_system_proxy.lpszProxyBypass) GlobalFree(g_system_proxy.lpszProxyBypass);
    ZeroMemory(&g_system_proxy, sizeof(g_system_proxy));
    debug_event(L"shared HTTP session closed", 0, 0);
    DeleteCriticalSection(&g_rate_lock); DeleteCriticalSection(&g_save_lock); DeleteCriticalSection(&g_lock);
}
const wchar_t *dd_status_name(DDStatus status) {
    static const wchar_t *names[] = {L"Queued", L"Connecting", L"Downloading", L"Paused", L"Completed", L"Error", L"Waiting", L"Seeding"};
    return status >= DD_QUEUED && status <= DD_SEEDING ? names[status] : L"Unknown";
}
void dd_format_bytes(uint64_t value, wchar_t *out, size_t count) {
    static const wchar_t *units[] = {L"B", L"KiB", L"MiB", L"GiB", L"TiB"};
    double amount = (double)value; int unit = 0; while (amount >= 1024 && unit < 4) { amount /= 1024; ++unit; }
    if (!unit) swprintf(out, count, L"%llu B", (unsigned long long)value); else swprintf(out, count, L"%.1f %ls", amount, units[unit]);
}

#include "engine_torrent.inc"
#include "engine_media.inc"
#include "engine_hls.inc"
