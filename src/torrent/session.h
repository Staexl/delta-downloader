/* Delta Downloader - BitTorrent module: private session / peer structures shared by session.c and peer.c. */
#ifndef DD_TOR_SESSION_H
#define DD_TOR_SESSION_H

#include "tor_internal.h"

#define MAX_REQS_PER_PEER 160
#define MAX_UPLOAD_QUEUE 128
#define MAX_KNOWN_PEERS 2000
#define MAX_PEERS_PER_ADDRESS 8
#define MAX_PEX_BYTES 8192
#define MAX_PEX_PEERS_PER_PEER 300
#define MAX_BANNED 256
#define MAX_STRIKES 64
#define MAX_INCOMING_QUEUE 32
#define MAX_PEER_QUEUE 1024
#define MAX_PUBLISHED_PEERS 200
#define MAX_PRE_HAVES 64
#define MAX_CONNECTING 20
#define BLOCK_SIZE TOR_BLOCK_SIZE
#define OUR_UT_PEX 1
#define OUR_UT_METADATA 2

enum { PS_CONNECTING, PS_HANDSHAKE, PS_READY };

typedef struct {
    uint32_t piece;
    uint32_t begin;
    uint32_t length;
    uint64_t sent;
    int released;                 /* the block was handed back to the picker (snub) but data may still arrive */
} Req;

typedef struct {
    uint32_t piece;
    uint32_t begin;
    uint32_t length;
} UpReq;

typedef struct Peer {
    SOCKET socket_handle;
    TorAddr addr;
    int incoming;
    int stage;
    int dead;
    uint32_t uid;
    uint64_t created_at;
    uint64_t last_recv;
    uint64_t last_send;
    uint64_t last_block;
    uint8_t *in;
    size_t in_len;
    size_t in_cap;
    uint8_t *out;
    size_t out_len;
    size_t out_off;
    size_t out_cap;
    uint8_t peer_id[20];
    uint8_t reserved[8];
    int supports_ext;
    int supports_dht;
    int am_choking;
    int am_interested;
    int peer_choking;
    int peer_interested;
    uint8_t *has;                 /* bit array over pieces, NULL until metadata is known */
    int has_count;
    uint8_t *raw_bitfield;        /* bitfield received before metadata was known */
    size_t raw_bitfield_len;
    uint32_t pre_have[MAX_PRE_HAVES];
    int pre_have_count;
    int ext_metadata_id;
    int ext_pex_id;
    int64_t metadata_size;
    int ext_handshake_seen;
    int pex_received;             /* addresses accepted from this peer's ut_pex messages (capped) */
    int metadata_request_piece;   /* -1 when none outstanding */
    uint64_t metadata_request_time;
    int metadata_rejected;
    int reqq;
    char client[32];
    int listen_port;
    Req reqs[MAX_REQS_PER_PEER];
    int req_count;
    UpReq up[MAX_UPLOAD_QUEUE];
    int up_count;
    uint64_t window_start;
    uint64_t window_down;
    uint64_t window_up;
    double down_rate;
    double up_rate;
    int snubbed;
    int unsolicited;
    int interest_dirty;
    uint64_t interest_checked;
    uint64_t unchoked_at;
    int optimistic;
    uint64_t no_pick_until;       /* the picker found nothing for this peer; do not scan again until then */
} Peer;

typedef struct ActivePiece {
    uint32_t index;
    uint32_t block_count;
    uint32_t blocks_have;
    uint8_t *state;               /* per block: 0 missing, 1 requested, 2 received */
    uint8_t *requests;            /* per block: number of outstanding requests */
    uint32_t contributors[4];     /* IPv4 addresses (network order) that sent blocks */
    int contributor_count;
    int contributor_overflow;
    int list_index;
} ActivePiece;

typedef struct {
    TorAddr addr;
    uint64_t next_try;
    int fails;
    int connected;
    int sticky;
} Known;

typedef struct {
    SOCKET socket_handle;
    TorAddr addr;
    uint8_t handshake[68];
} IncomingConn;

typedef struct {
    uint32_t ip;
    int count;
} Strike;

struct TorSession {
    wchar_t state_dir[TOR_PATH_LEN];
    wchar_t save_dir[TOR_PATH_LEN];
    wchar_t torrent_path[TOR_PATH_LEN];
    wchar_t resume_path[TOR_PATH_LEN];
    uint32_t job_id;
    int listen_port;
    int bound_port;
    int max_peers;
    int seed_ratio;
    TorHost host;

    CRITICAL_SECTION lock;
    HANDLE thread;
    volatile LONG stop_requested;
    volatile LONG hold;                 /* stop as soon as the metadata of a magnet is known */
    volatile LONG worker_running;
    volatile LONG wanted_dirty;

    uint8_t info_hash[20];
    uint8_t peer_id[20];
    int fresh;                    /* no stored state existed when the session was opened */
    int prepared;
    int user_wanted_set;

    int have_meta;
    Meta meta;
    Geometry geometry;
    Magnet magnet;
    wchar_t magnet_name[TOR_NAME_LEN];
    Storage *storage;
    int is_private;

    /* Published to tor_get_* (guarded by lock). */
    TorStats stats;
    TorFileInfo *pub_files;
    int pub_file_count;
    TorPeerInfo pub_peers[MAX_PUBLISHED_PEERS];
    int pub_peer_count;
    TorTrackerInfo pub_trackers[TOR_MAX_TRACKERS];
    int pub_tracker_count;
    uint8_t *pub_have;
    uint8_t *file_wanted;         /* per internal file, guarded by lock */
    int *visible_index;           /* public index -> internal file index */
    int visible_count;

    /* Queues filled by other threads (guarded by lock). */
    TorAddr peer_queue[MAX_PEER_QUEUE];
    int peer_queue_count;
    IncomingConn incoming_queue[MAX_INCOMING_QUEUE];
    int incoming_queue_count;
    TorAddr injected_queue[16];
    int injected_queue_count;

    TrackerClient *trackers[TOR_MAX_TRACKERS];
    int tracker_count;
    DhtSearch *dht_search;

    /* Worker-thread state. */
    uint8_t *have;                /* per piece 0/1 */
    uint8_t *piece_wanted;
    uint16_t *availability;
    uint64_t *file_done;
    int pieces_done;
    int needed_pieces;            /* wanted and not yet verified */
    ActivePiece **active_map;
    ActivePiece **active_list;
    int active_count;
    int active_capacity;
    Peer **peers;
    int peer_count;
    int peer_capacity;
    Known *known;
    int known_count;
    uint32_t banned[MAX_BANNED];
    int banned_count;
    Strike strikes[MAX_STRIKES];
    int strike_count;
    uint32_t next_uid;
    uint64_t base_downloaded;
    uint64_t base_uploaded;
    uint64_t session_downloaded;
    uint64_t session_uploaded;
    uint64_t rate_window_start;
    uint64_t rate_down_mark;
    uint64_t rate_up_mark;
    double down_rate;
    double up_rate;
    uint64_t upload_credit;
    int seeding;
    int completed_announced;
    int resume_dirty;
    uint64_t resume_written;
    uint64_t last_choke;
    uint64_t last_optimistic;
    uint64_t last_publish;
    uint64_t last_connect_try;
    uint64_t no_peers_since;
    int known_cursor;
    int hash_failures;
    int warned_no_peers;

    /* Metadata download (magnets). */
    uint8_t *md_buffer;
    int64_t md_size;
    int md_piece_count;
    uint8_t *md_state;            /* 0 missing, 1 requested, 2 received */
    uint64_t *md_requested_at;
    int md_received;
    uint64_t md_progress_at;      /* last time the metadata download advanced (or started) */
};

/* peer.c */
void peers_poll(TorSession *session, uint32_t timeout_ms);
void peers_tick(TorSession *session, uint64_t now);
void peers_free_all(TorSession *session);
void peers_add_incoming(TorSession *session, SOCKET socket_handle, const TorAddr *addr, const uint8_t handshake[68]);
void peers_on_metadata_ready(TorSession *session);
void peers_send_have(TorSession *session, uint32_t piece);
void peers_forget_wanted_change(TorSession *session);
void peer_send_ext(Peer *peer, int ext_id, const uint8_t *payload, size_t length);
void peer_send_message(Peer *peer, int id, const uint8_t *payload, size_t length);
void peer_drop(TorSession *session, Peer *peer);
int known_add(TorSession *session, const TorAddr *addr, int sticky);
void active_free_all(TorSession *session);
int session_take_download(TorSession *session, int wanted);
int session_take_upload(TorSession *session, int wanted);
void peers_publish(TorSession *session);
int peers_count_ready(TorSession *session, int *seeds);

/* session.c */
void session_set_warning(TorSession *session, const wchar_t *text);
void session_fail(TorSession *session, const wchar_t *text);
void session_mark_resume_dirty(TorSession *session);
void session_adjust_piece_files(TorSession *session, uint32_t piece, int sign);
void session_after_piece_verified(TorSession *session, uint32_t piece);
void session_recompute_wanted(TorSession *session);
void session_on_metadata_message(TorSession *session, Peer *peer, const MetadataMsg *msg);
void session_serve_metadata(TorSession *session, Peer *peer, const MetadataMsg *msg);
int session_next_metadata_request(TorSession *session, Peer *peer);
void session_note_metadata_size(TorSession *session, int64_t size);
int session_ext_handshake_payload(TorSession *session, uint8_t *dest, size_t capacity);
void session_add_pex_peers(TorSession *session, const uint8_t *data, size_t length);
int session_should_stop(TorSession *session);
uint64_t session_piece_offset(const TorSession *session, uint32_t piece);

#endif
