/* Delta Downloader — native HLS (contract section 4.1).
 *
 * Self-contained C11 / Win32 module: playlist parsing, variant choice, AES-128 decryption, segment
 * bookkeeping in a parts folder, a parallel segment runner and the final assembly. The network is
 * reached only through the caller's fetch callback, so the engine adds cookies, referrer and user
 * agent to every request. Everything a server sends is untrusted input.
 *
 * Threading: hls_download and hls_prepare block the calling thread (the job's worker thread).
 * hls_download starts its own worker threads; the fetch, cancelled and progress callbacks are called
 * from them. The progress callback is serialized by the runner and must not call back into this
 * module. The runner never holds a lock of its own while it calls fetch. */
#ifndef DD_HLS_H
#define DD_HLS_H
#ifndef UNICODE
#define UNICODE
#endif
#ifndef _UNICODE
#define _UNICODE
#endif
#include <windows.h>
#include <stdint.h>
#include <stddef.h>

#define HLS_URL_LEN 4096
#define HLS_PATH_LEN 1024
#define HLS_MESSAGE_LEN 512
#define HLS_MAX_PLAYLIST (8u * 1024u * 1024u)
#define HLS_MAX_SEGMENTS 20000
#define HLS_MAX_VARIANTS 1000
#define HLS_MAX_RENDITIONS 1000
#define HLS_MAX_LINE 65536
#define HLS_MAX_ATTRIBUTES 64
#define HLS_MAX_ATTRIBUTE 4096
#define HLS_MAX_SEGMENT_BYTES (4ull * 1024 * 1024 * 1024)
#define HLS_MAX_WORKERS 8
#define HLS_ATTEMPTS 4
#define HLS_NAME_CHARS 150
#define HLS_NO_TEXT 0xFFFFFFFFu

enum {
    HLS_OK = 0,
    HLS_ERR_INVALID,            /* not a usable HLS playlist */
    HLS_ERR_LIVE,               /* no EXT-X-ENDLIST */
    HLS_ERR_PROTECTED,          /* SAMPLE-AES, DRM key formats, keys that are not web addresses */
    HLS_ERR_SEPARATE_AUDIO,     /* every variant keeps its sound in a separate rendition */
    HLS_ERR_TOO_MANY,           /* more than HLS_MAX_SEGMENTS segments */
    HLS_ERR_FETCH,              /* a request failed for good; see HlsResult.failure */
    HLS_ERR_LOCAL,              /* disk or memory */
    HLS_ERR_CANCELLED
};
/* Why a request failed. Same order and meaning as the engine's DD_FAIL_* values. */
enum { HLS_FAIL_NONE = 0, HLS_FAIL_NETWORK = 1, HLS_FAIL_SOURCE = 2, HLS_FAIL_LOCAL = 3 };
enum { HLS_PLAYLIST_MEDIA = 1, HLS_PLAYLIST_MASTER = 2 };
enum { HLS_MEDIA_OTHER, HLS_MEDIA_AUDIO, HLS_MEDIA_VIDEO, HLS_MEDIA_SUBTITLES };
enum { HLS_KEY_AES128 = 1, HLS_KEY_OTHER = 2 };
typedef enum { HLS_FETCH_PLAYLIST, HLS_FETCH_KEY, HLS_FETCH_MAP, HLS_FETCH_SEGMENT } HlsFetchKind;

typedef struct {
    int code;                           /* HLS_OK or HLS_ERR_* */
    int failure;                        /* HLS_FAIL_* for HLS_ERR_FETCH and HLS_ERR_LOCAL */
    int status;                         /* HTTP status of the failing request, 0 when none */
    int item;                           /* failing segment index, -1 for playlists, keys and init sections */
    int line;                           /* playlist line of a parse error, 0 when not applicable */
    wchar_t message[HLS_MESSAGE_LEN];   /* short text for the person */
} HlsResult;

typedef struct {
    uint32_t uri;                       /* offset in HlsPlaylist.text of the URI as written */
    uint64_t bandwidth;
    int width, height;                  /* 0 without RESOLUTION */
    uint32_t audio_group;               /* HLS_NO_TEXT without AUDIO */
    int audio_only;                     /* CODECS names audio codecs only */
} HlsVariant;

typedef struct {
    int type;                           /* HLS_MEDIA_* */
    uint32_t group;
    int has_uri;                        /* 0: the media is inside the variant stream itself */
} HlsRendition;

typedef struct {
    int method;                         /* HLS_KEY_AES128 or HLS_KEY_OTHER */
    uint32_t uri;                       /* AES-128 key URI as written */
    int has_iv;
    unsigned char iv[16];
} HlsKey;

typedef struct {
    uint32_t uri;
    int has_range;
    uint64_t offset, length;
    int key;                            /* index in keys, -1 = not encrypted */
} HlsMap;

typedef struct {
    uint32_t uri;
    int has_range;
    uint64_t offset, length;
    int key, map;                       /* indexes, -1 = none */
    uint64_t sequence;                  /* media sequence number (the default IV) */
    double duration;
} HlsSegment;

typedef struct {
    int type;                           /* HLS_PLAYLIST_MEDIA or HLS_PLAYLIST_MASTER */
    wchar_t url[HLS_URL_LEN];           /* final address of this playlist: the base of relative URIs */
    char *text;                         /* URIs and group names as written, UTF-8, each NUL-terminated */
    size_t text_used, text_capacity;
    HlsVariant *variants; int variant_count;
    HlsRendition *renditions; int rendition_count;
    HlsSegment *segments; int segment_count;
    HlsKey *keys; int key_count;
    HlsMap *maps; int map_count;
    uint64_t media_sequence;
    double duration;                    /* sum of EXTINF */
    int endlist, iframes_only;
    /* filled by hls_prepare */
    wchar_t master_url[HLS_URL_LEN];    /* "" when the link was a media playlist */
    uint64_t bandwidth;
    int width, height;
} HlsPlaylist;

/* ---- network, through the caller ---- */
typedef struct HlsSink HlsSink;

typedef struct {
    const wchar_t *url;
    HlsFetchKind kind;
    int has_range;                      /* send Range: bytes=offset-(offset+length-1); expect 206 from offset */
    uint64_t offset, length;
    int attempt;                        /* 0-based */
} HlsRequest;

typedef struct {
    int status;                         /* HTTP status of the final response, 0 when none arrived */
    int failure;                        /* HLS_FAIL_NETWORK (outage: timeouts, resets, 5xx, 408, 425, 429)
                                           or HLS_FAIL_SOURCE (other statuses, wrong range) */
    wchar_t message[HLS_MESSAGE_LEN];   /* short reason when the fetch failed */
    wchar_t final_url[HLS_URL_LEN];     /* address after redirects; "" = the requested one */
} HlsResponse;

/* Returns 1 when a 2xx response arrived and its whole body went through hls_sink_write, else 0.
 * When hls_sink_write returns 0 the fetcher stops reading and returns 0 at once. */
typedef int (*HlsFetchFn)(void *context, const HlsRequest *request, HlsSink *sink, HlsResponse *response);
/* Delivers response bytes. Returns 0 when the transfer must stop (too large, disk error, cancelled). */
int hls_sink_write(HlsSink *sink, const void *data, size_t size);
/* Convenience for fetchers: HLS_FAIL_NETWORK for 408, 425, 429 and 5xx, else HLS_FAIL_SOURCE. */
int hls_status_failure(int status);

typedef struct {
    uint64_t bytes;                     /* finished parts plus bytes in flight */
    uint64_t estimate;                  /* expected total, 0 while unknown */
    int segments_done, segments_total;
    int maps_done, maps_total;
} HlsProgress;

typedef struct {
    HlsFetchFn fetch;
    void *fetch_context;
    int (*cancelled)(void *context);    /* polled, lock-free; nonzero stops the run */
    void (*progress)(void *context, const HlsProgress *progress);
    void *context;                      /* for cancelled and progress */
    int workers;                        /* 1..HLS_MAX_WORKERS */
    DWORD retry_delay_ms;               /* first wait between attempts, doubled each time; 0 = 500 */
    int max_height;                     /* 0: the best variant; else the best one no taller (hls_choose_variant_within) */
} HlsRunOptions;

/* ---- playlists ---- */
/* Parses a master or media playlist; url is its final address. On failure the playlist is empty. */
int hls_parse(const unsigned char *data, size_t size, const wchar_t *url, HlsPlaylist *out, HlsResult *result);
void hls_free(HlsPlaylist *playlist);
const char *hls_text(const HlsPlaylist *playlist, uint32_t offset);
/* Best BANDWIDTH (ties: larger RESOLUTION) among variants whose sound is muxed. Audio-only variants
 * count only when every variant is audio-only. HLS_ERR_SEPARATE_AUDIO when no variant qualifies. */
int hls_choose_variant(const HlsPlaylist *master, int *index);
/* The same choice with a picture limit (2.2): the best variant whose RESOLUTION height is at most max_height;
 * when every variant with a known height is taller, the smallest of them (most BANDWIDTH among equals); when no
 * variant gives a height, or max_height is 0, or only audio-only variants qualify, hls_choose_variant's answer. */
int hls_choose_variant_within(const HlsPlaylist *master, int max_height, int *index);
/* HLS_ERR_INVALID, HLS_ERR_PROTECTED, HLS_ERR_LIVE or HLS_OK for a parsed media playlist. */
int hls_check_media(const HlsPlaylist *media);
/* Fetches url; a master playlist leads to its best variant. On HLS_OK media holds the checked media
 * playlist (release with hls_free). HLS_ERR_SEPARATE_AUDIO means "hand the link to yt-dlp". */
int hls_prepare(const wchar_t *url, const HlsRunOptions *options, HlsPlaylist *media, HlsResult *result);

/* RFC 3986 reference resolution plus the rules for addresses Delta requests: http(s), a host, no user
 * name or password, at most HLS_URL_LEN - 1 characters. Spaces, unsafe characters and non-ASCII in
 * the path and query are percent-encoded; fragments are dropped. Returns 1 on success. */
int hls_resolve(const wchar_t *base, const wchar_t *reference, wchar_t *out, size_t count);
int hls_variant_url(const HlsPlaylist *master, int index, wchar_t *out, size_t count);
int hls_segment_url(const HlsPlaylist *media, int index, wchar_t *out, size_t count);
int hls_map_url(const HlsPlaylist *media, int index, wchar_t *out, size_t count);
int hls_key_url(const HlsPlaylist *media, int index, wchar_t *out, size_t count);

/* ---- decryption ---- */
/* One-shot AES-128-CBC; with pkcs7 the padding is checked and removed. out needs size bytes.
 * Returns 1 on success. The runner decrypts while bytes arrive, with the same code. */
int hls_aes128_decrypt(const unsigned char key[16], const unsigned char iv[16], const unsigned char *in,
    size_t size, unsigned char *out, size_t *out_size, int pkcs7);

/* ---- parts folder: <state>\parts\job-<id>\ ---- */
typedef struct {
    int fresh;                          /* 1 when no earlier parts were kept */
    int segments_done, segments_total;
    int maps_done, maps_total;
    uint64_t bytes_done;
} HlsPartsState;
/* Creates the folder; when its plan file is missing or names another segment or init section count,
 * deletes the old parts and starts over. Otherwise reports the finished parts. */
int hls_parts_prepare(const wchar_t *dir, const HlsPlaylist *media, HlsPartsState *state, HlsResult *result);
/* Read-only summary (for a paused job after a restart). Returns 0 when there is no plan file. */
int hls_parts_scan(const wchar_t *dir, HlsPartsState *state);
/* Deletes this module's files in dir, then dir itself when it is empty. */
void hls_parts_clear(const wchar_t *dir);

/* ---- running ---- */
/* Downloads every missing init section and segment into dir (calls hls_parts_prepare first).
 * Blocks until done, cancelled or failed. Finished parts are kept in every case. */
int hls_download(const HlsPlaylist *media, const wchar_t *dir, const HlsRunOptions *options, HlsResult *result);

/* ---- output ---- */
/* ".mp4" with EXT-X-MAP (".ts" when the map is a .ts file), packed audio keeps .aac/.mp3/.ac3/.ec3,
 * otherwise ".ts". */
const wchar_t *hls_output_extension(const HlsPlaylist *media);
/* "<title or playlist name><extension>", sanitized for Windows, at most HLS_NAME_CHARS before the extension. */
void hls_output_name(const wchar_t *title, const wchar_t *url, const wchar_t *extension, wchar_t *out, size_t count);

typedef struct {
    int unique;                         /* take "name (2).ext", "name (3).ext"... when the name is taken */
    int (*name_taken)(void *context, const wchar_t *path);  /* optional: another job uses this path */
    int (*cancelled)(void *context);
    void *context;
} HlsAssembleOptions;
/* Writes init sections and segments in order to a temporary file beside destination, checks every
 * part's size, then moves it into place without replacing anything. final_path receives the name used. */
int hls_assemble(const wchar_t *dir, const HlsPlaylist *media, const wchar_t *destination,
    const HlsAssembleOptions *options, wchar_t *final_path, size_t final_count, uint64_t *size, HlsResult *result);

const wchar_t *hls_error_text(int code);

#endif
