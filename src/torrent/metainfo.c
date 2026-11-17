/* .torrent and magnet parsing, path sanitizing, tor_inspect. All input is untrusted. */
#include "tor_internal.h"

#define MAX_COMPONENT_CHARS 200
#define MAX_RELATIVE_PATH_CHARS 700

uint32_t geometry_piece_size(const Geometry *geometry, uint32_t piece)
{
    if (geometry == NULL || piece >= geometry->piece_count || geometry->piece_length == 0) {
        return 0;
    }
    uint64_t start = (uint64_t)piece * geometry->piece_length;
    if (start >= geometry->total_size) {
        return 0;
    }
    uint64_t remaining = geometry->total_size - start;
    return remaining < geometry->piece_length ? (uint32_t)remaining : geometry->piece_length;
}

/* ------------------------------------------------------------- sanitizing */

static int is_reserved_device_name(const wchar_t *text)
{
    wchar_t stem[16];
    size_t length = 0;
    while (text[length] != 0 && text[length] != L'.' && length < 8) {
        stem[length] = (wchar_t)towupper(text[length]);
        length++;
    }
    if (text[length] != 0 && text[length] != L'.') {
        return 0;                          /* stem longer than any reserved name */
    }
    while (length > 0 && stem[length - 1] == L' ') {
        length--;
    }
    stem[length] = 0;
    if (!wcscmp(stem, L"CON") || !wcscmp(stem, L"PRN") || !wcscmp(stem, L"AUX") || !wcscmp(stem, L"NUL") ||
        !wcscmp(stem, L"CONIN$") || !wcscmp(stem, L"CONOUT$")) {
        return 1;
    }
    if (length == 4 && (!wcsncmp(stem, L"COM", 3) || !wcsncmp(stem, L"LPT", 3))) {
        wchar_t digit = stem[3];
        /* 1-9 and the superscript digits (U+00B9, U+00B2, U+00B3), which Windows also treats as device numbers. */
        if ((digit >= L'1' && digit <= L'9') || digit == 0x00B9 || digit == 0x00B2 || digit == 0x00B3) {
            return 1;
        }
    }
    return 0;
}

void sanitize_component(wchar_t *text, size_t capacity)
{
    if (capacity < 3) {
        if (capacity > 0) {
            text[0] = 0;
        }
        return;
    }
    size_t length = wcsnlen(text, capacity - 1);
    text[length] = 0;
    for (size_t i = 0; i < length; i++) {
        wchar_t c = text[i];
        if (c < 0x20 || c == L'<' || c == L'>' || c == L':' || c == L'"' || c == L'/' || c == L'\\' ||
            c == L'|' || c == L'?' || c == L'*' || c == 0x7F) {
            text[i] = L'_';
        }
    }
    if (length > MAX_COMPONENT_CHARS) {
        length = MAX_COMPONENT_CHARS;
        text[length] = 0;
    }
    while (length > 0 && (text[length - 1] == L'.' || text[length - 1] == L' ')) {
        text[--length] = 0;
    }
    if (length == 0) {
        text[0] = L'_';
        text[1] = 0;
        return;
    }
    if (is_reserved_device_name(text) && length + 2 <= capacity) {
        memmove(text + 1, text, (length + 1) * sizeof(wchar_t));
        text[0] = L'_';
    }
}

static void decode_component(const BeNode *node, wchar_t *dest, size_t capacity)
{
    tor_utf8_to_wide(node->text, node->text_length, dest, capacity);
    sanitize_component(dest, capacity);
}

/* ---------------------------------------------------------------- trackers */

int meta_add_tracker(Meta *meta, const char *url)
{
    size_t length = strlen(url);
    if (length == 0 || length >= TOR_TRACKER_URL_LEN || meta->tracker_count >= TOR_MAX_TRACKERS) {
        return 0;
    }
    for (size_t i = 0; i < length; i++) {
        unsigned char c = (unsigned char)url[i];
        if (c < 0x21 || c > 0x7E) {
            return 0;
        }
    }
    for (int i = 0; i < meta->tracker_count; i++) {
        if (strcmp(meta->trackers[i].url, url) == 0) {
            return 1;
        }
    }
    if (meta->trackers == NULL) {
        meta->trackers = (MetaTracker *)calloc(TOR_MAX_TRACKERS, sizeof(MetaTracker));
        if (meta->trackers == NULL) {
            return 0;
        }
    }
    tor_strlcpy(meta->trackers[meta->tracker_count].url, TOR_TRACKER_URL_LEN, url);
    meta->tracker_count++;
    return 1;
}

static void add_tracker_node(Meta *meta, const BeNode *node)
{
    if (node == NULL || node->type != BE_STR || node->text_length == 0 || node->text_length >= TOR_TRACKER_URL_LEN) {
        return;
    }
    char url[TOR_TRACKER_URL_LEN];
    memcpy(url, node->text, node->text_length);
    url[node->text_length] = 0;
    meta_add_tracker(meta, url);
}

static void collect_trackers(Meta *meta, const BeNode *root)
{
    add_tracker_node(meta, be_get_type(root, "announce", BE_STR));
    const BeNode *tiers = be_get_type(root, "announce-list", BE_LIST);
    if (tiers == NULL) {
        return;
    }
    for (size_t t = 0; t < tiers->item_count; t++) {
        const BeNode *tier = &tiers->items[t];
        if (tier->type == BE_LIST) {
            for (size_t i = 0; i < tier->item_count; i++) {
                add_tracker_node(meta, &tier->items[i]);
            }
        } else if (tier->type == BE_STR) {
            add_tracker_node(meta, tier);
        }
    }
}

/* ------------------------------------------------------------------- info */

void meta_free(Meta *meta)
{
    if (meta->files != NULL) {
        for (int i = 0; i < meta->file_count; i++) {
            free(meta->files[i].path);
        }
        free(meta->files);
    }
    free(meta->pieces);
    free(meta->trackers);
    free(meta->info_raw);
    memset(meta, 0, sizeof(*meta));
}

#define FAIL(text) do { tor_wcslcpy(error, error_count, text); return 0; } while (0)

static int is_pad_attr(const BeNode *attr)
{
    if (attr == NULL || attr->type != BE_STR) {
        return 0;
    }
    return memchr(attr->text, 'p', attr->text_length) != NULL;
}

typedef struct {
    wchar_t *lower;
} NameKey;

/* Orders lower-cased paths with the separator sorted before every other character (sanitized components never
 * contain characters below 0x20). A path is then immediately followed by the paths nested below it. */
static int compare_name_keys(const void *a, const void *b)
{
    const wchar_t *left = ((const NameKey *)a)->lower;
    const wchar_t *right = ((const NameKey *)b)->lower;
    while (*left != 0 && *right != 0) {
        int left_value = *left == L'\\' ? 1 : (int)*left;
        int right_value = *right == L'\\' ? 1 : (int)*right;
        if (left_value != right_value) {
            return left_value < right_value ? -1 : 1;
        }
        left++;
        right++;
    }
    if (*left != 0) {
        return 1;
    }
    return *right != 0 ? -1 : 0;
}

#define PATH_OK 0
#define PATH_DUPLICATE 1
#define PATH_NESTED 2
#define PART_SUFFIX_TEXT L".delta-part"

/* Adds one lower-cased key; returns 0 when memory ran out. */
static int add_name_key(NameKey *keys, int *count, const wchar_t *path, const wchar_t *suffix)
{
    size_t path_length = wcslen(path);
    size_t suffix_length = suffix != NULL ? wcslen(suffix) : 0;
    wchar_t *text = (wchar_t *)malloc((path_length + suffix_length + 1) * sizeof(wchar_t));
    if (text == NULL) {
        return 0;
    }
    memcpy(text, path, path_length * sizeof(wchar_t));
    if (suffix_length > 0) {
        memcpy(text + path_length, suffix, suffix_length * sizeof(wchar_t));
    }
    text[path_length + suffix_length] = 0;
    CharLowerBuffW(text, (DWORD)(path_length + suffix_length));
    keys[*count].lower = text;
    (*count)++;
    return 1;
}

/* Windows file names are case-insensitive. Rejects equal paths, a path that is also a folder holding another
 * file (a file "a" together with a file "a" + backslash + "b"), and clashes with the ".delta-part" name used
 * while a file is incomplete. */
static int check_paths(const Meta *meta)
{
    int count = 0;
    NameKey *keys = (NameKey *)calloc((size_t)meta->file_count * 2 + 1, sizeof(NameKey));
    if (keys == NULL) {
        return PATH_DUPLICATE;
    }
    int result = PATH_OK;
    for (int i = 0; i < meta->file_count && result == PATH_OK; i++) {
        if (meta->files[i].pad) {
            continue;
        }
        if (!add_name_key(keys, &count, meta->files[i].path, NULL) ||
            !add_name_key(keys, &count, meta->files[i].path, PART_SUFFIX_TEXT)) {
            result = PATH_DUPLICATE;
        }
    }
    if (result == PATH_OK) {
        qsort(keys, (size_t)count, sizeof(NameKey), compare_name_keys);
        for (int i = 1; i < count && result == PATH_OK; i++) {
            const wchar_t *previous = keys[i - 1].lower;
            const wchar_t *current = keys[i].lower;
            if (wcscmp(previous, current) == 0) {
                result = PATH_DUPLICATE;
            } else {
                size_t previous_length = wcslen(previous);
                if (wcsncmp(previous, current, previous_length) == 0 && current[previous_length] == L'\\') {
                    result = PATH_NESTED;
                }
            }
        }
    }
    for (int i = 0; i < count; i++) {
        free(keys[i].lower);
    }
    free(keys);
    return result;
}

static int parse_file_entry(const BeNode *entry, MetaFile *file, wchar_t *error, size_t error_count)
{
    int64_t length = 0;
    if (entry->type != BE_DICT || !be_get_int(entry, "length", &length) || length < 0 ||
        (uint64_t)length > TOR_MAX_TOTAL_SIZE) {
        FAIL(L"The torrent contains a file with an invalid length.");
    }
    file->size = (uint64_t)length;
    const BeNode *path = be_get_type(entry, "path.utf-8", BE_LIST);
    if (path == NULL || path->item_count == 0) {
        path = be_get_type(entry, "path", BE_LIST);
    }
    if (path == NULL || path->item_count == 0) {
        FAIL(L"The torrent contains a file without a path.");
    }
    wchar_t *joined = (wchar_t *)malloc((MAX_RELATIVE_PATH_CHARS + 2) * sizeof(wchar_t));
    if (joined == NULL) {
        FAIL(L"Out of memory.");
    }
    joined[0] = 0;
    size_t joined_length = 0;
    int pad_by_name = 0;
    for (size_t i = 0; i < path->item_count; i++) {
        const BeNode *part = &path->items[i];
        wchar_t component[TOR_NAME_LEN];
        if (part->type != BE_STR) {
            free(joined);
            FAIL(L"The torrent contains a malformed file path.");
        }
        decode_component(part, component, TOR_NAME_LEN);
        size_t component_length = wcslen(component);
        if (i == 0 && path->item_count > 1 && _wcsicmp(component, L".pad") == 0) {
            pad_by_name = 1;
        }
        if (i + 1 == path->item_count && wcsncmp(component, L"_____padding_file_", 18) == 0) {
            pad_by_name = 1;
        }
        size_t needed = joined_length + (i > 0 ? 1 : 0) + component_length;
        if (needed > MAX_RELATIVE_PATH_CHARS) {
            free(joined);
            FAIL(L"A file path inside the torrent is too long.");
        }
        if (i > 0) {
            joined[joined_length++] = L'\\';
        }
        memcpy(joined + joined_length, component, component_length * sizeof(wchar_t));
        joined_length += component_length;
        joined[joined_length] = 0;
    }
    file->path = joined;
    file->pad = is_pad_attr(be_get(entry, "attr")) || pad_by_name;
    return 1;
}

static int parse_info_node(const BeNode *info, Meta *meta, wchar_t *error, size_t error_count)
{
    if (info == NULL || info->type != BE_DICT) {
        FAIL(L"The torrent has no valid info dictionary.");
    }
    const BeNode *pieces = be_get_type(info, "pieces", BE_STR);
    if (pieces == NULL) {
        int64_t version = 0;
        if (be_get_int(info, "meta version", &version) && version >= 2) {
            FAIL(L"BitTorrent v2-only torrents are not supported.");
        }
        FAIL(L"The torrent has no pieces list.");
    }
    int64_t piece_length = 0;
    if (!be_get_int(info, "piece length", &piece_length) || piece_length < 1024 || piece_length > 64ll * 1024 * 1024) {
        FAIL(L"The torrent has an invalid piece length.");
    }
    if (pieces->text_length == 0 || pieces->text_length % 20 != 0 || pieces->text_length > TOR_MAX_PIECES_BYTES) {
        FAIL(L"The torrent has an invalid pieces list.");
    }
    const BeNode *name = be_get_type(info, "name.utf-8", BE_STR);
    if (name == NULL || name->text_length == 0) {
        name = be_get_type(info, "name", BE_STR);
    }
    if (name == NULL || name->text_length == 0) {
        FAIL(L"The torrent has no name.");
    }
    decode_component(name, meta->name, TOR_NAME_LEN);

    int64_t is_private = 0;
    be_get_int(info, "private", &is_private);
    meta->is_private = is_private == 1;
    meta->piece_length = (uint32_t)piece_length;

    const BeNode *files = be_get_type(info, "files", BE_LIST);
    uint64_t total = 0;
    if (files != NULL) {
        if (files->item_count == 0) {
            FAIL(L"The torrent contains no files.");
        }
        if (files->item_count > TOR_MAX_FILES) {
            FAIL(L"The torrent contains too many files.");
        }
        meta->multi_file = 1;
        meta->files = (MetaFile *)calloc(files->item_count, sizeof(MetaFile));
        if (meta->files == NULL) {
            FAIL(L"Out of memory.");
        }
        meta->file_count = (int)files->item_count;
        for (size_t i = 0; i < files->item_count; i++) {
            MetaFile *file = &meta->files[i];
            if (!parse_file_entry(&files->items[i], file, error, error_count)) {
                meta->file_count = (int)i;      /* only entries with a path are freed */
                return 0;
            }
            file->offset = total;
            if (!tor_add_u64(total, file->size, &total) || total > TOR_MAX_TOTAL_SIZE) {
                meta->file_count = (int)i + 1;
                FAIL(L"The torrent is larger than the supported maximum size.");
            }
        }
    } else {
        int64_t length = 0;
        if (!be_get_int(info, "length", &length) || length < 0 || (uint64_t)length > TOR_MAX_TOTAL_SIZE) {
            FAIL(L"The torrent has an invalid length.");
        }
        meta->files = (MetaFile *)calloc(1, sizeof(MetaFile));
        if (meta->files == NULL) {
            FAIL(L"Out of memory.");
        }
        meta->files[0].path = _wcsdup(meta->name);
        if (meta->files[0].path == NULL) {
            FAIL(L"Out of memory.");
        }
        meta->files[0].size = (uint64_t)length;
        meta->file_count = 1;
        total = (uint64_t)length;
    }
    if (total == 0) {
        FAIL(L"The torrent contains no data.");
    }
    meta->total_size = total;
    uint64_t expected_pieces = (total + (uint64_t)piece_length - 1) / (uint64_t)piece_length;
    if (expected_pieces != pieces->text_length / 20) {
        FAIL(L"The torrent piece count does not match its size.");
    }
    meta->piece_count = (uint32_t)expected_pieces;
    meta->pieces = (uint8_t *)malloc(pieces->text_length);
    if (meta->pieces == NULL) {
        FAIL(L"Out of memory.");
    }
    memcpy(meta->pieces, pieces->text, pieces->text_length);
    int path_problem = check_paths(meta);
    if (path_problem == PATH_DUPLICATE) {
        FAIL(L"The torrent contains duplicate file paths.");
    }
    if (path_problem == PATH_NESTED) {
        FAIL(L"The torrent uses the same path for a file and for a folder that holds another file.");
    }
    return 1;
}

static int copy_info_raw(Meta *meta, const uint8_t *raw, size_t length)
{
    meta->info_raw = (uint8_t *)malloc(length);
    if (meta->info_raw == NULL) {
        return 0;
    }
    memcpy(meta->info_raw, raw, length);
    meta->info_length = length;
    sha1_buffer(raw, length, meta->info_hash);
    return 1;
}

int meta_parse_torrent(const uint8_t *data, size_t length, Meta *meta, wchar_t *error, size_t error_count)
{
    memset(meta, 0, sizeof(*meta));
    if (data == NULL || length == 0) {
        FAIL(L"The torrent file is empty.");
    }
    if (length > TOR_MAX_METADATA) {
        FAIL(L"The torrent file is too large.");
    }
    BeNode root;
    size_t consumed = 0;
    if (!be_decode(data, length, &root, &consumed) || root.type != BE_DICT) {
        FAIL(L"The torrent file is not valid bencoded data.");
    }
    const BeNode *info = be_get(&root, "info");
    int ok = parse_info_node(info, meta, error, error_count);
    if (ok && !copy_info_raw(meta, info->raw, info->raw_length)) {
        tor_wcslcpy(error, error_count, L"Out of memory.");
        ok = 0;
    }
    if (ok) {
        collect_trackers(meta, &root);
    } else {
        meta_free(meta);
    }
    be_release(&root);
    return ok;
}

int meta_parse_info(const uint8_t *info_bytes, size_t length, Meta *meta, wchar_t *error, size_t error_count)
{
    memset(meta, 0, sizeof(*meta));
    if (info_bytes == NULL || length == 0 || length > TOR_MAX_METADATA) {
        FAIL(L"The metadata has an invalid size.");
    }
    BeNode root;
    size_t consumed = 0;
    if (!be_decode(info_bytes, length, &root, &consumed) || root.type != BE_DICT || consumed != length) {
        FAIL(L"The metadata is not a valid info dictionary.");
    }
    int ok = parse_info_node(&root, meta, error, error_count);
    if (ok && !copy_info_raw(meta, info_bytes, length)) {
        tor_wcslcpy(error, error_count, L"Out of memory.");
        ok = 0;
    }
    if (!ok) {
        meta_free(meta);
    }
    be_release(&root);
    return ok;
}

uint8_t *meta_build_torrent_file(const uint8_t *info, size_t info_length,
                                 const MetaTracker *trackers, int tracker_count, size_t *out_size)
{
    size_t capacity = info_length + 64;
    for (int i = 0; i < tracker_count; i++) {
        capacity += strlen(trackers[i].url) + 24;
    }
    uint8_t *buffer = (uint8_t *)malloc(capacity);
    if (buffer == NULL) {
        return NULL;
    }
    size_t used = 0;
    if (tracker_count > 0) {
        used += (size_t)snprintf((char *)buffer + used, capacity - used, "d13:announce-listl");
        for (int i = 0; i < tracker_count; i++) {
            used += (size_t)snprintf((char *)buffer + used, capacity - used, "l%u:%s" "e",
                                     (unsigned)strlen(trackers[i].url), trackers[i].url);
        }
        used += (size_t)snprintf((char *)buffer + used, capacity - used, "e4:info");
    } else {
        used += (size_t)snprintf((char *)buffer + used, capacity - used, "d4:info");
    }
    memcpy(buffer + used, info, info_length);
    used += info_length;
    buffer[used++] = 'e';
    *out_size = used;
    return buffer;
}

/* ----------------------------------------------------------------- magnet */

static int percent_decode(const char *text, size_t length, char *dest, size_t capacity, size_t *out_length)
{
    size_t used = 0;
    for (size_t i = 0; i < length; i++) {
        unsigned char c = (unsigned char)text[i];
        if (c == '%' && i + 2 < length) {
            uint8_t byte;
            if (tor_unhex(text + i + 1, 2, &byte)) {
                c = byte;
                i += 2;
            }
        } else if (c == '+') {
            c = ' ';
        }
        if (used + 1 >= capacity) {
            return 0;
        }
        dest[used++] = (char)c;
    }
    dest[used] = 0;
    *out_length = used;
    return 1;
}

static int base32_value(int c)
{
    if (c >= 'A' && c <= 'Z') {
        return c - 'A';
    }
    if (c >= 'a' && c <= 'z') {
        return c - 'a';
    }
    if (c >= '2' && c <= '7') {
        return c - '2' + 26;
    }
    return -1;
}

static int parse_btih(const char *text, uint8_t hash[20])
{
    size_t length = strlen(text);
    if (length == 40) {
        return tor_unhex(text, 40, hash);
    }
    if (length == 32) {
        uint64_t bits = 0;
        int bit_count = 0;
        size_t out = 0;
        for (size_t i = 0; i < 32; i++) {
            int value = base32_value((unsigned char)text[i]);
            if (value < 0) {
                return 0;
            }
            bits = (bits << 5) | (uint64_t)value;
            bit_count += 5;
            if (bit_count >= 8) {
                bit_count -= 8;
                if (out >= 20) {
                    return 0;
                }
                hash[out++] = (uint8_t)(bits >> bit_count);
            }
        }
        return out == 20;
    }
    return 0;
}

int magnet_parse_utf8(const char *uri, Magnet *magnet, wchar_t *error, size_t error_count)
{
    memset(magnet, 0, sizeof(*magnet));
    size_t length = strlen(uri);
    if (length > 65536 || length < 8 || _strnicmp(uri, "magnet:?", 8) != 0) {
        FAIL(L"This is not a valid magnet link.");
    }
    int have_hash = 0;
    int saw_v2 = 0;
    char *decoded = (char *)malloc(length + 1);
    if (decoded == NULL) {
        FAIL(L"Out of memory.");
    }
    const char *cursor = uri + 8;
    while (*cursor != 0) {
        const char *end = strchr(cursor, '&');
        size_t part_length = end != NULL ? (size_t)(end - cursor) : strlen(cursor);
        const char *equals = (const char *)memchr(cursor, '=', part_length);
        if (equals != NULL) {
            size_t key_length = (size_t)(equals - cursor);
            const char *value = equals + 1;
            size_t value_length = part_length - key_length - 1;
            size_t decoded_length = 0;
            if (percent_decode(value, value_length, decoded, length + 1, &decoded_length)) {
                if (key_length == 2 && memcmp(cursor, "xt", 2) == 0) {
                    if (_strnicmp(decoded, "urn:btih:", 9) == 0) {
                        uint8_t hash[20];
                        if (!have_hash && parse_btih(decoded + 9, hash)) {
                            memcpy(magnet->info_hash, hash, 20);
                            have_hash = 1;
                        }
                    } else if (_strnicmp(decoded, "urn:btmh:", 9) == 0) {
                        saw_v2 = 1;
                    }
                } else if (key_length == 2 && memcmp(cursor, "dn", 2) == 0) {
                    tor_utf8_to_wide((const uint8_t *)decoded, decoded_length, magnet->display_name, TOR_NAME_LEN);
                    sanitize_component(magnet->display_name, TOR_NAME_LEN);
                } else if (key_length == 2 && memcmp(cursor, "tr", 2) == 0) {
                    if (decoded_length > 0 && decoded_length < TOR_TRACKER_URL_LEN &&
                        magnet->tracker_count < TOR_MAX_TRACKERS) {
                        int printable = 1;
                        int duplicate = 0;
                        for (size_t i = 0; i < decoded_length; i++) {
                            if ((unsigned char)decoded[i] < 0x21 || (unsigned char)decoded[i] > 0x7E) {
                                printable = 0;
                            }
                        }
                        for (int i = 0; i < magnet->tracker_count; i++) {
                            if (strcmp(magnet->trackers[i].url, decoded) == 0) {
                                duplicate = 1;
                            }
                        }
                        if (printable && !duplicate) {
                            tor_strlcpy(magnet->trackers[magnet->tracker_count].url, TOR_TRACKER_URL_LEN, decoded);
                            magnet->tracker_count++;
                        }
                    }
                } else if (key_length == 4 && memcmp(cursor, "x.pe", 4) == 0) {
                    char *colon = strrchr(decoded, ':');
                    if (colon != NULL && magnet->peer_count < 8) {
                        *colon = 0;
                        struct in_addr ip;
                        long port = strtol(colon + 1, NULL, 10);
                        if (inet_pton(AF_INET, decoded, &ip) == 1 && port > 0 && port < 65536) {
                            magnet->peers[magnet->peer_count].ip = ip.s_addr;
                            magnet->peers[magnet->peer_count].port = (uint16_t)port;
                            magnet->peer_count++;
                        }
                    }
                }
            }
        }
        if (end == NULL) {
            break;
        }
        cursor = end + 1;
    }
    free(decoded);
    if (!have_hash) {
        if (saw_v2) {
            FAIL(L"v2-only magnets are not supported.");
        }
        FAIL(L"The magnet link has no valid BitTorrent info hash.");
    }
    if (magnet->display_name[0] == 0) {
        char hex[41];
        tor_hex(magnet->info_hash, 20, hex);
        for (int i = 0; i < 41; i++) {
            magnet->display_name[i] = (wchar_t)(unsigned char)hex[i];
        }
    }
    return 1;
}

int magnet_parse(const wchar_t *uri, Magnet *magnet, wchar_t *error, size_t error_count)
{
    if (uri == NULL) {
        FAIL(L"This is not a valid magnet link.");
    }
    int needed = WideCharToMultiByte(CP_UTF8, 0, uri, -1, NULL, 0, NULL, NULL);
    if (needed <= 0 || needed > 70000) {
        FAIL(L"This is not a valid magnet link.");
    }
    char *utf8 = (char *)malloc((size_t)needed);
    if (utf8 == NULL) {
        FAIL(L"Out of memory.");
    }
    WideCharToMultiByte(CP_UTF8, 0, uri, -1, utf8, needed, NULL, NULL);
    int ok = magnet_parse_utf8(utf8, magnet, error, error_count);
    free(utf8);
    return ok;
}

/* -------------------------------------------------------------- inspection */

void tor_free(void *pointer)
{
    free(pointer);
}

static int count_visible_files(const Meta *meta)
{
    int visible = 0;
    for (int i = 0; i < meta->file_count; i++) {
        if (!meta->files[i].pad) {
            visible++;
        }
    }
    return visible;
}

int tor_inspect(const unsigned char *torrent, size_t size, const wchar_t *magnet,
                TorStats *summary, TorFileInfo **files, int *file_count,
                wchar_t *error, size_t error_count)
{
    TorStats local;
    if (summary == NULL) {
        summary = &local;
    }
    memset(summary, 0, sizeof(*summary));
    if (files != NULL) {
        *files = NULL;
    }
    if (file_count != NULL) {
        *file_count = 0;
    }
    if (error != NULL && error_count > 0) {
        error[0] = 0;
    }
    wchar_t scratch[TOR_ERROR_LEN];
    if (error == NULL || error_count == 0) {
        error = scratch;
        error_count = TOR_ERROR_LEN;
    }
    if (torrent != NULL && size > 0) {
        Meta meta;
        if (!meta_parse_torrent(torrent, size, &meta, error, error_count)) {
            return 0;
        }
        TorFileInfo *list = NULL;
        int visible = count_visible_files(&meta);
        if (files != NULL) {
            list = (TorFileInfo *)calloc((size_t)visible + 1, sizeof(TorFileInfo));
            if (list == NULL) {
                meta_free(&meta);
                tor_wcslcpy(error, error_count, L"Out of memory.");
                return 0;
            }
            int index = 0;
            for (int i = 0; i < meta.file_count; i++) {
                if (meta.files[i].pad) {
                    continue;
                }
                tor_wcslcpy(list[index].path, TOR_PATH_LEN, meta.files[i].path);
                list[index].size = meta.files[i].size;
                list[index].wanted = 1;
                index++;
            }
            *files = list;
        }
        if (file_count != NULL) {
            *file_count = visible;
        }
        summary->state = TOR_STOPPED;
        summary->have_metadata = 1;
        memcpy(summary->info_hash, meta.info_hash, 20);
        tor_wcslcpy(summary->name, TOR_NAME_LEN, meta.name);
        summary->total_size = meta.total_size;
        summary->total_wanted = meta.total_size;
        summary->file_count = visible;
        summary->pieces_total = (int)meta.piece_count;
        summary->trackers_total = meta.tracker_count;
        meta_free(&meta);
        return 1;
    }
    if (magnet != NULL) {
        Magnet parsed;
        if (!magnet_parse(magnet, &parsed, error, error_count)) {
            return 0;
        }
        summary->state = TOR_STOPPED;
        summary->have_metadata = 0;
        memcpy(summary->info_hash, parsed.info_hash, 20);
        tor_wcslcpy(summary->name, TOR_NAME_LEN, parsed.display_name);
        summary->trackers_total = parsed.tracker_count;
        return 1;
    }
    tor_wcslcpy(error, error_count, L"No torrent or magnet link was supplied.");
    return 0;
}
