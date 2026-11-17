/* Peer wire message validation (BEP 3, 9, 10). Pure functions: no sockets, safe to fuzz. */
#include "tor_internal.h"

static uint32_t read_u32(const uint8_t *bytes)
{
    return ((uint32_t)bytes[0] << 24) | ((uint32_t)bytes[1] << 16) | ((uint32_t)bytes[2] << 8) | (uint32_t)bytes[3];
}

/* Checks index/begin/length against the torrent geometry (when it is known). */
static int block_in_range(const Geometry *geometry, uint32_t index, uint32_t begin, uint32_t length)
{
    if (length == 0 || length > TOR_MAX_REQUEST_LEN) {
        return 0;
    }
    if (geometry == NULL) {
        return 1;
    }
    if (index >= geometry->piece_count) {
        return 0;
    }
    uint32_t piece_size = geometry_piece_size(geometry, index);
    if (begin >= piece_size) {
        return 0;
    }
    return (uint64_t)begin + length <= piece_size;
}

int peer_msg_parse(const uint8_t *body, size_t length, const Geometry *geometry, PeerMsg *msg)
{
    memset(msg, 0, sizeof(*msg));
    if (length == 0) {
        msg->id = PM_KEEPALIVE;
        return 1;
    }
    if (body == NULL || length > TOR_MAX_PEER_FRAME) {
        return 0;
    }
    msg->id = body[0];
    const uint8_t *payload = body + 1;
    size_t payload_length = length - 1;
    switch (body[0]) {
    case PM_CHOKE:
    case PM_UNCHOKE:
    case PM_INTERESTED:
    case PM_NOT_INTERESTED:
        return payload_length == 0;
    case PM_HAVE:
        if (payload_length != 4) {
            return 0;
        }
        msg->index = read_u32(payload);
        return geometry == NULL || msg->index < geometry->piece_count;
    case PM_BITFIELD:
        msg->data = payload;
        msg->data_length = payload_length;
        if (geometry == NULL) {
            return payload_length <= 65536;
        }
        if (payload_length != ((size_t)geometry->piece_count + 7) / 8) {
            return 0;
        }
        if (geometry->piece_count % 8 != 0 && payload_length > 0) {
            unsigned spare_mask = 0xFFu >> (geometry->piece_count % 8);
            if ((payload[payload_length - 1] & spare_mask) != 0) {
                return 0;                       /* spare bits must be zero */
            }
        }
        return 1;
    case PM_REQUEST:
    case PM_CANCEL:
        if (payload_length != 12) {
            return 0;
        }
        msg->index = read_u32(payload);
        msg->begin = read_u32(payload + 4);
        msg->length = read_u32(payload + 8);
        return block_in_range(geometry, msg->index, msg->begin, msg->length);
    case PM_PIECE:
        if (payload_length < 9 || payload_length - 8 > TOR_MAX_PEER_FRAME) {
            return 0;
        }
        msg->index = read_u32(payload);
        msg->begin = read_u32(payload + 4);
        msg->data = payload + 8;
        msg->data_length = payload_length - 8;
        msg->length = (uint32_t)msg->data_length;
        if (geometry == NULL) {
            return 1;
        }
        if (msg->data_length > TOR_MAX_REQUEST_LEN) {
            return 0;
        }
        return block_in_range(geometry, msg->index, msg->begin, msg->length);
    case PM_PORT:
        if (payload_length != 2) {
            return 0;
        }
        msg->port = (uint16_t)((payload[0] << 8) | payload[1]);
        return 1;
    case PM_EXTENDED:
        if (payload_length < 1) {
            return 0;
        }
        msg->ext_id = payload[0];
        msg->data = payload + 1;
        msg->data_length = payload_length - 1;
        return 1;
    default:
        msg->id = PM_UNKNOWN;                   /* unknown message ids are skipped, not fatal */
        return 1;
    }
}

/* Real extension handshakes and ut_metadata headers are a few hundred bytes. Refusing larger ones keeps a peer from
 * making the decoder build hundreds of thousands of nodes for every message. */
#define MAX_EXT_HANDSHAKE_BYTES 16384
#define MAX_METADATA_MESSAGE_BYTES (TOR_METADATA_PIECE + 1024)

int peer_parse_ext_handshake(const uint8_t *payload, size_t length, ExtHandshake *out)
{
    memset(out, 0, sizeof(*out));
    if (payload == NULL || length > MAX_EXT_HANDSHAKE_BYTES) {
        return 0;
    }
    BeNode root;
    size_t consumed = 0;
    if (!be_decode(payload, length, &root, &consumed)) {
        return 0;
    }
    int ok = root.type == BE_DICT;
    if (ok) {
        const BeNode *map = be_get_type(&root, "m", BE_DICT);
        int64_t value = 0;
        if (map != NULL) {
            if (be_get_int(map, "ut_metadata", &value) && value > 0 && value < 256) {
                out->ut_metadata_id = (int)value;
            }
            if (be_get_int(map, "ut_pex", &value) && value > 0 && value < 256) {
                out->ut_pex_id = (int)value;
            }
        }
        if (be_get_int(&root, "metadata_size", &value)) {
            out->metadata_size = value;
        }
        if (be_get_int(&root, "reqq", &value) && value > 0 && value < 100000) {
            out->reqq = (int)value;
        }
        if (be_get_int(&root, "p", &value) && value > 0 && value < 65536) {
            out->listen_port = (int)value;
        }
        const BeNode *version = be_get_type(&root, "v", BE_STR);
        if (version != NULL) {
            size_t copy = version->text_length < sizeof(out->client) - 1 ? version->text_length : sizeof(out->client) - 1;
            for (size_t i = 0; i < copy; i++) {
                unsigned char c = version->text[i];
                out->client[i] = (c >= 0x20 && c < 0x7F) ? (char)c : '?';
            }
            out->client[copy] = 0;
        }
    }
    be_release(&root);
    return ok;
}

int peer_parse_metadata_msg(const uint8_t *payload, size_t length, MetadataMsg *out)
{
    memset(out, 0, sizeof(*out));
    if (payload == NULL || length > MAX_METADATA_MESSAGE_BYTES) {
        return 0;
    }
    BeNode root;
    size_t consumed = 0;
    if (!be_decode(payload, length, &root, &consumed)) {
        return 0;
    }
    int ok = 0;
    int64_t type = 0;
    int64_t piece = 0;
    if (root.type == BE_DICT && be_get_int(&root, "msg_type", &type) && type >= 0 && type <= 2 &&
        be_get_int(&root, "piece", &piece) && piece >= 0 && piece < (1 << 20)) {
        out->msg_type = (int)type;
        out->piece = (int)piece;
        int64_t total = 0;
        if (be_get_int(&root, "total_size", &total)) {
            out->total_size = total;
        }
        if (type == 1) {
            out->data = payload + consumed;
            out->data_length = length - consumed;
        }
        ok = 1;
    }
    be_release(&root);
    return ok;
}

void peer_decode_client(const uint8_t peer_id[20], char *dest, size_t capacity)
{
    static const struct {
        const char *code;
        const char *name;
    } known[] = {
        { "UT", "uTorrent" }, { "TR", "Transmission" }, { "qB", "qBittorrent" }, { "DE", "Deluge" },
        { "LT", "libtorrent" }, { "lt", "libTorrent" }, { "AZ", "Vuze" }, { "BT", "BitTorrent" },
        { "DD", "Delta" }, { "KT", "KTorrent" }, { "FG", "FlashGet" }, { "WW", "WebTorrent" },
        { "WD", "WebTorrent" }, { "BI", "BiglyBT" }, { "UM", "uTorrent Mac" }, { "XL", "Xunlei" },
    };
    dest[0] = 0;
    if (capacity == 0) {
        return;
    }
    if (peer_id[0] != '-' || peer_id[7] != '-') {
        return;
    }
    for (size_t i = 0; i < sizeof(known) / sizeof(known[0]); i++) {
        if (peer_id[1] == (uint8_t)known[i].code[0] && peer_id[2] == (uint8_t)known[i].code[1]) {
            char version[16];
            int used = 0;
            for (int d = 3; d < 7 && used < 10; d++) {
                if (peer_id[d] >= '0' && peer_id[d] <= '9') {
                    if (used > 0) {
                        version[used++] = '.';
                    }
                    version[used++] = (char)peer_id[d];
                }
            }
            version[used] = 0;
            tor_format(dest, capacity, "%s %s", known[i].name, version);
            return;
        }
    }
}
