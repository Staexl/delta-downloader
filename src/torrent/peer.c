/* Peer connections: socket I/O, wire protocol state machine, piece picker, requesting, uploading, choking. */
#include "session.h"

#define CONNECT_TIMEOUT_MS 8000
#define HANDSHAKE_TIMEOUT_MS 10000
#define KEEPALIVE_MS 100000
#define SILENCE_LIMIT_MS 150000
#define SNUB_MS 30000
#define MAX_IN_BUFFER (2u * 1024u * 1024u)
#define MAX_OUT_BUFFER (8u * 1024u * 1024u)
#define RECV_CHUNK 65536
#define UNCHOKE_SLOTS 3

static void process_input(TorSession *session, Peer *peer, uint64_t now);

static int bit_get(const uint8_t *bits, uint32_t index)
{
    return (bits[index >> 3] >> (7 - (index & 7))) & 1;
}

static void bit_set(uint8_t *bits, uint32_t index)
{
    bits[index >> 3] |= (uint8_t)(0x80u >> (index & 7));
}

static uint32_t read_u32(const uint8_t *bytes)
{
    return ((uint32_t)bytes[0] << 24) | ((uint32_t)bytes[1] << 16) | ((uint32_t)bytes[2] << 8) | (uint32_t)bytes[3];
}

static void write_u32(uint8_t *bytes, uint32_t value)
{
    bytes[0] = (uint8_t)(value >> 24);
    bytes[1] = (uint8_t)(value >> 16);
    bytes[2] = (uint8_t)(value >> 8);
    bytes[3] = (uint8_t)value;
}

int session_take_download(TorSession *session, int wanted)
{
    if (session->host.take_download == NULL) {
        return wanted;
    }
    int granted = session->host.take_download(session->host.context, wanted);
    if (granted < 0) {
        granted = 0;
    }
    return granted > wanted ? wanted : granted;
}

int session_take_upload(TorSession *session, int wanted)
{
    if (session->host.take_upload == NULL) {
        return wanted;
    }
    int granted = session->host.take_upload(session->host.context, wanted);
    if (granted < 0) {
        granted = 0;
    }
    return granted > wanted ? wanted : granted;
}

/* ------------------------------------------------------------ known peers */

static int is_banned(const TorSession *session, uint32_t ip)
{
    for (int i = 0; i < session->banned_count; i++) {
        if (session->banned[i] == ip) {
            return 1;
        }
    }
    return 0;
}

int known_add(TorSession *session, const TorAddr *addr, int sticky)
{
    if (!sticky && !tor_addr_usable(addr)) {
        return 0;
    }
    if (addr->port == 0 || is_banned(session, addr->ip)) {
        return 0;
    }
    if (addr->port == session->bound_port && session->bound_port != 0) {
        const uint8_t *octets = (const uint8_t *)&addr->ip;
        if (octets[0] == 127) {
            return 0;                       /* ourselves */
        }
    }
    for (int i = 0; i < session->known_count; i++) {
        if (tor_addr_equal(&session->known[i].addr, addr)) {
            if (sticky) {
                session->known[i].sticky = 1;
            }
            return 0;
        }
    }
    if (session->known_count >= MAX_KNOWN_PEERS) {
        /* Table full: recycle an address that failed repeatedly, otherwise junk from a tracker, DHT node or PEX peer
         * would block real peers for the rest of the session. */
        for (int i = 0; i < session->known_count; i++) {
            Known *dead = &session->known[i];
            if (!dead->connected && !dead->sticky && dead->fails >= 8) {
                memset(dead, 0, sizeof(*dead));
                dead->addr = *addr;
                dead->sticky = sticky;
                return 1;
            }
        }
        return 0;
    }
    Known *entry = &session->known[session->known_count++];
    memset(entry, 0, sizeof(*entry));
    entry->addr = *addr;
    entry->sticky = sticky;
    return 1;
}

static Known *known_find(TorSession *session, const TorAddr *addr)
{
    for (int i = 0; i < session->known_count; i++) {
        if (tor_addr_equal(&session->known[i].addr, addr)) {
            return &session->known[i];
        }
    }
    return NULL;
}

void session_add_pex_peers(TorSession *session, const uint8_t *data, size_t length)
{
    if (session->is_private) {
        return;
    }
    TorAddr found[64];
    int count = tor_parse_compact_peers(data, length, found, 64);
    for (int i = 0; i < count; i++) {
        known_add(session, &found[i], 0);
    }
}

/* ----------------------------------------------------------- active pieces */

static ActivePiece *active_add(TorSession *session, uint32_t index)
{
    uint32_t size = geometry_piece_size(&session->geometry, index);
    uint32_t blocks = (size + BLOCK_SIZE - 1) / BLOCK_SIZE;
    ActivePiece *piece = (ActivePiece *)calloc(1, sizeof(ActivePiece));
    if (piece == NULL) {
        return NULL;
    }
    piece->state = (uint8_t *)calloc(blocks, 1);
    piece->requests = (uint8_t *)calloc(blocks, 1);
    if (piece->state == NULL || piece->requests == NULL) {
        free(piece->state);
        free(piece->requests);
        free(piece);
        return NULL;
    }
    if (session->active_count == session->active_capacity) {
        int capacity = session->active_capacity == 0 ? 32 : session->active_capacity * 2;
        ActivePiece **grown = (ActivePiece **)realloc(session->active_list, (size_t)capacity * sizeof(ActivePiece *));
        if (grown == NULL) {
            free(piece->state);
            free(piece->requests);
            free(piece);
            return NULL;
        }
        session->active_list = grown;
        session->active_capacity = capacity;
    }
    piece->index = index;
    piece->block_count = blocks;
    piece->list_index = session->active_count;
    session->active_list[session->active_count++] = piece;
    session->active_map[index] = piece;
    return piece;
}

static void active_remove(TorSession *session, ActivePiece *piece)
{
    int slot = piece->list_index;
    ActivePiece *last = session->active_list[session->active_count - 1];
    session->active_list[slot] = last;
    last->list_index = slot;
    session->active_count--;
    session->active_map[piece->index] = NULL;
    free(piece->state);
    free(piece->requests);
    free(piece);
}

void active_free_all(TorSession *session)
{
    while (session->active_count > 0) {
        active_remove(session, session->active_list[session->active_count - 1]);
    }
    free(session->active_list);
    session->active_list = NULL;
    session->active_capacity = 0;
}

/* ----------------------------------------------------------- peer plumbing */

static Peer *peer_alloc(void)
{
    Peer *peer = (Peer *)calloc(1, sizeof(Peer));
    if (peer == NULL) {
        return NULL;
    }
    peer->socket_handle = INVALID_SOCKET;
    peer->am_choking = 1;
    peer->peer_choking = 1;
    peer->metadata_request_piece = -1;
    peer->reqq = 250;
    return peer;
}

static int out_reserve(Peer *peer, size_t extra)
{
    if (peer->out_off > 0 && peer->out_off == peer->out_len) {
        peer->out_off = 0;
        peer->out_len = 0;
    }
    if (peer->out_len + extra <= peer->out_cap) {
        return 1;
    }
    if (peer->out_off > 0) {
        memmove(peer->out, peer->out + peer->out_off, peer->out_len - peer->out_off);
        peer->out_len -= peer->out_off;
        peer->out_off = 0;
        if (peer->out_len + extra <= peer->out_cap) {
            return 1;
        }
    }
    size_t needed = peer->out_len + extra;
    if (needed > MAX_OUT_BUFFER) {
        return 0;
    }
    size_t capacity = peer->out_cap == 0 ? 4096 : peer->out_cap;
    while (capacity < needed) {
        capacity *= 2;
    }
    uint8_t *grown = (uint8_t *)realloc(peer->out, capacity);
    if (grown == NULL) {
        return 0;
    }
    peer->out = grown;
    peer->out_cap = capacity;
    return 1;
}

static void out_append(Peer *peer, const void *data, size_t length)
{
    if (peer->dead) {
        return;
    }
    if (!out_reserve(peer, length)) {
        peer->dead = 1;
        return;
    }
    memcpy(peer->out + peer->out_len, data, length);
    peer->out_len += length;
}

void peer_send_message(Peer *peer, int id, const uint8_t *payload, size_t length)
{
    uint8_t header[5];
    write_u32(header, (uint32_t)(length + 1));
    header[4] = (uint8_t)id;
    if (!out_reserve(peer, 5 + length)) {
        peer->dead = 1;
        return;
    }
    out_append(peer, header, 5);
    if (length > 0) {
        out_append(peer, payload, length);
    }
}

void peer_send_ext(Peer *peer, int ext_id, const uint8_t *payload, size_t length)
{
    uint8_t header[6];
    write_u32(header, (uint32_t)(length + 2));
    header[4] = PM_EXTENDED;
    header[5] = (uint8_t)ext_id;
    if (!out_reserve(peer, 6 + length)) {
        peer->dead = 1;
        return;
    }
    out_append(peer, header, 6);
    out_append(peer, payload, length);
}

void peer_drop(TorSession *session, Peer *peer)
{
    peer->dead = 1;
}

static void send_handshake(TorSession *session, Peer *peer)
{
    uint8_t handshake[68];
    memset(handshake, 0, sizeof(handshake));
    handshake[0] = 19;
    memcpy(handshake + 1, "BitTorrent protocol", 19);
    handshake[25] |= 0x10;                       /* extension protocol */
    if (!session->is_private && dht_udp_port() != 0) {
        handshake[27] |= 0x01;                   /* DHT */
    }
    memcpy(handshake + 28, session->info_hash, 20);
    memcpy(handshake + 48, session->peer_id, 20);
    out_append(peer, handshake, sizeof(handshake));
}

static void allocate_peer_bits(TorSession *session, Peer *peer)
{
    if (peer->has == NULL && session->have_meta) {
        peer->has = (uint8_t *)calloc(((size_t)session->geometry.piece_count + 7) / 8 + 1, 1);
        if (peer->has == NULL) {
            peer->dead = 1;
        }
    }
}

static int add_peer_to_list(TorSession *session, Peer *peer)
{
    if (session->peer_count == session->peer_capacity) {
        int capacity = session->peer_capacity == 0 ? 64 : session->peer_capacity * 2;
        Peer **grown = (Peer **)realloc(session->peers, (size_t)capacity * sizeof(Peer *));
        if (grown == NULL) {
            return 0;
        }
        session->peers = grown;
        session->peer_capacity = capacity;
    }
    session->peers[session->peer_count++] = peer;
    return 1;
}

static void connect_to(TorSession *session, Known *known, uint64_t now)
{
    SOCKET handle = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    if (handle == INVALID_SOCKET) {
        known->fails++;
        known->next_try = now + 30000;
        return;
    }
    u_long nonblocking = 1;
    ioctlsocket(handle, FIONBIO, &nonblocking);
    struct sockaddr_in remote;
    memset(&remote, 0, sizeof(remote));
    remote.sin_family = AF_INET;
    remote.sin_addr.s_addr = known->addr.ip;
    remote.sin_port = htons(known->addr.port);
    int result = connect(handle, (struct sockaddr *)&remote, sizeof(remote));
    if (result != 0 && WSAGetLastError() != WSAEWOULDBLOCK) {
        closesocket(handle);
        known->fails++;
        known->next_try = now + (known->sticky ? 2000 : 30000);
        return;
    }
    Peer *peer = peer_alloc();
    if (peer == NULL || !add_peer_to_list(session, peer)) {
        free(peer);
        closesocket(handle);
        return;
    }
    peer->socket_handle = handle;
    peer->addr = known->addr;
    peer->stage = PS_CONNECTING;
    peer->created_at = now;
    peer->last_recv = now;
    peer->last_send = now;
    peer->uid = ++session->next_uid;
    peer->window_start = now;
    allocate_peer_bits(session, peer);
    known->connected = 1;
}

void peers_add_incoming(TorSession *session, SOCKET handle, const TorAddr *addr, const uint8_t handshake[68])
{
    uint64_t now = now_ms();
    int ready_or_connecting = session->peer_count;
    int same_address = 0;
    for (int i = 0; i < session->peer_count; i++) {
        if (!session->peers[i]->dead && session->peers[i]->addr.ip == addr->ip) {
            same_address++;
        }
    }
    if (is_banned(session, addr->ip) || ready_or_connecting >= session->max_peers + 10 || same_address >= MAX_PEERS_PER_ADDRESS) {
        closesocket(handle);                    /* one address must not be able to occupy every connection slot */
        return;
    }
    Peer *peer = peer_alloc();
    if (peer == NULL || !add_peer_to_list(session, peer)) {
        free(peer);
        closesocket(handle);
        return;
    }
    peer->socket_handle = handle;
    peer->addr = *addr;
    peer->incoming = 1;
    peer->stage = PS_HANDSHAKE;
    peer->created_at = now;
    peer->last_recv = now;
    peer->last_send = now;
    peer->uid = ++session->next_uid;
    peer->window_start = now;
    allocate_peer_bits(session, peer);
    peer->in = (uint8_t *)malloc(4096);
    if (peer->in == NULL) {
        peer->dead = 1;
        return;
    }
    peer->in_cap = 4096;
    memcpy(peer->in, handshake, 68);
    peer->in_len = 68;
    process_input(session, peer, now);
}

static void unrequest_block(TorSession *session, uint32_t piece, uint32_t begin)
{
    ActivePiece *active = session->active_map[piece];
    if (active == NULL) {
        return;
    }
    uint32_t block = begin / BLOCK_SIZE;
    if (block >= active->block_count) {
        return;
    }
    if (active->requests[block] > 0) {
        active->requests[block]--;
    }
    if (active->requests[block] == 0 && active->state[block] == 1) {
        active->state[block] = 0;
    }
}

static void remove_request(TorSession *session, Peer *peer, int slot, int unrequest)
{
    if (unrequest && !peer->reqs[slot].released) {
        unrequest_block(session, peer->reqs[slot].piece, peer->reqs[slot].begin);
    }
    for (int i = slot + 1; i < peer->req_count; i++) {
        peer->reqs[i - 1] = peer->reqs[i];
    }
    peer->req_count--;
}

static void remove_all_requests(TorSession *session, Peer *peer)
{
    while (peer->req_count > 0) {
        remove_request(session, peer, peer->req_count - 1, 1);
    }
}

static void release_peer(TorSession *session, Peer *peer, uint64_t now)
{
    remove_all_requests(session, peer);
    if (peer->has != NULL && session->availability != NULL) {
        for (uint32_t i = 0; i < session->geometry.piece_count; i++) {
            if (bit_get(peer->has, i) && session->availability[i] > 0) {
                session->availability[i]--;
            }
        }
    }
    Known *known = known_find(session, &peer->addr);
    if (known != NULL && !peer->incoming) {
        known->connected = 0;
        if (peer->stage != PS_READY) {
            known->fails++;
        }
        if (known->sticky) {
            known->next_try = now + 2000;
        } else {
            int shift = known->fails < 5 ? known->fails : 5;
            uint64_t delay = 20000ull << shift;
            known->next_try = now + (delay > 900000 ? 900000 : delay);
        }
    }
    if (peer->socket_handle != INVALID_SOCKET) {
        closesocket(peer->socket_handle);
    }
    free(peer->in);
    free(peer->out);
    free(peer->has);
    free(peer->raw_bitfield);
    free(peer);
}

static void reap_dead_peers(TorSession *session, uint64_t now)
{
    int kept = 0;
    for (int i = 0; i < session->peer_count; i++) {
        Peer *peer = session->peers[i];
        if (peer->dead) {
            release_peer(session, peer, now);
        } else {
            session->peers[kept++] = peer;
        }
    }
    session->peer_count = kept;
}

void peers_free_all(TorSession *session)
{
    uint64_t now = now_ms();
    for (int i = 0; i < session->peer_count; i++) {
        session->peers[i]->dead = 1;
    }
    reap_dead_peers(session, now);
    free(session->peers);
    session->peers = NULL;
    session->peer_capacity = 0;
}

/* ------------------------------------------------------------ interest */

static int piece_needed(const TorSession *session, uint32_t piece)
{
    return session->piece_wanted[piece] && !session->have[piece];
}

static int peer_has_needed(const TorSession *session, const Peer *peer)
{
    if (peer->has == NULL || session->needed_pieces == 0) {
        return 0;
    }
    for (uint32_t i = 0; i < session->geometry.piece_count; i++) {
        if (piece_needed(session, i) && bit_get(peer->has, i)) {
            return 1;
        }
    }
    return 0;
}

static void set_interested(Peer *peer, int interested)
{
    if (peer->am_interested != interested) {
        peer->am_interested = interested;
        peer_send_message(peer, interested ? PM_INTERESTED : PM_NOT_INTERESTED, NULL, 0);
    }
}

static void refresh_interest(TorSession *session, Peer *peer, uint64_t now)
{
    peer->interest_dirty = 0;
    peer->interest_checked = now;
    set_interested(peer, peer_has_needed(session, peer));
}

/* ------------------------------------------------------- piece verification */

static void strike_address(TorSession *session, uint32_t ip)
{
    int slot = -1;
    for (int i = 0; i < session->strike_count; i++) {
        if (session->strikes[i].ip == ip) {
            slot = i;
        }
    }
    if (slot < 0) {
        if (session->strike_count >= MAX_STRIKES) {
            return;
        }
        slot = session->strike_count++;
        session->strikes[slot].ip = ip;
        session->strikes[slot].count = 0;
    }
    session->strikes[slot].count++;
    if (session->strikes[slot].count >= 2 && session->banned_count < MAX_BANNED && !is_banned(session, ip)) {
        session->banned[session->banned_count++] = ip;
        for (int i = 0; i < session->peer_count; i++) {
            if (session->peers[i]->addr.ip == ip) {
                session->peers[i]->dead = 1;
            }
        }
        session_set_warning(session, L"A peer that sent corrupt data was banned.");
    }
}

/* Drops outstanding requests for a piece that is finished or discarded. */
static void forget_piece_requests(TorSession *session, uint32_t piece, int send_cancel)
{
    for (int i = 0; i < session->peer_count; i++) {
        Peer *peer = session->peers[i];
        for (int r = peer->req_count - 1; r >= 0; r--) {
            if (peer->reqs[r].piece == piece) {
                if (send_cancel && !peer->dead && peer->stage == PS_READY) {
                    uint8_t payload[12];
                    write_u32(payload, peer->reqs[r].piece);
                    write_u32(payload + 4, peer->reqs[r].begin);
                    write_u32(payload + 8, peer->reqs[r].length);
                    peer_send_message(peer, PM_CANCEL, payload, 12);
                }
                remove_request(session, peer, r, 0);
            }
        }
    }
}

void peers_send_have(TorSession *session, uint32_t piece)
{
    uint8_t payload[4];
    write_u32(payload, piece);
    for (int i = 0; i < session->peer_count; i++) {
        Peer *peer = session->peers[i];
        if (peer->stage == PS_READY && !peer->dead) {
            peer_send_message(peer, PM_HAVE, payload, 4);
        }
    }
}

static void verify_piece(TorSession *session, ActivePiece *active)
{
    uint32_t index = active->index;
    uint32_t size = geometry_piece_size(&session->geometry, index);
    uint8_t *data = (uint8_t *)malloc(size);
    int good = 0;
    if (data != NULL) {
        if (storage_read(session->storage, session_piece_offset(session, index), data, size)) {
            uint8_t digest[20];
            sha1_buffer(data, size, digest);
            good = memcmp(digest, session->meta.pieces + (size_t)index * 20, 20) == 0;
        }
        free(data);
    }
    if (good) {
        session->have[index] = 1;
        session->pieces_done++;
        if (session->piece_wanted[index] && session->needed_pieces > 0) {
            session->needed_pieces--;
        }
        forget_piece_requests(session, index, 1);
        active_remove(session, active);
        session_adjust_piece_files(session, index, 1);
        peers_send_have(session, index);
        session_after_piece_verified(session, index);
    } else {
        session->hash_failures++;
        if (active->contributor_count == 1 && !active->contributor_overflow) {
            strike_address(session, active->contributors[0]);
        }
        session_set_warning(session, L"A downloaded piece failed verification and will be fetched again.");
        forget_piece_requests(session, index, 1);
        active_remove(session, active);
    }
}

void peers_forget_wanted_change(TorSession *session)
{
    for (int i = session->active_count - 1; i >= 0; i--) {
        ActivePiece *active = session->active_list[i];
        if (!session->piece_wanted[active->index]) {
            forget_piece_requests(session, active->index, 1);
            active_remove(session, active);
        }
    }
    for (int i = 0; i < session->peer_count; i++) {
        session->peers[i]->interest_dirty = 1;
    }
}

static void note_contributor(ActivePiece *active, uint32_t ip)
{
    for (int i = 0; i < active->contributor_count; i++) {
        if (active->contributors[i] == ip) {
            return;
        }
    }
    if (active->contributor_count < 4) {
        active->contributors[active->contributor_count++] = ip;
    } else {
        active->contributor_overflow = 1;
    }
}

static void handle_piece(TorSession *session, Peer *peer, const PeerMsg *msg, uint64_t now)
{
    int slot = -1;
    for (int i = 0; i < peer->req_count; i++) {
        if (peer->reqs[i].piece == msg->index && peer->reqs[i].begin == msg->begin && peer->reqs[i].length == msg->length) {
            slot = i;
            break;
        }
    }
    if (slot < 0) {
        peer->unsolicited++;
        if (peer->unsolicited > 200) {
            peer->dead = 1;
        }
        return;
    }
    remove_request(session, peer, slot, 1);
    peer->last_block = now;
    peer->snubbed = 0;
    peer->window_down += msg->length;
    session->session_downloaded += msg->length;
    ActivePiece *active = session->active_map[msg->index];
    if (active == NULL || session->have[msg->index]) {
        return;
    }
    uint32_t block = msg->begin / BLOCK_SIZE;
    if (block >= active->block_count || active->state[block] == 2) {
        return;
    }
    wchar_t error[TOR_ERROR_LEN];
    error[0] = 0;
    if (!storage_write(session->storage, session_piece_offset(session, msg->index) + msg->begin, msg->data, msg->length,
                       error, TOR_ERROR_LEN)) {
        session_fail(session, error[0] != 0 ? error : L"Writing to disk failed.");
        return;
    }
    active->state[block] = 2;
    active->blocks_have++;
    note_contributor(active, peer->addr.ip);
    if (active->requests[block] > 0) {
        /* Endgame duplicates: cancel the same block on other peers. */
        for (int p = 0; p < session->peer_count; p++) {
            Peer *other = session->peers[p];
            if (other == peer) {
                continue;
            }
            for (int r = other->req_count - 1; r >= 0; r--) {
                if (other->reqs[r].piece == msg->index && other->reqs[r].begin == msg->begin) {
                    uint8_t payload[12];
                    write_u32(payload, msg->index);
                    write_u32(payload + 4, msg->begin);
                    write_u32(payload + 8, other->reqs[r].length);
                    peer_send_message(other, PM_CANCEL, payload, 12);
                    remove_request(session, other, r, 1);
                }
            }
        }
        active->requests[block] = 0;
    }
    if (active->blocks_have == active->block_count) {
        verify_piece(session, active);
    }
}

/* ------------------------------------------------------------- picking */

static int peer_has_request(const Peer *peer, uint32_t piece, uint32_t begin)
{
    for (int i = 0; i < peer->req_count; i++) {
        if (peer->reqs[i].piece == piece && peer->reqs[i].begin == begin) {
            return 1;
        }
    }
    return 0;
}

static int pick_block(TorSession *session, Peer *peer, ActivePiece **chosen_piece, uint32_t *chosen_block)
{
    /* 1. finish partially downloaded pieces first. */
    for (int i = 0; i < session->active_count; i++) {
        ActivePiece *active = session->active_list[i];
        if (!bit_get(peer->has, active->index)) {
            continue;
        }
        for (uint32_t b = 0; b < active->block_count; b++) {
            if (active->state[b] == 0) {
                *chosen_piece = active;
                *chosen_block = b;
                return 1;
            }
        }
    }
    /* 2. start a new piece: random for the first four, then rarest-first with random tie-break. */
    uint32_t count = session->geometry.piece_count;
    int64_t best = -1;
    if (session->pieces_done < 4) {
        uint32_t start = random_u32() % count;
        for (uint32_t k = 0; k < count; k++) {
            uint32_t i = (start + k) % count;
            if (piece_needed(session, i) && session->active_map[i] == NULL && bit_get(peer->has, i)) {
                best = i;
                break;
            }
        }
    } else {
        unsigned best_availability = 0xFFFFu;
        unsigned ties = 0;
        for (uint32_t i = 0; i < count; i++) {
            if (!piece_needed(session, i) || session->active_map[i] != NULL || !bit_get(peer->has, i)) {
                continue;
            }
            unsigned availability = session->availability[i];
            if (availability < best_availability) {
                best_availability = availability;
                best = i;
                ties = 1;
            } else if (availability == best_availability) {
                ties++;
                if (random_u32() % ties == 0) {
                    best = i;
                }
            }
        }
    }
    if (best >= 0) {
        ActivePiece *active = active_add(session, (uint32_t)best);
        if (active != NULL) {
            *chosen_piece = active;
            *chosen_block = 0;
            return 1;
        }
        return 0;
    }
    /* 3. endgame: every missing block is already requested; duplicate them on this peer. */
    for (int i = 0; i < session->active_count; i++) {
        ActivePiece *active = session->active_list[i];
        if (!bit_get(peer->has, active->index)) {
            continue;
        }
        for (uint32_t b = 0; b < active->block_count; b++) {
            if (active->state[b] == 1 && !peer_has_request(peer, active->index, b * BLOCK_SIZE)) {
                *chosen_piece = active;
                *chosen_block = b;
                return 1;
            }
        }
    }
    return 0;
}

static int target_depth(const Peer *peer)
{
    int depth = (int)(peer->down_rate * 2.0 / BLOCK_SIZE);
    if (depth < 4) {
        depth = 4;
    }
    if (depth > 64) {
        depth = 64;
    }
    if (depth > peer->reqq) {
        depth = peer->reqq;
    }
    return depth;
}

static void fill_requests(TorSession *session, Peer *peer, uint64_t now)
{
    if (!session->have_meta || peer->peer_choking || !peer->am_interested || peer->has == NULL || session->needed_pieces == 0) {
        return;
    }
    if (now < peer->no_pick_until) {
        return;
    }
    int live = 0;
    for (int i = 0; i < peer->req_count; i++) {
        if (!peer->reqs[i].released) {
            live++;
        }
    }
    int depth = peer->snubbed ? 1 : target_depth(peer);
    while (live < depth && peer->req_count < MAX_REQS_PER_PEER && !peer->dead) {
        ActivePiece *active = NULL;
        uint32_t block = 0;
        if (!pick_block(session, peer, &active, &block)) {
            peer->no_pick_until = now + 250;
            break;
        }
        uint32_t begin = block * BLOCK_SIZE;
        uint32_t piece_size = geometry_piece_size(&session->geometry, active->index);
        uint32_t length = piece_size - begin < BLOCK_SIZE ? piece_size - begin : BLOCK_SIZE;
        /* A block we asked this peer for earlier (released by the snub timer) is simply re-armed. */
        int reused = 0;
        for (int i = 0; i < peer->req_count; i++) {
            if (peer->reqs[i].released && peer->reqs[i].piece == active->index && peer->reqs[i].begin == begin) {
                peer->reqs[i].released = 0;
                peer->reqs[i].sent = now;
                reused = 1;
                break;
            }
        }
        active->state[block] = 1;
        if (active->requests[block] < 255) {
            active->requests[block]++;
        }
        live++;
        if (reused) {
            continue;
        }
        Req *request = &peer->reqs[peer->req_count++];
        request->piece = active->index;
        request->begin = begin;
        request->length = length;
        request->sent = now;
        request->released = 0;
        uint8_t payload[12];
        write_u32(payload, active->index);
        write_u32(payload + 4, begin);
        write_u32(payload + 8, length);
        peer_send_message(peer, PM_REQUEST, payload, 12);
    }
}

static void check_snub(TorSession *session, Peer *peer, uint64_t now)
{
    if (peer->req_count == 0 || peer->stage != PS_READY) {
        return;
    }
    uint64_t oldest = UINT64_MAX;
    for (int i = 0; i < peer->req_count; i++) {
        if (!peer->reqs[i].released && peer->reqs[i].sent < oldest) {
            oldest = peer->reqs[i].sent;
        }
    }
    if (oldest == UINT64_MAX || now - oldest < SNUB_MS || now - peer->last_block < SNUB_MS) {
        return;
    }
    peer->snubbed = 1;
    for (int i = 0; i < peer->req_count; i++) {
        if (!peer->reqs[i].released) {
            unrequest_block(session, peer->reqs[i].piece, peer->reqs[i].begin);
            peer->reqs[i].released = 1;
        }
    }
}

/* -------------------------------------------------------------- handshake */

static int handle_handshake(TorSession *session, Peer *peer, const uint8_t *data)
{
    if (data[0] != 19 || memcmp(data + 1, "BitTorrent protocol", 19) != 0) {
        return 0;
    }
    if (memcmp(data + 28, session->info_hash, 20) != 0) {
        return 0;
    }
    memcpy(peer->reserved, data + 20, 8);
    memcpy(peer->peer_id, data + 48, 20);
    if (memcmp(peer->peer_id, session->peer_id, 20) == 0) {
        return 0;                             /* connected to ourselves */
    }
    for (int i = 0; i < session->peer_count; i++) {
        Peer *other = session->peers[i];
        if (other != peer && !other->dead && other->stage == PS_READY && memcmp(other->peer_id, peer->peer_id, 20) == 0) {
            return 0;                         /* duplicate connection */
        }
    }
    peer->supports_ext = (peer->reserved[5] & 0x10) != 0;
    peer->supports_dht = (peer->reserved[7] & 0x01) != 0;
    peer_decode_client(peer->peer_id, peer->client, sizeof(peer->client));
    if (peer->incoming) {
        send_handshake(session, peer);
    }
    peer->stage = PS_READY;
    Known *known = known_find(session, &peer->addr);
    if (known != NULL && !peer->incoming) {
        known->fails = 0;
    }
    if (peer->supports_ext) {
        uint8_t payload[256];
        int length = session_ext_handshake_payload(session, payload, sizeof(payload));
        if (length > 0) {
            peer_send_ext(peer, 0, payload, (size_t)length);
        }
    }
    if (session->have_meta && session->pieces_done > 0) {
        size_t bytes = ((size_t)session->geometry.piece_count + 7) / 8;
        uint8_t *bits = (uint8_t *)calloc(bytes, 1);
        if (bits == NULL) {
            return 0;
        }
        for (uint32_t i = 0; i < session->geometry.piece_count; i++) {
            if (session->have[i]) {
                bit_set(bits, i);
            }
        }
        peer_send_message(peer, PM_BITFIELD, bits, bytes);
        free(bits);
    }
    if (peer->supports_dht && dht_udp_port() != 0 && !session->is_private) {
        uint8_t payload[2];
        uint16_t port = dht_udp_port();
        payload[0] = (uint8_t)(port >> 8);
        payload[1] = (uint8_t)port;
        peer_send_message(peer, PM_PORT, payload, 2);
    }
    return 1;
}

/* -------------------------------------------------------------- messages */

static void apply_bitfield_bits(TorSession *session, Peer *peer, const uint8_t *bits)
{
    for (uint32_t i = 0; i < session->geometry.piece_count; i++) {
        if (bit_get(bits, i) && !bit_get(peer->has, i)) {
            bit_set(peer->has, i);
            peer->has_count++;
            if (session->availability[i] < 0xFFFF) {
                session->availability[i]++;
            }
        }
    }
    peer->interest_dirty = 1;
}

static void handle_extended(TorSession *session, Peer *peer, const PeerMsg *msg)
{
    if (msg->ext_id == 0) {
        ExtHandshake handshake;
        if (!peer_parse_ext_handshake(msg->data, msg->data_length, &handshake)) {
            return;
        }
        peer->ext_handshake_seen = 1;
        peer->ext_metadata_id = handshake.ut_metadata_id;
        peer->ext_pex_id = handshake.ut_pex_id;
        if (handshake.reqq > 0) {
            peer->reqq = handshake.reqq;
        }
        if (handshake.client[0] != 0) {
            tor_strlcpy(peer->client, sizeof(peer->client), handshake.client);
        }
        peer->listen_port = handshake.listen_port;
        if (handshake.metadata_size > 0 && handshake.metadata_size <= (int64_t)TOR_MAX_METADATA && handshake.ut_metadata_id > 0) {
            peer->metadata_size = handshake.metadata_size;
            session_note_metadata_size(session, handshake.metadata_size);
        }
    } else if (msg->ext_id == OUR_UT_METADATA) {
        MetadataMsg metadata;
        if (!peer_parse_metadata_msg(msg->data, msg->data_length, &metadata)) {
            return;
        }
        if (metadata.msg_type == 0) {
            session_serve_metadata(session, peer, &metadata);
        } else {
            session_on_metadata_message(session, peer, &metadata);
        }
    } else if (msg->ext_id == OUR_UT_PEX) {
        BeNode root;
        size_t consumed = 0;
        if (msg->data_length <= MAX_PEX_BYTES && peer->pex_received < MAX_PEX_PEERS_PER_PEER &&
            be_decode(msg->data, msg->data_length, &root, &consumed)) {
            const BeNode *added = be_get_type(&root, "added", BE_STR);
            if (added != NULL) {
                size_t allowed = (size_t)(MAX_PEX_PEERS_PER_PEER - peer->pex_received) * 6;
                if (allowed > 64 * 6) {
                    allowed = 64 * 6;              /* session_add_pex_peers looks at 64 addresses per message */
                }
                size_t used = added->text_length < allowed ? added->text_length : allowed;
                session_add_pex_peers(session, added->text, used);
                peer->pex_received += (int)(used / 6);
            }
            be_release(&root);
        }
    }
}

static void handle_frame(TorSession *session, Peer *peer, const uint8_t *body, size_t length, uint64_t now)
{
    PeerMsg msg;
    const Geometry *geometry = session->have_meta ? &session->geometry : NULL;
    if (!peer_msg_parse(body, length, geometry, &msg)) {
        peer->dead = 1;
        return;
    }
    switch (msg.id) {
    case PM_CHOKE:
        peer->peer_choking = 1;
        remove_all_requests(session, peer);
        break;
    case PM_UNCHOKE:
        peer->peer_choking = 0;
        break;
    case PM_INTERESTED:
        peer->peer_interested = 1;
        break;
    case PM_NOT_INTERESTED:
        peer->peer_interested = 0;
        peer->up_count = 0;
        break;
    case PM_HAVE:
        if (!session->have_meta) {
            if (peer->pre_have_count < MAX_PRE_HAVES) {
                peer->pre_have[peer->pre_have_count++] = msg.index;
            }
        } else if (peer->has != NULL && !bit_get(peer->has, msg.index)) {
            bit_set(peer->has, msg.index);
            peer->has_count++;
            if (session->availability[msg.index] < 0xFFFF) {
                session->availability[msg.index]++;
            }
            if (piece_needed(session, msg.index) && !peer->am_interested) {
                set_interested(peer, 1);
            }
        }
        break;
    case PM_BITFIELD:
        if (!session->have_meta) {
            free(peer->raw_bitfield);
            peer->raw_bitfield = (uint8_t *)malloc(msg.data_length + 1);
            if (peer->raw_bitfield == NULL) {
                peer->dead = 1;
                break;
            }
            memcpy(peer->raw_bitfield, msg.data, msg.data_length);
            peer->raw_bitfield_len = msg.data_length;
        } else if (peer->has != NULL) {
            apply_bitfield_bits(session, peer, msg.data);
        }
        break;
    case PM_REQUEST:
        if (!session->have_meta || peer->am_choking || !session->have[msg.index]) {
            break;
        }
        if (peer->up_count < MAX_UPLOAD_QUEUE) {
            peer->up[peer->up_count].piece = msg.index;
            peer->up[peer->up_count].begin = msg.begin;
            peer->up[peer->up_count].length = msg.length;
            peer->up_count++;
        }
        break;
    case PM_CANCEL:
        for (int i = 0; i < peer->up_count; i++) {
            if (peer->up[i].piece == msg.index && peer->up[i].begin == msg.begin && peer->up[i].length == msg.length) {
                for (int j = i + 1; j < peer->up_count; j++) {
                    peer->up[j - 1] = peer->up[j];
                }
                peer->up_count--;
                break;
            }
        }
        break;
    case PM_PIECE:
        if (session->have_meta && session->storage != NULL) {
            handle_piece(session, peer, &msg, now);
        }
        break;
    case PM_EXTENDED:
        if (peer->supports_ext) {
            handle_extended(session, peer, &msg);
        }
        break;
    default:
        break;
    }
}

static void process_input(TorSession *session, Peer *peer, uint64_t now)
{
    size_t position = 0;
    while (!peer->dead) {
        size_t available = peer->in_len - position;
        if (peer->stage == PS_HANDSHAKE) {
            if (available < 68) {
                break;
            }
            if (!handle_handshake(session, peer, peer->in + position)) {
                peer->dead = 1;
                break;
            }
            position += 68;
            continue;
        }
        if (peer->stage != PS_READY || available < 4) {
            break;
        }
        uint32_t length = read_u32(peer->in + position);
        if (length > TOR_MAX_PEER_FRAME) {
            peer->dead = 1;
            break;
        }
        if (available - 4 < length) {
            break;                            /* wait for the rest of the frame */
        }
        handle_frame(session, peer, peer->in + position + 4, length, now);
        position += 4 + (size_t)length;
    }
    if (position > 0) {
        memmove(peer->in, peer->in + position, peer->in_len - position);
        peer->in_len -= position;
    }
}

/* Re-allocates the input buffer when process_input asked for more capacity. */
static int ensure_input_capacity(Peer *peer, size_t wanted_free)
{
    size_t needed = peer->in_len + wanted_free;
    if (needed > MAX_IN_BUFFER) {
        return 0;
    }
    if (peer->in != NULL && peer->in_cap >= needed) {
        return 1;
    }
    size_t capacity = peer->in_cap < 4096 ? 4096 : peer->in_cap;
    while (capacity < needed) {
        capacity *= 2;
    }
    uint8_t *grown = (uint8_t *)realloc(peer->in, capacity);
    if (grown == NULL) {
        return 0;
    }
    peer->in = grown;
    peer->in_cap = capacity;
    return 1;
}

void peers_on_metadata_ready(TorSession *session)
{
    for (int i = 0; i < session->peer_count; i++) {
        Peer *peer = session->peers[i];
        allocate_peer_bits(session, peer);
        if (peer->dead || peer->has == NULL) {
            continue;
        }
        if (peer->raw_bitfield != NULL) {
            size_t expected = ((size_t)session->geometry.piece_count + 7) / 8;
            int valid = peer->raw_bitfield_len == expected;
            if (valid && session->geometry.piece_count % 8 != 0) {
                unsigned spare = 0xFFu >> (session->geometry.piece_count % 8);
                valid = (peer->raw_bitfield[expected - 1] & spare) == 0;
            }
            if (!valid) {
                peer->dead = 1;
                continue;
            }
            apply_bitfield_bits(session, peer, peer->raw_bitfield);
            free(peer->raw_bitfield);
            peer->raw_bitfield = NULL;
        }
        for (int h = 0; h < peer->pre_have_count; h++) {
            uint32_t index = peer->pre_have[h];
            if (index < session->geometry.piece_count && !bit_get(peer->has, index)) {
                bit_set(peer->has, index);
                peer->has_count++;
                if (session->availability[index] < 0xFFFF) {
                    session->availability[index]++;
                }
            }
        }
        peer->pre_have_count = 0;
        peer->interest_dirty = 1;
    }
}

/* --------------------------------------------------------------- uploads */

static void serve_uploads(TorSession *session, Peer *peer)
{
    while (peer->up_count > 0 && !peer->dead && peer->out_len - peer->out_off < 192 * 1024) {
        UpReq request = peer->up[0];
        if (peer->am_choking || !session->have[request.piece]) {
            for (int j = 1; j < peer->up_count; j++) {
                peer->up[j - 1] = peer->up[j];
            }
            peer->up_count--;
            continue;
        }
        while (session->upload_credit < request.length) {
            int granted = session_take_upload(session, (int)(request.length - session->upload_credit));
            if (granted <= 0) {
                return;
            }
            session->upload_credit += (uint64_t)granted;
        }
        uint8_t *message = (uint8_t *)malloc(13 + (size_t)request.length);
        if (message == NULL) {
            peer->dead = 1;
            return;
        }
        write_u32(message, 9 + request.length);
        message[4] = PM_PIECE;
        write_u32(message + 5, request.piece);
        write_u32(message + 9, request.begin);
        if (!storage_read(session->storage, session_piece_offset(session, request.piece) + request.begin, message + 13, request.length)) {
            free(message);
            peer->dead = 1;
            return;
        }
        out_append(peer, message, 13 + (size_t)request.length);
        free(message);
        session->upload_credit -= request.length;
        session->session_uploaded += request.length;
        peer->window_up += request.length;
        for (int j = 1; j < peer->up_count; j++) {
            peer->up[j - 1] = peer->up[j];
        }
        peer->up_count--;
    }
}

/* -------------------------------------------------------------- choking */

static void set_choking(Peer *peer, int choke)
{
    if (peer->am_choking != choke) {
        peer->am_choking = choke;
        peer_send_message(peer, choke ? PM_CHOKE : PM_UNCHOKE, NULL, 0);
        if (choke) {
            peer->up_count = 0;
        }
    }
}

static void rechoke(TorSession *session, uint64_t now)
{
    Peer *candidates[1024];
    int count = 0;
    for (int i = 0; i < session->peer_count && count < 1024; i++) {
        Peer *peer = session->peers[i];
        if (peer->stage == PS_READY && !peer->dead && peer->peer_interested) {
            candidates[count++] = peer;
        }
    }
    int seeding = session->needed_pieces == 0;
    /* Simple selection sort of the best UNCHOKE_SLOTS by rate. */
    Peer *winners[UNCHOKE_SLOTS];
    int winner_count = 0;
    for (int slot = 0; slot < UNCHOKE_SLOTS && slot < count; slot++) {
        int best = -1;
        double best_rate = -1.0;
        for (int i = 0; i < count; i++) {
            int taken = 0;
            for (int w = 0; w < winner_count; w++) {
                if (winners[w] == candidates[i]) {
                    taken = 1;
                }
            }
            double rate = seeding ? candidates[i]->up_rate : candidates[i]->down_rate;
            if (!taken && rate > best_rate) {
                best_rate = rate;
                best = i;
            }
        }
        if (best >= 0) {
            winners[winner_count++] = candidates[best];
        }
    }
    if (now - session->last_optimistic > 30000 || session->last_optimistic == 0) {
        session->last_optimistic = now;
        for (int i = 0; i < count; i++) {
            candidates[i]->optimistic = 0;
        }
        int others = 0;
        for (int i = 0; i < count; i++) {
            int is_winner = 0;
            for (int w = 0; w < winner_count; w++) {
                if (winners[w] == candidates[i]) {
                    is_winner = 1;
                }
            }
            if (!is_winner) {
                others++;
            }
        }
        if (others > 0) {
            int pick = (int)(random_u32() % (uint32_t)others);
            for (int i = 0; i < count; i++) {
                int is_winner = 0;
                for (int w = 0; w < winner_count; w++) {
                    if (winners[w] == candidates[i]) {
                        is_winner = 1;
                    }
                }
                if (!is_winner && pick-- == 0) {
                    candidates[i]->optimistic = 1;
                    break;
                }
            }
        }
    }
    for (int i = 0; i < session->peer_count; i++) {
        Peer *peer = session->peers[i];
        if (peer->stage != PS_READY || peer->dead) {
            continue;
        }
        int keep = 0;
        for (int w = 0; w < winner_count; w++) {
            if (winners[w] == peer) {
                keep = 1;
            }
        }
        if (peer->optimistic && peer->peer_interested) {
            keep = 1;
        }
        set_choking(peer, keep ? 0 : 1);
    }
    session->last_choke = now;
}

static void quick_unchoke(TorSession *session)
{
    int unchoked = 0;
    for (int i = 0; i < session->peer_count; i++) {
        if (!session->peers[i]->am_choking && session->peers[i]->stage == PS_READY) {
            unchoked++;
        }
    }
    for (int i = 0; i < session->peer_count && unchoked < UNCHOKE_SLOTS + 1; i++) {
        Peer *peer = session->peers[i];
        if (peer->stage == PS_READY && !peer->dead && peer->peer_interested && peer->am_choking) {
            set_choking(peer, 0);
            unchoked++;
        }
    }
}

/* ------------------------------------------------------------------ I/O */

static void update_rates(TorSession *session, Peer *peer, uint64_t now)
{
    uint64_t elapsed = now - peer->window_start;
    if (elapsed >= 500) {
        double seconds = (double)elapsed / 1000.0;
        peer->down_rate = peer->down_rate * 0.6 + ((double)peer->window_down / seconds) * 0.4;
        peer->up_rate = peer->up_rate * 0.6 + ((double)peer->window_up / seconds) * 0.4;
        peer->window_down = 0;
        peer->window_up = 0;
        peer->window_start = now;
    }
}

static void flush_output(Peer *peer, uint64_t now)
{
    while (peer->out_off < peer->out_len && !peer->dead) {
        int chunk = (int)(peer->out_len - peer->out_off);
        int sent = send(peer->socket_handle, (const char *)peer->out + peer->out_off, chunk, 0);
        if (sent > 0) {
            peer->out_off += (size_t)sent;
            peer->last_send = now;
        } else {
            if (WSAGetLastError() != WSAEWOULDBLOCK) {
                peer->dead = 1;
            }
            break;
        }
    }
    if (peer->out_off == peer->out_len) {
        peer->out_off = 0;
        peer->out_len = 0;
    }
}

void peers_poll(TorSession *session, uint32_t timeout_ms)
{
    fd_set readable;
    fd_set writable;
    fd_set failed;
    FD_ZERO(&readable);
    FD_ZERO(&writable);
    FD_ZERO(&failed);
    int watched = 0;
    for (int i = 0; i < session->peer_count && watched < FD_SETSIZE - 4; i++) {
        Peer *peer = session->peers[i];
        if (peer->dead || peer->socket_handle == INVALID_SOCKET) {
            continue;
        }
        if (peer->stage == PS_CONNECTING) {
            FD_SET(peer->socket_handle, &writable);
            FD_SET(peer->socket_handle, &failed);
        } else {
            FD_SET(peer->socket_handle, &readable);
            if (peer->out_off < peer->out_len) {
                FD_SET(peer->socket_handle, &writable);
            }
        }
        watched++;
    }
    if (watched == 0) {
        Sleep(timeout_ms);
        return;
    }
    struct timeval timeout;
    timeout.tv_sec = 0;
    timeout.tv_usec = (long)timeout_ms * 1000;
    int ready = select(0, &readable, &writable, &failed, &timeout);
    if (ready <= 0) {
        return;
    }
    uint64_t now = now_ms();
    int throttled = 0;
    for (int i = 0; i < session->peer_count; i++) {
        Peer *peer = session->peers[i];
        if (peer->dead || peer->socket_handle == INVALID_SOCKET) {
            continue;
        }
        if (peer->stage == PS_CONNECTING) {
            if (FD_ISSET(peer->socket_handle, &failed)) {
                peer->dead = 1;
            } else if (FD_ISSET(peer->socket_handle, &writable)) {
                int error = 0;
                int error_length = sizeof(error);
                getsockopt(peer->socket_handle, SOL_SOCKET, SO_ERROR, (char *)&error, &error_length);
                if (error != 0) {
                    peer->dead = 1;
                } else {
                    peer->stage = PS_HANDSHAKE;
                    peer->last_recv = now;
                    send_handshake(session, peer);
                }
            }
            continue;
        }
        if (FD_ISSET(peer->socket_handle, &writable)) {
            flush_output(peer, now);
        }
        if (FD_ISSET(peer->socket_handle, &readable) && !peer->dead) {
            if (!ensure_input_capacity(peer, RECV_CHUNK)) {
                peer->dead = 1;
                continue;
            }
            int granted = session_take_download(session, RECV_CHUNK);
            if (granted <= 0) {
                throttled = 1;
                continue;
            }
            int got = recv(peer->socket_handle, (char *)peer->in + peer->in_len, granted, 0);
            if (got > 0) {
                peer->in_len += (size_t)got;
                peer->last_recv = now;
                process_input(session, peer, now);
            } else if (got == 0 || WSAGetLastError() != WSAEWOULDBLOCK) {
                peer->dead = 1;
            }
        }
    }
    if (throttled) {
        Sleep(10);
    }
}

/* ----------------------------------------------------------------- tick */

static int count_ready_and_connecting(const TorSession *session, int *connecting)
{
    int total = 0;
    *connecting = 0;
    for (int i = 0; i < session->peer_count; i++) {
        if (session->peers[i]->dead) {
            continue;
        }
        total++;
        if (session->peers[i]->stage == PS_CONNECTING) {
            (*connecting)++;
        }
    }
    return total;
}

int peers_count_ready(TorSession *session, int *seeds)
{
    int ready = 0;
    int seed_count = 0;
    for (int i = 0; i < session->peer_count; i++) {
        Peer *peer = session->peers[i];
        if (peer->stage == PS_READY && !peer->dead) {
            ready++;
            if (session->have_meta && peer->has_count >= (int)session->geometry.piece_count && session->geometry.piece_count > 0) {
                seed_count++;
            }
        }
    }
    if (seeds != NULL) {
        *seeds = seed_count;
    }
    return ready;
}

void peers_tick(TorSession *session, uint64_t now)
{
    int connecting = 0;
    for (int i = 0; i < session->peer_count; i++) {
        Peer *peer = session->peers[i];
        if (peer->dead) {
            continue;
        }
        update_rates(session, peer, now);
        if (peer->stage == PS_CONNECTING && now - peer->created_at > CONNECT_TIMEOUT_MS) {
            peer->dead = 1;
            continue;
        }
        if (peer->stage == PS_HANDSHAKE && now - peer->created_at > CONNECT_TIMEOUT_MS + HANDSHAKE_TIMEOUT_MS) {
            peer->dead = 1;
            continue;
        }
        if (peer->stage != PS_READY) {
            continue;
        }
        if (now - peer->last_recv > SILENCE_LIMIT_MS) {
            peer->dead = 1;
            continue;
        }
        if (now - peer->last_send > KEEPALIVE_MS) {
            uint8_t keepalive[4] = { 0, 0, 0, 0 };
            out_append(peer, keepalive, 4);
        }
        if (session->have_meta) {
            if (peer->interest_dirty && now - peer->interest_checked > 1000) {
                refresh_interest(session, peer, now);
            }
            check_snub(session, peer, now);
            fill_requests(session, peer, now);
            if (peer->peer_interested && peer->am_choking) {
                /* handled by quick_unchoke below */
            }
            serve_uploads(session, peer);
        } else if (peer->supports_ext && peer->ext_metadata_id > 0) {
            session_next_metadata_request(session, peer);
        }
        if (peer->out_off < peer->out_len) {
            flush_output(peer, now);
        }
    }
    quick_unchoke(session);
    if (now - session->last_choke >= 10000) {
        rechoke(session, now);
    }
    reap_dead_peers(session, now);

    /* Start new outgoing connections. */
    int total = count_ready_and_connecting(session, &connecting);
    int started = 0;
    if (session->known_count > 0) {
        for (int step = 0; step < session->known_count && total < session->max_peers && connecting < MAX_CONNECTING && started < 6; step++) {
            session->known_cursor = (session->known_cursor + 1) % session->known_count;
            Known *known = &session->known[session->known_cursor];
            if (known->connected || now < known->next_try || is_banned(session, known->addr.ip)) {
                continue;
            }
            if (!known->sticky && known->fails >= 8) {
                continue;
            }
            connect_to(session, known, now);
            total++;
            connecting++;
            started++;
        }
    }
}

void peers_publish(TorSession *session)
{
    EnterCriticalSection(&session->lock);
    int count = 0;
    for (int i = 0; i < session->peer_count && count < MAX_PUBLISHED_PEERS; i++) {
        Peer *peer = session->peers[i];
        if (peer->stage != PS_READY || peer->dead) {
            continue;
        }
        TorPeerInfo *info = &session->pub_peers[count++];
        memset(info, 0, sizeof(*info));
        tor_addr_to_string(&peer->addr, info->address, sizeof(info->address));
        tor_strlcpy(info->client, sizeof(info->client), peer->client);
        info->down_rate = peer->down_rate;
        info->up_rate = peer->up_rate;
        if (session->have_meta && session->geometry.piece_count > 0) {
            info->percent = (int)((uint64_t)peer->has_count * 100 / session->geometry.piece_count);
        }
        unsigned flags = 0;
        if (peer->peer_choking) {
            flags |= TOR_PEER_CHOKES_US;
        }
        if (peer->peer_interested) {
            flags |= TOR_PEER_INTERESTED;
        }
        if (peer->am_choking) {
            flags |= TOR_PEER_WE_CHOKE;
        }
        if (peer->am_interested) {
            flags |= TOR_PEER_WE_INTERESTED;
        }
        if (peer->incoming) {
            flags |= TOR_PEER_INCOMING;
        }
        if (session->have_meta && peer->has_count >= (int)session->geometry.piece_count) {
            flags |= TOR_PEER_SEED;
        }
        info->flags = flags;
    }
    session->pub_peer_count = count;
    LeaveCriticalSection(&session->lock);
}
