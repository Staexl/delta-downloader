/* torrent-fuzz: deterministic mutation fuzzing of every parser that reads untrusted data.
 *
 * Targets: bencode decoder, metainfo parser, magnet parser, peer message parsers, tracker response parsers
 * (HTTP and UDP) and the DHT packet parser. Each input is copied to the very end of a committed page that is
 * followed by a PAGE_NOACCESS guard page, so any read past the end faults immediately; every second input is
 * placed at the start of a page preceded by a guard page to catch reads before the buffer.
 *
 *   torrent-fuzz [iterations-per-target]     (default 200000, fixed seed)
 */
#include "../src/torrent/tor_internal.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define MAX_INPUT 4096
#define SEED_SLOTS 16

static uint64_t rng_state = 0x9E3779B97F4A7C15ull;

static uint32_t rng(void)
{
    rng_state ^= rng_state << 13;
    rng_state ^= rng_state >> 7;
    rng_state ^= rng_state << 17;
    return (uint32_t)(rng_state >> 16);
}

typedef struct {
    uint8_t *region;
    size_t page;
} Guarded;

static Guarded guarded_create(void)
{
    SYSTEM_INFO info;
    GetSystemInfo(&info);
    Guarded guarded;
    guarded.page = info.dwPageSize;
    /* Layout: [guard][data pages ... ][guard] */
    size_t data_pages = (MAX_INPUT + guarded.page - 1) / guarded.page + 1;
    size_t total = (data_pages + 2) * guarded.page;
    guarded.region = (uint8_t *)VirtualAlloc(NULL, total, MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE);
    if (guarded.region == NULL) {
        fprintf(stderr, "VirtualAlloc failed\n");
        exit(2);
    }
    DWORD old;
    VirtualProtect(guarded.region, guarded.page, PAGE_NOACCESS, &old);
    VirtualProtect(guarded.region + (data_pages + 1) * guarded.page, guarded.page, PAGE_NOACCESS, &old);
    return guarded;
}

/* Copies data so that it ends at the trailing guard page (or starts right after the leading guard). */
static const uint8_t *guarded_place(Guarded *guarded, const uint8_t *data, size_t length, int at_end)
{
    size_t data_pages = (MAX_INPUT + guarded->page - 1) / guarded->page + 1;
    uint8_t *start = guarded->region + guarded->page;
    uint8_t *end = guarded->region + (data_pages + 1) * guarded->page;
    uint8_t *destination = at_end ? end - length : start;
    if (length > 0) {
        memcpy(destination, data, length);
    }
    return destination;
}

typedef struct {
    uint8_t data[MAX_INPUT];
    size_t length;
} Sample;

static Sample seeds[6][SEED_SLOTS];
static int seed_counts[6];

static void add_seed(int target, const void *data, size_t length)
{
    if (seed_counts[target] >= SEED_SLOTS || length > MAX_INPUT) {
        return;
    }
    Sample *sample = &seeds[target][seed_counts[target]++];
    memcpy(sample->data, data, length);
    sample->length = length;
}

static size_t mutate(const Sample *base, const Sample *other, uint8_t *out)
{
    size_t length = base->length;
    memcpy(out, base->data, length);
    int rounds = 1 + (int)(rng() % 6);
    for (int round = 0; round < rounds; round++) {
        switch (rng() % 9) {
        case 0:
            if (length > 0) {
                out[rng() % length] ^= (uint8_t)(1u << (rng() % 8));
            }
            break;
        case 1:
            if (length > 0) {
                out[rng() % length] = (uint8_t)rng();
            }
            break;
        case 2:
            if (length > 1) {
                length = rng() % length;
            }
            break;
        case 3:
            if (length + 1 < MAX_INPUT) {
                size_t at = length > 0 ? rng() % length : 0;
                memmove(out + at + 1, out + at, length - at);
                out[at] = (uint8_t)rng();
                length++;
            }
            break;
        case 4:
            if (length > 1) {
                size_t at = rng() % length;
                memmove(out + at, out + at + 1, length - at - 1);
                length--;
            }
            break;
        case 5:
            if (length > 0) {
                size_t at = rng() % length;
                size_t run = 1 + rng() % 8;
                for (size_t i = 0; i < run && at + i < length; i++) {
                    out[at + i] = (uint8_t)(rng() % 2 ? 0xFF : 0x00);
                }
            }
            break;
        case 6:
            /* Turn a digit into another digit: provokes huge or negative looking bencode numbers. */
            for (int tries = 0; tries < 8 && length > 0; tries++) {
                size_t at = rng() % length;
                if (out[at] >= '0' && out[at] <= '9') {
                    out[at] = (uint8_t)('0' + rng() % 10);
                    break;
                }
            }
            break;
        case 7: {
            size_t at = length > 0 ? rng() % length : 0;
            size_t take = other->length > 0 ? rng() % other->length : 0;
            size_t from = other->length > take ? rng() % (other->length - take + 1) : 0;
            if (at + take < MAX_INPUT && from + take <= other->length) {
                memcpy(out + at, other->data + from, take);
                if (at + take > length) {
                    length = at + take;
                }
            }
            break;
        }
        default:
            if (length > 2) {
                size_t at = rng() % length;
                size_t take = 1 + rng() % (length - at);
                if (length + take < MAX_INPUT) {
                    memmove(out + at + take, out + at, length - at);
                    length += take;
                }
            }
            break;
        }
    }
    return length;
}

static void hex_pattern(uint8_t *dest, size_t length, uint8_t base)
{
    for (size_t i = 0; i < length; i++) {
        dest[i] = (uint8_t)(base + i * 7);
    }
}

static void build_seeds(void)
{
    char text[2048];
    uint8_t pieces[60];
    hex_pattern(pieces, sizeof(pieces), 3);
    size_t used = (size_t)snprintf(text, sizeof(text),
        "d8:announce22:http://t.example/a/ann13:announce-listll22:http://t.example/a/annel20:udp://t2.example:80ee"
        "4:infod6:lengthi40000e4:name8:test.bin12:piece lengthi16384e6:pieces60:");
    memcpy(text + used, pieces, 60);
    used += 60;
    text[used++] = 'e';
    text[used++] = 'e';
    add_seed(0, text, used);
    add_seed(1, text, used);
    used = (size_t)snprintf(text, sizeof(text),
        "d4:infod5:filesld6:lengthi30000e4:pathl3:dir5:a.txteed6:lengthi10000e4:pathl5:b.bin"
        "eee4:name4:root12:piece lengthi16384e7:privatei1e6:pieces60:");
    memcpy(text + used, pieces, 60);
    used += 60;
    text[used++] = 'e';
    text[used++] = 'e';
    add_seed(0, text, used);
    add_seed(1, text, used);
    used = (size_t)snprintf(text, sizeof(text),
        "d4:infod5:filesld6:lengthi100e4:attr1:p4:pathl4:.pad3:100eed6:lengthi16284e4:pathl1:xeee"
        "4:name1:n12:piece lengthi16384e6:pieces20:");
    memcpy(text + used, pieces, 20);
    used += 20;
    text[used++] = 'e';
    text[used++] = 'e';
    add_seed(1, text, used);
    add_seed(0, "d1:ai1e1:bl1:x1:yd1:ci-5eee1:c0:e", 34);
    add_seed(0, "li1ei2eli3eee", 13);

    const char *magnets[] = {
        "magnet:?xt=urn:btih:0123456789abcdef0123456789abcdef01234567&dn=A%20Name&tr=http%3A%2F%2Ft.example%2Fa&x.pe=1.2.3.4:5555",
        "magnet:?xt=urn:btih:ABCDEFGHIJKLMNOPQRSTUVWXYZ234567&tr=udp%3A%2F%2Fx.example%3A80&dn=%E2%9C%93+x",
        "magnet:?xt=urn:btmh:1220aabbccdd&xt=urn:btih:0123456789abcdef0123456789abcdef01234567&unknown=%zz%",
    };
    for (size_t i = 0; i < 3; i++) {
        add_seed(2, magnets[i], strlen(magnets[i]));
    }

    uint8_t message[300];
    size_t length;
    /* id 4 have, 5 bitfield, 6 request, 7 piece, 8 cancel, 9 port, 20 extended, plus the simple ones */
    message[0] = 4; message[1] = 0; message[2] = 0; message[3] = 0; message[4] = 2;
    add_seed(3, message, 5);
    message[0] = 5; message[1] = 0xE0;
    add_seed(3, message, 2);
    message[0] = 6;
    memset(message + 1, 0, 12);
    message[4] = 1; message[8] = 0x40; message[10] = 0x40;
    add_seed(3, message, 13);
    message[0] = 7;
    memset(message + 1, 0, 8);
    message[4] = 1;
    memset(message + 9, 0xAB, 40);
    add_seed(3, message, 49);
    message[0] = 8;
    add_seed(3, message, 13);
    message[0] = 9; message[1] = 0x1A; message[2] = 0xE1;
    add_seed(3, message, 3);
    message[0] = 1;
    add_seed(3, message, 1);
    length = (size_t)snprintf((char *)message + 2, sizeof(message) - 2,
        "d1:md11:ut_metadatai3e6:ut_pexi1ee13:metadata_sizei31235e1:pi6881e4:reqqi250e1:v10:TestClient1e");
    message[0] = 20; message[1] = 0;
    add_seed(3, message, length + 2);
    length = (size_t)snprintf((char *)message + 2, sizeof(message) - 2, "d8:msg_typei1e5:piecei0e10:total_sizei31235eeDATADATA");
    message[0] = 20; message[1] = 2;
    add_seed(3, message, length + 2);

    uint8_t reply[600];
    memcpy(reply, "d8:completei5e10:incompletei2e8:intervali1800e5:peers12:", 56);
    memset(reply + 56, 0x11, 12);
    reply[68] = 'e';
    add_seed(4, reply, 69);
    length = (size_t)snprintf((char *)reply, sizeof(reply),
        "d8:intervali900e5:peersld2:ip9:10.1.2.304:porti6881eed2:ip7:1.1.1.14:porti80eeee");
    add_seed(4, reply, length);
    length = (size_t)snprintf((char *)reply, sizeof(reply), "d14:failure reason12:not allowede");
    add_seed(4, reply, length);
    memset(reply, 0, sizeof(reply));
    reply[3] = 1;
    reply[7] = 7;                    /* transaction 7 */
    reply[11] = 60;
    reply[15] = 3;
    reply[19] = 4;
    memset(reply + 20, 0x22, 18);
    add_seed(5, reply, 38);          /* UDP announce reply, tx 7 */
    memset(reply, 0, 8);
    reply[3] = 3;
    reply[7] = 7;
    memcpy(reply + 8, "error text", 10);
    add_seed(5, reply, 18);

    const char *dht[] = {
        "d1:rd2:id20:abcdefghij01234567895:nodes26:aaaaaaaaaaaaaaaaaaaa\x01\x02\x03\x04\x1a\xe1" "5:token4:abcd6:valuesl6:\x05\x06\x07\x08\x1a\xe2" "ee1:t2:aa1:y1:re",
        "d1:ad2:id20:abcdefghij01234567899:info_hash20:mnopqrstuvwxyz01234ee1:q9:get_peers1:t2:bb1:y1:qe",
        "d1:ad2:id20:abcdefghij01234567894:porti6881e5:token8:12345678e1:q13:announce_peer1:t2:cc1:y1:qe",
        "d1:eli201e5:erroree1:t2:dd1:y1:ee",
    };
    for (size_t i = 0; i < 4; i++) {
        add_seed(5 + 0, dht[i], strlen(dht[i]));
    }
}

/* ------------------------------------------------------------- targets */

static unsigned long long counters[8];

static void check(int condition, const char *message)
{
    if (!condition) {
        fprintf(stderr, "INVARIANT FAILED: %s\n", message);
        exit(3);
    }
}

static void target_bencode(const uint8_t *data, size_t length)
{
    BeNode root;
    size_t used = 0;
    if (be_decode(data, length, &root, &used)) {
        check(used <= length, "bencode consumed more than the input");
        check(root.raw >= data && root.raw + root.raw_length <= data + length, "raw span outside input");
        be_get(&root, "info");
        be_release(&root);
        counters[0]++;
    }
}

static void target_metainfo(const uint8_t *data, size_t length)
{
    Meta meta;
    wchar_t error[TOR_ERROR_LEN];
    if (meta_parse_torrent(data, length, &meta, error, TOR_ERROR_LEN)) {
        uint64_t sum = 0;
        for (int i = 0; i < meta.file_count; i++) {
            sum += meta.files[i].size;
            check(meta.files[i].path != NULL && wcslen(meta.files[i].path) > 0, "empty path");
            for (const wchar_t *c = meta.files[i].path; *c; c++) {
                check(*c != L'/' && *c != L':' && *c != L'*', "unsafe character survived");
            }
        }
        check(sum == meta.total_size, "file sizes do not add up");
        for (int i = 0; i < meta.file_count; i++) {
            for (int j = 0; j < meta.file_count; j++) {
                if (i == j || meta.files[i].pad || meta.files[j].pad) {
                    continue;
                }
                size_t shorter = wcslen(meta.files[i].path);
                check(_wcsicmp(meta.files[i].path, meta.files[j].path) != 0, "duplicate paths accepted");
                check(!(wcslen(meta.files[j].path) > shorter && _wcsnicmp(meta.files[i].path, meta.files[j].path, shorter) == 0 &&
                        meta.files[j].path[shorter] == L'\\'), "a file path is also a folder of another file");
            }
        }
        check((uint64_t)meta.piece_count * meta.piece_length >= meta.total_size, "piece count too small");
        meta_free(&meta);
        counters[1]++;
    }
    meta_parse_info(data, length, &meta, error, TOR_ERROR_LEN) ? meta_free(&meta) : (void)0;
}

static void target_magnet(const uint8_t *data, size_t length)
{
    char *text = (char *)malloc(length + 1);
    if (text == NULL) {
        return;
    }
    memcpy(text, data, length);
    text[length] = 0;
    Magnet *magnet = (Magnet *)malloc(sizeof(Magnet));
    wchar_t error[TOR_ERROR_LEN];
    if (magnet != NULL) {
        if (magnet_parse_utf8(text, magnet, error, TOR_ERROR_LEN)) {
            check(magnet->tracker_count <= TOR_MAX_TRACKERS, "tracker count");
            counters[2]++;
        }
        free(magnet);
    }
    free(text);
}

static void target_peer(const uint8_t *data, size_t length, unsigned selector)
{
    Geometry geometry;
    geometry.piece_length = 16384u << (selector % 3);
    geometry.total_size = 100000 + (selector % 7) * 33333;
    geometry.piece_count = (uint32_t)((geometry.total_size + geometry.piece_length - 1) / geometry.piece_length);
    PeerMsg msg;
    const Geometry *use = (selector % 4 == 3) ? NULL : &geometry;
    if (peer_msg_parse(data, length, use, &msg)) {
        if (use != NULL && (msg.id == PM_REQUEST || msg.id == PM_CANCEL || msg.id == PM_PIECE)) {
            uint32_t size = geometry_piece_size(use, msg.index);
            check(size > 0 && (uint64_t)msg.begin + msg.length <= size, "block outside the piece");
        }
        if (msg.id == PM_BITFIELD || msg.id == PM_PIECE || msg.id == PM_EXTENDED) {
            check(msg.data >= data && msg.data + msg.data_length <= data + length, "data pointer outside input");
        }
        if (msg.id == PM_EXTENDED) {
            ExtHandshake handshake;
            MetadataMsg metadata;
            peer_parse_ext_handshake(msg.data, msg.data_length, &handshake);
            if (peer_parse_metadata_msg(msg.data, msg.data_length, &metadata) && metadata.data != NULL) {
                check(metadata.data + metadata.data_length <= msg.data + msg.data_length, "metadata data outside");
            }
        }
        counters[3]++;
    }
    ExtHandshake handshake;
    MetadataMsg metadata;
    peer_parse_ext_handshake(data, length, &handshake);
    peer_parse_metadata_msg(data, length, &metadata);
    uint8_t id[20];
    char client[32];
    memcpy(id, data, length < 20 ? length : 20);
    if (length < 20) {
        memset(id + length, '-', 20 - length);
    }
    peer_decode_client(id, client, sizeof(client));
}

static TrackerResult tracker_result;

static void target_tracker(const uint8_t *data, size_t length, unsigned selector)
{
    if (selector % 2 == 0) {
        if (tracker_parse_http(data, length, &tracker_result)) {
            check(tracker_result.peer_count <= TRACKER_MAX_PEERS, "too many peers");
            counters[4]++;
        }
    } else if (tracker_parse_udp_announce(data, length, 7, &tracker_result)) {
        check(tracker_result.peer_count <= TRACKER_MAX_PEERS, "too many udp peers");
        counters[4]++;
    }
}

static DhtMsg dht_message;

static void target_dht(const uint8_t *data, size_t length)
{
    if (dht_parse_packet(data, length, &dht_message)) {
        check(dht_message.node_count <= DHT_MAX_NODES_PARSED && dht_message.value_count <= DHT_MAX_VALUES_PARSED, "dht counts");
        check(dht_message.transaction_length >= 0 && dht_message.transaction_length <= 8, "transaction length");
        counters[5]++;
    }
}

/* Builds a multi-file torrent with the given (path component list as "a/b/c" text, length) entries; paths use '/'
 * between components. Returns the bencoded size. */
static size_t build_regression_torrent(char *out, size_t capacity, const char *const *paths, const int *lengths, int count)
{
    size_t used = (size_t)snprintf(out, capacity, "d4:infod5:filesl");
    int total = 0;
    for (int i = 0; i < count; i++) {
        used += (size_t)snprintf(out + used, capacity - used, "d6:lengthi%de4:pathl", lengths[i]);
        const char *cursor = paths[i];
        while (*cursor != 0) {
            const char *end = strchr(cursor, '/');
            size_t part = end != NULL ? (size_t)(end - cursor) : strlen(cursor);
            used += (size_t)snprintf(out + used, capacity - used, "%u:%.*s", (unsigned)part, (int)part, cursor);
            cursor += part;
            if (*cursor == '/') {
                cursor++;
            }
        }
        used += (size_t)snprintf(out + used, capacity - used, "ee");
        total += lengths[i];
    }
    uint8_t pieces[20 * 4];
    hex_pattern(pieces, sizeof(pieces), 9);
    size_t piece_count = ((size_t)total + 16383) / 16384;
    used += (size_t)snprintf(out + used, capacity - used, "e4:name4:root12:piece lengthi16384e6:pieces%u:", (unsigned)(piece_count * 20));
    memcpy(out + used, pieces, piece_count * 20);
    used += piece_count * 20;
    out[used++] = 'e';
    out[used++] = 'e';
    return used;
}

static int regression_accepts(const char *const *paths, const int *lengths, int count)
{
    char buffer[4096];
    size_t size = build_regression_torrent(buffer, sizeof(buffer), paths, lengths, count);
    Meta meta;
    wchar_t error[TOR_ERROR_LEN];
    if (!meta_parse_torrent((const uint8_t *)buffer, size, &meta, error, TOR_ERROR_LEN)) {
        return 0;
    }
    meta_free(&meta);
    return 1;
}

/* Fixed inputs for defects found in review. */
static void run_regressions(void)
{
    int lengths[4] = { 100, 100, 100, 100 };
    const char *good[] = { "a", "a-b", "b/c" };
    check(regression_accepts(good, lengths, 3), "regression: a valid torrent was rejected");
    const char *file_and_folder[] = { "a", "a/b" };
    check(!regression_accepts(file_and_folder, lengths, 2), "regression: file 'a' and file 'a/b' accepted");
    const char *file_and_folder_far[] = { "d/a", "d/a-b", "d/a/deep/c" };
    check(!regression_accepts(file_and_folder_far, lengths, 3), "regression: nested path hidden behind a sibling accepted");
    const char *file_and_folder_case[] = { "Dir", "dir/x" };
    check(!regression_accepts(file_and_folder_case, lengths, 2), "regression: case-insensitive file/folder clash accepted");
    const char *part_clash[] = { "x", "x.delta-part" };
    check(!regression_accepts(part_clash, lengths, 2), "regression: clash with the .delta-part name accepted");
    const char *same_case[] = { "A.txt", "a.TXT" };
    check(!regression_accepts(same_case, lengths, 2), "regression: case-insensitive duplicate accepted");
    const char *reserved[] = { "COM\xC2\xB9", "CONOUT$", "ok" };
    char buffer[4096];
    size_t size = build_regression_torrent(buffer, sizeof(buffer), reserved, lengths, 3);
    Meta meta;
    wchar_t error[TOR_ERROR_LEN];
    check(meta_parse_torrent((const uint8_t *)buffer, size, &meta, error, TOR_ERROR_LEN), "regression: reserved-name torrent rejected");
    check(meta.files[0].path[0] == L'_' && meta.files[1].path[0] == L'_', "regression: device names COM(superscript 1) / CONOUT$ not prefixed");
    meta_free(&meta);

    /* Oversized extension payloads are refused instead of decoded. */
    static uint8_t big[40000];
    memset(big, 'e', sizeof(big));
    big[0] = 'l';
    for (size_t i = 1; i + 1 < sizeof(big); i += 3) {
        big[i] = 'i';
        big[i + 1] = '0';
        big[i + 2] = 'e';
    }
    ExtHandshake handshake;
    MetadataMsg metadata;
    check(!peer_parse_ext_handshake(big, sizeof(big), &handshake), "regression: oversized extension handshake decoded");
    check(!peer_parse_metadata_msg(big, sizeof(big), &metadata), "regression: oversized metadata message decoded");
}

int wmain(int argc, wchar_t **argv)
{
    unsigned long iterations = 200000;
    if (argc > 1) {
        iterations = wcstoul(argv[1], NULL, 10);
    }
    run_regressions();
    printf("FUZZ regressions ok\n");
    build_seeds();
    Guarded guarded = guarded_create();
    static const char *names[6] = { "bencode", "metainfo", "magnet", "peer-messages", "tracker-responses", "dht-packets" };
    /* Targets 0 and 1 share the torrent seeds (index 0); the tracker target uses seed sets 4 and 5. */
    uint8_t buffer[MAX_INPUT];
    unsigned long long total = 0;
    int pools[6] = { 0, 0, 2, 3, 4, 5 };
    for (int target = 0; target < 6; target++) {
        /* The seed pool for the tracker target covers HTTP (4) and UDP (5) samples alternately. */
        for (unsigned long i = 0; i < iterations; i++) {
            int pool = pools[target];
            if (target == 1) {
                pool = 0;
            }
            if (target == 4 && (i % 2)) {
                pool = 5;
            }
            if (target == 5) {
                pool = 5;
            }
            int count = seed_counts[pool];
            const Sample *base = &seeds[pool][rng() % (unsigned)count];
            const Sample *other = &seeds[pool][rng() % (unsigned)count];
            size_t length = (i % 8 == 0) ? base->length : mutate(base, other, buffer);
            if (i % 8 == 0) {
                memcpy(buffer, base->data, length);
            }
            if (rng() % 50 == 0) {
                /* Completely random bytes. */
                length = rng() % 200;
                for (size_t k = 0; k < length; k++) {
                    buffer[k] = (uint8_t)rng();
                }
            }
            const uint8_t *input = guarded_place(&guarded, buffer, length, (i & 1) == 0);
            switch (target) {
            case 0: target_bencode(input, length); break;
            case 1: target_metainfo(input, length); break;
            case 2: target_magnet(input, length); break;
            case 3: target_peer(input, length, (unsigned)i); break;
            case 4: target_tracker(input, length, (unsigned)i); break;
            default: target_dht(input, length); break;
            }
            total++;
        }
        printf("FUZZ %-18s iterations=%lu accepted=%llu\n", names[target], iterations, counters[target]);
        fflush(stdout);
    }
    printf("FUZZ TOTAL iterations=%llu crashes=0 (a crash would have terminated the process)\n", total);
    return 0;
}
