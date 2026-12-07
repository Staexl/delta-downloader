/* Native HLS: playlists, variant choice, AES-128, parts folder, segment runner, assembly. See hls.h. */
#include "hls.h"
#include <bcrypt.h>
#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <wchar.h>
#include <wctype.h>

#define HLS_BUFFER 65536
#define HLS_COPY_BUFFER (256 * 1024)
#define HLS_MAX_KEYS (HLS_MAX_SEGMENTS + 16)
#define HLS_MAX_MAPS (HLS_MAX_SEGMENTS + 16)
#define HLS_MAX_DELAY 8000
#define SINK_STOPPED (-1)
#define PLAN_NAME L"hls.plan"

typedef struct Run Run;
typedef struct { BCRYPT_ALG_HANDLE provider; BCRYPT_KEY_HANDLE key; unsigned char iv[16]; } Cipher;

struct HlsSink {
    HANDLE file;                        /* INVALID_HANDLE_VALUE: the body stays in memory */
    unsigned char *data;
    size_t size, capacity;
    uint64_t received, limit, written;
    const wchar_t *limit_message;
    int fault;                          /* HLS_FAIL_* or SINK_STOPPED once the sink refused bytes */
    wchar_t fault_message[HLS_MESSAGE_LEN];
    int encrypted;
    Cipher cipher;
    unsigned char carry[16], *work, *plain;
    size_t carry_length;
    unsigned char head[64];             /* first plain bytes, to recognise web pages */
    size_t head_length;
    Run *run;
    int worker;                         /* < 0: bytes are not counted as progress */
    const HlsRunOptions *options;
};

/* ------------------------------------------------------------------ small helpers */

static void copy_text(wchar_t *dst, size_t capacity, const wchar_t *src) {
    if (!dst || !capacity) return;
    size_t i = 0;
    if (src) for (; i + 1 < capacity && src[i]; ++i) dst[i] = src[i];
    dst[i] = 0;
}
static void windows_message(wchar_t *out, size_t count, const wchar_t *action, DWORD code) {
    wchar_t detail[256] = L"";
    FormatMessageW(FORMAT_MESSAGE_FROM_SYSTEM | FORMAT_MESSAGE_IGNORE_INSERTS, NULL, code, 0, detail, 256, NULL);
    for (size_t i = wcslen(detail); i && iswspace(detail[i - 1]); --i) detail[i - 1] = 0;
    swprintf(out, count, L"%ls (Windows error %lu)%ls%ls", action, (unsigned long)code, detail[0] ? L": " : L"", detail);
}
const wchar_t *hls_error_text(int code) {
    switch (code) {
    case HLS_OK: return L"";
    case HLS_ERR_INVALID: return L"This link is not a playable HLS stream.";
    case HLS_ERR_LIVE: return L"Live streams can't be saved.";
    case HLS_ERR_PROTECTED: return L"This stream is protected and can't be saved.";
    case HLS_ERR_SEPARATE_AUDIO: return L"This stream keeps its sound separately. Install yt-dlp and ffmpeg (Settings shows how) to save it.";
    case HLS_ERR_TOO_MANY: return L"This stream has more than 20 000 segments.";
    case HLS_ERR_FETCH: return L"The stream could not be downloaded.";
    case HLS_ERR_LOCAL: return L"The stream could not be saved on this computer.";
    case HLS_ERR_CANCELLED: return L"Stopped.";
    default: return L"The stream could not be saved.";
    }
}
static void result_clear(HlsResult *result) {
    memset(result, 0, sizeof(*result));
    result->item = -1;
}
static int finish(HlsResult *result, int code, int failure, const wchar_t *message) {
    result->code = code;
    result->failure = failure;
    copy_text(result->message, HLS_MESSAGE_LEN, message ? message : hls_error_text(code));
    return code;
}
int hls_status_failure(int status) {
    return status == 408 || status == 425 || status == 429 || (status >= 500 && status <= 599) ? HLS_FAIL_NETWORK : HLS_FAIL_SOURCE;
}
static void *grow(void *items, int *capacity, int count, size_t size) {
    if (count < *capacity) return items;
    int next = *capacity ? *capacity * 2 : 16;
    void *grown = realloc(items, (size_t)next * size);
    if (grown) *capacity = next;
    return grown;
}
static int is_blank(char c) { return c == ' ' || c == '\t'; }
static void trim(const char **text, size_t *length) {
    while (*length && is_blank(**text)) { ++*text; --*length; }
    while (*length && is_blank((*text)[*length - 1])) --*length;
}
static int hex_digit(char c) {
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    return -1;
}
static int parse_u64(const char *text, size_t length, uint64_t *out) {
    trim(&text, &length);
    if (!length || length > 20) return 0;
    uint64_t value = 0;
    for (size_t i = 0; i < length; ++i) {
        if (text[i] < '0' || text[i] > '9') return 0;
        unsigned digit = (unsigned)(text[i] - '0');
        if (value > (UINT64_MAX - digit) / 10) return 0;
        value = value * 10 + digit;
    }
    *out = value;
    return 1;
}
/* Decimal without exponent, independent of the C locale. */
static int parse_decimal(const char *text, size_t length, double *out) {
    trim(&text, &length);
    size_t i = 0;
    int digits = 0;
    double value = 0;
    for (; i < length && text[i] >= '0' && text[i] <= '9'; ++i) {
        if (++digits > 15) return 0;
        value = value * 10 + (text[i] - '0');
    }
    if (i < length && text[i] == '.') {
        double scale = 0.1;
        for (++i; i < length && text[i] >= '0' && text[i] <= '9'; ++i) { value += (text[i] - '0') * scale; scale /= 10; }
    }
    if (i != length || !digits) return 0;
    *out = value;
    return 1;
}
/* "n[@o]" */
static int parse_byte_range(const char *text, size_t length, uint64_t *size, uint64_t *offset, int *has_offset) {
    trim(&text, &length);
    const char *at = memchr(text, '@', length);
    size_t first = at ? (size_t)(at - text) : length;
    if (!parse_u64(text, first, size) || !*size || *size > HLS_MAX_SEGMENT_BYTES) return 0;
    *has_offset = at != NULL;
    *offset = 0;
    if (at && !parse_u64(at + 1, length - first - 1, offset)) return 0;
    return *offset <= UINT64_MAX - *size;
}
static int parse_iv(const char *text, size_t length, unsigned char iv[16]) {
    trim(&text, &length);
    if (length < 3 || text[0] != '0' || (text[1] != 'x' && text[1] != 'X') || length - 2 > 32) return 0;
    text += 2;
    length -= 2;
    memset(iv, 0, 16);
    for (size_t i = 0; i < length; ++i) {
        int value = hex_digit(text[length - 1 - i]);
        if (value < 0) return 0;
        iv[15 - i / 2] |= (unsigned char)(i % 2 ? value << 4 : value);
    }
    return 1;
}
static int parse_resolution(const char *text, size_t length, int *width, int *height) {
    trim(&text, &length);
    size_t x = 0;
    while (x < length && text[x] != 'x' && text[x] != 'X') ++x;
    uint64_t w, h;
    if (x >= length || !parse_u64(text, x, &w) || !parse_u64(text + x + 1, length - x - 1, &h) || w > 1000000 || h > 1000000) return 0;
    *width = (int)w;
    *height = (int)h;
    return 1;
}
/* Audio (and text) codec names from RFC 6381 CODECS lists; anything else counts as video. */
static int codec_not_video(const char *text, size_t length) {
    static const char *const known[] = { "mp4a", "ac-3", "ec-3", "ac-4", "opus", "flac", "alac", "dtsc", "dtse", "dtsh",
        "dtsl", "dtsx", "mhm1", "mha1", "mp3", "vorbis", "stpp", "wvtt" };
    size_t prefix = 0;
    while (prefix < length && text[prefix] != '.') ++prefix;
    for (size_t i = 0; i < sizeof(known) / sizeof(known[0]); ++i)
        if (strlen(known[i]) == prefix && !_strnicmp(text, known[i], prefix)) return 1;
    return 0;
}
static int codecs_audio_only(const char *text, size_t length) {
    int entries = 0;
    while (length) {
        size_t part = 0;
        while (part < length && text[part] != ',') ++part;
        const char *entry = text;
        size_t entry_length = part;
        trim(&entry, &entry_length);
        if (entry_length) {
            if (!codec_not_video(entry, entry_length)) return 0;
            ++entries;
        }
        text += part;
        length -= part;
        if (length) { ++text; --length; }
    }
    return entries > 0;
}

/* ------------------------------------------------------------------ attribute lists (RFC 8216 4.2) */

typedef struct { const char *name, *value; size_t name_length, value_length; } Attribute;

static int name_char(char c) {
    return (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '-' || c == '_';
}
static int parse_attributes(const char *text, size_t length, Attribute *list, int *count) {
    size_t i = 0;
    int used = 0;
    for (;;) {
        while (i < length && is_blank(text[i])) ++i;
        if (i >= length) break;
        size_t start = i;
        while (i < length && name_char(text[i])) ++i;
        if (i == start || used >= HLS_MAX_ATTRIBUTES) return 0;
        Attribute *attribute = &list[used++];
        attribute->name = text + start;
        attribute->name_length = i - start;
        while (i < length && is_blank(text[i])) ++i;
        if (i >= length || text[i] != '=') return 0;
        ++i;
        while (i < length && is_blank(text[i])) ++i;
        if (i < length && text[i] == '"') {
            size_t value = ++i;
            while (i < length && text[i] != '"') ++i;
            if (i >= length) return 0;
            attribute->value = text + value;
            attribute->value_length = i - value;
            ++i;
        } else {
            size_t value = i;
            while (i < length && text[i] != ',') ++i;
            size_t end = i;
            while (end > value && is_blank(text[end - 1])) --end;
            attribute->value = text + value;
            attribute->value_length = end - value;
        }
        if (attribute->value_length > HLS_MAX_ATTRIBUTE) return 0;
        while (i < length && is_blank(text[i])) ++i;
        if (i >= length) break;
        if (text[i] != ',') return 0;
        ++i;
    }
    *count = used;
    return 1;
}
static const Attribute *find_attribute(const Attribute *list, int count, const char *name) {
    size_t length = strlen(name);
    for (int i = 0; i < count; ++i)
        if (list[i].name_length == length && !_strnicmp(list[i].name, name, length)) return &list[i];
    return NULL;
}
static int value_is(const Attribute *attribute, const char *text) {
    size_t length = strlen(text);
    return attribute && attribute->value_length == length && !_strnicmp(attribute->value, text, length);
}

/* ------------------------------------------------------------------ addresses (RFC 3986 section 5) */

typedef struct { const char *text; size_t length; int defined; } Piece;
typedef struct { Piece scheme, authority, path, query; } Reference;
typedef struct { char *data; size_t used, capacity; int overflow; } Writer;

static int scheme_char(char c, int first) {
    if ((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z')) return 1;
    return !first && ((c >= '0' && c <= '9') || c == '+' || c == '-' || c == '.');
}
static void split_reference(const char *text, size_t length, Reference *out) {
    memset(out, 0, sizeof(*out));
    size_t i = 0;
    while (i < length && scheme_char(text[i], i == 0)) ++i;
    if (i > 0 && i < length && text[i] == ':') {
        out->scheme = (Piece){ text, i, 1 };
        ++i;
    } else i = 0;
    if (length - i >= 2 && text[i] == '/' && text[i + 1] == '/') {
        size_t start = i + 2;
        for (i = start; i < length && text[i] != '/' && text[i] != '?' && text[i] != '#'; ++i) {}
        out->authority = (Piece){ text + start, i - start, 1 };
    }
    size_t start = i;
    while (i < length && text[i] != '?' && text[i] != '#') ++i;
    out->path = (Piece){ text + start, i - start, 1 };
    if (i < length && text[i] == '?') {
        start = ++i;
        while (i < length && text[i] != '#') ++i;
        out->query = (Piece){ text + start, i - start, 1 };
    }
}
static void pop_segment(const char *path, size_t *used) {
    while (*used && path[*used - 1] != '/') --*used;
    if (*used) --*used;
}
/* RFC 3986 5.2.4, in place: the output never overtakes the input. */
static size_t remove_dot_segments(char *path, size_t length) {
    char *in = path, *end = path + length;
    size_t used = 0;
    while (in < end) {
        size_t rest = (size_t)(end - in);
        if (rest >= 3 && !memcmp(in, "../", 3)) in += 3;
        else if (rest >= 2 && !memcmp(in, "./", 2)) in += 2;
        else if (rest >= 3 && !memcmp(in, "/./", 3)) in += 2;
        else if (rest == 2 && !memcmp(in, "/.", 2)) { in += 1; *in = '/'; }
        else if (rest >= 4 && !memcmp(in, "/../", 4)) { in += 3; pop_segment(path, &used); }
        else if (rest == 3 && !memcmp(in, "/..", 3)) { in += 2; *in = '/'; pop_segment(path, &used); }
        else if ((rest == 1 && in[0] == '.') || (rest == 2 && !memcmp(in, "..", 2))) in = end;
        else {
            size_t segment = in[0] == '/' ? 1 : 0;
            while (in + segment < end && in[segment] != '/') ++segment;
            memmove(path + used, in, segment);
            used += segment;
            in += segment;
        }
    }
    return used;
}
static void put(Writer *writer, const char *text, size_t length) {
    if (writer->overflow || length > writer->capacity - writer->used) { writer->overflow = 1; return; }
    memcpy(writer->data + writer->used, text, length);
    writer->used += length;
}
static void put_encoded(Writer *writer, const char *text, size_t length) {
    static const char hex[] = "0123456789ABCDEF";
    for (size_t i = 0; i < length; ++i) {
        unsigned char c = (unsigned char)text[i];
        if (c <= 0x20 || c >= 0x7F || strchr("\"<>\\^`{|}", c)) {
            char escaped[3] = { '%', hex[c >> 4], hex[c & 15] };
            put(writer, escaped, 3);
        } else put(writer, (const char *)&c, 1);
    }
}
static int valid_authority(const char *text, size_t length) {
    if (!length) return 0;
    for (size_t i = 0; i < length; ++i) {
        unsigned char c = (unsigned char)text[i];
        if (c <= 0x20 || c == 0x7F || strchr("@\"<>\\^`{|}/?#%", c)) return 0;
    }
    size_t host = length;
    if (text[0] == '[') {
        const char *close = memchr(text, ']', length);
        if (!close || close == text + 1) return 0;
        host = (size_t)(close - text) + 1;
        if (host < length && text[host] != ':') return 0;
    } else {
        const char *colon = memchr(text, ':', length);
        if (colon) host = (size_t)(colon - text);
    }
    if (!host) return 0;
    if (host < length) {
        size_t port = host + 1;
        unsigned value = 0;
        if (length - port > 5) return 0;
        for (size_t i = port; i < length; ++i) {
            if (text[i] < '0' || text[i] > '9') return 0;
            value = value * 10 + (unsigned)(text[i] - '0');
        }
        if (value > 65535) return 0;
    }
    return 1;
}
static size_t build_address(Piece scheme, Piece authority, const char *path, size_t path_length, Piece query, char *out, size_t capacity) {
    const char *name;
    if (scheme.length == 4 && !_strnicmp(scheme.text, "http", 4)) name = "http";
    else if (scheme.length == 5 && !_strnicmp(scheme.text, "https", 5)) name = "https";
    else return 0;
    if (!authority.defined || !valid_authority(authority.text, authority.length)) return 0;
    Writer writer = { out, 0, capacity, 0 };
    put(&writer, name, strlen(name));
    put(&writer, "://", 3);
    put(&writer, authority.text, authority.length);
    if (path_length) put_encoded(&writer, path, path_length);
    else put(&writer, "/", 1);
    if (query.defined) {
        put(&writer, "?", 1);
        put_encoded(&writer, query.text, query.length);
    }
    if (writer.overflow || writer.used >= capacity) return 0;
    out[writer.used] = 0;
    return writer.used;
}
/* Resolves reference against base (both UTF-8). Returns the address length, or 0 when it is not
   an address Delta requests. */
static size_t resolve_utf8(const char *base, size_t base_length, const char *reference, size_t length, char *out, size_t capacity) {
    if (length > 3 * HLS_URL_LEN || base_length > 3 * HLS_URL_LEN) return 0;
    for (size_t i = 0; i < length; ++i) if ((unsigned char)reference[i] < 0x20 || reference[i] == 0x7F) return 0;
    size_t room = base_length + length + 4;
    char *work = malloc(2 * room);
    if (!work) return 0;
    char *copy = work, *path = work + room;
    memcpy(copy, reference, length);
    /* Backslashes before the query are path separators, as browsers read them. */
    for (size_t i = 0; i < length && copy[i] != '?' && copy[i] != '#'; ++i) if (copy[i] == '\\') copy[i] = '/';
    Reference b, r;
    split_reference(base, base_length, &b);
    split_reference(copy, length, &r);
    size_t written = 0;
    if (b.scheme.defined && b.authority.defined) {
        Piece scheme = b.scheme, authority = b.authority, query = r.query;
        size_t path_length = 0;
        if (r.scheme.defined || r.authority.defined) {
            if (r.scheme.defined) scheme = r.scheme;
            authority = r.authority;
            memcpy(path, r.path.text, r.path.length);
            path_length = remove_dot_segments(path, r.path.length);
        } else if (!r.path.length) {
            memcpy(path, b.path.text, b.path.length);
            path_length = b.path.length;
            if (!r.query.defined) query = b.query;
        } else if (r.path.text[0] == '/') {
            memcpy(path, r.path.text, r.path.length);
            path_length = remove_dot_segments(path, r.path.length);
        } else {
            size_t keep = b.path.length;
            while (keep && b.path.text[keep - 1] != '/') --keep;
            if (!b.path.length) { path[0] = '/'; keep = 1; }
            else memcpy(path, b.path.text, keep);
            memcpy(path + keep, r.path.text, r.path.length);
            path_length = remove_dot_segments(path, keep + r.path.length);
        }
        written = build_address(scheme, authority, path, path_length, query, out, capacity);
    }
    free(work);
    return written;
}
static int to_utf8(const wchar_t *text, char *out, size_t capacity, size_t *length) {
    int n = WideCharToMultiByte(CP_UTF8, 0, text, -1, out, capacity > INT_MAX ? INT_MAX : (int)capacity, NULL, NULL);
    if (n <= 0) return 0;
    *length = (size_t)n - 1;
    return 1;
}
static int resolve_text(const wchar_t *base, const char *reference, size_t length, wchar_t *out, size_t count) {
    char base8[3 * HLS_URL_LEN + 1], address[HLS_URL_LEN];
    size_t base_length;
    if (!out || !count) return 0;
    out[0] = 0;
    if (!base || !reference || !wmemchr(base, 0, HLS_URL_LEN) || !to_utf8(base, base8, sizeof(base8), &base_length)) return 0;
    if (!resolve_utf8(base8, base_length, reference, length, address, sizeof(address))) return 0;
    if (MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, address, -1, out, count > INT_MAX ? INT_MAX : (int)count) <= 0) {
        out[0] = 0;
        return 0;
    }
    return 1;
}
int hls_resolve(const wchar_t *base, const wchar_t *reference, wchar_t *out, size_t count) {
    if (out && count) out[0] = 0;
    if (!reference) return 0;
    size_t length = wcslen(reference);
    if (length > 3 * HLS_URL_LEN) return 0;
    char *text = malloc(3 * length + 1);
    size_t text_length;
    int ok = text && to_utf8(reference, text, 3 * length + 1, &text_length) && resolve_text(base, text, text_length, out, count);
    free(text);
    return ok;
}

/* ------------------------------------------------------------------ playlists */

static uint32_t text_add(HlsPlaylist *playlist, const char *text, size_t length) {
    if (length > HLS_MAX_LINE || playlist->text_used + length + 1 >= HLS_NO_TEXT) return HLS_NO_TEXT;
    if (playlist->text_used + length + 1 > playlist->text_capacity) {
        size_t capacity = playlist->text_capacity ? playlist->text_capacity : 4096;
        while (capacity < playlist->text_used + length + 1) capacity *= 2;
        char *grown = realloc(playlist->text, capacity);
        if (!grown) return HLS_NO_TEXT;
        playlist->text = grown;
        playlist->text_capacity = capacity;
    }
    uint32_t offset = (uint32_t)playlist->text_used;
    memcpy(playlist->text + offset, text, length);
    playlist->text[offset + length] = 0;
    playlist->text_used += length + 1;
    return offset;
}
const char *hls_text(const HlsPlaylist *playlist, uint32_t offset) {
    return playlist && playlist->text && offset < playlist->text_used ? playlist->text + offset : "";
}
static int text_is(const HlsPlaylist *playlist, uint32_t offset, const char *text, size_t length) {
    const char *stored = hls_text(playlist, offset);
    return strlen(stored) == length && !memcmp(stored, text, length);
}
void hls_free(HlsPlaylist *playlist) {
    if (!playlist) return;
    free(playlist->text);
    free(playlist->variants);
    free(playlist->renditions);
    free(playlist->segments);
    free(playlist->keys);
    free(playlist->maps);
    playlist->text = NULL;
    playlist->variants = NULL;
    playlist->renditions = NULL;
    playlist->segments = NULL;
    playlist->keys = NULL;
    playlist->maps = NULL;
    playlist->text_used = playlist->text_capacity = 0;
    playlist->variant_count = playlist->rendition_count = playlist->segment_count = playlist->key_count = playlist->map_count = 0;
}

typedef struct {
    HlsPlaylist *p;
    char base[3 * HLS_URL_LEN + 1];     /* playlist address, UTF-8 */
    size_t base_length;
    int variant_capacity, rendition_capacity, segment_capacity, key_capacity, map_capacity;
    int identity_key, other_key, map;   /* keys and init section in force; -1 = none */
    double duration;                    /* pending EXTINF */
    int has_range, range_has_offset, gap;
    uint64_t range_length, range_offset, position;
    const char *previous_uri;           /* previous segment line, for implicit byte range offsets */
    size_t previous_length;
    int previous_ranged;
    uint64_t previous_end;
    int pending_variant;                /* 1: a STREAM-INF waits for its URI; -1: a broken one, skip its URI */
    HlsVariant variant;
    int saw_stream_inf, saw_segment;
} Parser;

static int uri_valid(const Parser *parser, const char *uri, size_t length) {
    char address[HLS_URL_LEN];
    return length && resolve_utf8(parser->base, parser->base_length, uri, length, address, sizeof(address)) > 0;
}
static int tag(const char *line, size_t length, const char *name, const char **value, size_t *value_length) {
    size_t n = strlen(name);
    if (length < n || memcmp(line, name, n) || (length > n && line[n] != ':')) return 0;
    *value = length > n ? line + n + 1 : line + length;
    *value_length = length > n ? length - n - 1 : 0;
    return 1;
}
static int add_key(Parser *parser, const HlsKey *key, int *index) {
    HlsPlaylist *p = parser->p;
    if (p->key_count >= HLS_MAX_KEYS) return HLS_ERR_INVALID;
    HlsKey *grown = grow(p->keys, &parser->key_capacity, p->key_count, sizeof(HlsKey));
    if (!grown) return HLS_ERR_LOCAL;
    p->keys = grown;
    p->keys[p->key_count] = *key;
    *index = p->key_count++;
    return HLS_OK;
}
static int on_key(Parser *parser, const char *value, size_t length) {
    HlsPlaylist *p = parser->p;
    Attribute list[HLS_MAX_ATTRIBUTES];
    int count;
    if (!parse_attributes(value, length, list, &count)) return HLS_ERR_INVALID;
    const Attribute *method = find_attribute(list, count, "METHOD");
    if (!method) return HLS_ERR_INVALID;
    if (value_is(method, "NONE")) {
        parser->identity_key = parser->other_key = -1;
        return HLS_OK;
    }
    const Attribute *format = find_attribute(list, count, "KEYFORMAT");
    int identity = !format || value_is(format, "identity");
    HlsKey key;
    memset(&key, 0, sizeof(key));
    key.uri = HLS_NO_TEXT;
    key.method = identity && value_is(method, "AES-128") ? HLS_KEY_AES128 : HLS_KEY_OTHER;
    if (key.method == HLS_KEY_AES128) {
        const Attribute *uri = find_attribute(list, count, "URI"), *iv = find_attribute(list, count, "IV");
        if (!uri || !uri->value_length || (iv && !parse_iv(iv->value, iv->value_length, key.iv))) return HLS_ERR_INVALID;
        key.has_iv = iv != NULL;
        if (parser->identity_key >= 0) {
            const HlsKey *current = &p->keys[parser->identity_key];
            if (current->method == HLS_KEY_AES128 && current->has_iv == key.has_iv && !memcmp(current->iv, key.iv, 16)
                && text_is(p, current->uri, uri->value, uri->value_length)) return HLS_OK;
        }
        key.uri = text_add(p, uri->value, uri->value_length);
        if (key.uri == HLS_NO_TEXT) return HLS_ERR_LOCAL;
    } else if (!identity && parser->other_key >= 0) return HLS_OK;
    int index, code = add_key(parser, &key, &index);
    if (code) return code;
    if (identity) parser->identity_key = index;
    else parser->other_key = index;
    return HLS_OK;
}
static int current_key(const Parser *parser) {
    return parser->identity_key >= 0 ? parser->identity_key : parser->other_key;
}
static int on_map(Parser *parser, const char *value, size_t length) {
    HlsPlaylist *p = parser->p;
    Attribute list[HLS_MAX_ATTRIBUTES];
    int count, has_offset;
    if (!parse_attributes(value, length, list, &count)) return HLS_ERR_INVALID;
    const Attribute *uri = find_attribute(list, count, "URI"), *range = find_attribute(list, count, "BYTERANGE");
    if (!uri || !uri_valid(parser, uri->value, uri->value_length)) return HLS_ERR_INVALID;
    HlsMap map;
    memset(&map, 0, sizeof(map));
    if (range) {
        if (!parse_byte_range(range->value, range->value_length, &map.length, &map.offset, &has_offset)) return HLS_ERR_INVALID;
        map.has_range = 1;
    }
    map.key = current_key(parser);
    if (parser->map >= 0) {
        const HlsMap *current = &p->maps[parser->map];
        if (current->has_range == map.has_range && current->offset == map.offset && current->length == map.length
            && current->key == map.key && text_is(p, current->uri, uri->value, uri->value_length)) return HLS_OK;
    }
    if (p->map_count >= HLS_MAX_MAPS) return HLS_ERR_INVALID;
    HlsMap *grown = grow(p->maps, &parser->map_capacity, p->map_count, sizeof(HlsMap));
    if (!grown) return HLS_ERR_LOCAL;
    p->maps = grown;
    map.uri = text_add(p, uri->value, uri->value_length);
    if (map.uri == HLS_NO_TEXT) return HLS_ERR_LOCAL;
    p->maps[p->map_count] = map;
    parser->map = p->map_count++;
    return HLS_OK;
}
static int on_stream_inf(Parser *parser, const char *value, size_t length) {
    Attribute list[HLS_MAX_ATTRIBUTES];
    int count;
    const Attribute *attribute;
    parser->saw_stream_inf = 1;
    parser->pending_variant = -1;
    if (!parse_attributes(value, length, list, &count)) return HLS_OK;
    HlsVariant variant;
    memset(&variant, 0, sizeof(variant));
    variant.uri = variant.audio_group = HLS_NO_TEXT;
    if ((attribute = find_attribute(list, count, "BANDWIDTH")) && !parse_u64(attribute->value, attribute->value_length, &variant.bandwidth)) variant.bandwidth = 0;
    if ((attribute = find_attribute(list, count, "RESOLUTION")) && !parse_resolution(attribute->value, attribute->value_length, &variant.width, &variant.height))
        variant.width = variant.height = 0;
    if ((attribute = find_attribute(list, count, "AUDIO")) && attribute->value_length) {
        variant.audio_group = text_add(parser->p, attribute->value, attribute->value_length);
        if (variant.audio_group == HLS_NO_TEXT) return HLS_ERR_LOCAL;
    }
    if ((attribute = find_attribute(list, count, "CODECS"))) variant.audio_only = codecs_audio_only(attribute->value, attribute->value_length);
    if (variant.width || variant.height) variant.audio_only = 0;
    parser->variant = variant;
    parser->pending_variant = 1;
    return HLS_OK;
}
static int on_media(Parser *parser, const char *value, size_t length) {
    HlsPlaylist *p = parser->p;
    Attribute list[HLS_MAX_ATTRIBUTES];
    int count;
    if (!parse_attributes(value, length, list, &count)) return HLS_OK;
    const Attribute *type = find_attribute(list, count, "TYPE"), *group = find_attribute(list, count, "GROUP-ID");
    const Attribute *uri = find_attribute(list, count, "URI");
    if (!type || !group || !group->value_length) return HLS_OK;
    if (p->rendition_count >= HLS_MAX_RENDITIONS) return HLS_ERR_INVALID;
    HlsRendition *grown = grow(p->renditions, &parser->rendition_capacity, p->rendition_count, sizeof(HlsRendition));
    if (!grown) return HLS_ERR_LOCAL;
    p->renditions = grown;
    HlsRendition rendition;
    rendition.type = value_is(type, "AUDIO") ? HLS_MEDIA_AUDIO : value_is(type, "VIDEO") ? HLS_MEDIA_VIDEO
        : value_is(type, "SUBTITLES") ? HLS_MEDIA_SUBTITLES : HLS_MEDIA_OTHER;
    rendition.has_uri = uri && uri->value_length;
    rendition.group = text_add(p, group->value, group->value_length);
    if (rendition.group == HLS_NO_TEXT) return HLS_ERR_LOCAL;
    p->renditions[p->rendition_count++] = rendition;
    return HLS_OK;
}
static int on_tag(Parser *parser, const char *line, size_t length) {
    HlsPlaylist *p = parser->p;
    const char *value;
    size_t n;
    if (tag(line, length, "#EXTINF", &value, &n)) {
        size_t comma = 0;
        double duration;
        while (comma < n && value[comma] != ',') ++comma;
        parser->duration = parse_decimal(value, comma, &duration) ? duration : 0;
        return HLS_OK;
    }
    if (tag(line, length, "#EXT-X-BYTERANGE", &value, &n)) {
        if (!parse_byte_range(value, n, &parser->range_length, &parser->range_offset, &parser->range_has_offset)) return HLS_ERR_INVALID;
        parser->has_range = 1;
        return HLS_OK;
    }
    if (tag(line, length, "#EXT-X-KEY", &value, &n)) return on_key(parser, value, n);
    if (tag(line, length, "#EXT-X-MAP", &value, &n)) return on_map(parser, value, n);
    if (tag(line, length, "#EXT-X-MEDIA-SEQUENCE", &value, &n)) return parse_u64(value, n, &p->media_sequence) ? HLS_OK : HLS_ERR_INVALID;
    if (tag(line, length, "#EXT-X-ENDLIST", &value, &n)) { p->endlist = 1; return HLS_OK; }
    if (tag(line, length, "#EXT-X-I-FRAMES-ONLY", &value, &n)) { p->iframes_only = 1; return HLS_OK; }
    if (tag(line, length, "#EXT-X-GAP", &value, &n)) { parser->gap = 1; return HLS_OK; }
    if (tag(line, length, "#EXT-X-STREAM-INF", &value, &n)) return on_stream_inf(parser, value, n);
    if (tag(line, length, "#EXT-X-MEDIA", &value, &n)) return on_media(parser, value, n);
    return HLS_OK;
}
static int on_uri(Parser *parser, const char *line, size_t length) {
    HlsPlaylist *p = parser->p;
    if (parser->pending_variant) {
        int pending = parser->pending_variant;
        parser->pending_variant = 0;
        if (pending < 0) return HLS_OK;
        if (!uri_valid(parser, line, length) || p->variant_count >= HLS_MAX_VARIANTS) return HLS_ERR_INVALID;
        HlsVariant *grown = grow(p->variants, &parser->variant_capacity, p->variant_count, sizeof(HlsVariant));
        if (!grown) return HLS_ERR_LOCAL;
        p->variants = grown;
        HlsVariant variant = parser->variant;
        variant.uri = text_add(p, line, length);
        if (variant.uri == HLS_NO_TEXT) return HLS_ERR_LOCAL;
        p->variants[p->variant_count++] = variant;
        return HLS_OK;
    }
    parser->saw_segment = 1;
    if (!uri_valid(parser, line, length)) return HLS_ERR_INVALID;
    uint64_t offset = 0;
    if (parser->has_range) {
        if (parser->range_has_offset) offset = parser->range_offset;
        else if (parser->previous_ranged && parser->previous_length == length && !memcmp(parser->previous_uri, line, length))
            offset = parser->previous_end;
        if (offset > UINT64_MAX - parser->range_length) return HLS_ERR_INVALID;
    }
    int gap = parser->gap, has_range = parser->has_range;
    uint64_t sequence = p->media_sequence + parser->position, range_length = parser->range_length;
    double duration = parser->duration;
    parser->previous_uri = line;
    parser->previous_length = length;
    parser->previous_ranged = has_range;
    parser->previous_end = offset + range_length;
    parser->position++;
    parser->duration = 0;
    parser->has_range = parser->range_has_offset = parser->gap = 0;
    if (gap) return HLS_OK;
    if (p->segment_count >= HLS_MAX_SEGMENTS) return HLS_ERR_TOO_MANY;
    HlsSegment *grown = grow(p->segments, &parser->segment_capacity, p->segment_count, sizeof(HlsSegment));
    if (!grown) return HLS_ERR_LOCAL;
    p->segments = grown;
    HlsSegment *segment = &p->segments[p->segment_count];
    memset(segment, 0, sizeof(*segment));
    if (p->segment_count && text_is(p, p->segments[p->segment_count - 1].uri, line, length)) segment->uri = p->segments[p->segment_count - 1].uri;
    else segment->uri = text_add(p, line, length);
    if (segment->uri == HLS_NO_TEXT) return HLS_ERR_LOCAL;
    segment->has_range = has_range;
    segment->offset = offset;
    segment->length = has_range ? range_length : 0;
    segment->key = current_key(parser);
    segment->map = parser->map;
    segment->sequence = sequence;
    segment->duration = duration;
    p->duration += duration;
    p->segment_count++;
    return HLS_OK;
}
int hls_parse(const unsigned char *data, size_t size, const wchar_t *url, HlsPlaylist *out, HlsResult *result) {
    HlsResult local;
    if (!result) result = &local;
    result_clear(result);
    if (!out) return finish(result, HLS_ERR_INVALID, 0, NULL);
    memset(out, 0, sizeof(*out));
    Parser *parser = calloc(1, sizeof(Parser));
    if (!parser) return finish(result, HLS_ERR_LOCAL, HLS_FAIL_LOCAL, L"Not enough memory to read the stream playlist.");
    int code = HLS_OK, line_number = 0, header = 0;
    if (!data || !url || !wmemchr(url, 0, HLS_URL_LEN) || size > HLS_MAX_PLAYLIST || memchr(data, 0, size)
        || !to_utf8(url, parser->base, sizeof(parser->base), &parser->base_length)) code = HLS_ERR_INVALID;
    else {
        copy_text(out->url, HLS_URL_LEN, url);
        parser->p = out;
        parser->identity_key = parser->other_key = parser->map = -1;
        const char *text = (const char *)data;
        size_t at = size >= 3 && !memcmp(text, "\xEF\xBB\xBF", 3) ? 3 : 0;
        while (at < size && !code) {
            size_t end = at;
            while (end < size && text[end] != '\n' && text[end] != '\r') ++end;
            const char *line = text + at;
            size_t length = end - at;
            at = end;
            if (at < size && text[at] == '\r') { ++at; if (at < size && text[at] == '\n') ++at; }
            else if (at < size) ++at;
            ++line_number;
            trim(&line, &length);
            if (!length) continue;
            if (!header) {
                if (length >= 7 && !memcmp(line, "#EXTM3U", 7) && (length == 7 || is_blank(line[7]))) header = 1;
                else code = HLS_ERR_INVALID;
                continue;
            }
            if (line[0] == '#') {
                if (length >= 4 && !memcmp(line, "#EXT", 4)) code = length > HLS_MAX_LINE ? HLS_ERR_INVALID : on_tag(parser, line, length);
                continue;
            }
            code = length > HLS_MAX_LINE ? HLS_ERR_INVALID : on_uri(parser, line, length);
        }
        if (!code && !header) code = HLS_ERR_INVALID;
        if (!code && parser->saw_stream_inf && parser->saw_segment) code = HLS_ERR_INVALID;
        if (!code) out->type = parser->saw_stream_inf ? HLS_PLAYLIST_MASTER : HLS_PLAYLIST_MEDIA;
    }
    free(parser);
    if (code) {
        hls_free(out);
        out->type = 0;
        result->line = line_number;
        return finish(result, code, code == HLS_ERR_LOCAL ? HLS_FAIL_LOCAL : 0,
            code == HLS_ERR_LOCAL ? L"Not enough memory to read the stream playlist." : NULL);
    }
    return finish(result, HLS_OK, 0, NULL);
}

static int variant_muxed(const HlsPlaylist *master, const HlsVariant *variant) {
    if (variant->audio_group == HLS_NO_TEXT) return 1;
    const char *group = hls_text(master, variant->audio_group);
    int members = 0;
    for (int i = 0; i < master->rendition_count; ++i) {
        const HlsRendition *rendition = &master->renditions[i];
        if (rendition->type != HLS_MEDIA_AUDIO || strcmp(hls_text(master, rendition->group), group)) continue;
        if (!rendition->has_uri) return 1;
        ++members;
    }
    return members == 0;
}
static int better_variant(const HlsVariant *a, const HlsVariant *b) {
    if (a->bandwidth != b->bandwidth) return a->bandwidth > b->bandwidth;
    return (uint64_t)a->width * (uint64_t)a->height > (uint64_t)b->width * (uint64_t)b->height;
}
int hls_choose_variant(const HlsPlaylist *master, int *index) {
    return hls_choose_variant_within(master, 0, index);
}
int hls_choose_variant_within(const HlsPlaylist *master, int max_height, int *index) {
    if (index) *index = -1;
    if (!master || master->type != HLS_PLAYLIST_MASTER || master->variant_count <= 0) return HLS_ERR_INVALID;
    int best = -1, all_audio = 1;
    for (int pass = 0; pass < 2 && best < 0; ++pass) {
        for (int i = 0; i < master->variant_count; ++i) {
            const HlsVariant *variant = &master->variants[i];
            if (!variant->audio_only) all_audio = 0;
            if (variant->audio_only != pass || !variant_muxed(master, variant)) continue;
            if (best < 0 || better_variant(variant, &master->variants[best])) best = i;
        }
        if (!all_audio) break;
    }
    if (best < 0) return HLS_ERR_SEPARATE_AUDIO;
    if (max_height > 0 && !master->variants[best].audio_only) {
        /* Among the same candidates (muxed, with a picture): the best that fits, else the smallest picture. */
        int fit = -1, smallest = -1;
        for (int i = 0; i < master->variant_count; ++i) {
            const HlsVariant *variant = &master->variants[i];
            if (variant->audio_only || !variant_muxed(master, variant) || variant->height <= 0) continue;
            if (variant->height <= max_height) {
                if (fit < 0 || better_variant(variant, &master->variants[fit])) fit = i;
            } else if (smallest < 0 || variant->height < master->variants[smallest].height
                || (variant->height == master->variants[smallest].height && variant->bandwidth > master->variants[smallest].bandwidth)) {
                smallest = i;
            }
        }
        if (fit >= 0) best = fit;
        else if (smallest >= 0) best = smallest;
    }
    if (index) *index = best;
    return HLS_OK;
}
static int resolve_stored(const HlsPlaylist *playlist, uint32_t uri, wchar_t *out, size_t count) {
    const char *text = hls_text(playlist, uri);
    return resolve_text(playlist->url, text, strlen(text), out, count);
}
int hls_variant_url(const HlsPlaylist *master, int index, wchar_t *out, size_t count) {
    if (out && count) out[0] = 0;
    return master && index >= 0 && index < master->variant_count && resolve_stored(master, master->variants[index].uri, out, count);
}
int hls_segment_url(const HlsPlaylist *media, int index, wchar_t *out, size_t count) {
    if (out && count) out[0] = 0;
    return media && index >= 0 && index < media->segment_count && resolve_stored(media, media->segments[index].uri, out, count);
}
int hls_map_url(const HlsPlaylist *media, int index, wchar_t *out, size_t count) {
    if (out && count) out[0] = 0;
    return media && index >= 0 && index < media->map_count && resolve_stored(media, media->maps[index].uri, out, count);
}
int hls_key_url(const HlsPlaylist *media, int index, wchar_t *out, size_t count) {
    if (out && count) out[0] = 0;
    return media && index >= 0 && index < media->key_count && media->keys[index].method == HLS_KEY_AES128
        && resolve_stored(media, media->keys[index].uri, out, count);
}
/* 0 when the key cannot be used: SAMPLE-AES, DRM key formats, or a key that is not a web address. */
static int key_usable(const HlsPlaylist *media, int key) {
    wchar_t url[HLS_URL_LEN];
    return key < 0 || hls_key_url(media, key, url, HLS_URL_LEN);
}
int hls_check_media(const HlsPlaylist *media) {
    if (!media || media->type != HLS_PLAYLIST_MEDIA || media->iframes_only) return HLS_ERR_INVALID;
    for (int i = 0; i < media->map_count; ++i) {
        int key = media->maps[i].key;
        if (key >= media->key_count) return HLS_ERR_INVALID;
        if (!key_usable(media, key)) return HLS_ERR_PROTECTED;
        if (key >= 0 && !media->keys[key].has_iv) return HLS_ERR_INVALID;
    }
    int checked = -1;
    for (int i = 0; i < media->segment_count; ++i) {
        const HlsSegment *segment = &media->segments[i];
        if (segment->key >= media->key_count || segment->map >= media->map_count) return HLS_ERR_INVALID;
        if (segment->key != checked) {
            if (!key_usable(media, segment->key)) return HLS_ERR_PROTECTED;
            checked = segment->key;
        }
    }
    if (!media->endlist) return HLS_ERR_LIVE;
    if (!media->segment_count) return HLS_ERR_INVALID;
    return HLS_OK;
}

/* ------------------------------------------------------------------ AES-128-CBC */

static void cipher_close(Cipher *cipher) {
    if (cipher->key) BCryptDestroyKey(cipher->key);
    if (cipher->provider) BCryptCloseAlgorithmProvider(cipher->provider, 0);
    cipher->key = NULL;
    cipher->provider = NULL;
}
static int cipher_open(Cipher *cipher, const unsigned char key[16], const unsigned char iv[16]) {
    memset(cipher, 0, sizeof(*cipher));
    memcpy(cipher->iv, iv, 16);
    if (BCryptGenerateSymmetricKey(BCRYPT_AES_CBC_ALG_HANDLE, &cipher->key, NULL, 0, (PUCHAR)key, 16, 0) >= 0) return 1;
    cipher->key = NULL;
    /* Systems without the CNG pseudo handles. */
    if (BCryptOpenAlgorithmProvider(&cipher->provider, BCRYPT_AES_ALGORITHM, NULL, 0) < 0) { cipher->provider = NULL; return 0; }
    if (BCryptSetProperty(cipher->provider, BCRYPT_CHAINING_MODE, (PUCHAR)BCRYPT_CHAIN_MODE_CBC, sizeof(BCRYPT_CHAIN_MODE_CBC), 0) < 0
        || BCryptGenerateSymmetricKey(cipher->provider, &cipher->key, NULL, 0, (PUCHAR)key, 16, 0) < 0) {
        cipher->key = NULL;
        cipher_close(cipher);
        return 0;
    }
    return 1;
}
/* Whole blocks only; BCrypt leaves the last cipher block in iv, so calls chain. */
static int cipher_blocks(Cipher *cipher, const unsigned char *in, size_t size, unsigned char *out) {
    while (size) {
        ULONG part = size > (1u << 30) ? (1u << 30) : (ULONG)size, done = 0;
        if (BCryptDecrypt(cipher->key, (PUCHAR)in, part, NULL, cipher->iv, 16, out, part, &done, 0) < 0 || done != part) return 0;
        in += part;
        out += part;
        size -= part;
    }
    return 1;
}
static int pkcs7_keep(const unsigned char block[16], size_t *keep) {
    unsigned pad = block[15];
    if (pad < 1 || pad > 16) return 0;
    for (unsigned i = 16 - pad; i < 16; ++i) if (block[i] != pad) return 0;
    *keep = 16 - pad;
    return 1;
}
int hls_aes128_decrypt(const unsigned char key[16], const unsigned char iv[16], const unsigned char *in,
        size_t size, unsigned char *out, size_t *out_size, int pkcs7) {
    if (out_size) *out_size = 0;
    if (!key || !iv || !out || (!in && size) || size % 16 || (pkcs7 && !size)) return 0;
    Cipher cipher;
    if (!cipher_open(&cipher, key, iv)) return 0;
    int ok = cipher_blocks(&cipher, in, size, out);
    cipher_close(&cipher);
    size_t length = size, keep = 0;
    if (ok && pkcs7) {
        ok = pkcs7_keep(out + size - 16, &keep);
        length = size - 16 + keep;
    }
    if (ok && out_size) *out_size = length;
    return ok;
}

/* ------------------------------------------------------------------ sinks and the runner */

typedef struct { wchar_t *url; unsigned char key[16]; } CachedKey;
struct Run {
    const HlsPlaylist *media;
    const wchar_t *dir;
    HlsRunOptions options;
    int *tasks, task_count;             /* task >= 0: segment index; task < 0: init section -task - 1 */
    volatile LONG next, stop, completed;
    CRITICAL_SECTION lock;              /* progress and failure */
    CRITICAL_SECTION key_lock;          /* key cache; held while a key is fetched so each is fetched once */
    CachedKey *keys;
    int key_count, key_capacity;
    uint64_t inflight[HLS_MAX_WORKERS], segment_bytes, map_bytes, exact_total;
    int segments_done, maps_done, failed;
    HlsResult failure;
};

static int options_cancelled(const HlsRunOptions *options) {
    return options && options->cancelled && options->cancelled(options->context);
}
static int run_stopped(Run *run) {
    if (InterlockedCompareExchange(&run->stop, 0, 0)) return 1;
    if (!options_cancelled(&run->options)) return 0;
    InterlockedExchange(&run->stop, 1);
    return 1;
}
static void run_report(Run *run) {
    if (!run->options.progress) return;
    HlsProgress progress;
    memset(&progress, 0, sizeof(progress));
    progress.bytes = run->segment_bytes + run->map_bytes;
    for (int i = 0; i < HLS_MAX_WORKERS; ++i) progress.bytes += run->inflight[i];
    progress.segments_done = run->segments_done;
    progress.segments_total = run->media->segment_count;
    progress.maps_done = run->maps_done;
    progress.maps_total = run->media->map_count;
    if (run->exact_total) progress.estimate = run->exact_total;
    else if (run->segments_done) {
        uint64_t maps = run->maps_done ? run->map_bytes / (uint64_t)run->maps_done * (uint64_t)run->media->map_count : 0;
        progress.estimate = maps + run->segment_bytes / (uint64_t)run->segments_done * (uint64_t)run->media->segment_count;
    }
    if (progress.estimate && progress.estimate < progress.bytes) progress.estimate = progress.bytes;
    run->options.progress(run->options.context, &progress);
}
static void run_inflight(Run *run, int worker, uint64_t bytes, int reset) {
    if (worker < 0 || worker >= HLS_MAX_WORKERS) return;
    EnterCriticalSection(&run->lock);
    run->inflight[worker] = reset ? 0 : run->inflight[worker] + bytes;
    run_report(run);
    LeaveCriticalSection(&run->lock);
}
static void run_part_done(Run *run, int worker, int map, uint64_t bytes) {
    EnterCriticalSection(&run->lock);
    if (worker >= 0 && worker < HLS_MAX_WORKERS) run->inflight[worker] = 0;
    if (map) { run->maps_done++; run->map_bytes += bytes; }
    else { run->segments_done++; run->segment_bytes += bytes; }
    run_report(run);
    LeaveCriticalSection(&run->lock);
}
static void run_fail(Run *run, const HlsResult *problem) {
    EnterCriticalSection(&run->lock);
    if (!run->failed || problem->failure > run->failure.failure) run->failure = *problem;
    run->failed = 1;
    LeaveCriticalSection(&run->lock);
    InterlockedExchange(&run->stop, 1);
}
static int wait_for(Run *run, const HlsRunOptions *options, DWORD milliseconds) {
    for (DWORD waited = 0; waited < milliseconds; waited += 50) {
        if (run ? run_stopped(run) : options_cancelled(options)) return 0;
        Sleep(milliseconds - waited < 50 ? milliseconds - waited : 50);
    }
    return !(run ? run_stopped(run) : options_cancelled(options));
}
static DWORD retry_delay(const HlsRunOptions *options, int attempt) {
    DWORD base = options->retry_delay_ms ? options->retry_delay_ms : 500;
    if (base > HLS_MAX_DELAY) base = HLS_MAX_DELAY;
    DWORD delay = base << (attempt > 4 ? 4 : attempt);
    return delay > HLS_MAX_DELAY ? HLS_MAX_DELAY : delay;
}

static void sink_init(HlsSink *sink, uint64_t limit, const wchar_t *limit_message) {
    memset(sink, 0, sizeof(*sink));
    sink->file = INVALID_HANDLE_VALUE;
    sink->limit = limit;
    sink->limit_message = limit_message;
    sink->worker = -1;
}
static void sink_release(HlsSink *sink) {
    free(sink->data);
    sink->data = NULL;
    sink->size = sink->capacity = 0;
    cipher_close(&sink->cipher);
}
static int sink_fault(HlsSink *sink, int failure, const wchar_t *message) {
    if (!sink->fault) {
        sink->fault = failure;
        copy_text(sink->fault_message, HLS_MESSAGE_LEN, message);
    }
    return 0;
}
static int sink_fault_windows(HlsSink *sink, const wchar_t *action, DWORD code) {
    wchar_t message[HLS_MESSAGE_LEN];
    windows_message(message, HLS_MESSAGE_LEN, action, code);
    return sink_fault(sink, HLS_FAIL_LOCAL, message);
}
static int sink_store(HlsSink *sink, const unsigned char *data, size_t size) {
    if (sink->head_length < sizeof(sink->head)) {
        size_t take = sizeof(sink->head) - sink->head_length;
        if (take > size) take = size;
        memcpy(sink->head + sink->head_length, data, take);
        sink->head_length += take;
    }
    if (sink->file != INVALID_HANDLE_VALUE) {
        while (size) {
            DWORD part = size > (1u << 30) ? (1u << 30) : (DWORD)size, written = 0;
            if (!WriteFile(sink->file, data, part, &written, NULL) || written != part)
                return sink_fault_windows(sink, L"Could not save a stream part", GetLastError());
            data += part;
            size -= part;
            sink->written += part;
        }
        return 1;
    }
    if (size > sink->capacity - sink->size) {
        size_t capacity = sink->capacity ? sink->capacity : 16384;
        while (capacity - sink->size < size) capacity *= 2;
        unsigned char *grown = realloc(sink->data, capacity);
        if (!grown) return sink_fault(sink, HLS_FAIL_LOCAL, L"Not enough memory to download the stream.");
        sink->data = grown;
        sink->capacity = capacity;
    }
    memcpy(sink->data + sink->size, data, size);
    sink->size += size;
    sink->written += size;
    return 1;
}
/* Decrypts as bytes arrive. The last whole block is held back: it carries the PKCS#7 padding. */
static int sink_decrypt(HlsSink *sink, const unsigned char *data, size_t size) {
    while (size) {
        size_t take = size < HLS_BUFFER ? size : HLS_BUFFER;
        memcpy(sink->work, sink->carry, sink->carry_length);
        memcpy(sink->work + sink->carry_length, data, take);
        size_t total = sink->carry_length + take, keep = total % 16;
        if (!keep) keep = 16;
        if (keep > total) keep = total;
        size_t ready = total - keep;
        if (ready) {
            if (!cipher_blocks(&sink->cipher, sink->work, ready, sink->plain))
                return sink_fault(sink, HLS_FAIL_LOCAL, L"Windows could not decrypt the stream.");
            if (!sink_store(sink, sink->plain, ready)) return 0;
        }
        memcpy(sink->carry, sink->work + ready, keep);
        sink->carry_length = keep;
        data += take;
        size -= take;
    }
    return 1;
}
static int sink_finish(HlsSink *sink) {
    if (!sink->encrypted) return 1;
    unsigned char block[16];
    size_t keep;
    if (sink->carry_length != 16 || !cipher_blocks(&sink->cipher, sink->carry, 16, block) || !pkcs7_keep(block, &keep))
        return sink_fault(sink, HLS_FAIL_SOURCE, L"A segment could not be decrypted (wrong key or damaged data).");
    sink->carry_length = 0;
    return !keep || sink_store(sink, block, keep);
}
static int sink_stopped(HlsSink *sink) {
    return sink->run ? run_stopped(sink->run) : options_cancelled(sink->options);
}
int hls_sink_write(HlsSink *sink, const void *data, size_t size) {
    if (!sink || sink->fault) return 0;
    if (sink_stopped(sink)) {
        sink->fault = SINK_STOPPED;
        return 0;
    }
    if (!size) return 1;
    if (!data) return sink_fault(sink, HLS_FAIL_SOURCE, L"The server sent no data.");
    if (size > sink->limit - sink->received) return sink_fault(sink, HLS_FAIL_SOURCE, sink->limit_message);
    sink->received += size;
    if (!(sink->encrypted ? sink_decrypt(sink, data, size) : sink_store(sink, data, size))) return 0;
    if (sink->run) run_inflight(sink->run, sink->worker, size, 0);
    return 1;
}
static int response_ok(const HlsResponse *response) {
    return !response->status || (response->status >= 200 && response->status <= 299);
}
static void fetch_problem(const HlsSink *sink, const HlsResponse *response, const wchar_t *what, HlsResult *problem) {
    result_clear(problem);
    problem->status = response->status;
    if (sink->fault > 0) {
        problem->failure = sink->fault;
        copy_text(problem->message, HLS_MESSAGE_LEN, sink->fault_message);
    } else {
        int failure = response->failure;
        if (failure != HLS_FAIL_NETWORK && failure != HLS_FAIL_SOURCE)
            failure = response->status >= 300 ? hls_status_failure(response->status) : HLS_FAIL_NETWORK;
        problem->failure = failure;
        if (response->message[0] && wmemchr(response->message, 0, HLS_MESSAGE_LEN)) copy_text(problem->message, HLS_MESSAGE_LEN, response->message);
        else if (response->status) swprintf(problem->message, HLS_MESSAGE_LEN, L"The server answered HTTP %d for %ls.", response->status, what);
        else swprintf(problem->message, HLS_MESSAGE_LEN, L"Could not download %ls.", what);
    }
    problem->code = problem->failure == HLS_FAIL_LOCAL ? HLS_ERR_LOCAL : HLS_ERR_FETCH;
}
static void set_problem(HlsResult *problem, int failure, const wchar_t *message) {
    result_clear(problem);
    problem->failure = failure;
    problem->code = failure == HLS_FAIL_LOCAL ? HLS_ERR_LOCAL : HLS_ERR_FETCH;
    copy_text(problem->message, HLS_MESSAGE_LEN, message);
}
static int looks_like_page(const unsigned char *head, size_t length) {
    static const char *const marks[] = { "<!doctype", "<html", "<?xml", "<head", "<body", "#extm3u" };
    size_t i = length >= 3 && head[0] == 0xEF && head[1] == 0xBB && head[2] == 0xBF ? 3 : 0;
    while (i < length && (head[i] == ' ' || head[i] == '\t' || head[i] == '\r' || head[i] == '\n')) ++i;
    for (size_t m = 0; m < sizeof(marks) / sizeof(marks[0]); ++m) {
        size_t n = strlen(marks[m]);
        if (length - i >= n && !_strnicmp((const char *)head + i, marks[m], n)) return 1;
    }
    return 0;
}

/* ------------------------------------------------------------------ parts folder */

typedef struct { int segments_done, maps_done; uint64_t segment_bytes, map_bytes; } Totals;

static int join_path(wchar_t *out, size_t count, const wchar_t *dir, const wchar_t *name) {
    size_t n = wcslen(dir);
    int written = swprintf(out, count, L"%ls%ls%ls", dir, n && dir[n - 1] != L'\\' && dir[n - 1] != L'/' ? L"\\" : L"", name);
    return written > 0 && (size_t)written < count;
}
static int part_path(const wchar_t *dir, int map, int index, const wchar_t *extension, wchar_t *out) {
    wchar_t name[48];
    swprintf(name, 48, L"%ls-%05d.%ls", map ? L"map" : L"seg", index, extension);
    return join_path(out, HLS_PATH_LEN, dir, name);
}
/* "seg-00012.part", "map-00000.tmp" */
static int parse_part_name(const wchar_t *name, int *map, int *index, int *finished) {
    if (!wcsncmp(name, L"seg-", 4)) *map = 0;
    else if (!wcsncmp(name, L"map-", 4)) *map = 1;
    else return 0;
    int value = 0;
    for (int i = 4; i < 9; ++i) {
        if (name[i] < L'0' || name[i] > L'9') return 0;
        value = value * 10 + (name[i] - L'0');
    }
    if (!wcscmp(name + 9, L".part")) *finished = 1;
    else if (!wcscmp(name + 9, L".tmp")) *finished = 0;
    else return 0;
    *index = value;
    return 1;
}
static int make_directory(const wchar_t *path) {
    wchar_t temp[HLS_PATH_LEN];
    size_t n = wcslen(path), first = 3;
    if (!n || n >= HLS_PATH_LEN) return 0;
    copy_text(temp, HLS_PATH_LEN, path);
    if (n > 2 && temp[0] == L'\\' && temp[1] == L'\\') {
        wchar_t *server_end = wcschr(temp + 2, L'\\');
        wchar_t *share_end = server_end ? wcschr(server_end + 1, L'\\') : NULL;
        first = share_end ? (size_t)(share_end - temp + 1) : n;
    }
    for (size_t i = first; i < n; ++i) if (temp[i] == L'\\' || temp[i] == L'/') {
        wchar_t old = temp[i];
        temp[i] = 0;
        if (!CreateDirectoryW(temp, NULL) && GetLastError() != ERROR_ALREADY_EXISTS) return 0;
        temp[i] = old;
    }
    if (CreateDirectoryW(temp, NULL)) return 1;
    DWORD attributes = GetFileAttributesW(temp);
    return attributes != INVALID_FILE_ATTRIBUTES && (attributes & FILE_ATTRIBUTE_DIRECTORY);
}
/* What the parts belong to: segment and init section counts and the chosen variant. */
typedef struct { int segments, maps, width, height; unsigned long long bandwidth; } Plan;

static void plan_of(const HlsPlaylist *media, Plan *plan) {
    plan->segments = media->segment_count;
    plan->maps = media->map_count;
    plan->bandwidth = media->bandwidth;
    plan->width = media->width;
    plan->height = media->height;
}
static int read_plan(const wchar_t *dir, Plan *plan) {
    wchar_t path[HLS_PATH_LEN];
    char text[256], tail;
    DWORD received = 0;
    if (!join_path(path, HLS_PATH_LEN, dir, PLAN_NAME)) return 0;
    HANDLE file = CreateFileW(path, GENERIC_READ, FILE_SHARE_READ, NULL, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, NULL);
    if (file == INVALID_HANDLE_VALUE) return 0;
    BOOL ok = ReadFile(file, text, sizeof(text) - 1, &received, NULL);
    CloseHandle(file);
    if (!ok) return 0;
    text[received] = 0;
    int version;
    Plan read;
    if (sscanf(text, "delta-hls %d segments %d maps %d variant %llu %dx%d %c", &version, &read.segments, &read.maps,
            &read.bandwidth, &read.width, &read.height, &tail) != 6 || version != 1
        || read.segments < 0 || read.segments > HLS_MAX_SEGMENTS || read.maps < 0 || read.maps > HLS_MAX_MAPS) return 0;
    *plan = read;
    return 1;
}
static int same_plan(const Plan *a, const Plan *b) {
    return a->segments == b->segments && a->maps == b->maps && a->bandwidth == b->bandwidth && a->width == b->width && a->height == b->height;
}
static int write_plan(const wchar_t *dir, const Plan *plan) {
    wchar_t path[HLS_PATH_LEN], temporary[HLS_PATH_LEN];
    char text[160];
    DWORD written = 0;
    if (!join_path(path, HLS_PATH_LEN, dir, PLAN_NAME) || !join_path(temporary, HLS_PATH_LEN, dir, PLAN_NAME L".tmp")) return 0;
    int length = snprintf(text, sizeof(text), "delta-hls 1\nsegments %d\nmaps %d\nvariant %llu %dx%d\n",
        plan->segments, plan->maps, plan->bandwidth, plan->width, plan->height);
    HANDLE file = CreateFileW(temporary, GENERIC_WRITE, 0, NULL, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, NULL);
    if (file == INVALID_HANDLE_VALUE) return 0;
    int ok = length > 0 && WriteFile(file, text, (DWORD)length, &written, NULL) && written == (DWORD)length && FlushFileBuffers(file);
    CloseHandle(file);
    if (ok) ok = MoveFileExW(temporary, path, MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH);
    if (!ok) DeleteFileW(temporary);
    return ok;
}
static void delete_own_files(const wchar_t *dir) {
    wchar_t pattern[HLS_PATH_LEN], path[HLS_PATH_LEN];
    WIN32_FIND_DATAW data;
    if (!join_path(pattern, HLS_PATH_LEN, dir, L"*")) return;
    HANDLE find = FindFirstFileW(pattern, &data);
    if (find == INVALID_HANDLE_VALUE) return;
    do {
        int map, index, finished;
        if (data.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) continue;
        if ((parse_part_name(data.cFileName, &map, &index, &finished) || !wcscmp(data.cFileName, PLAN_NAME)
            || !wcscmp(data.cFileName, PLAN_NAME L".tmp")) && join_path(path, HLS_PATH_LEN, dir, data.cFileName)) DeleteFileW(path);
    } while (FindNextFileW(find, &data));
    FindClose(find);
}
/* Counts finished parts. With tidy, leftovers (temporary, empty or out of range) are deleted. */
static void scan_parts(const wchar_t *dir, int segments, int maps, unsigned char *done, Totals *totals, int tidy) {
    wchar_t pattern[HLS_PATH_LEN], path[HLS_PATH_LEN];
    WIN32_FIND_DATAW data;
    memset(totals, 0, sizeof(*totals));
    if (!join_path(pattern, HLS_PATH_LEN, dir, L"*")) return;
    HANDLE find = FindFirstFileW(pattern, &data);
    if (find == INVALID_HANDLE_VALUE) return;
    do {
        int map, index, finished;
        if ((data.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) || !parse_part_name(data.cFileName, &map, &index, &finished)) continue;
        uint64_t size = ((uint64_t)data.nFileSizeHigh << 32) | data.nFileSizeLow;
        if (!finished || !size || index >= (map ? maps : segments)) {
            if (tidy && join_path(path, HLS_PATH_LEN, dir, data.cFileName)) DeleteFileW(path);
            continue;
        }
        if (done) done[map ? segments + index : index] = 1;
        if (map) { totals->maps_done++; totals->map_bytes += size; }
        else { totals->segments_done++; totals->segment_bytes += size; }
    } while (FindNextFileW(find, &data));
    FindClose(find);
}
static int prepare_parts(const wchar_t *dir, const HlsPlaylist *media, unsigned char *done, Totals *totals, int *fresh, HlsResult *result) {
    wchar_t message[HLS_MESSAGE_LEN];
    Plan wanted, found;
    memset(totals, 0, sizeof(*totals));
    if (!dir || !*dir || wcslen(dir) + 24 >= HLS_PATH_LEN)
        return finish(result, HLS_ERR_LOCAL, HLS_FAIL_LOCAL, L"The folder for the stream parts has too long a path.");
    if (!make_directory(dir)) {
        windows_message(message, HLS_MESSAGE_LEN, L"Could not create the folder for the stream parts", GetLastError());
        return finish(result, HLS_ERR_LOCAL, HLS_FAIL_LOCAL, message);
    }
    plan_of(media, &wanted);
    *fresh = !read_plan(dir, &found) || !same_plan(&found, &wanted);
    if (*fresh) {
        delete_own_files(dir);
        if (!write_plan(dir, &wanted)) {
            windows_message(message, HLS_MESSAGE_LEN, L"Could not write the stream plan", GetLastError());
            return finish(result, HLS_ERR_LOCAL, HLS_FAIL_LOCAL, message);
        }
    }
    scan_parts(dir, media->segment_count, media->map_count, done, totals, 1);
    return HLS_OK;
}
static void fill_state(HlsPartsState *state, const Totals *totals, int segments, int maps, int fresh) {
    state->fresh = fresh || !(totals->segments_done + totals->maps_done);
    state->segments_done = totals->segments_done;
    state->segments_total = segments;
    state->maps_done = totals->maps_done;
    state->maps_total = maps;
    state->bytes_done = totals->segment_bytes + totals->map_bytes;
}
int hls_parts_prepare(const wchar_t *dir, const HlsPlaylist *media, HlsPartsState *state, HlsResult *result) {
    HlsResult local;
    Totals totals;
    int fresh = 1;
    if (!result) result = &local;
    result_clear(result);
    if (state) memset(state, 0, sizeof(*state));
    if (!media || media->type != HLS_PLAYLIST_MEDIA) return finish(result, HLS_ERR_INVALID, 0, NULL);
    int code = prepare_parts(dir, media, NULL, &totals, &fresh, result);
    if (code) return code;
    if (state) fill_state(state, &totals, media->segment_count, media->map_count, fresh);
    return finish(result, HLS_OK, 0, NULL);
}
int hls_parts_scan(const wchar_t *dir, HlsPartsState *state) {
    Totals totals;
    Plan plan;
    if (state) memset(state, 0, sizeof(*state));
    if (!dir || !*dir || wcslen(dir) + 24 >= HLS_PATH_LEN || !read_plan(dir, &plan)) return 0;
    scan_parts(dir, plan.segments, plan.maps, NULL, &totals, 0);
    if (state) fill_state(state, &totals, plan.segments, plan.maps, 0);
    return 1;
}
void hls_parts_clear(const wchar_t *dir) {
    if (!dir || !*dir || wcslen(dir) + 24 >= HLS_PATH_LEN) return;
    delete_own_files(dir);
    RemoveDirectoryW(dir);
}

/* ------------------------------------------------------------------ fetching */

enum { PART_DONE, PART_FAILED, PART_STOPPED };

/* 1 = key in hand, 0 = failed (problem filled), -1 = stopped. */
static int run_key(Run *run, int key_index, int attempt, unsigned char key[16], HlsResult *problem) {
    wchar_t url[HLS_URL_LEN];
    if (!hls_key_url(run->media, key_index, url, HLS_URL_LEN)) {
        set_problem(problem, HLS_FAIL_SOURCE, L"The stream's key address is not valid.");
        return 0;
    }
    EnterCriticalSection(&run->key_lock);
    for (int i = 0; i < run->key_count; ++i) if (!wcscmp(run->keys[i].url, url)) {
        memcpy(key, run->keys[i].key, 16);
        LeaveCriticalSection(&run->key_lock);
        return 1;
    }
    HlsSink sink;
    sink_init(&sink, 1024, L"The stream's key is not valid.");
    sink.run = run;
    HlsRequest request = { .url = url, .kind = HLS_FETCH_KEY, .attempt = attempt };
    HlsResponse response;
    memset(&response, 0, sizeof(response));
    int ok = run->options.fetch(run->options.fetch_context, &request, &sink, &response) && !sink.fault && response_ok(&response);
    if (ok && sink.size != 16) ok = sink_fault(&sink, HLS_FAIL_SOURCE, L"The stream's key is not valid.");
    if (ok) {
        memcpy(key, sink.data, 16);
        CachedKey *grown = grow(run->keys, &run->key_capacity, run->key_count, sizeof(CachedKey));
        wchar_t *copy = grown ? _wcsdup(url) : NULL;
        if (grown) run->keys = grown;
        if (copy) {
            run->keys[run->key_count].url = copy;
            memcpy(run->keys[run->key_count].key, key, 16);
            run->key_count++;
        }
    }
    int stopped = !ok && (sink.fault == SINK_STOPPED || run_stopped(run));
    if (!ok && !stopped) fetch_problem(&sink, &response, L"the stream key", problem);
    sink_release(&sink);
    LeaveCriticalSection(&run->key_lock);
    return ok ? 1 : stopped ? -1 : 0;
}
static int run_part(Run *run, int worker, int task, int attempt, unsigned char *buffers, HlsResult *problem) {
    const HlsPlaylist *media = run->media;
    int is_map = task < 0, index = is_map ? -task - 1 : task;
    const HlsMap *map = is_map ? &media->maps[index] : NULL;
    const HlsSegment *segment = is_map ? NULL : &media->segments[index];
    int key_index = is_map ? map->key : segment->key, has_range = is_map ? map->has_range : segment->has_range;
    uint64_t offset = is_map ? map->offset : segment->offset, length = is_map ? map->length : segment->length;
    wchar_t url[HLS_URL_LEN], temporary[HLS_PATH_LEN], finished[HLS_PATH_LEN];
    unsigned char key[16], iv[16];
    result_clear(problem);
    if (!(is_map ? hls_map_url(media, index, url, HLS_URL_LEN) : hls_segment_url(media, index, url, HLS_URL_LEN))) {
        set_problem(problem, HLS_FAIL_SOURCE, L"A segment address in the playlist is not valid.");
        problem->item = is_map ? -1 : index;
        return PART_FAILED;
    }
    if (!part_path(run->dir, is_map, index, L"tmp", temporary) || !part_path(run->dir, is_map, index, L"part", finished)) {
        set_problem(problem, HLS_FAIL_LOCAL, L"The folder for the stream parts has too long a path.");
        return PART_FAILED;
    }
    if (key_index >= 0) {
        int got = run_key(run, key_index, attempt, key, problem);
        if (got < 0) return PART_STOPPED;
        if (!got) { problem->item = is_map ? -1 : index; return PART_FAILED; }
        const HlsKey *entry = &media->keys[key_index];
        if (entry->has_iv) memcpy(iv, entry->iv, 16);
        else if (is_map) {
            set_problem(problem, HLS_FAIL_SOURCE, L"The stream's key information is not valid.");
            return PART_FAILED;
        } else {
            memset(iv, 0, 8);
            for (int i = 0; i < 8; ++i) iv[15 - i] = (unsigned char)(segment->sequence >> (8 * i));
        }
    }
    HANDLE file = CreateFileW(temporary, GENERIC_WRITE, 0, NULL, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, NULL);
    if (file == INVALID_HANDLE_VALUE) {
        set_problem(problem, HLS_FAIL_LOCAL, L"");
        windows_message(problem->message, HLS_MESSAGE_LEN, L"Could not create a stream part", GetLastError());
        return PART_FAILED;
    }
    HlsSink sink;
    sink_init(&sink, has_range ? length : HLS_MAX_SEGMENT_BYTES,
        has_range ? L"The server sent more than the requested part of the stream." : L"A stream segment is too large.");
    sink.file = file;
    sink.run = run;
    sink.worker = worker;
    if (key_index >= 0) {
        if (!cipher_open(&sink.cipher, key, iv)) {
            CloseHandle(file);
            DeleteFileW(temporary);
            set_problem(problem, HLS_FAIL_LOCAL, L"Windows could not start AES decryption.");
            return PART_FAILED;
        }
        sink.encrypted = 1;
        sink.work = buffers;
        sink.plain = buffers + HLS_BUFFER + 16;
    }
    HlsRequest request = { .url = url, .kind = is_map ? HLS_FETCH_MAP : HLS_FETCH_SEGMENT, .has_range = has_range,
        .offset = offset, .length = length, .attempt = attempt };
    HlsResponse response;
    memset(&response, 0, sizeof(response));
    int ok = run->options.fetch(run->options.fetch_context, &request, &sink, &response) && !sink.fault && response_ok(&response);
    if (ok) ok = sink_finish(&sink);
    if (ok && has_range && sink.received != length) ok = sink_fault(&sink, HLS_FAIL_SOURCE, L"The server sent the wrong part of the stream.");
    if (ok && !sink.written) ok = sink_fault(&sink, HLS_FAIL_SOURCE, L"The server sent an empty segment.");
    if (ok && looks_like_page(sink.head, sink.head_length)) ok = sink_fault(&sink, HLS_FAIL_SOURCE, L"The server sent a web page instead of video data.");
    if (ok && !FlushFileBuffers(file)) ok = sink_fault_windows(&sink, L"Could not save a stream part", GetLastError());
    CloseHandle(file);
    sink_release(&sink);
    if (ok && !MoveFileExW(temporary, finished, MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH))
        ok = sink_fault_windows(&sink, L"Could not save a stream part", GetLastError());
    if (!ok) {
        DeleteFileW(temporary);
        run_inflight(run, worker, 0, 1);
        if (sink.fault == SINK_STOPPED || run_stopped(run)) return PART_STOPPED;
        fetch_problem(&sink, &response, is_map ? L"the stream's init section" : L"a segment", problem);
        problem->item = is_map ? -1 : index;
        return PART_FAILED;
    }
    run_part_done(run, worker, is_map, sink.written);
    return PART_DONE;
}
typedef struct { Run *run; int index; } Worker;
static DWORD WINAPI run_worker(void *argument) {
    Worker *worker = argument;
    Run *run = worker->run;
    HlsResult problem;
    unsigned char *buffers = malloc(2 * (HLS_BUFFER + 16));
    if (!buffers) {
        set_problem(&problem, HLS_FAIL_LOCAL, L"Not enough memory to download the stream.");
        run_fail(run, &problem);
        return 0;
    }
    while (!run_stopped(run)) {
        LONG claim = InterlockedIncrement(&run->next) - 1;
        if (claim >= run->task_count) break;
        for (int attempt = 0; attempt < HLS_ATTEMPTS; ++attempt) {
            int outcome = run_part(run, worker->index, run->tasks[claim], attempt, buffers, &problem);
            if (outcome == PART_DONE) { InterlockedIncrement(&run->completed); break; }
            if (outcome == PART_STOPPED) break;
            if (problem.failure == HLS_FAIL_LOCAL || attempt + 1 == HLS_ATTEMPTS) { run_fail(run, &problem); break; }
            if (!wait_for(run, NULL, retry_delay(&run->options, attempt))) break;
        }
    }
    free(buffers);
    return 0;
}
static uint64_t exact_total(const HlsPlaylist *media) {
    uint64_t total = 0;
    for (int i = 0; i < media->map_count; ++i) {
        if (!media->maps[i].has_range || media->maps[i].key >= 0) return 0;
        total += media->maps[i].length;
    }
    for (int i = 0; i < media->segment_count; ++i) {
        if (!media->segments[i].has_range || media->segments[i].key >= 0) return 0;
        total += media->segments[i].length;
    }
    return total;
}
int hls_download(const HlsPlaylist *media, const wchar_t *dir, const HlsRunOptions *options, HlsResult *result) {
    HlsResult local;
    if (!result) result = &local;
    result_clear(result);
    if (!media || !dir || !*dir || !options || !options->fetch) return finish(result, HLS_ERR_INVALID, 0, NULL);
    int code = hls_check_media(media);
    if (code) return finish(result, code, 0, NULL);
    Run run;
    memset(&run, 0, sizeof(run));
    run.media = media;
    run.dir = dir;
    run.options = *options;
    int items = media->segment_count + media->map_count, fresh;
    unsigned char *done = calloc((size_t)items, 1);
    run.tasks = malloc((size_t)items * sizeof(int));
    if (!done || !run.tasks) {
        free(done);
        free(run.tasks);
        return finish(result, HLS_ERR_LOCAL, HLS_FAIL_LOCAL, L"Not enough memory to download the stream.");
    }
    Totals totals;
    code = prepare_parts(dir, media, done, &totals, &fresh, result);
    if (code) {
        free(done);
        free(run.tasks);
        return code;
    }
    run.segments_done = totals.segments_done;
    run.segment_bytes = totals.segment_bytes;
    run.maps_done = totals.maps_done;
    run.map_bytes = totals.map_bytes;
    for (int i = 0; i < media->map_count; ++i) if (!done[media->segment_count + i]) run.tasks[run.task_count++] = -i - 1;
    for (int i = 0; i < media->segment_count; ++i) if (!done[i]) run.tasks[run.task_count++] = i;
    free(done);
    run.exact_total = exact_total(media);
    InitializeCriticalSection(&run.lock);
    InitializeCriticalSection(&run.key_lock);
    EnterCriticalSection(&run.lock);
    run_report(&run);
    LeaveCriticalSection(&run.lock);
    int workers = options->workers < 1 ? 1 : options->workers > HLS_MAX_WORKERS ? HLS_MAX_WORKERS : options->workers;
    if (workers > run.task_count) workers = run.task_count;
    HANDLE threads[HLS_MAX_WORKERS] = { 0 };
    Worker list[HLS_MAX_WORKERS];
    int started = 0;
    DWORD start_error = 0;
    for (int i = 0; i < workers; ++i) {
        list[i].run = &run;
        list[i].index = i;
        threads[i] = CreateThread(NULL, 0, run_worker, &list[i], 0, NULL);
        if (threads[i]) ++started;
        else start_error = GetLastError();
    }
    if (run.task_count && !started) {
        HlsResult problem;
        set_problem(&problem, HLS_FAIL_LOCAL, L"");
        windows_message(problem.message, HLS_MESSAGE_LEN, L"Could not start a download connection", start_error);
        run_fail(&run, &problem);
    }
    for (int i = 0; i < workers; ++i) if (threads[i]) {
        WaitForSingleObject(threads[i], INFINITE);
        CloseHandle(threads[i]);
    }
    if (run.completed == run.task_count) code = finish(result, HLS_OK, 0, NULL);
    else if (run.failed) {
        *result = run.failure;
        code = result->code;
    } else code = finish(result, HLS_ERR_CANCELLED, 0, NULL);
    for (int i = 0; i < run.key_count; ++i) free(run.keys[i].url);
    free(run.keys);
    free(run.tasks);
    DeleteCriticalSection(&run.key_lock);
    DeleteCriticalSection(&run.lock);
    return code;
}
static int load_playlist(const wchar_t *url, const HlsRunOptions *options, HlsPlaylist *out, HlsResult *result) {
    for (int attempt = 0; ; ++attempt) {
        if (options_cancelled(options)) return finish(result, HLS_ERR_CANCELLED, 0, NULL);
        HlsSink sink;
        sink_init(&sink, HLS_MAX_PLAYLIST, L"The stream playlist is larger than 8 MiB.");
        sink.options = options;
        HlsRequest request = { .url = url, .kind = HLS_FETCH_PLAYLIST, .attempt = attempt };
        HlsResponse response;
        memset(&response, 0, sizeof(response));
        int ok = options->fetch(options->fetch_context, &request, &sink, &response) && !sink.fault && response_ok(&response);
        if (ok) {
            const wchar_t *base = response.final_url[0] && wmemchr(response.final_url, 0, HLS_URL_LEN) ? response.final_url : url;
            int code = hls_parse(sink.data ? sink.data : (const unsigned char *)"", sink.size, base, out, result);
            sink_release(&sink);
            return code;
        }
        HlsResult problem;
        int stopped = sink.fault == SINK_STOPPED || options_cancelled(options);
        if (!stopped) fetch_problem(&sink, &response, L"the playlist", &problem);
        sink_release(&sink);
        if (stopped) return finish(result, HLS_ERR_CANCELLED, 0, NULL);
        if (problem.failure == HLS_FAIL_LOCAL || attempt + 1 >= HLS_ATTEMPTS) {
            *result = problem;
            return problem.code;
        }
        if (!wait_for(NULL, options, retry_delay(options, attempt))) return finish(result, HLS_ERR_CANCELLED, 0, NULL);
    }
}
int hls_prepare(const wchar_t *url, const HlsRunOptions *options, HlsPlaylist *media, HlsResult *result) {
    HlsResult local;
    HlsPlaylist first;
    wchar_t checked[HLS_URL_LEN];
    if (!result) result = &local;
    result_clear(result);
    if (!media) return finish(result, HLS_ERR_INVALID, 0, NULL);
    memset(media, 0, sizeof(*media));
    if (!url || !options || !options->fetch || !hls_resolve(url, L"", checked, HLS_URL_LEN)) return finish(result, HLS_ERR_INVALID, 0, NULL);
    int code = load_playlist(url, options, &first, result);
    if (code) return code;
    if (first.type == HLS_PLAYLIST_MEDIA) *media = first;
    else {
        int index;
        wchar_t variant[HLS_URL_LEN];
        code = hls_choose_variant_within(&first, options->max_height, &index);
        if (!code && !hls_variant_url(&first, index, variant, HLS_URL_LEN)) code = HLS_ERR_INVALID;
        if (code) {
            hls_free(&first);
            return finish(result, code, 0, NULL);
        }
        code = load_playlist(variant, options, media, result);
        if (!code && media->type != HLS_PLAYLIST_MEDIA) {
            hls_free(media);
            code = finish(result, HLS_ERR_INVALID, 0, NULL);
        }
        if (!code) {
            copy_text(media->master_url, HLS_URL_LEN, first.url);
            media->bandwidth = first.variants[index].bandwidth;
            media->width = first.variants[index].width;
            media->height = first.variants[index].height;
        }
        hls_free(&first);
        if (code) return code;
    }
    code = hls_check_media(media);
    if (code) {
        hls_free(media);
        return finish(result, code, 0, NULL);
    }
    return finish(result, HLS_OK, 0, NULL);
}

/* ------------------------------------------------------------------ output */

static int path_ends(const char *uri, const char *extension) {
    size_t length = strcspn(uri, "?#"), n = strlen(extension);
    return length >= n && !_strnicmp(uri + length - n, extension, n);
}
const wchar_t *hls_output_extension(const HlsPlaylist *media) {
    if (!media || media->type != HLS_PLAYLIST_MEDIA) return L".ts";
    if (media->map_count) return path_ends(hls_text(media, media->maps[0].uri), ".ts") ? L".ts" : L".mp4";
    if (media->segment_count) {
        const char *uri = hls_text(media, media->segments[0].uri);
        if (path_ends(uri, ".aac")) return L".aac";
        if (path_ends(uri, ".mp3")) return L".mp3";
        if (path_ends(uri, ".ac3")) return L".ac3";
        if (path_ends(uri, ".ec3")) return L".ec3";
    }
    return L".ts";
}
static int reserved_name(const wchar_t *name) {
    static const wchar_t *const devices[] = { L"CON", L"PRN", L"AUX", L"NUL" };
    size_t stem = wcscspn(name, L".");
    for (size_t i = 0; i < 4; ++i) if (stem == 3 && !_wcsnicmp(name, devices[i], 3)) return 1;
    return stem == 4 && (!_wcsnicmp(name, L"COM", 3) || !_wcsnicmp(name, L"LPT", 3)) && name[3] >= L'1' && name[3] <= L'9';
}
/* Windows-safe name of at most HLS_NAME_CHARS characters; out holds HLS_NAME_CHARS + 1. */
static void clean_name(const wchar_t *source, size_t length, wchar_t *out) {
    size_t used = 0;
    int space = 0;
    for (size_t i = 0; i < length && source[i] && used < HLS_NAME_CHARS; ++i) {
        wchar_t c = source[i];
        if (c == L' ' || c == L'\t' || c == L'\r' || c == L'\n' || c == 0xA0 || c == 0x3000) { space = used > 0; continue; }
        if (c < 32 || c == 127 || wcschr(L"<>:\"/\\|?*", c)) c = L'_';
        if (space) {
            out[used++] = L' ';
            space = 0;
            if (used >= HLS_NAME_CHARS) break;
        }
        out[used++] = c;
    }
    if (used && out[used - 1] >= 0xD800 && out[used - 1] <= 0xDBFF) --used;
    while (used && (out[used - 1] == L'.' || out[used - 1] == L' ')) --used;
    out[used] = 0;
    if (used && reserved_name(out)) {
        if (used >= HLS_NAME_CHARS) used = HLS_NAME_CHARS - 1;
        wmemmove(out + 1, out, used);
        out[0] = L'_';
        out[used + 1] = 0;
    }
}
static void url_stem(const wchar_t *url, wchar_t *out) {
    char text[3 * HLS_URL_LEN + 1], bytes[3 * HLS_URL_LEN + 1];
    wchar_t wide[HLS_URL_LEN];
    size_t length, used = 0;
    Reference reference;
    out[0] = 0;
    if (!url || !wmemchr(url, 0, HLS_URL_LEN) || !to_utf8(url, text, sizeof(text), &length)) return;
    split_reference(text, length, &reference);
    const char *path = reference.path.text;
    size_t start = reference.path.length;
    while (start && path[start - 1] != '/') --start;
    for (size_t i = start; i < reference.path.length; ++i) {
        int high, low;
        if (path[i] == '%' && i + 2 < reference.path.length
            && (high = hex_digit(path[i + 1])) >= 0 && (low = hex_digit(path[i + 2])) >= 0) {
            bytes[used++] = (high || low) ? (char)(high * 16 + low) : '_';
            i += 2;
        } else bytes[used++] = path[i];
    }
    bytes[used] = 0;
    if (used >= 5 && !_stricmp(bytes + used - 5, ".m3u8")) bytes[used -= 5] = 0;
    else if (used >= 4 && !_stricmp(bytes + used - 4, ".m3u")) bytes[used -= 4] = 0;
    if (!used) return;
    if (MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, bytes, -1, wide, HLS_URL_LEN) <= 0) {
        size_t i = 0;
        for (; i < used && i + 1 < HLS_URL_LEN; ++i) wide[i] = (unsigned char)bytes[i] < 128 ? (wchar_t)bytes[i] : L'_';
        wide[i] = 0;
    }
    clean_name(wide, wcslen(wide), out);
}
void hls_output_name(const wchar_t *title, const wchar_t *url, const wchar_t *extension, wchar_t *out, size_t count) {
    wchar_t name[HLS_NAME_CHARS + 1] = L"";
    if (!out || !count) return;
    if (title) clean_name(title, wcslen(title), name);
    if (!name[0]) url_stem(url, name);
    if (!name[0]) copy_text(name, HLS_NAME_CHARS + 1, L"video");
    if (swprintf(out, count, L"%ls%ls", name, extension ? extension : L"") < 0) copy_text(out, count, L"");
}

/* ------------------------------------------------------------------ assembly */

static int copy_part(HANDLE output, const wchar_t *path, unsigned char *buffer, uint64_t *copied, HlsResult *result) {
    wchar_t message[HLS_MESSAGE_LEN];
    LARGE_INTEGER size;
    HANDLE input = CreateFileW(path, GENERIC_READ, FILE_SHARE_READ, NULL, OPEN_EXISTING, FILE_FLAG_SEQUENTIAL_SCAN, NULL);
    if (input == INVALID_HANDLE_VALUE) {
        windows_message(message, HLS_MESSAGE_LEN, L"A stream part is missing", GetLastError());
        finish(result, HLS_ERR_LOCAL, HLS_FAIL_LOCAL, message);
        return 0;
    }
    uint64_t total = 0;
    int ok = GetFileSizeEx(input, &size);
    while (ok) {
        DWORD received = 0, written = 0;
        if (!ReadFile(input, buffer, HLS_COPY_BUFFER, &received, NULL)) {
            windows_message(message, HLS_MESSAGE_LEN, L"Could not read a stream part", GetLastError());
            finish(result, HLS_ERR_LOCAL, HLS_FAIL_LOCAL, message);
            ok = 0;
            break;
        }
        if (!received) break;
        if (!WriteFile(output, buffer, received, &written, NULL) || written != received) {
            windows_message(message, HLS_MESSAGE_LEN, L"Could not write the video file", GetLastError());
            finish(result, HLS_ERR_LOCAL, HLS_FAIL_LOCAL, message);
            ok = 0;
            break;
        }
        total += received;
    }
    CloseHandle(input);
    if (ok && (!total || total != (uint64_t)size.QuadPart)) {
        finish(result, HLS_ERR_LOCAL, HLS_FAIL_LOCAL, L"A stream part failed its size check.");
        ok = 0;
    }
    if (ok) *copied += total;
    return ok;
}
static int numbered_name(const wchar_t *destination, int number, wchar_t *out) {
    const wchar_t *slash = wcsrchr(destination, L'\\'), *other = wcsrchr(destination, L'/');
    if (other && (!slash || other > slash)) slash = other;
    const wchar_t *name = slash ? slash + 1 : destination, *dot = wcsrchr(name, L'.');
    if (!dot || dot == name) dot = name + wcslen(name);
    int written = swprintf(out, HLS_PATH_LEN, L"%.*ls (%d)%ls", (int)(dot - destination), destination, number, dot);
    return written > 0 && written < HLS_PATH_LEN;
}
int hls_assemble(const wchar_t *dir, const HlsPlaylist *media, const wchar_t *destination,
        const HlsAssembleOptions *options, wchar_t *final_path, size_t final_count, uint64_t *size, HlsResult *result) {
    HlsResult local;
    wchar_t folder[HLS_PATH_LEN], temporary[HLS_PATH_LEN], candidate[HLS_PATH_LEN], part[HLS_PATH_LEN], message[HLS_MESSAGE_LEN];
    if (!result) result = &local;
    result_clear(result);
    if (final_path && final_count) final_path[0] = 0;
    if (size) *size = 0;
    if (!dir || !media || media->type != HLS_PLAYLIST_MEDIA || !media->segment_count || !destination || !*destination)
        return finish(result, HLS_ERR_INVALID, 0, NULL);
    if (wcslen(destination) + 48 >= HLS_PATH_LEN) return finish(result, HLS_ERR_LOCAL, HLS_FAIL_LOCAL, L"The destination path is too long.");
    copy_text(folder, HLS_PATH_LEN, destination);
    wchar_t *slash = wcsrchr(folder, L'\\'), *other = wcsrchr(folder, L'/');
    if (other && (!slash || other > slash)) slash = other;
    if (slash && slash > folder && slash[-1] != L':') *slash = 0;
    else if (slash) slash[1] = 0;
    if (slash && !make_directory(folder)) {
        windows_message(message, HLS_MESSAGE_LEN, L"Could not create the destination folder", GetLastError());
        return finish(result, HLS_ERR_LOCAL, HLS_FAIL_LOCAL, message);
    }
    swprintf(temporary, HLS_PATH_LEN, L"%ls.delta-hls-%lu-%llu.tmp", destination, (unsigned long)GetCurrentProcessId(), (unsigned long long)GetTickCount64());
    HANDLE output = CreateFileW(temporary, GENERIC_WRITE, 0, NULL, CREATE_NEW, FILE_ATTRIBUTE_NORMAL, NULL);
    if (output == INVALID_HANDLE_VALUE) {
        windows_message(message, HLS_MESSAGE_LEN, L"Could not create the video file", GetLastError());
        return finish(result, HLS_ERR_LOCAL, HLS_FAIL_LOCAL, message);
    }
    unsigned char *buffer = malloc(HLS_COPY_BUFFER);
    int ok = buffer != NULL, cancelled = 0, last_map = -1;
    uint64_t total = 0;
    if (!ok) finish(result, HLS_ERR_LOCAL, HLS_FAIL_LOCAL, L"Not enough memory to assemble the video.");
    for (int i = 0; ok && i < media->segment_count; ++i) {
        if (options && options->cancelled && options->cancelled(options->context)) { cancelled = 1; ok = 0; break; }
        int map = media->segments[i].map;
        if (map >= 0 && map != last_map) {
            ok = part_path(dir, 1, map, L"part", part) && copy_part(output, part, buffer, &total, result);
            last_map = map;
        }
        if (ok) ok = part_path(dir, 0, i, L"part", part) && copy_part(output, part, buffer, &total, result);
    }
    if (ok && !FlushFileBuffers(output)) {
        windows_message(message, HLS_MESSAGE_LEN, L"Could not save the video file", GetLastError());
        finish(result, HLS_ERR_LOCAL, HLS_FAIL_LOCAL, message);
        ok = 0;
    }
    CloseHandle(output);
    free(buffer);
    if (!ok) {
        DeleteFileW(temporary);
        if (cancelled) return finish(result, HLS_ERR_CANCELLED, 0, NULL);
        return result->code ? result->code : finish(result, HLS_ERR_LOCAL, HLS_FAIL_LOCAL, NULL);
    }
    copy_text(candidate, HLS_PATH_LEN, destination);
    for (int number = 1; ; ++number) {
        int taken = options && options->name_taken && options->name_taken(options->context, candidate);
        if (!taken) {
            if (MoveFileExW(temporary, candidate, MOVEFILE_WRITE_THROUGH)) break;
            DWORD error = GetLastError();
            if (error != ERROR_ALREADY_EXISTS && error != ERROR_FILE_EXISTS) {
                DeleteFileW(temporary);
                windows_message(message, HLS_MESSAGE_LEN, L"Could not save the video file", error);
                return finish(result, HLS_ERR_LOCAL, HLS_FAIL_LOCAL, message);
            }
        }
        if (!options || !options->unique || number >= 9999 || !numbered_name(destination, number + 1, candidate)) {
            DeleteFileW(temporary);
            return finish(result, HLS_ERR_LOCAL, HLS_FAIL_LOCAL, L"The destination already exists. Existing files are never overwritten.");
        }
    }
    WIN32_FILE_ATTRIBUTE_DATA data;
    if (!GetFileAttributesExW(candidate, GetFileExInfoStandard, &data)
        || (((uint64_t)data.nFileSizeHigh << 32) | data.nFileSizeLow) != total)
        return finish(result, HLS_ERR_LOCAL, HLS_FAIL_LOCAL, L"The saved video failed its size check.");
    copy_text(final_path, final_count, candidate);
    if (size) *size = total;
    return finish(result, HLS_OK, 0, NULL);
}
