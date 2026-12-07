/* Delta Downloader — BitTorrent transfer module (public contract).
 *
 * Self-contained C11 / Win32 module. The download engine (engine.c) drives one
 * TorSession per torrent job through this header only. Everything a peer,
 * tracker, DHT node or .torrent file sends is untrusted input.
 *
 * Threading: every function here may be called from any thread. tor_get_*
 * functions never block on network or disk activity.
 */
#ifndef DD_TORRENT_H
#define DD_TORRENT_H
#ifndef UNICODE
#define UNICODE
#endif
#ifndef _UNICODE
#define _UNICODE
#endif
#include <windows.h>
#include <stdint.h>
#include <stddef.h>

#define TOR_NAME_LEN 260
#define TOR_PATH_LEN 1024
#define TOR_ERROR_LEN 512
#define TOR_MAX_FILES 20000                     /* torrents with more files are rejected */
#define TOR_MAX_METADATA (8u * 1024u * 1024u)   /* largest accepted .torrent / info dictionary */
#define TOR_BLOCK_SIZE 16384

typedef struct TorSession TorSession;

typedef enum {
    TOR_STOPPED,      /* not running: never started, or stopped by tor_stop */
    TOR_CHECKING,     /* verifying data already on disk */
    TOR_METADATA,     /* magnet link: fetching the info dictionary from peers */
    TOR_DOWNLOADING,
    TOR_SEEDING,      /* all wanted data verified, still uploading */
    TOR_FINISHED,     /* all wanted data verified, seeding goal reached or disabled; worker has exited */
    TOR_FAILED        /* unrecoverable; see TorStats.error. Worker has exited. */
} TorState;

typedef struct {
    TorState state;
    int have_metadata;              /* 0 until the info dictionary is known */
    unsigned char info_hash[20];
    wchar_t name[TOR_NAME_LEN];     /* sanitized torrent name; the magnet "dn" (or hex hash) before metadata */
    wchar_t root[TOR_PATH_LEN];     /* absolute path of the file (single-file) or root folder; "" before metadata */
    wchar_t error[TOR_ERROR_LEN];   /* failure reason when TOR_FAILED; otherwise last non-fatal warning or "" */
    uint64_t total_size;            /* whole torrent, bytes (0 before metadata) */
    uint64_t total_wanted;          /* bytes of files selected for download */
    uint64_t done_wanted;           /* verified bytes of selected files */
    uint64_t downloaded;            /* payload bytes received, all sessions (persisted) */
    uint64_t uploaded;              /* payload bytes sent, all sessions (persisted) */
    double down_rate, up_rate;      /* bytes per second, averaged over about two seconds */
    int peers_connected;            /* completed handshakes */
    int seeds_connected;
    int peers_known;                /* candidate addresses, connected or not */
    int pieces_total, pieces_done;
    int file_count;
    int checking_percent;           /* 0..100 while TOR_CHECKING */
    int trackers_total, trackers_working;
    int dht_nodes;                  /* nodes contacted by the most recent DHT lookup */
} TorStats;

typedef struct {
    wchar_t path[TOR_PATH_LEN];     /* relative to TorStats.root; single-file torrents: the file name */
    uint64_t size;
    uint64_t done;                  /* verified bytes that belong to this file */
    int wanted;                     /* 1 = download, 0 = skip */
} TorFileInfo;

#define TOR_PEER_CHOKES_US      0x01u
#define TOR_PEER_INTERESTED     0x02u   /* peer is interested in us */
#define TOR_PEER_WE_CHOKE       0x04u
#define TOR_PEER_WE_INTERESTED  0x08u
#define TOR_PEER_INCOMING       0x10u
#define TOR_PEER_SEED           0x20u

typedef struct {
    char address[64];               /* "203.0.113.5:6881" */
    char client[32];                /* decoded from the peer id / extension handshake, or "" */
    double down_rate, up_rate;      /* bytes per second */
    int percent;                    /* peer's own completion, 0..100 */
    unsigned flags;                 /* TOR_PEER_* */
} TorPeerInfo;

typedef struct {
    char url[256];
    int state;                      /* 0 = not contacted yet, 1 = working, 2 = failed */
    int peers;                      /* peers returned by the last successful announce */
    char message[96];               /* failure reason or "" */
} TorTrackerInfo;

/* Services supplied by the host engine. Called from torrent worker threads; must be fast.
 * take_*: return how many of `wanted` bytes may be transferred right now (0..wanted).
 * A NULL function pointer means unlimited. */
typedef struct {
    int (*take_download)(void *context, int wanted);
    int (*take_upload)(void *context, int wanted);
    void *context;
} TorHost;

typedef struct {
    const wchar_t *state_dir;       /* existing directory; holds job-<id>.torrent / .resume / .skip and dht-nodes.dat */
    uint32_t job_id;
    const wchar_t *save_dir;        /* data is written to save_dir\<name>; created when missing */
    const wchar_t *magnet;          /* magnet URI, or NULL */
    const unsigned char *torrent;   /* .torrent file bytes, or NULL (copied by tor_open) */
    size_t torrent_size;
    int listen_port;                /* TCP port for incoming peers; 0 = outgoing connections only */
    int max_peers;                  /* connection cap for this torrent; 0 = default (60) */
    int seed_ratio_percent;         /* after completion keep seeding until uploaded >= percent of total_wanted.
                                       0 = stop when complete, negative = seed until stopped */
    TorHost host;
    int hold_after_metadata;        /* magnet: fetch the file list, then stop before any content moves */
} TorConfig;

/* Process-wide setup (Winsock, shared listener and DHT). Idempotent; returns 1 on success. */
int tor_global_init(void);
/* Call after every session is closed. */
void tor_global_shutdown(void);

/* Parse without any network or disk activity. Pass either .torrent bytes or a magnet URI.
 * Fills summary->name, info_hash, total_size, file_count, have_metadata. For .torrent input
 * *files receives a tor_free()-able array (may be NULL to skip). Returns 1 on success. */
int tor_inspect(const unsigned char *torrent, size_t size, const wchar_t *magnet,
                TorStats *summary, TorFileInfo **files, int *file_count,
                wchar_t *error, size_t error_count);
void tor_free(void *pointer);

/* Create a session; no network activity yet. When state_dir already holds job-<id>.torrent,
 * that stored metadata and job-<id>.resume are used and torrent/magnet may both be NULL.
 * Returns NULL and fills error on failure. */
TorSession *tor_open(const TorConfig *config, wchar_t *error, size_t error_count);
/* Start or resume the worker. Nonblocking. Returns 1 when running (or already running). */
int tor_start(TorSession *session);
/* Ask the worker to stop (announce "stopped", flush files, write resume data). Nonblocking. */
void tor_stop(TorSession *session);
/* 1 when no worker thread is running. Waits up to `milliseconds`. */
int tor_wait_stopped(TorSession *session, DWORD milliseconds);
/* Stop, join and free. Downloaded data and resume files stay on disk. */
void tor_close(TorSession *session);
/* Stop, join, delete job-<id>.torrent/.resume/.skip and free. When delete_partial_files is nonzero
 * every file that is not completely verified is deleted too (then empty folders it created);
 * completely verified files are always kept. */
void tor_close_and_purge(TorSession *session, int delete_partial_files);

void tor_get_stats(TorSession *session, TorStats *out);
/* Each returns the number of entries written (never more than capacity). */
int tor_get_files(TorSession *session, TorFileInfo *out, int capacity);
int tor_get_peers(TorSession *session, TorPeerInfo *out, int capacity);
int tor_get_trackers(TorSession *session, TorTrackerInfo *out, int capacity);
/* Downsamples piece completion into `capacity` cells: 0 = nothing, 255 = fully verified. Returns cells written. */
int tor_get_piece_map(TorSession *session, unsigned char *out, int capacity);
/* Select or skip a file. Allowed before start and while running. Returns 1 on success. */
int tor_set_file_wanted(TorSession *session, int index, int wanted);
/* Clear (or set) the hold described in TorConfig; harmless once the metadata is known. */
void tor_set_hold(TorSession *session, int hold);
/* Change limits on a live session. */
void tor_set_limits(TorSession *session, int max_peers, int seed_ratio_percent);

#endif
