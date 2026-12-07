#ifndef DELTA_H
#define DELTA_H
#ifndef UNICODE
#define UNICODE
#endif
#ifndef _UNICODE
#define _UNICODE
#endif
#include <windows.h>
#include <stdint.h>
#define DD_VERSION_TEXT "2.3.0"
#define DD_MAX_JOBS 256
#define DD_MAX_SEGMENTS 8
#define DD_URL_LEN 4096
#define DD_PATH_LEN 1024
#define DD_NAME_LEN 260
#define DD_ERROR_LEN 512
#define DD_PROXY_LEN 512
#define DD_HASH_LEN 65
#define DD_ETAG_LEN 512
#define DD_MODIFIED_LEN 128
#define DD_MIRRORS_LEN 2048
#define DD_DETAIL_LEN 160
#define DD_THEME_LEN 24

/* DD_WAITING: the source is unreachable; the job retries by itself (see retry_at).
 * DD_SEEDING: a finished torrent that is still uploading. */
typedef enum { DD_QUEUED, DD_CONNECTING, DD_DOWNLOADING, DD_PAUSED, DD_COMPLETED, DD_ERROR, DD_WAITING, DD_SEEDING } DDStatus;
/* DD_KIND_HLS: a stream playlist Delta saves itself; DD_KIND_MEDIA: a page video saved by yt-dlp. */
typedef enum { DD_KIND_HTTP, DD_KIND_TORRENT, DD_KIND_HLS, DD_KIND_MEDIA } DDKind;
/* What a stream or page video is saved as (2.2): the best picture, the best picture no taller than a height, or
 * the sound alone as an MP3 (page videos and streams through yt-dlp + ffmpeg). Names and heights: request.c. */
typedef enum { DD_FORMAT_BEST, DD_FORMAT_2160, DD_FORMAT_1440, DD_FORMAT_1080, DD_FORMAT_720, DD_FORMAT_480, DD_FORMAT_360,
    DD_FORMAT_MP3, DD_FORMAT_COUNT } DDFormat;

typedef struct {
    /* ---- layout shared with state version 4; do not reorder ---- */
    uint32_t id;
    wchar_t url[DD_URL_LEN], path[DD_PATH_LEN], name[DD_NAME_LEN];
    wchar_t error[DD_ERROR_LEN], category[32];
    DDStatus status;
    /* HTTP jobs: bytes per connection. HLS jobs use only index 0: segment_done[0] = segments saved,
       segment_size[0] = segments in the playlist (0 until it was read); code for HTTP connections must
       check the kind first. */
    uint64_t total, downloaded, segment_done[DD_MAX_SEGMENTS], segment_size[DD_MAX_SEGMENTS];
    double speed;
    int connections, resumable;
    uint64_t added;
    wchar_t expected_hash[DD_HASH_LEN];
    int requested_connections, hash_verified;
    /* ---- added in state version 5 ---- */
    int kind;                           /* DDKind */
    int retries;                        /* automatic retry rounds since the last received byte */
    uint64_t retry_at;                  /* GetTickCount64 time of the next automatic retry (DD_WAITING) */
    wchar_t mirrors[DD_MIRRORS_LEN];    /* alternate source URLs, one per line */
    int mirror_index;                   /* 0 = url, n = the nth mirror is the active source */
    wchar_t detail[DD_DETAIL_LEN];      /* short live sub-status, e.g. "Retrying in 12 s" */
    uint64_t uploaded;                  /* torrents: payload bytes sent */
    double upload_speed;
    int peers, seeds;                   /* torrents: connected peers / seeds */
    unsigned char info_hash[20];
    int file_count;                     /* torrents: files in the torrent (0 until metadata is known) */
} DDJob;

typedef struct {
    /* ---- layout shared with state version 4 ---- */
    wchar_t download_dir[DD_PATH_LEN];
    int max_parallel, connections, speed_limit_kbps;
    int schedule_enabled, schedule_start_minute, schedule_end_minute;
    wchar_t proxy[DD_PROXY_LEN];
    int clipboard_monitor;
    /* ---- added in state version 5 ---- */
    int auto_retry;                     /* keep retrying when a server stops answering */
    int retry_limit_minutes;            /* give up after this long without progress; 0 = never */
    int resume_on_start;                /* continue unfinished downloads when the app starts */
    int upload_limit_kbps;              /* torrents; 0 = unlimited */
    int torrent_port;                   /* incoming peer port */
    int torrent_incoming;               /* accept incoming peer connections */
    int torrent_max_peers;              /* per torrent */
    int seed_ratio_percent;             /* 0 = stop when complete, <0 = seed until paused */
    wchar_t theme[DD_THEME_LEN];        /* interface theme id: "midnight" or "caramella" */
} DDSettings;

/* A browser cookie as the extension sends it (chrome.cookies.Cookie). */
typedef struct {
    const wchar_t *name, *value, *domain, *path;
    int secure, host_only, http_only;
    double expires;                     /* Unix seconds; 0 = session cookie */
} DDCookie;

typedef struct {
    int connections;
    wchar_t expected_hash[DD_HASH_LEN];
    const wchar_t *mirrors;             /* optional, one URL per line */
    /* ---- browser requests (2.1); all optional, NULL / 0 = none ---- */
    const wchar_t *referrer;            /* sent as Referer on every request of the job */
    const wchar_t *user_agent;          /* replaces Delta's own User-Agent for the job */
    const wchar_t *filename;            /* the browser's name for the file; Content-Disposition does not replace it */
    const wchar_t *title;               /* names stream outputs */
    const wchar_t *page;                /* page the download came from (stream jobs) */
    const DDCookie *cookies;            /* sent only where each one matches the request address */
    int cookie_count;
    int rename_if_exists;               /* take "name (2).ext" instead of refusing a destination in use */
    int format;                         /* DD_FORMAT_*: what a stream or page video is saved as (2.2) */
} DDAddOptions;

int dd_init(const wchar_t *state_dir);
void dd_shutdown(void);
int dd_add(const wchar_t *url, const wchar_t *destination, int start_now, wchar_t *error, size_t error_count);
int dd_add_ex(const wchar_t *url, const wchar_t *destination, int start_now, const DDAddOptions *options, wchar_t *error, size_t error_count);
void dd_start(uint32_t id);
void dd_pause(uint32_t id);
/* Removes the job and the partial data of an unfinished transfer. Completed files are always kept. */
void dd_remove(uint32_t id);
void dd_start_all(void);
void dd_pause_all(void);
int dd_snapshot(DDJob *out, int capacity);
/* Cheap totals for the taskbar button and completion alerts. */
typedef struct {
    int active, waiting, completed, failed, unknown_size;
    uint64_t active_total, active_done;
} DDCounts;
void dd_get_counts(DDCounts *out);
int dd_get_job(uint32_t id, DDJob *out);
void dd_get_settings(DDSettings *out);
void dd_set_settings(const DDSettings *settings);
int dd_proxy_valid(const wchar_t *proxy);
void dd_tick(void);
void dd_save(void);
const wchar_t *dd_status_name(DDStatus status);
void dd_format_bytes(uint64_t value, wchar_t *out, size_t count);

/* ---- streams (engine_hls.inc, engine_media.inc; docs\GRABBERS_2.1.md section 4) ---- */
/* Adds an HLS stream (kind DD_KIND_HLS) or a page video for yt-dlp (DD_KIND_MEDIA) saved in directory (NULL or
 * "" = the download folder). options may carry the browser's referrer, user agent, cookies, title (names the
 * output) and page. Returns the job id, or 0 with a message in error. */
int dd_add_stream(const wchar_t *url, int kind, const wchar_t *directory, int start_now, const DDAddOptions *options,
    wchar_t *error, size_t error_count);
/* What a stream or page-video job is saved as: DD_FORMAT_* (DD_FORMAT_BEST when it has no browser options). */
int dd_job_format(uint32_t id);
/* The page a stream job came from ("" when unknown). Returns 0 when there is no such job. */
int dd_job_page(uint32_t id, wchar_t *page, size_t count);

/* Replace the source address of an unfinished HTTP job (expired or moved link). Partial data is
 * kept when the new source reports the same size. Returns 1 on success. */
int dd_set_url(uint32_t id, const wchar_t *url, wchar_t *error, size_t error_count);
/* Replace the list of alternate sources (one URL per line). Returns 1 on success. */
int dd_set_mirrors(uint32_t id, const wchar_t *mirrors, wchar_t *error, size_t error_count);

/* ---- torrents (engine_torrent.c) ---- */
struct TorFileInfo;
struct TorPeerInfo;
struct TorTrackerInfo;
/* Adds a torrent from .torrent bytes or a magnet URI. skip lists file indexes that must not be
 * downloaded. Returns the new job id, or 0 with a message in error. */
int dd_add_torrent(const unsigned char *torrent, size_t size, const wchar_t *magnet, const wchar_t *directory,
    int start_now, const int *skip, int skip_count, wchar_t *error, size_t error_count);
int dd_torrent_files(uint32_t id, void *files, int capacity);       /* TorFileInfo[] */
int dd_torrent_peers(uint32_t id, void *peers, int capacity);       /* TorPeerInfo[] */
int dd_torrent_trackers(uint32_t id, void *trackers, int capacity); /* TorTrackerInfo[] */
int dd_torrent_piece_map(uint32_t id, unsigned char *cells, int capacity);
int dd_torrent_set_wanted(uint32_t id, int file_index, int wanted);
/* "Choose files first": the torrent is added but nothing is downloaded until dd_torrent_choose (or dd_start). */
int dd_add_torrent_choose(const unsigned char *torrent, size_t size, const wchar_t *magnet, const wchar_t *directory,
    wchar_t *error, size_t error_count);
int dd_torrent_choosing(uint32_t id);
int dd_torrent_choose(uint32_t id, const int *skip, int skip_count, int start_now);

#endif
