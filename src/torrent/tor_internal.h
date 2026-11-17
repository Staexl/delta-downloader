/* Delta Downloader - BitTorrent module: internal declarations shared between the .c files.
 * Everything here is private to src/torrent and the tests; the public contract is torrent.h. */
#ifndef DD_TOR_INTERNAL_H
#define DD_TOR_INTERNAL_H

#define WIN32_LEAN_AND_MEAN
#ifndef FD_SETSIZE
#define FD_SETSIZE 1024
#endif
#include <winsock2.h>
#include <ws2tcpip.h>
#include "torrent.h"
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <wchar.h>

#define TOR_MAX_TRACKERS 64
#define TOR_TRACKER_URL_LEN 256
#define TOR_MAX_PIECES_BYTES (TOR_MAX_METADATA)
#define TOR_MAX_TOTAL_SIZE (1ull << 50)
#define TOR_MAX_PEER_FRAME (1024u * 1024u + 13u)
#define TOR_MAX_REQUEST_LEN (128u * 1024u)
#define TOR_METADATA_PIECE 16384

/* ---------------------------------------------------------------- util.c */

typedef struct {
    uint32_t state[5];
    uint64_t total_bytes;
    uint8_t block[64];
    size_t block_used;
} Sha1Ctx;

void sha1_init(Sha1Ctx *ctx);
void sha1_update(Sha1Ctx *ctx, const void *data, size_t length);
void sha1_final(Sha1Ctx *ctx, uint8_t out[20]);
void sha1_buffer(const void *data, size_t length, uint8_t out[20]);

void random_bytes(void *buffer, size_t length);
uint32_t random_u32(void);
uint64_t now_ms(void);

void tor_wcslcpy(wchar_t *dest, size_t capacity, const wchar_t *source);
void tor_strlcpy(char *dest, size_t capacity, const char *source);
/* snprintf-style helpers that always terminate. */
void tor_wformat(wchar_t *dest, size_t capacity, const wchar_t *format, ...);
void tor_format(char *dest, size_t capacity, const char *format, ...);
/* UTF-8 (falling back to the ANSI code page when invalid) to UTF-16; always terminates; returns length. */
size_t tor_utf8_to_wide(const uint8_t *text, size_t length, wchar_t *dest, size_t capacity);
void tor_hex(const uint8_t *bytes, size_t count, char *dest);
int tor_unhex(const char *text, size_t chars, uint8_t *dest);
/* Overflow-checked a+b / a*b on uint64; return 0 on overflow. */
int tor_add_u64(uint64_t a, uint64_t b, uint64_t *result);
int tor_mul_u64(uint64_t a, uint64_t b, uint64_t *result);
/* Creates a directory and all missing parents. */
int tor_make_dirs(const wchar_t *path);
int tor_path_exists(const wchar_t *path);
/* Reads a whole file (at most max_bytes); caller frees with free(). */
uint8_t *tor_read_file(const wchar_t *path, size_t max_bytes, size_t *size);
int tor_write_file_atomic(const wchar_t *path, const void *data, size_t size);

typedef struct {
    uint32_t ip;      /* network byte order */
    uint16_t port;    /* host byte order */
} TorAddr;

void tor_addr_to_string(const TorAddr *address, char *dest, size_t capacity);
int tor_addr_equal(const TorAddr *a, const TorAddr *b);
/* Rejects port 0, 0.x, multicast, broadcast and (unless loopback testing) 127.x. */
int tor_addr_usable(const TorAddr *address);
/* Parses "a.b.c.d:port"; hostnames are resolved with getaddrinfo. */
int tor_parse_host_port(const char *text, TorAddr *address);
/* Reads compact 6-byte IPv4 entries; returns the number accepted. */
int tor_parse_compact_peers(const uint8_t *data, size_t length, TorAddr *out, int capacity);

/* ------------------------------------------------------------- bencode.c */

typedef enum { BE_INT = 1, BE_STR, BE_LIST, BE_DICT } BeType;

typedef struct BeNode {
    int type;
    int64_t number;               /* BE_INT */
    const uint8_t *text;          /* BE_STR: points into the input buffer */
    size_t text_length;
    const uint8_t *raw;           /* exact bytes of this value in the input */
    size_t raw_length;
    struct BeNode *items;         /* BE_LIST: values; BE_DICT: key, value, key, value ... */
    size_t item_count;
    size_t item_capacity;
} BeNode;

#define BE_MAX_DEPTH 64
#define BE_MAX_NODES (1u << 20)

/* Decodes one value from the start of data. On success returns 1, fills *root (free with be_release)
 * and *consumed with the number of bytes used. The node text pointers refer to data, which must outlive the node. */
int be_decode(const uint8_t *data, size_t length, BeNode *root, size_t *consumed);
void be_release(BeNode *node);
const BeNode *be_get(const BeNode *dict, const char *key);
const BeNode *be_get_type(const BeNode *dict, const char *key, int type);
int be_get_int(const BeNode *dict, const char *key, int64_t *value);

/* ------------------------------------------------------------ metainfo.c */

typedef struct {
    wchar_t *path;                /* sanitized relative path using backslashes (heap) */
    uint64_t size;
    uint64_t offset;              /* absolute offset inside the torrent byte stream */
    int pad;                      /* BEP 47 padding file */
} MetaFile;

typedef struct {
    char url[TOR_TRACKER_URL_LEN];
} MetaTracker;

typedef struct {
    uint8_t info_hash[20];
    wchar_t name[TOR_NAME_LEN];
    int multi_file;
    int is_private;
    uint32_t piece_length;
    uint32_t piece_count;
    uint8_t *pieces;              /* piece_count * 20 bytes */
    uint64_t total_size;
    MetaFile *files;
    int file_count;
    MetaTracker *trackers;
    int tracker_count;
    uint8_t *info_raw;            /* exact original bytes of the info dictionary */
    size_t info_length;
} Meta;

typedef struct {
    uint8_t info_hash[20];
    wchar_t display_name[TOR_NAME_LEN];
    MetaTracker trackers[TOR_MAX_TRACKERS];
    int tracker_count;
    TorAddr peers[8];
    int peer_count;
} Magnet;

int meta_parse_torrent(const uint8_t *data, size_t length, Meta *meta, wchar_t *error, size_t error_count);
/* Parses a bare info dictionary (as fetched with ut_metadata); the hash is computed from the bytes. */
int meta_parse_info(const uint8_t *info, size_t length, Meta *meta, wchar_t *error, size_t error_count);
void meta_free(Meta *meta);
int meta_add_tracker(Meta *meta, const char *url);
int magnet_parse(const wchar_t *uri, Magnet *magnet, wchar_t *error, size_t error_count);
int magnet_parse_utf8(const char *uri, Magnet *magnet, wchar_t *error, size_t error_count);
void sanitize_component(wchar_t *text, size_t capacity);
/* Builds { announce-list, info } for storing next to a job. Caller frees with free(). */
uint8_t *meta_build_torrent_file(const uint8_t *info, size_t info_length,
                                 const MetaTracker *trackers, int tracker_count, size_t *out_size);

/* Piece geometry helper used by the wire parser and the session. */
typedef struct {
    uint32_t piece_count;
    uint32_t piece_length;
    uint64_t total_size;
} Geometry;

uint32_t geometry_piece_size(const Geometry *geometry, uint32_t piece);

/* --------------------------------------------------------------- storage.c */

#define STORAGE_MAX_OPEN 32

typedef struct Storage Storage;

Storage *storage_create(const Meta *meta, const wchar_t *save_dir, const wchar_t *state_dir,
                        uint32_t job_id, wchar_t *error, size_t error_count);
void storage_destroy(Storage *storage);
const wchar_t *storage_root(const Storage *storage);
int storage_root_exists(const Storage *storage);
void storage_set_wanted(Storage *storage, int file, int wanted);
/* Inspect what exists on disk (part or final file) so that reads route correctly. */
void storage_scan_disk(Storage *storage);
int storage_file_on_disk(const Storage *storage, int file);
/* Returns existing size of the on-disk data of a file or -1 when absent. */
int64_t storage_file_disk_size(Storage *storage, int file);
int storage_scratch_exists(const Storage *storage);
int storage_write(Storage *storage, uint64_t offset, const uint8_t *data, size_t length, wchar_t *error, size_t error_count);
int storage_read(Storage *storage, uint64_t offset, uint8_t *data, size_t length);
/* Closes the handle and renames <path>.delta-part to <path>. */
int storage_seal_file(Storage *storage, int file, wchar_t *error, size_t error_count);
int storage_file_sealed(const Storage *storage, int file);
void storage_mark_sealed(Storage *storage, int file);
void storage_close_all(Storage *storage);
int storage_free_space_ok(const wchar_t *directory, uint64_t needed, wchar_t *error, size_t error_count);
/* Deletes unfinished ".delta-part" files (when requested), the scratch file, and empty folders left behind.
 * Final-named files are never deleted here. */
void storage_purge(Storage *storage, int delete_partial);
/* Marks the destination as not created by this job (it refused to use existing data): purge keeps every data file. */
void storage_disown(Storage *storage);

/* -------------------------------------------------------------- peerwire.c */

typedef enum {
    PM_KEEPALIVE = -1, PM_CHOKE = 0, PM_UNCHOKE = 1, PM_INTERESTED = 2, PM_NOT_INTERESTED = 3,
    PM_HAVE = 4, PM_BITFIELD = 5, PM_REQUEST = 6, PM_PIECE = 7, PM_CANCEL = 8, PM_PORT = 9,
    PM_EXTENDED = 20, PM_UNKNOWN = 255
} PeerMsgId;

typedef struct {
    int id;
    uint32_t index;
    uint32_t begin;
    uint32_t length;              /* request/cancel length, piece data length */
    const uint8_t *data;          /* piece data, bitfield bytes, extension payload (points into input) */
    size_t data_length;
    uint16_t port;
    uint8_t ext_id;
} PeerMsg;

/* Validates one complete frame body (the bytes after the 4-byte length). geometry may be NULL before metadata
 * is known (bitfield/have/request/piece indices cannot then be checked and are only length-checked).
 * Returns 1 when the message is well formed; 0 means the peer broke the protocol. */
int peer_msg_parse(const uint8_t *body, size_t length, const Geometry *geometry, PeerMsg *msg);

typedef struct {
    int ut_metadata_id;
    int ut_pex_id;
    int64_t metadata_size;
    int reqq;
    int listen_port;
    char client[32];
} ExtHandshake;

int peer_parse_ext_handshake(const uint8_t *payload, size_t length, ExtHandshake *out);

typedef struct {
    int msg_type;                 /* 0 request, 1 data, 2 reject */
    int piece;
    int64_t total_size;
    const uint8_t *data;
    size_t data_length;
} MetadataMsg;

int peer_parse_metadata_msg(const uint8_t *payload, size_t length, MetadataMsg *out);
void peer_decode_client(const uint8_t peer_id[20], char *dest, size_t capacity);

/* ------------------------------------------------------------- tracker.c */

#define TRACKER_MAX_PEERS 1000

typedef struct {
    char failure[96];
    char warning[96];
    int interval;
    int min_interval;
    int peer_count;
    int seeders, leechers;
    TorAddr peers[TRACKER_MAX_PEERS];
} TrackerResult;

int tracker_parse_http(const uint8_t *body, size_t length, TrackerResult *result);
/* Parses the response to a UDP announce (action 1) or error (action 3). */
int tracker_parse_udp_announce(const uint8_t *packet, size_t length, uint32_t transaction, TrackerResult *result);

typedef struct TrackerClient TrackerClient;
typedef struct {
    uint64_t uploaded, downloaded, left;
} TrackerStats;
typedef void (*TrackerStatsFn)(void *context, TrackerStats *stats);
typedef void (*TrackerPeersFn)(void *context, const TorAddr *peers, int count);
typedef struct {
    int state;                    /* 0 not yet, 1 working, 2 failed */
    int peers;
    char message[96];
} TrackerStatus;

TrackerClient *tracker_start(const char *url, const uint8_t info_hash[20], const uint8_t peer_id[20],
                             int listen_port, TrackerStatsFn stats_fn, TrackerPeersFn peers_fn, void *context);
void tracker_get_status(TrackerClient *client, TrackerStatus *status);
void tracker_notify_completed(TrackerClient *client);
void tracker_poke(TrackerClient *client);           /* re-announce soon (no peers) */
void tracker_request_stop(TrackerClient *client);   /* send "stopped", then exit */
int tracker_wait_stopped(TrackerClient *client, DWORD milliseconds);
void tracker_destroy(TrackerClient *client);

/* ---------------------------------------------------------------- dht.c */

typedef struct DhtSearch DhtSearch;
typedef void (*DhtPeerSink)(void *context, const TorAddr *peers, int count);

#define DHT_MAX_NODES_PARSED 64
#define DHT_MAX_VALUES_PARSED 128

typedef struct {
    char type;                    /* 'q', 'r', 'e' */
    uint8_t transaction[8];
    int transaction_length;
    char query[16];
    uint8_t id[20];
    int has_id;
    uint8_t target[20];           /* info_hash or target */
    int has_target;
    uint8_t token[32];
    int token_length;
    int implied_port;
    int port;
    struct {
        uint8_t id[20];
        TorAddr address;
    } nodes[DHT_MAX_NODES_PARSED];
    int node_count;
    TorAddr values[DHT_MAX_VALUES_PARSED];
    int value_count;
    int error_code;
} DhtMsg;

int dht_parse_packet(const uint8_t *packet, size_t length, DhtMsg *msg);
int dht_start(int loopback);
void dht_stop(void);
void dht_set_state_dir(const wchar_t *state_dir);
uint16_t dht_udp_port(void);
DhtSearch *dht_search_add(const uint8_t info_hash[20], int announce_port, DhtPeerSink sink, void *context);
void dht_search_remove(DhtSearch *search);
void dht_search_urgent(DhtSearch *search, int urgent);
int dht_search_nodes(DhtSearch *search);
int dht_good_nodes(void);

/* ---------------------------------------------------------------- global.c */

int tor_loopback_mode(void);
/* Starts the shared TCP listener the first time a non-zero port is requested. Returns the bound port or 0. */
int global_ensure_listener(int port);
void global_register_session(TorSession *session, const uint8_t info_hash[20]);
void global_unregister_session(TorSession *session);
/* Implemented in session.c: takes ownership of the socket when it returns 1. */
int session_accept_incoming(TorSession *session, SOCKET socket, const TorAddr *address, const uint8_t handshake[68]);

/* Test hook: hand a peer address straight to a session (harness --peer). Never filtered, retried forever. */
void tor_test_add_peer(TorSession *session, TorAddr address);

#endif
