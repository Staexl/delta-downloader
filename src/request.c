/* Validator for browser requests (protocol v2, docs\GRABBERS_2.1.md section 1). json.c builds the tree, but a
 * strict syntax pass runs first: json.c also accepts things a request must not carry (control characters inside
 * strings, unknown escapes, lone surrogates, \u0000, numbers that are not JSON). */
#include "request.h"
#include <winhttp.h>
#include <math.h>
#include <stdlib.h>
#include <string.h>
#include <wchar.h>

#define SYNTAX_MAX_DEPTH 32
#define MAX_EXACT_NUMBER 9007199254740992.0    /* 2^53: larger numbers do not survive re-serialization */

static const wchar_t *const MEMBERS[] = { L"v", L"action", L"kind", L"url", L"referrer", L"userAgent", L"filename",
    L"title", L"size", L"source", L"cookies", L"format" };
static const wchar_t *const COOKIE_MEMBERS[] = { L"name", L"value", L"domain", L"path", L"secure", L"hostOnly",
    L"httpOnly", L"expires" };
static const wchar_t *const ACTIONS[] = { L"add", L"ping" };
static const wchar_t *const KINDS[] = { L"auto", L"hls", L"page", L"torrent-file" };
static const wchar_t *const SOURCES[] = { L"menu", L"popup", L"capture", L"media", L"overlay", L"magnet-click" };
/* In DDFormat order (delta.h); the first is the default. */
static const wchar_t *const FORMATS[] = { L"best", L"2160p", L"1440p", L"1080p", L"720p", L"480p", L"360p", L"mp3" };
static const int FORMAT_HEIGHTS[] = { 0, 2160, 1440, 1080, 720, 480, 360, 0 };
_Static_assert(sizeof(FORMATS) / sizeof(*FORMATS) == DD_FORMAT_COUNT && sizeof(FORMAT_HEIGHTS) / sizeof(*FORMAT_HEIGHTS) == DD_FORMAT_COUNT,
    "one name and one height per DDFormat");
#define COUNT(list) ((int)(sizeof(list) / sizeof(*(list))))

/* ------------------------------------------------------------ strict syntax (RFC 8259) */

typedef struct { const wchar_t *cursor; int depth; } Syntax;

static void syntax_space(Syntax *syntax) {
    while (*syntax->cursor == L' ' || *syntax->cursor == L'\t' || *syntax->cursor == L'\r' || *syntax->cursor == L'\n') ++syntax->cursor;
}

static int hex4(const wchar_t *text, unsigned *value) {
    unsigned result = 0;
    for (int i = 0; i < 4; ++i) {
        wchar_t c = text[i];
        int digit = c >= L'0' && c <= L'9' ? c - L'0' : c >= L'a' && c <= L'f' ? c - L'a' + 10 : c >= L'A' && c <= L'F' ? c - L'A' + 10 : -1;
        if (digit < 0) return 0;   /* also stops at the end of the text */
        result = result * 16 + (unsigned)digit;
    }
    *value = result;
    return 1;
}

static int syntax_string(Syntax *syntax) {
    const wchar_t *c = syntax->cursor;
    if (*c++ != L'"') return 0;
    for (;;) {
        wchar_t character = *c++;
        if (character == L'"') break;
        if (character < 0x20) return 0;                                /* raw control, or the end of the text */
        if (character >= 0xDC00 && character <= 0xDFFF) return 0;      /* low surrogate without its high half */
        if (character >= 0xD800 && character <= 0xDBFF) {
            if (*c < 0xDC00 || *c > 0xDFFF) return 0;
            ++c;
            continue;
        }
        if (character != L'\\') continue;
        character = *c++;
        if (character == L'u') {
            unsigned unit, low;
            if (!hex4(c, &unit)) return 0;
            c += 4;
            if (!unit || (unit >= 0xDC00 && unit <= 0xDFFF)) return 0;   /* NUL inside a value; lone low surrogate */
            if (unit >= 0xD800 && unit <= 0xDBFF) {
                if (c[0] != L'\\' || c[1] != L'u' || !hex4(c + 2, &low) || low < 0xDC00 || low > 0xDFFF) return 0;
                c += 6;
            }
        } else if (!character || !wcschr(L"\"\\/bfnrt", character)) return 0;
    }
    syntax->cursor = c;
    return 1;
}

static int syntax_digits(const wchar_t **cursor) {
    const wchar_t *start = *cursor;
    while (**cursor >= L'0' && **cursor <= L'9') ++*cursor;
    return *cursor > start;
}

static int syntax_number(Syntax *syntax) {
    const wchar_t *c = syntax->cursor;
    if (*c == L'-') ++c;
    if (*c == L'0') ++c;
    else if (*c >= L'1' && *c <= L'9') syntax_digits(&c);
    else return 0;
    if (*c == L'.') { ++c; if (!syntax_digits(&c)) return 0; }
    if (*c == L'e' || *c == L'E') {
        ++c;
        if (*c == L'+' || *c == L'-') ++c;
        if (!syntax_digits(&c)) return 0;
    }
    syntax->cursor = c;
    return 1;
}

static int syntax_literal(Syntax *syntax, const wchar_t *word) {
    size_t length = wcslen(word);
    if (wcsncmp(syntax->cursor, word, length)) return 0;
    syntax->cursor += length;
    return 1;
}

static int syntax_value(Syntax *syntax);

static int syntax_container(Syntax *syntax, int object) {
    wchar_t closing = object ? L'}' : L']';
    if (++syntax->depth > SYNTAX_MAX_DEPTH) return 0;
    ++syntax->cursor;
    syntax_space(syntax);
    if (*syntax->cursor == closing) { ++syntax->cursor; --syntax->depth; return 1; }
    for (;;) {
        if (object) {
            syntax_space(syntax);
            if (!syntax_string(syntax)) return 0;
            syntax_space(syntax);
            if (*syntax->cursor != L':') return 0;
            ++syntax->cursor;
        }
        if (!syntax_value(syntax)) return 0;
        syntax_space(syntax);
        if (*syntax->cursor == L',') { ++syntax->cursor; continue; }
        if (*syntax->cursor != closing) return 0;
        ++syntax->cursor;
        --syntax->depth;
        return 1;
    }
}

static int syntax_value(Syntax *syntax) {
    syntax_space(syntax);
    switch (*syntax->cursor) {
    case L'{': return syntax_container(syntax, 1);
    case L'[': return syntax_container(syntax, 0);
    case L'"': return syntax_string(syntax);
    case L't': return syntax_literal(syntax, L"true");
    case L'f': return syntax_literal(syntax, L"false");
    case L'n': return syntax_literal(syntax, L"null");
    default: return syntax_number(syntax);
    }
}

static int strict_json(const wchar_t *text) {
    Syntax syntax = { text, 0 };
    if (!syntax_value(&syntax)) return 0;
    syntax_space(&syntax);
    return !*syntax.cursor;
}

/* Well-formed UTF-8 only: no overlong forms, no encoded surrogates, nothing above U+10FFFF, no NUL. */
static int utf8_valid(const unsigned char *bytes, size_t length) {
    for (size_t i = 0; i < length; ) {
        unsigned lead = bytes[i];
        if (lead < 0x80) {
            if (!lead) return 0;
            ++i;
            continue;
        }
        size_t extra;
        unsigned value, minimum;
        if (lead >= 0xC2 && lead <= 0xDF) { extra = 1; value = lead & 0x1F; minimum = 0x80; }
        else if (lead >= 0xE0 && lead <= 0xEF) { extra = 2; value = lead & 0x0F; minimum = 0x800; }
        else if (lead >= 0xF0 && lead <= 0xF4) { extra = 3; value = lead & 0x07; minimum = 0x10000; }
        else return 0;
        if (length - i <= extra) return 0;
        for (size_t k = 1; k <= extra; ++k) {
            unsigned next = bytes[i + k];
            if ((next & 0xC0) != 0x80) return 0;
            value = (value << 6) | (next & 0x3F);
        }
        if (value < minimum || value > 0x10FFFF || (value >= 0xD800 && value <= 0xDFFF)) return 0;
        i += extra + 1;
    }
    return 1;
}

/* ------------------------------------------------------------ field rules */

static int is_control(wchar_t c) { return c < 0x20 || (c >= 0x7F && c <= 0x9F); }

/* Every kind of space, which a link may not contain. */
static int is_space(wchar_t c) {
    return c == 0x20 || c == 0xA0 || c == 0x1680 || (c >= 0x2000 && c <= 0x200A) || c == 0x2028 || c == 0x2029
        || c == 0x202F || c == 0x205F || c == 0x3000 || c == 0xFEFF;
}

static int link_text_ok(const wchar_t *url) {
    size_t length = wcslen(url);
    if (!length || length >= DD_URL_LEN) return 0;
    for (const wchar_t *c = url; *c; ++c) if (is_control(*c) || is_space(*c) || *c == L'"' || *c == L'\\') return 0;
    return 1;
}

int request_web_url(const wchar_t *url) {
    if (!url || !link_text_ok(url)) return 0;
    size_t scheme = !_wcsnicmp(url, L"http://", 7) ? 7 : !_wcsnicmp(url, L"https://", 8) ? 8 : 0;
    if (!scheme) return 0;
    /* No sign-in details in the link: user:password@host would be stored and shown in the list. */
    for (const wchar_t *c = url + scheme; *c && *c != L'/' && *c != L'?' && *c != L'#'; ++c) if (*c == L'@') return 0;
    URL_COMPONENTS parts;
    ZeroMemory(&parts, sizeof(parts));
    parts.dwStructSize = sizeof(parts);
    parts.dwHostNameLength = parts.dwUserNameLength = parts.dwPasswordLength = (DWORD)-1;
    return WinHttpCrackUrl(url, 0, 0, &parts) && parts.dwHostNameLength > 0
        && (parts.nScheme == INTERNET_SCHEME_HTTP || parts.nScheme == INTERNET_SCHEME_HTTPS)
        && !parts.dwUserNameLength && !parts.dwPasswordLength;
}

static int magnet_link(const wchar_t *url) { return url && link_text_ok(url) && !_wcsnicmp(url, L"magnet:?", 8); }

int request_user_agent_ok(const wchar_t *text) {
    size_t length = text ? wcslen(text) : 0;
    if (!length || length > 1024) return 0;
    for (; *text; ++text) if (*text < 0x20 || *text > 0x7E) return 0;
    return 1;
}

/* Cookie text: no C0 control and no DEL (what Chrome itself refuses in cookies; the extension filters the same way,
   so one odd cookie never turns a whole request invalid). Non-ASCII is valid here; the engine leaves it out. */
static int plain_text(const wchar_t *text, size_t minimum, size_t maximum, const wchar_t *forbidden) {
    size_t length = wcslen(text);
    if (length < minimum || length > maximum) return 0;
    for (; *text; ++text) if (*text < 0x20 || *text == 0x7F || wcschr(forbidden, *text)) return 0;
    return 1;
}

int request_cookie_ok(const DDCookie *cookie) {
    if (!cookie || !cookie->name || !cookie->value || !cookie->domain || !cookie->path) return 0;
    if (!plain_text(cookie->name, 1, 4096, L";=") || !plain_text(cookie->value, 0, 8192, L";")) return 0;
    const wchar_t *domain = cookie->domain[0] == L'.' ? cookie->domain + 1 : cookie->domain;
    if (!*domain || wcslen(cookie->domain) > 255) return 0;
    for (const wchar_t *c = domain; *c; ++c) {
        int plain = (*c >= L'a' && *c <= L'z') || (*c >= L'A' && *c <= L'Z') || (*c >= L'0' && *c <= L'9') || *c == L'.' || *c == L'-';
        if (!plain) return 0;
    }
    if (cookie->path[0] != L'/' || !plain_text(cookie->path, 1, 1024, L"")) return 0;
    return isfinite(cookie->expires) && cookie->expires >= 0 && cookie->expires <= MAX_EXACT_NUMBER;
}

/* A .torrent file Chrome saved: X:\...\name.torrent, an existing file of 1 byte to 8 MiB. Backslashes and spaces
 * are part of such paths, so the link rules do not apply; ':' after the drive (an NTFS stream) is refused. */
static int torrent_path_ok(const wchar_t *path) {
    size_t length = wcslen(path);
    if (length < 12 || length > 1023) return 0;
    wchar_t drive = (wchar_t)(path[0] | 0x20);
    if (drive < L'a' || drive > L'z' || path[1] != L':' || path[2] != L'\\') return 0;
    for (size_t i = 0; i < length; ++i) {
        wchar_t c = path[i];
        if (is_control(c) || wcschr(L"\"<>|?*", c) || (c == L':' && i != 1)) return 0;
    }
    if (_wcsicmp(path + length - 8, L".torrent") || path[length - 9] == L'\\' || path[length - 9] == L'/') return 0;
    WIN32_FILE_ATTRIBUTE_DATA data;
    if (!GetFileAttributesExW(path, GetFileExInfoStandard, &data)
        || (data.dwFileAttributes & (FILE_ATTRIBUTE_DIRECTORY | FILE_ATTRIBUTE_DEVICE))) return 0;
    uint64_t size = ((uint64_t)data.nFileSizeHigh << 32) | data.nFileSizeLow;
    return size >= 1 && size <= DD_TORRENT_FILE_MAX;
}

/* ------------------------------------------------------------ members */

/* A known member may appear once: json_member would quietly take the first of two. */
static int unique_members(const JsonValue *object, const wchar_t *const *names, int count) {
    int seen[16] = {0};
    for (const JsonValue *member = object->child; member; member = member->next) {
        for (int i = 0; i < count; ++i) if (member->key && !wcscmp(member->key, names[i]) && seen[i]++) return 0;
    }
    return 1;
}

static int optional_text(const JsonValue *object, const wchar_t *key, const wchar_t **out) {
    const JsonValue *value = json_member(object, key);
    *out = NULL;
    if (!value) return 1;
    if (value->type != JSON_STRING) return 0;
    *out = value->string;
    return 1;
}

static int optional_flag(const JsonValue *object, const wchar_t *key, int fallback, int *out) {
    const JsonValue *value = json_member(object, key);
    *out = fallback;
    if (!value) return 1;
    if (value->type != JSON_BOOL) return 0;
    *out = value->number != 0;
    return 1;
}

/* Sizes and expiry times: finite, 0 to 2^53. */
static int optional_amount(const JsonValue *object, const wchar_t *key, double fallback, double *out) {
    const JsonValue *value = json_member(object, key);
    *out = fallback;
    if (!value) return 1;
    if (value->type != JSON_NUMBER || !isfinite(value->number) || value->number < 0 || value->number > MAX_EXACT_NUMBER) return 0;
    *out = value->number;
    return 1;
}

/* The first name is the default when the member is absent. */
static int optional_choice(const JsonValue *object, const wchar_t *key, const wchar_t *const *names, int count, int *out) {
    const JsonValue *value = json_member(object, key);
    *out = 0;
    if (!value) return 1;
    if (value->type != JSON_STRING) return 0;
    for (int i = 0; i < count; ++i) if (!wcscmp(value->string, names[i])) { *out = i; return 1; }
    return 0;
}

static int read_cookie(const JsonValue *item, DDCookie *cookie) {
    const wchar_t *path;
    if (item->type != JSON_OBJECT || !unique_members(item, COOKIE_MEMBERS, COUNT(COOKIE_MEMBERS))) return 0;
    if (!optional_text(item, L"name", &cookie->name) || !optional_text(item, L"value", &cookie->value)
        || !optional_text(item, L"domain", &cookie->domain) || !optional_text(item, L"path", &path)) return 0;
    cookie->path = path ? path : L"/";
    /* Chrome writes domain cookies with a leading dot; without hostOnly that is the best guess. */
    int host_only = cookie->domain && cookie->domain[0] != L'.';
    if (!optional_flag(item, L"secure", 0, &cookie->secure) || !optional_flag(item, L"hostOnly", host_only, &cookie->host_only)
        || !optional_flag(item, L"httpOnly", 0, &cookie->http_only) || !optional_amount(item, L"expires", 0, &cookie->expires)) return 0;
    return request_cookie_ok(cookie);
}

static int read_request(DDRequest *request) {
    const JsonValue *tree = request->tree;
    if (!unique_members(tree, MEMBERS, COUNT(MEMBERS))) return 0;
    const JsonValue *version = json_member(tree, L"v"), *url = json_member(tree, L"url");
    if (!version) {
        /* Protocol 1, the 2.0 extension's {"url": "..."}: only the link is read. */
        if (!url || url->type != JSON_STRING || (!request_web_url(url->string) && !magnet_link(url->string))) return 0;
        request->version = 1;
        request->url = url->string;
        return 1;
    }
    if (version->type != JSON_NUMBER || version->number != 2) return 0;
    request->version = 2;
    int action, kind, source;
    if (!optional_choice(tree, L"action", ACTIONS, COUNT(ACTIONS), &action) || !optional_choice(tree, L"kind", KINDS, COUNT(KINDS), &kind)
        || !optional_choice(tree, L"source", SOURCES, COUNT(SOURCES), &source)) return 0;
    request->action = (DDRequestAction)action;
    request->kind = (DDRequestKind)kind;
    request->source = (DDRequestSource)source;
    if (url) {
        if (url->type != JSON_STRING) return 0;
        request->url = url->string;
        int good = kind == DD_REQUEST_TORRENT_FILE ? torrent_path_ok(url->string)
            : kind == DD_REQUEST_AUTO ? request_web_url(url->string) || magnet_link(url->string)
            : request_web_url(url->string);
        if (!good) return 0;
    } else if (request->action == DD_ACTION_ADD) return 0;
    if (!optional_text(tree, L"referrer", &request->referrer) || (request->referrer && !request_web_url(request->referrer))) return 0;
    if (!optional_text(tree, L"userAgent", &request->user_agent) || (request->user_agent && !request_user_agent_ok(request->user_agent))) return 0;
    if (!optional_text(tree, L"filename", &request->filename)
        || (request->filename && (!request->filename[0] || wcslen(request->filename) > 255))) return 0;
    if (!optional_text(tree, L"title", &request->title) || (request->title && wcslen(request->title) > 300)) return 0;
    if (!optional_amount(tree, L"size", -1, &request->size)) return 0;
    /* What a stream or page video is saved as. Any other kind ignores it, but the value must still be one we know. */
    int format;
    if (!optional_choice(tree, L"format", FORMATS, COUNT(FORMATS), &format)) return 0;
    if (kind == DD_REQUEST_HLS || kind == DD_REQUEST_PAGE) request->format = format;
    const JsonValue *cookies = json_member(tree, L"cookies");
    if (!cookies) return 1;
    if (cookies->type != JSON_ARRAY || cookies->count > DD_REQUEST_MAX_COOKIES) return 0;
    if (!cookies->count) return 1;
    request->cookies = calloc((size_t)cookies->count, sizeof(DDCookie));
    if (!request->cookies) return 0;
    for (const JsonValue *item = cookies->child; item; item = item->next) {
        if (!read_cookie(item, &request->cookies[request->cookie_count])) return 0;
        ++request->cookie_count;
    }
    return 1;
}

/* ------------------------------------------------------------ public */

static void clear(DDRequest *request) {
    ZeroMemory(request, sizeof(*request));
    request->size = -1;
}

void request_free(DDRequest *request) {
    if (!request) return;
    free(request->cookies);
    json_free(request->tree);
    clear(request);
}

int request_parse(const wchar_t *text, DDRequest *request) {
    clear(request);
    if (!text || !strict_json(text)) return 0;
    JsonValue *tree = json_parse(text);
    if (!tree || tree->type != JSON_OBJECT) { json_free(tree); return 0; }
    request->tree = tree;
    if (read_request(request)) return 1;
    request_free(request);
    return 0;
}

int request_parse_utf8(const char *bytes, size_t length, DDRequest *request) {
    clear(request);
    if (!bytes || !length || length > DD_REQUEST_FRAME_MAX || !utf8_valid((const unsigned char *)bytes, length)) return 0;
    wchar_t *text = malloc((length + 1) * sizeof(wchar_t));
    if (!text) return 0;
    int units = MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, bytes, (int)length, text, (int)length);
    int ok = 0;
    if (units > 0) {
        text[units] = 0;
        ok = request_parse(text, request);
    }
    free(text);
    return ok;
}

wchar_t *request_serialize(const DDRequest *request) {
    JsonOut out;
    jo_init(&out);
    jo_begin_object(&out);
    if (request->version < 2) jo_kstring(&out, L"url", request->url);
    else {
        jo_kint(&out, L"v", 2);
        jo_kstring(&out, L"action", ACTIONS[request->action]);
        jo_kstring(&out, L"kind", KINDS[request->kind]);
        if (request->url) jo_kstring(&out, L"url", request->url);
        if (request->referrer) jo_kstring(&out, L"referrer", request->referrer);
        if (request->user_agent) jo_kstring(&out, L"userAgent", request->user_agent);
        if (request->filename) jo_kstring(&out, L"filename", request->filename);
        if (request->title) jo_kstring(&out, L"title", request->title);
        if (request->size >= 0) jo_knumber(&out, L"size", request->size);
        jo_kstring(&out, L"source", SOURCES[request->source]);
        if (request->format > DD_FORMAT_BEST && request->format < DD_FORMAT_COUNT) jo_kstring(&out, L"format", FORMATS[request->format]);
        if (request->cookie_count) {
            jo_key(&out, L"cookies");
            jo_begin_array(&out);
            for (int i = 0; i < request->cookie_count; ++i) {
                const DDCookie *cookie = &request->cookies[i];
                jo_begin_object(&out);
                jo_kstring(&out, L"name", cookie->name);
                jo_kstring(&out, L"value", cookie->value);
                jo_kstring(&out, L"domain", cookie->domain);
                jo_kstring(&out, L"path", cookie->path);
                jo_kbool(&out, L"secure", cookie->secure);
                jo_kbool(&out, L"hostOnly", cookie->host_only);
                jo_kbool(&out, L"httpOnly", cookie->http_only);
                jo_knumber(&out, L"expires", cookie->expires);
                jo_end_object(&out);
            }
            jo_end_array(&out);
        }
    }
    jo_end_object(&out);
    return jo_take(&out);
}

int request_format_parse(const wchar_t *text) {
    for (int i = 0; text && i < COUNT(FORMATS); ++i) if (!wcscmp(text, FORMATS[i])) return i;
    return -1;
}

const wchar_t *request_format_name(int format) {
    return format >= 0 && format < COUNT(FORMATS) ? FORMATS[format] : NULL;
}

int request_format_height(int format) {
    return format >= 0 && format < COUNT(FORMAT_HEIGHTS) ? FORMAT_HEIGHTS[format] : 0;
}

void request_add_options(const DDRequest *request, DDAddOptions *options) {
    ZeroMemory(options, sizeof(*options));
    if (request->version < 2) return;
    options->referrer = request->referrer;
    options->user_agent = request->user_agent;
    options->filename = request->filename;
    options->title = request->title;
    options->cookies = request->cookies;
    options->cookie_count = request->cookie_count;
    options->format = request->format;
    /* Every protocol-2 add comes from the browser (caught download, menu, popup, video): an existing file of the
       same name gets "name (2).ext" instead of a refusal. */
    options->rename_if_exists = 1;
}
