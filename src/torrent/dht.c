/* Mainline DHT (BEP 5), IPv4 only. One shared node (UDP socket + thread) serves every torrent session.
 * All mutable state is guarded by g.lock; the thread drops the lock only while waiting in select(). */
#include "tor_internal.h"

#define DHT_TABLE_MAX 512
#define DHT_CAND_MAX 96
#define DHT_PENDING_MAX 256
#define DHT_ALPHA 8
#define DHT_CLOSEST_KEEP 16
#define DHT_LOOKUP_TIMEOUT_MS 25000
#define DHT_QUERY_TIMEOUT_MS 4000
#define DHT_CACHE_MAX 200
#define DHT_BOOTSTRAP_MAX 16

typedef struct {
    uint8_t id[20];
    TorAddr addr;
    uint64_t last_seen;
    int fails;
    int good;                                  /* has answered one of our queries */
} DhtNode;

typedef struct {
    uint8_t id[20];
    int id_known;
    TorAddr addr;
    int queried, replied, failed;
    uint64_t sent_at;
    uint8_t token[32];
    int token_length;
} DhtCandidate;

struct DhtSearch {
    struct DhtSearch *next;
    uint8_t hash[20];
    int announce_port;
    DhtPeerSink sink;
    void *context;
    volatile LONG urgent;
    int active;
    uint64_t next_start;
    uint64_t started_at;
    DhtCandidate cand[DHT_CAND_MAX];
    int cand_count;
    int contacted;
    volatile LONG last_contacted;
};

typedef struct {
    uint16_t transaction;
    DhtSearch *search;
    TorAddr addr;
    uint64_t sent_at;
    int kind;                                  /* 0 get_peers, 1 announce_peer, 2 find_node (bootstrap) */
} DhtPending;

static struct {
    CRITICAL_SECTION lock;
    int initialised;
    int running;
    int loopback;
    SOCKET socket_handle;
    HANDLE thread;
    volatile LONG stop;
    uint16_t port;
    uint8_t self_id[20];
    uint8_t secret[8];
    DhtNode table[DHT_TABLE_MAX];
    int table_count;
    DhtSearch *searches;
    DhtPending pending[DHT_PENDING_MAX];
    uint16_t next_transaction;
    TorAddr bootstrap[DHT_BOOTSTRAP_MAX];
    int bootstrap_count;
    int bootstrap_unsent;                      /* index of the first bootstrap address not yet queried */
    volatile LONG resolver_running;
    uint64_t last_resolve;
    wchar_t state_dir[TOR_PATH_LEN];
    int cache_loaded;
} g;

/* ---------------------------------------------------------------- parsing */

static int read_id(const BeNode *dict, const char *key, uint8_t out[20])
{
    const BeNode *node = be_get_type(dict, key, BE_STR);
    if (node == NULL || node->text_length != 20) {
        return 0;
    }
    memcpy(out, node->text, 20);
    return 1;
}

int dht_parse_packet(const uint8_t *packet, size_t length, DhtMsg *msg)
{
    memset(msg, 0, sizeof(*msg));
    if (packet == NULL || length < 8 || length > 4096) {
        return 0;
    }
    BeNode root;
    size_t consumed = 0;
    if (!be_decode(packet, length, &root, &consumed) || root.type != BE_DICT) {
        be_release(&root);
        return 0;
    }
    int ok = 0;
    const BeNode *type = be_get_type(&root, "y", BE_STR);
    const BeNode *transaction = be_get_type(&root, "t", BE_STR);
    if (type != NULL && type->text_length == 1 && transaction != NULL && transaction->text_length >= 1 &&
        transaction->text_length <= sizeof(msg->transaction)) {
        msg->type = (char)type->text[0];
        msg->transaction_length = (int)transaction->text_length;
        memcpy(msg->transaction, transaction->text, transaction->text_length);
        if (msg->type == 'q') {
            const BeNode *name = be_get_type(&root, "q", BE_STR);
            const BeNode *args = be_get_type(&root, "a", BE_DICT);
            if (name != NULL && args != NULL && name->text_length > 0 && name->text_length < sizeof(msg->query)) {
                memcpy(msg->query, name->text, name->text_length);
                msg->query[name->text_length] = 0;
                msg->has_id = read_id(args, "id", msg->id);
                msg->has_target = read_id(args, "info_hash", msg->target) || read_id(args, "target", msg->target);
                const BeNode *token = be_get_type(args, "token", BE_STR);
                if (token != NULL && token->text_length <= sizeof(msg->token)) {
                    memcpy(msg->token, token->text, token->text_length);
                    msg->token_length = (int)token->text_length;
                }
                int64_t value = 0;
                if (be_get_int(args, "port", &value) && value > 0 && value < 65536) {
                    msg->port = (int)value;
                }
                if (be_get_int(args, "implied_port", &value)) {
                    msg->implied_port = value != 0;
                }
                ok = msg->has_id;
            }
        } else if (msg->type == 'r') {
            const BeNode *reply = be_get_type(&root, "r", BE_DICT);
            if (reply != NULL) {
                msg->has_id = read_id(reply, "id", msg->id);
                const BeNode *token = be_get_type(reply, "token", BE_STR);
                if (token != NULL && token->text_length <= sizeof(msg->token)) {
                    memcpy(msg->token, token->text, token->text_length);
                    msg->token_length = (int)token->text_length;
                }
                const BeNode *nodes = be_get_type(reply, "nodes", BE_STR);
                if (nodes != NULL) {
                    for (size_t offset = 0; offset + 26 <= nodes->text_length && msg->node_count < DHT_MAX_NODES_PARSED;
                         offset += 26) {
                        const uint8_t *entry = nodes->text + offset;
                        TorAddr address;
                        memcpy(&address.ip, entry + 20, 4);
                        address.port = (uint16_t)((entry[24] << 8) | entry[25]);
                        if (tor_addr_usable(&address)) {
                            memcpy(msg->nodes[msg->node_count].id, entry, 20);
                            msg->nodes[msg->node_count].address = address;
                            msg->node_count++;
                        }
                    }
                }
                const BeNode *values = be_get_type(reply, "values", BE_LIST);
                if (values != NULL) {
                    for (size_t i = 0; i < values->item_count && msg->value_count < DHT_MAX_VALUES_PARSED; i++) {
                        const BeNode *entry = &values->items[i];
                        if (entry->type == BE_STR && entry->text_length == 6) {
                            TorAddr address;
                            memcpy(&address.ip, entry->text, 4);
                            address.port = (uint16_t)((entry->text[4] << 8) | entry->text[5]);
                            if (tor_addr_usable(&address)) {
                                msg->values[msg->value_count++] = address;
                            }
                        }
                    }
                }
                ok = msg->has_id;
            }
        } else if (msg->type == 'e') {
            const BeNode *list = be_get_type(&root, "e", BE_LIST);
            if (list != NULL && list->item_count >= 1 && list->items[0].type == BE_INT) {
                msg->error_code = (int)list->items[0].number;
                ok = 1;
            }
        }
    }
    be_release(&root);
    return ok;
}

/* -------------------------------------------------------- distance helpers */

static const uint8_t *g_sort_target;

static int closer(const uint8_t *a, const uint8_t *b, const uint8_t *target)
{
    for (int i = 0; i < 20; i++) {
        int da = a[i] ^ target[i];
        int db = b[i] ^ target[i];
        if (da != db) {
            return da < db ? -1 : 1;
        }
    }
    return 0;
}

static int compare_candidates(const void *left, const void *right)
{
    const DhtCandidate *a = (const DhtCandidate *)left;
    const DhtCandidate *b = (const DhtCandidate *)right;
    if (a->id_known != b->id_known) {
        return a->id_known ? -1 : 1;
    }
    if (!a->id_known) {
        return 0;
    }
    return closer(a->id, b->id, g_sort_target);
}

static void sort_candidates(DhtSearch *search)
{
    g_sort_target = search->hash;
    qsort(search->cand, (size_t)search->cand_count, sizeof(DhtCandidate), compare_candidates);
}

static void candidate_add(DhtSearch *search, const uint8_t *id, const TorAddr *addr)
{
    for (int i = 0; i < search->cand_count; i++) {
        if (tor_addr_equal(&search->cand[i].addr, addr)) {
            if (id != NULL && !search->cand[i].id_known) {
                memcpy(search->cand[i].id, id, 20);
                search->cand[i].id_known = 1;
                sort_candidates(search);
            }
            return;
        }
    }
    DhtCandidate fresh;
    memset(&fresh, 0, sizeof(fresh));
    fresh.addr = *addr;
    if (id != NULL) {
        memcpy(fresh.id, id, 20);
        fresh.id_known = 1;
    }
    if (search->cand_count == DHT_CAND_MAX) {
        DhtCandidate *last = &search->cand[DHT_CAND_MAX - 1];
        if (!fresh.id_known || (last->id_known && closer(fresh.id, last->id, search->hash) >= 0)) {
            return;
        }
        search->cand_count--;                  /* drop the farthest */
    }
    search->cand[search->cand_count++] = fresh;
    sort_candidates(search);
}

/* ---------------------------------------------------------- routing table */

static void table_touch(const uint8_t *id, const TorAddr *addr, int answered)
{
    if (memcmp(id, g.self_id, 20) == 0) {
        return;
    }
    for (int i = 0; i < g.table_count; i++) {
        if (tor_addr_equal(&g.table[i].addr, addr)) {
            memcpy(g.table[i].id, id, 20);
            g.table[i].last_seen = now_ms();
            g.table[i].fails = 0;
            if (answered) {
                g.table[i].good = 1;
            }
            return;
        }
    }
    int slot = -1;
    if (g.table_count < DHT_TABLE_MAX) {
        slot = g.table_count++;
    } else {
        for (int i = 0; i < g.table_count; i++) {
            if (g.table[i].fails >= 2) {
                slot = i;
                break;
            }
        }
        if (slot < 0) {
            return;
        }
    }
    memcpy(g.table[slot].id, id, 20);
    g.table[slot].addr = *addr;
    g.table[slot].last_seen = now_ms();
    g.table[slot].fails = 0;
    g.table[slot].good = answered;
}

static int closest_nodes(const uint8_t *target, DhtNode *out, int count)
{
    int found = 0;
    for (int i = 0; i < g.table_count; i++) {
        if (g.table[i].fails >= 3) {
            continue;
        }
        int position = found;
        while (position > 0 && closer(g.table[i].id, out[position - 1].id, target) < 0) {
            position--;
        }
        if (position >= count) {
            continue;
        }
        int last = found < count ? found : count - 1;
        for (int j = last; j > position; j--) {
            out[j] = out[j - 1];
        }
        out[position] = g.table[i];
        if (found < count) {
            found++;
        }
    }
    return found;
}

int dht_good_nodes(void)
{
    int good = 0;
    if (!g.initialised) {
        return 0;
    }
    EnterCriticalSection(&g.lock);
    for (int i = 0; i < g.table_count; i++) {
        if (g.table[i].good) {
            good++;
        }
    }
    LeaveCriticalSection(&g.lock);
    return good;
}

/* -------------------------------------------------------------- messaging */

typedef struct {
    uint8_t data[1500];
    size_t used;
    int overflow;
} Packet;

static void packet_put(Packet *packet, const void *bytes, size_t count)
{
    if (packet->used + count > sizeof(packet->data)) {
        packet->overflow = 1;
        return;
    }
    memcpy(packet->data + packet->used, bytes, count);
    packet->used += count;
}

static void packet_text(Packet *packet, const char *format, ...)
{
    char text[128];
    va_list args;
    va_start(args, format);
    int written = vsnprintf(text, sizeof(text), format, args);
    va_end(args);
    if (written < 0 || (size_t)written >= sizeof(text)) {
        packet->overflow = 1;
        return;
    }
    packet_put(packet, text, (size_t)written);
}

static void send_packet(const Packet *packet, const TorAddr *to)
{
    if (packet->overflow || g.socket_handle == INVALID_SOCKET) {
        return;
    }
    struct sockaddr_in target;
    memset(&target, 0, sizeof(target));
    target.sin_family = AF_INET;
    target.sin_addr.s_addr = to->ip;
    target.sin_port = htons(to->port);
    sendto(g.socket_handle, (const char *)packet->data, (int)packet->used, 0, (struct sockaddr *)&target, sizeof(target));
}

static uint16_t new_transaction(void)
{
    return ++g.next_transaction;
}

static DhtPending *add_pending(uint16_t transaction, DhtSearch *search, const TorAddr *addr, int kind)
{
    int slot = -1;
    uint64_t now = now_ms();
    uint64_t oldest = UINT64_MAX;
    int oldest_slot = 0;
    for (int i = 0; i < DHT_PENDING_MAX; i++) {
        if (g.pending[i].transaction == 0) {
            slot = i;
            break;
        }
        if (g.pending[i].sent_at < oldest) {
            oldest = g.pending[i].sent_at;
            oldest_slot = i;
        }
    }
    if (slot < 0) {
        slot = oldest_slot;
    }
    g.pending[slot].transaction = transaction;
    g.pending[slot].search = search;
    g.pending[slot].addr = *addr;
    g.pending[slot].sent_at = now;
    g.pending[slot].kind = kind;
    return &g.pending[slot];
}

static void send_find_node(const TorAddr *to, const uint8_t target[20], DhtSearch *search, int kind)
{
    uint16_t transaction = new_transaction();
    if (transaction == 0) {
        transaction = new_transaction();
    }
    uint8_t tid[2] = { (uint8_t)(transaction >> 8), (uint8_t)transaction };
    Packet packet;
    packet.used = 0;
    packet.overflow = 0;
    packet_text(&packet, "d1:ad2:id20:");
    packet_put(&packet, g.self_id, 20);
    packet_text(&packet, "6:target20:");
    packet_put(&packet, target, 20);
    packet_text(&packet, "e1:q9:find_node1:t2:");
    packet_put(&packet, tid, 2);
    packet_text(&packet, "1:y1:qe");
    add_pending(transaction, search, to, kind);
    send_packet(&packet, to);
}

static void send_get_peers(DhtSearch *search, DhtCandidate *candidate)
{
    uint16_t transaction = new_transaction();
    if (transaction == 0) {
        transaction = new_transaction();
    }
    uint8_t tid[2] = { (uint8_t)(transaction >> 8), (uint8_t)transaction };
    Packet packet;
    packet.used = 0;
    packet.overflow = 0;
    packet_text(&packet, "d1:ad2:id20:");
    packet_put(&packet, g.self_id, 20);
    packet_text(&packet, "9:info_hash20:");
    packet_put(&packet, search->hash, 20);
    packet_text(&packet, "e1:q9:get_peers1:t2:");
    packet_put(&packet, tid, 2);
    packet_text(&packet, "1:y1:qe");
    add_pending(transaction, search, &candidate->addr, 0);
    candidate->queried = 1;
    candidate->sent_at = now_ms();
    search->contacted++;
    send_packet(&packet, &candidate->addr);
}

static void send_announce(DhtSearch *search, const DhtCandidate *candidate)
{
    uint16_t transaction = new_transaction();
    if (transaction == 0) {
        transaction = new_transaction();
    }
    uint8_t tid[2] = { (uint8_t)(transaction >> 8), (uint8_t)transaction };
    Packet packet;
    packet.used = 0;
    packet.overflow = 0;
    packet_text(&packet, "d1:ad2:id20:");
    packet_put(&packet, g.self_id, 20);
    packet_text(&packet, "9:info_hash20:");
    packet_put(&packet, search->hash, 20);
    packet_text(&packet, "4:porti%de5:token%d:", search->announce_port, candidate->token_length);
    packet_put(&packet, candidate->token, (size_t)candidate->token_length);
    packet_text(&packet, "e1:q13:announce_peer1:t2:");
    packet_put(&packet, tid, 2);
    packet_text(&packet, "1:y1:qe");
    add_pending(transaction, search, &candidate->addr, 1);
    send_packet(&packet, &candidate->addr);
}

static void make_token(const TorAddr *addr, uint8_t token[8])
{
    uint8_t input[12];
    uint8_t digest[20];
    memcpy(input, g.secret, 8);
    memcpy(input + 8, &addr->ip, 4);
    sha1_buffer(input, sizeof(input), digest);
    memcpy(token, digest, 8);
}

static void send_reply(const DhtMsg *query, const TorAddr *to, int with_nodes, int with_token)
{
    Packet packet;
    packet.used = 0;
    packet.overflow = 0;
    packet_text(&packet, "d1:rd2:id20:");
    packet_put(&packet, g.self_id, 20);
    if (with_nodes && query->has_target) {
        DhtNode nearest[8];
        int count = closest_nodes(query->target, nearest, 8);
        uint8_t compact[8 * 26];
        for (int i = 0; i < count; i++) {
            memcpy(compact + i * 26, nearest[i].id, 20);
            memcpy(compact + i * 26 + 20, &nearest[i].addr.ip, 4);
            compact[i * 26 + 24] = (uint8_t)(nearest[i].addr.port >> 8);
            compact[i * 26 + 25] = (uint8_t)nearest[i].addr.port;
        }
        packet_text(&packet, "5:nodes%d:", count * 26);
        packet_put(&packet, compact, (size_t)count * 26);
    }
    if (with_token) {
        uint8_t token[8];
        make_token(to, token);
        packet_text(&packet, "5:token8:");
        packet_put(&packet, token, 8);
    }
    packet_text(&packet, "e1:t%d:", query->transaction_length);
    packet_put(&packet, query->transaction, (size_t)query->transaction_length);
    packet_text(&packet, "1:y1:re");
    send_packet(&packet, to);
}

static void send_error(const DhtMsg *query, const TorAddr *to)
{
    Packet packet;
    packet.used = 0;
    packet.overflow = 0;
    packet_text(&packet, "d1:eli204e14:Method Unknowne1:t%d:", query->transaction_length);
    packet_put(&packet, query->transaction, (size_t)query->transaction_length);
    packet_text(&packet, "1:y1:ee");
    send_packet(&packet, to);
}

/* ---------------------------------------------------------------- handlers */

static void handle_query(const DhtMsg *msg, const TorAddr *from)
{
    table_touch(msg->id, from, 0);
    if (strcmp(msg->query, "ping") == 0) {
        send_reply(msg, from, 0, 0);
    } else if (strcmp(msg->query, "find_node") == 0) {
        send_reply(msg, from, 1, 0);
    } else if (strcmp(msg->query, "get_peers") == 0) {
        send_reply(msg, from, 1, 1);
    } else if (strcmp(msg->query, "announce_peer") == 0) {
        send_reply(msg, from, 0, 0);            /* acknowledged but not stored: we are not a tracker */
    } else {
        send_error(msg, from);
    }
}

static void handle_response(const DhtMsg *msg, const TorAddr *from)
{
    uint16_t transaction = 0;
    if (msg->transaction_length != 2) {
        return;
    }
    transaction = (uint16_t)((msg->transaction[0] << 8) | msg->transaction[1]);
    DhtPending *pending = NULL;
    for (int i = 0; i < DHT_PENDING_MAX; i++) {
        if (g.pending[i].transaction == transaction && tor_addr_equal(&g.pending[i].addr, from)) {
            pending = &g.pending[i];
            break;
        }
    }
    if (pending == NULL || !msg->has_id) {
        return;
    }
    DhtSearch *search = pending->search;
    int kind = pending->kind;
    pending->transaction = 0;
    table_touch(msg->id, from, 1);
    if (kind == 2 || search == NULL) {
        /* Bootstrap reply: the nodes become routing table entries. */
        for (int i = 0; i < msg->node_count; i++) {
            table_touch(msg->nodes[i].id, &msg->nodes[i].address, 0);
        }
        return;
    }
    if (kind != 0) {
        return;
    }
    for (int i = 0; i < search->cand_count; i++) {
        DhtCandidate *candidate = &search->cand[i];
        if (tor_addr_equal(&candidate->addr, from)) {
            candidate->replied = 1;
            if (!candidate->id_known) {
                memcpy(candidate->id, msg->id, 20);
                candidate->id_known = 1;
            }
            candidate->token_length = msg->token_length;
            memcpy(candidate->token, msg->token, sizeof(candidate->token));
            break;
        }
    }
    sort_candidates(search);
    for (int i = 0; i < msg->node_count; i++) {
        table_touch(msg->nodes[i].id, &msg->nodes[i].address, 0);
        candidate_add(search, msg->nodes[i].id, &msg->nodes[i].address);
    }
    if (msg->value_count > 0 && search->sink != NULL) {
        search->sink(search->context, msg->values, msg->value_count);
    }
}

static void handle_packet(const uint8_t *packet, size_t length, const struct sockaddr_in *source)
{
    TorAddr from;
    from.ip = source->sin_addr.s_addr;
    from.port = ntohs(source->sin_port);
    if (!tor_addr_usable(&from)) {
        return;
    }
    DhtMsg *msg = (DhtMsg *)malloc(sizeof(DhtMsg));
    if (msg == NULL) {
        return;
    }
    if (dht_parse_packet(packet, length, msg)) {
        if (msg->type == 'q') {
            handle_query(msg, &from);
        } else if (msg->type == 'r') {
            handle_response(msg, &from);
        }
    }
    free(msg);
}

/* ---------------------------------------------------------------- searches */

static void search_begin(DhtSearch *search)
{
    search->active = 1;
    search->started_at = now_ms();
    search->contacted = 0;
    search->cand_count = 0;
    DhtNode nearest[DHT_CLOSEST_KEEP];
    int count = closest_nodes(search->hash, nearest, DHT_CLOSEST_KEEP);
    for (int i = 0; i < count; i++) {
        candidate_add(search, nearest[i].id, &nearest[i].addr);
    }
    if (count < 8) {
        for (int i = 0; i < g.bootstrap_count; i++) {
            candidate_add(search, NULL, &g.bootstrap[i]);
        }
    }
}

static void search_finish(DhtSearch *search)
{
    search->active = 0;
    int replied = 0;
    int announced = 0;
    for (int i = 0; i < search->cand_count; i++) {
        DhtCandidate *candidate = &search->cand[i];
        if (candidate->replied) {
            replied++;
            if (search->announce_port > 0 && announced < 8 && candidate->token_length > 0) {
                send_announce(search, candidate);
                announced++;
            }
        }
    }
    InterlockedExchange(&search->last_contacted, search->contacted);
    uint64_t now = now_ms();
    if (search->contacted == 0 || replied == 0) {
        search->next_start = now + (InterlockedCompareExchange(&search->urgent, 0, 0) ? 8000 : 20000);
    } else if (InterlockedCompareExchange(&search->urgent, 0, 0)) {
        search->next_start = now + 30000;
    } else {
        search->next_start = now + 300000 + (uint64_t)(random_u32() % 600000);
    }
}

static void search_step(DhtSearch *search)
{
    uint64_t now = now_ms();
    if (!search->active) {
        if (now >= search->next_start) {
            search_begin(search);
        } else if (InterlockedCompareExchange(&search->urgent, 0, 0) && search->next_start > now + 30000) {
            search->next_start = now + 30000;
        }
        if (!search->active) {
            return;
        }
    }
    InterlockedExchange(&search->last_contacted, search->contacted);
    int in_flight = 0;
    int pending_work = 0;
    for (int i = 0; i < search->cand_count; i++) {
        DhtCandidate *candidate = &search->cand[i];
        if (candidate->queried && !candidate->replied && !candidate->failed) {
            if (now - candidate->sent_at > DHT_QUERY_TIMEOUT_MS) {
                candidate->failed = 1;
                for (int n = 0; n < g.table_count; n++) {
                    if (tor_addr_equal(&g.table[n].addr, &candidate->addr)) {
                        g.table[n].fails++;
                    }
                }
            } else {
                in_flight++;
            }
        }
    }
    int considered = 0;
    for (int i = 0; i < search->cand_count && considered < DHT_CLOSEST_KEEP + DHT_ALPHA; i++) {
        DhtCandidate *candidate = &search->cand[i];
        if (candidate->failed) {
            continue;
        }
        considered++;
        if (!candidate->queried) {
            if (in_flight < DHT_ALPHA) {
                send_get_peers(search, candidate);
                in_flight++;
            }
            pending_work++;
        }
    }
    int timed_out = now - search->started_at > DHT_LOOKUP_TIMEOUT_MS;
    if (timed_out || (in_flight == 0 && pending_work == 0)) {
        search_finish(search);
    }
}

/* -------------------------------------------------------------- bootstrap */

static void add_bootstrap(const TorAddr *addr)
{
    for (int i = 0; i < g.bootstrap_count; i++) {
        if (tor_addr_equal(&g.bootstrap[i], addr)) {
            return;
        }
    }
    if (g.bootstrap_count < DHT_BOOTSTRAP_MAX) {
        g.bootstrap[g.bootstrap_count++] = *addr;
    }
}

static DWORD WINAPI resolver_thread(LPVOID parameter)
{
    static const char *hosts[] = {
        "router.bittorrent.com:6881", "dht.transmissionbt.com:6881", "router.utorrent.com:6881",
        "dht.libtorrent.org:25401",
    };
    for (size_t i = 0; i < sizeof(hosts) / sizeof(hosts[0]); i++) {
        TorAddr address;
        if (InterlockedCompareExchange(&g.stop, 0, 0)) {
            break;
        }
        if (tor_parse_host_port(hosts[i], &address)) {
            EnterCriticalSection(&g.lock);
            add_bootstrap(&address);
            LeaveCriticalSection(&g.lock);
        }
    }
    InterlockedExchange(&g.resolver_running, 0);
    return 0;
}

static void start_resolver(void)
{
    if (InterlockedCompareExchange(&g.resolver_running, 1, 0) == 0) {
        HANDLE handle = CreateThread(NULL, 256 * 1024, resolver_thread, NULL, 0, NULL);
        if (handle != NULL) {
            CloseHandle(handle);
        } else {
            InterlockedExchange(&g.resolver_running, 0);
        }
        g.last_resolve = now_ms();
    }
}

static void load_cache(void)
{
    if (g.loopback || g.cache_loaded || g.state_dir[0] == 0) {
        return;
    }
    g.cache_loaded = 1;
    wchar_t path[TOR_PATH_LEN];
    tor_wformat(path, TOR_PATH_LEN, L"%ls\\dht-nodes.dat", g.state_dir);
    size_t size = 0;
    uint8_t *data = tor_read_file(path, DHT_CACHE_MAX * 26 + 64, &size);
    if (data == NULL) {
        return;
    }
    for (size_t offset = 0; offset + 26 <= size; offset += 26) {
        TorAddr address;
        memcpy(&address.ip, data + offset + 20, 4);
        address.port = (uint16_t)((data[offset + 24] << 8) | data[offset + 25]);
        if (tor_addr_usable(&address)) {
            table_touch(data + offset, &address, 0);
            add_bootstrap(&address);
        }
    }
    free(data);
}

static void save_cache(void)
{
    if (g.loopback || g.state_dir[0] == 0) {
        return;
    }
    uint8_t *data = (uint8_t *)malloc(DHT_CACHE_MAX * 26);
    if (data == NULL) {
        return;
    }
    size_t used = 0;
    int saved = 0;
    for (int i = 0; i < g.table_count && saved < DHT_CACHE_MAX; i++) {
        if (g.table[i].good && g.table[i].fails == 0) {
            memcpy(data + used, g.table[i].id, 20);
            memcpy(data + used + 20, &g.table[i].addr.ip, 4);
            data[used + 24] = (uint8_t)(g.table[i].addr.port >> 8);
            data[used + 25] = (uint8_t)g.table[i].addr.port;
            used += 26;
            saved++;
        }
    }
    if (used > 0) {
        wchar_t path[TOR_PATH_LEN];
        tor_wformat(path, TOR_PATH_LEN, L"%ls\\dht-nodes.dat", g.state_dir);
        tor_write_file_atomic(path, data, used);
    }
    free(data);
}

/* ----------------------------------------------------------------- thread */

static DWORD WINAPI dht_thread(LPVOID parameter)
{
    uint8_t buffer[2048];
    uint64_t last_maintenance = 0;
    while (!InterlockedCompareExchange(&g.stop, 0, 0)) {
        fd_set readable;
        FD_ZERO(&readable);
        FD_SET(g.socket_handle, &readable);
        struct timeval timeout;
        timeout.tv_sec = 0;
        timeout.tv_usec = 100000;
        int ready = select(0, &readable, NULL, NULL, &timeout);
        EnterCriticalSection(&g.lock);
        if (ready > 0) {
            for (int burst = 0; burst < 64; burst++) {
                struct sockaddr_in source;
                int source_length = sizeof(source);
                int got = recvfrom(g.socket_handle, (char *)buffer, sizeof(buffer), 0, (struct sockaddr *)&source, &source_length);
                if (got <= 0) {
                    break;
                }
                handle_packet(buffer, (size_t)got, &source);
            }
        }
        uint64_t now = now_ms();
        if (g.bootstrap_unsent < g.bootstrap_count) {
            for (; g.bootstrap_unsent < g.bootstrap_count; g.bootstrap_unsent++) {
                send_find_node(&g.bootstrap[g.bootstrap_unsent], g.self_id, NULL, 2);
            }
        }
        for (DhtSearch *search = g.searches; search != NULL; search = search->next) {
            search_step(search);
        }
        if (now - last_maintenance > 5000) {
            last_maintenance = now;
            for (int i = 0; i < DHT_PENDING_MAX; i++) {
                if (g.pending[i].transaction != 0 && now - g.pending[i].sent_at > 30000) {
                    g.pending[i].transaction = 0;
                }
            }
            if (!g.loopback && g.table_count < 4 && now - g.last_resolve > 120000) {
                g.bootstrap_unsent = 0;         /* ask the bootstrap hosts again */
                start_resolver();
            }
        }
        LeaveCriticalSection(&g.lock);
    }
    return 0;
}

/* -------------------------------------------------------------------- API */

static INIT_ONCE lock_once = INIT_ONCE_STATIC_INIT;

static BOOL CALLBACK init_lock(PINIT_ONCE once, PVOID parameter, PVOID *context)
{
    InitializeCriticalSection(&g.lock);
    g.initialised = 1;
    return TRUE;
}

int dht_start(int loopback)
{
    /* Several sessions start their workers at the same time: the lock must be created exactly once. */
    InitOnceExecuteOnce(&lock_once, init_lock, NULL, NULL);
    EnterCriticalSection(&g.lock);
    if (g.running) {
        LeaveCriticalSection(&g.lock);
        return 1;
    }
    g.loopback = loopback;
    g.socket_handle = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
    if (g.socket_handle == INVALID_SOCKET) {
        LeaveCriticalSection(&g.lock);
        return 0;
    }
    DWORD bytes_returned = 0;
    BOOL behaviour = FALSE;
    WSAIoctl(g.socket_handle, _WSAIOW(IOC_VENDOR, 12), &behaviour, sizeof(behaviour), NULL, 0, &bytes_returned, NULL, NULL);
    u_long nonblocking = 1;
    ioctlsocket(g.socket_handle, FIONBIO, &nonblocking);       /* the receive loop drains datagrams until it would block */
    struct sockaddr_in local;
    memset(&local, 0, sizeof(local));
    local.sin_family = AF_INET;
    local.sin_addr.s_addr = htonl(loopback ? INADDR_LOOPBACK : INADDR_ANY);
    local.sin_port = 0;
    if (bind(g.socket_handle, (struct sockaddr *)&local, sizeof(local)) != 0) {
        closesocket(g.socket_handle);
        g.socket_handle = INVALID_SOCKET;
        LeaveCriticalSection(&g.lock);
        return 0;
    }
    int local_length = sizeof(local);
    getsockname(g.socket_handle, (struct sockaddr *)&local, &local_length);
    g.port = ntohs(local.sin_port);
    random_bytes(g.self_id, 20);
    random_bytes(g.secret, 8);
    g.table_count = 0;
    g.bootstrap_count = 0;
    g.bootstrap_unsent = 0;
    g.cache_loaded = 0;
    memset(g.pending, 0, sizeof(g.pending));
    InterlockedExchange(&g.stop, 0);
    char override_text[128];
    DWORD override_length = GetEnvironmentVariableA("DELTA_TOR_DHT_NODE", override_text, sizeof(override_text));
    if (override_length > 0 && override_length < sizeof(override_text)) {
        TorAddr address;
        if (tor_parse_host_port(override_text, &address)) {
            add_bootstrap(&address);
        }
    }
    if (!loopback) {
        start_resolver();
    }
    g.thread = CreateThread(NULL, 256 * 1024, dht_thread, NULL, 0, NULL);
    if (g.thread == NULL) {
        closesocket(g.socket_handle);
        g.socket_handle = INVALID_SOCKET;
        LeaveCriticalSection(&g.lock);
        return 0;
    }
    g.running = 1;
    LeaveCriticalSection(&g.lock);
    return 1;
}

void dht_stop(void)
{
    if (!g.initialised || !g.running) {
        return;
    }
    InterlockedExchange(&g.stop, 1);
    WaitForSingleObject(g.thread, 5000);
    CloseHandle(g.thread);
    g.thread = NULL;
    /* The resolver thread only touches g under the lock and exits on g.stop; give it a moment. */
    for (int i = 0; i < 50 && InterlockedCompareExchange(&g.resolver_running, 0, 0); i++) {
        Sleep(100);
    }
    EnterCriticalSection(&g.lock);
    save_cache();
    closesocket(g.socket_handle);
    g.socket_handle = INVALID_SOCKET;
    g.running = 0;
    DhtSearch *search = g.searches;
    while (search != NULL) {
        DhtSearch *next = search->next;
        free(search);
        search = next;
    }
    g.searches = NULL;
    LeaveCriticalSection(&g.lock);
}

void dht_set_state_dir(const wchar_t *state_dir)
{
    if (!g.initialised) {
        return;
    }
    EnterCriticalSection(&g.lock);
    if (g.state_dir[0] == 0 && state_dir != NULL) {
        tor_wcslcpy(g.state_dir, TOR_PATH_LEN, state_dir);
        load_cache();
    }
    LeaveCriticalSection(&g.lock);
}

uint16_t dht_udp_port(void)
{
    return g.running ? g.port : 0;
}

DhtSearch *dht_search_add(const uint8_t info_hash[20], int announce_port, DhtPeerSink sink, void *context)
{
    if (!g.initialised || !g.running) {
        return NULL;
    }
    DhtSearch *search = (DhtSearch *)calloc(1, sizeof(DhtSearch));
    if (search == NULL) {
        return NULL;
    }
    memcpy(search->hash, info_hash, 20);
    search->announce_port = announce_port;
    search->sink = sink;
    search->context = context;
    search->next_start = now_ms() + 500;
    EnterCriticalSection(&g.lock);
    search->next = g.searches;
    g.searches = search;
    LeaveCriticalSection(&g.lock);
    return search;
}

void dht_search_remove(DhtSearch *search)
{
    if (search == NULL || !g.initialised) {
        return;
    }
    EnterCriticalSection(&g.lock);
    DhtSearch **link = &g.searches;
    while (*link != NULL && *link != search) {
        link = &(*link)->next;
    }
    if (*link == search) {
        *link = search->next;
        for (int i = 0; i < DHT_PENDING_MAX; i++) {
            if (g.pending[i].search == search) {
                g.pending[i].transaction = 0;
                g.pending[i].search = NULL;
            }
        }
        free(search);
    }
    LeaveCriticalSection(&g.lock);
}

void dht_search_urgent(DhtSearch *search, int urgent)
{
    if (search != NULL) {
        InterlockedExchange(&search->urgent, urgent ? 1 : 0);
    }
}

int dht_search_nodes(DhtSearch *search)
{
    return search == NULL ? 0 : (int)InterlockedCompareExchange(&search->last_contacted, 0, 0);
}
