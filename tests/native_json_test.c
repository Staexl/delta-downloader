/* Tests for the browser-request validator (src\request.c), shared by the native-messaging host and the window.
 * It replaced the 2.0 parser of {"url": "..."}: every protocol-1 rejection of that parser is still here (one
 * deliberate change: an extra member is now ignored), followed by the protocol-2 rules of docs\GRABBERS_2.1.md
 * section 1. Built by tests\build_review_tests.ps1 as native-json-test.exe. */
#include "../src/request.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static int checks, failures;

static void expect(int passed, const char *name) {
    ++checks;
    if (!passed) { ++failures; fprintf(stderr, "FAIL %s\n", name); }
}

static int valid_bytes(const char *bytes, size_t length) {
    DDRequest request;
    int ok = request_parse_utf8(bytes, length, &request);
    request_free(&request);
    return ok;
}

static void check(const char *input, int expected, const char *name) {
    expect(valid_bytes(input, strlen(input)) == expected, name);
}

/* {"v":2,<members>} */
static void check_v2(const char *members, int expected, const char *name) {
    size_t length = strlen(members) + 16;
    char *json = malloc(length);
    if (!json) exit(2);
    snprintf(json, length, "{\"v\":2,%s}", members);
    check(json, expected, name);
    free(json);
}

/* A string of `count` copies of `fill` between prefix and suffix (heap). */
static char *repeat(const char *prefix, char fill, size_t count, const char *suffix) {
    size_t a = strlen(prefix), c = strlen(suffix);
    char *text = malloc(a + count + c + 1);
    if (!text) exit(2);
    memcpy(text, prefix, a);
    memset(text + a, fill, count);
    memcpy(text + a + count, suffix, c + 1);
    return text;
}

static void check_repeat(const char *prefix, char fill, size_t count, const char *suffix, int expected, const char *name) {
    char *json = repeat(prefix, fill, count, suffix);
    check(json, expected, name);
    free(json);
}

/* A path as UTF-8 JSON string content (backslashes and quotes escaped). */
static void json_path(const wchar_t *path, char *out, size_t capacity) {
    char utf8[4096];
    WideCharToMultiByte(CP_UTF8, 0, path, -1, utf8, sizeof(utf8), NULL, NULL);
    size_t used = 0;
    for (const char *c = utf8; *c && used + 3 < capacity; ++c) {
        if (*c == '\\' || *c == '"') out[used++] = '\\';
        out[used++] = *c;
    }
    out[used] = 0;
}

static void check_torrent_path(const wchar_t *path, int expected, const char *name) {
    char escaped[8192], json[9000];
    json_path(path, escaped, sizeof(escaped));
    snprintf(json, sizeof(json), "{\"v\":2,\"kind\":\"torrent-file\",\"url\":\"%s\",\"source\":\"capture\"}", escaped);
    check(json, expected, name);
}

static int write_bytes(const wchar_t *path, size_t size) {
    HANDLE file = CreateFileW(path, GENERIC_WRITE, 0, NULL, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, NULL);
    if (file == INVALID_HANDLE_VALUE) return 0;
    char block[4096];
    memset(block, 'd', sizeof(block));
    int ok = 1;
    for (size_t done = 0; ok && done < size; ) {
        DWORD part = (DWORD)(size - done < sizeof(block) ? size - done : sizeof(block)), written = 0;
        ok = WriteFile(file, block, part, &written, NULL) && written == part;
        done += part;
    }
    CloseHandle(file);
    return ok;
}

static void protocol_one(void) {
    /* every case of the 2.0 parser */
    check("{\"url\":\"https://example.com/file.zip\"}", 1, "https");
    check(" { \"url\" : \"http:\\/\\/example.com/a\" } \r\n", 1, "escaped slash and whitespace");
    check("{\"url\":\"https://example.com/\\u00e9\"}", 1, "unicode BMP");
    check("{\"url\":\"https://example.com/\\ud83d\\ude00.zip\"}", 1, "surrogate pair");
    check("{\"url\":\"https://example.com/\\ud83d.zip\"}", 0, "high surrogate alone");
    check("{\"url\":\"https://example.com/\\ude00.zip\"}", 0, "low surrogate alone");
    check("{\"url\":\"https://example.com/\\ud83d\\u0041\"}", 0, "bad surrogate pair");
    check("{\"url\":\"https://example.com/a\\b\"}", 0, "backspace URL policy");
    check("{\"url\":\"https://example.com/a\\f\"}", 0, "form feed URL policy");
    check("{\"url\":\"https://example.com/a\\t\"}", 0, "tab URL policy");
    check("{\"url\":\"https://example.com/a\\n\"}", 0, "newline URL policy");
    check("{\"url\":\"https://example.com/a\\r\"}", 0, "carriage return URL policy");
    check("{\"url\":\"https://example.com/\\u0000\"}", 0, "escaped null");
    check("{\"url\":\"https://example.com/\\u0022\"}", 0, "escaped quote URL policy");
    check("{\"url\":\"https://example.com/\\\\a\"}", 0, "backslash URL policy");
    check("{\"url\":\"https://example.com/a b\"}", 0, "raw space URL policy");
    check("{\"url\":\"https://example.com/\\x\"}", 0, "invalid escape");
    check("{\"url\":\"https://example.com/\\u12\"}", 0, "short unicode");
    check("{\"url\":\"https://example.com/a\"} trailing", 0, "trailing data");
    check("{\"url\":\"https://example.com/a\",\"url\":\"https://evil.test\"}", 0, "two url members");
    check("{\"url\":\"ftp://example.com/a\"}", 0, "unsupported scheme");
    expect(!valid_bytes("", 0), "empty");
    check("{", 0, "incomplete object");
    check("{\"url\"", 0, "missing colon");
    check("{\"url\":", 0, "missing string");
    check("{\"url\":\"https://example.com/a\"", 0, "missing object end");
    check("{\"url\":\"https://example.com/\xc0\xaf\"}", 0, "invalid UTF8");
    check("{\"url\":\"magnet:?xt=urn:btih:0123456789abcdef0123456789abcdef01234567\"}", 1, "magnet");
    check("{\"url\":\"MAGNET:?xt=urn:btih:0123456789abcdef0123456789abcdef01234567\"}", 1, "magnet upper case scheme");
    check("{\"url\":\"magnet:?xt=urn:btih:0123456789abcdef0123456789abcdef01234567&dn=My%20File.iso&tr=http%3A%2F%2F127.0.0.1%3A80%2Fannounce\"}", 1, "magnet with name and tracker");
    check("{\"url\":\"magnet:?xt=urn:btih:ab\\u0026dn=a\\/b\"}", 1, "magnet with escaped ampersand and slash");
    check("{\"url\":\"magnet:?dn=a@b&xt=urn:btih:ab\"}", 1, "magnet may contain at sign");
    check("{\"url\":\"magnet:xt=urn:btih:ab\"}", 0, "magnet without question mark");
    check("{\"url\":\"magnet:\"}", 0, "magnet scheme only");
    check("{\"url\":\"magnet:?xt=urn:btih:ab dn=x\"}", 0, "magnet raw space");
    check("{\"url\":\"magnet:?xt=urn:btih:ab\\u0022 --state C:\\evil\"}", 0, "magnet escaped quote and option");
    check("{\"url\":\"magnet:?xt=urn:btih:ab\\\"\"}", 0, "magnet quote");
    check("{\"url\":\"magnet:?xt=urn:btih:ab\\\\\"}", 0, "magnet trailing backslash");
    check("{\"url\":\"magnet:?xt=urn:btih:ab\\u0000\"}", 0, "magnet escaped null");
    check("{\"url\":\"magnet:?xt=urn:btih:ab\n&dn=x\"}", 0, "magnet newline");
    check("{\"url\":\"xmagnet:?xt=urn:btih:ab\"}", 0, "magnet scheme prefix");
    check("{\"url\":\" magnet:?xt=urn:btih:ab\"}", 0, "magnet leading space");
    check("{\"url\":\"javascript:alert(1)\"}", 0, "javascript scheme");
    check("{\"url\":\"file:///C:/x.torrent\"}", 0, "file scheme");
    check("{\"url\":\"C:\\x.torrent\"}", 0, "local torrent path");
    check("{\"url\":\"magnet:?xt=urn:btih:ab dn=x\"}", 0, "magnet escaped space");
    check("{\"url\":\"magnet:?xt=urn:btih:ab\x7f\"}", 0, "magnet DEL");
    check("{\"url\":\"magnet:?xt=urn:btih:ab\\\"}", 0, "magnet raw backslash");
    check("{\"url\":\"https://user@example.com/a\"}", 0, "at sign credentials");
    check("{\"url\":\"http://user:pw@example.com/a\"}", 0, "credentials");
    check("{\"url\":\"https://user@example.com/a\"}", 0, "user name only");
    check("{\"url\":\"https://example.com/a@b?x=@#@\"}", 1, "at sign after the host is fine");
    check("{\"url\":\"https://example.com@evil.test/a\"}", 0, "host look-alike before at sign");
    /* length: a long magnet (many trackers) fits, one past the limit does not */
    const char *head = "{\"url\":\"magnet:?xt=urn:btih:0123456789abcdef0123456789abcdef01234567&tr=";
    size_t fixed = strlen(head) - 8;
    check_repeat(head, 'a', 4094 - fixed, "\"}", 1, "magnet 4094 chars");
    check_repeat(head, 'a', 4095 - fixed, "\"}", 1, "magnet 4095 chars");
    check_repeat(head, 'a', 4096 - fixed, "\"}", 0, "magnet 4096 chars");
    check_repeat("{\"url\":\"https://example.com/", 'b', 4095 - 20, "\"}", 1, "https link 4095 chars");
    check_repeat("{\"url\":\"https://example.com/", 'b', 4096 - 20, "\"}", 0, "https link 4096 chars");
    /* every truncated prefix of a valid request is refused */
    const char *full = "{\"url\":\"https://example.com/\\ud83d\\ude00.zip\"}";
    char prefix[128];
    int all_refused = 1;
    for (size_t i = 0; i < strlen(full); ++i) {
        memcpy(prefix, full, i);
        prefix[i] = 0;
        if (valid_bytes(prefix, i)) all_refused = 0;
    }
    expect(all_refused, "every truncated prefix");
    DDRequest request;
    expect(request_parse_utf8(full, strlen(full), &request) && request.version == 1 && request.url
        && wcsstr(request.url, L"\xd83d\xde00.zip"), "exact surrogate decoding");
    request_free(&request);
    /* deliberate 2.1 change: protocol 1 reads only the link, other members are ignored */
    check("{\"url\":\"http://127.0.0.1/a\",\"x\":1}", 1, "protocol 1: extra member ignored");
    check("{\"url\":\"https://example.com/a\",\"cookies\":\"not a list\",\"kind\":7}", 1, "protocol 1: v2 members not read");
    check("{\"url\":\"C:\\\\x.torrent\",\"kind\":\"torrent-file\"}", 0, "protocol 1: kind not read, local path refused");
    check("{}", 0, "protocol 1: no link");
    check("{\"url\":5}", 0, "protocol 1: link not a string");
}

static void hostile_json(void) {
    check("[]", 0, "top level array");
    check("\"https://example.com/a\"", 0, "top level string");
    check("2", 0, "top level number");
    check("null", 0, "top level null");
    check("{\"url\":\"https://example.com/a\x01\"}", 0, "raw control character in a string");
    expect(!valid_bytes("{\"url\":\"https://example.com/a\"}\0", 32), "raw NUL after the object");
    expect(!valid_bytes("{\"url\":\"https://exa\0mple.com/a\"}", 32), "raw NUL inside a string");
    check("\xef\xbb\xbf{\"url\":\"https://example.com/a\"}", 0, "UTF-8 byte order mark");
    check("{\"url\":\"https://example.com/\xe0\x80\xaf\"}", 0, "overlong three-byte form");
    check("{\"url\":\"https://example.com/\xed\xa0\x80\"}", 0, "encoded surrogate");
    check("{\"url\":\"https://example.com/\xed\xa0\xbd\xed\xb8\x80\"}", 0, "encoded surrogate pair (CESU-8)");
    check("{\"url\":\"https://example.com/\xf4\x90\x80\x80\"}", 0, "code point above U+10FFFF");
    check("{\"url\":\"https://example.com/\x80\"}", 0, "stray continuation byte");
    check("{\"url\":\"https://example.com/\xe2\x82\"}", 0, "truncated sequence");
    check("{\"url\":\"https://example.com/\xf0\x9f\x98\x80.zip\"}", 1, "four-byte character");
    check("{\"url\":\"https://example.com/\xc3\xa9\"}", 1, "two-byte character");
    check("{\"v\":2,\"url\":\"https://example.com/a\",}", 0, "trailing comma");
    check("{'url':'https://example.com/a'}", 0, "single quotes");
    check("{\"url\":\"https://example.com/a\"/*c*/}", 0, "comment");
    check("{url:\"https://example.com/a\"}", 0, "bare key");
    check("\t\r\n {\"url\":\"https://example.com/a\"}\r\n\t ", 1, "JSON whitespace around");
    check("\x0b{\"url\":\"https://example.com/a\"}", 0, "vertical tab is not JSON whitespace");
    check("\x0c{\"url\":\"https://example.com/a\"}", 0, "form feed is not JSON whitespace");
    check("\xc2\xa0{\"url\":\"https://example.com/a\"}", 0, "no-break space is not JSON whitespace");
    check_v2("\"url\":\"https://example.com/a\",\"x\":tru", 0, "broken literal");
    check_v2("\"url\":\"https://example.com/a\",\"x\":nulll", 0, "literal with a tail");
    check_v2("\"url\":\"https://example.com/a\",\"x\":[1,]", 0, "trailing comma in an array");
    check_v2("\"url\":\"https://example.com/a\",\"x\":\"\\u00e\"", 0, "short escape in an unknown member");
    check_v2("\"url\":\"https://example.com/a\",\"x\":\"\\ud800x\"", 0, "lone surrogate in an unknown member");
    check_v2("\"url\":\"https://example.com/a\",\"x\":\"\\u0000\"", 0, "NUL in an unknown member");
    check_v2("\"url\":\"https://example.com/a\",\"x\":\"a\x1f\"", 0, "raw control in an unknown member");
    /* numbers */
    check_v2("\"url\":\"https://example.com/a\",\"size\":01", 0, "number with a leading zero");
    check_v2("\"url\":\"https://example.com/a\",\"size\":1.", 0, "number ending in a dot");
    check_v2("\"url\":\"https://example.com/a\",\"size\":.5", 0, "number starting with a dot");
    check_v2("\"url\":\"https://example.com/a\",\"size\":+1", 0, "number with a plus sign");
    check_v2("\"url\":\"https://example.com/a\",\"size\":0x10", 0, "hexadecimal number");
    check_v2("\"url\":\"https://example.com/a\",\"size\":NaN", 0, "NaN");
    check_v2("\"url\":\"https://example.com/a\",\"size\":Infinity", 0, "Infinity");
    check_v2("\"url\":\"https://example.com/a\",\"size\":-Infinity", 0, "-Infinity");
    check_v2("\"url\":\"https://example.com/a\",\"size\":1e5", 1, "exponent");
    check_v2("\"url\":\"https://example.com/a\",\"size\":1E+2", 1, "exponent with sign");
    check_v2("\"url\":\"https://example.com/a\",\"size\":1e", 0, "exponent without digits");
    check_v2("\"url\":\"https://example.com/a\",\"size\":-0", 1, "minus zero");
    /* nesting in unknown members: 32 levels in all are fine, 33 are not */
    check_repeat("{\"v\":2,\"url\":\"https://example.com/a\",\"x\":", '[', 31, "", 0, "unclosed nesting");
    {
        char json[512];
        int used = snprintf(json, sizeof(json), "{\"v\":2,\"url\":\"https://example.com/a\",\"x\":");
        for (int i = 0; i < 31; ++i) json[used++] = '[';
        for (int i = 0; i < 31; ++i) json[used++] = ']';
        json[used++] = '}';
        json[used] = 0;
        check(json, 1, "nesting 32 levels");
        used = snprintf(json, sizeof(json), "{\"v\":2,\"url\":\"https://example.com/a\",\"x\":");
        for (int i = 0; i < 32; ++i) json[used++] = '[';
        for (int i = 0; i < 32; ++i) json[used++] = ']';
        json[used++] = '}';
        json[used] = 0;
        check(json, 0, "nesting 33 levels");
    }
    /* frame size: 262144 bytes are accepted, one more is not */
    {
        const char *body = "{\"v\":2,\"url\":\"https://example.com/a\",\"pad\":\"";
        size_t fixed = strlen(body) + 2;
        char *json = repeat(body, 'p', DD_REQUEST_FRAME_MAX - fixed, "\"}");
        expect(strlen(json) == DD_REQUEST_FRAME_MAX && valid_bytes(json, strlen(json)), "request of 262144 bytes");
        free(json);
        json = repeat(body, 'p', DD_REQUEST_FRAME_MAX - fixed + 1, "\"}");
        expect(!valid_bytes(json, strlen(json)), "request of 262145 bytes");
        free(json);
    }
}

static void members(void) {
    check("{\"v\":2,\"url\":\"https://example.com/a.zip\"}", 1, "v2 minimal");
    check("{\"v\":2.0,\"url\":\"https://example.com/a.zip\"}", 1, "v written as 2.0");
    check("{\"v\":\"2\",\"url\":\"https://example.com/a.zip\"}", 0, "v as a string");
    check("{\"v\":1,\"url\":\"https://example.com/a.zip\"}", 0, "v 1 written out");
    check("{\"v\":3,\"url\":\"https://example.com/a.zip\"}", 0, "v 3");
    check("{\"v\":true,\"url\":\"https://example.com/a.zip\"}", 0, "v true");
    check("{\"v\":null,\"url\":\"https://example.com/a.zip\"}", 0, "v null");
    check("{\"v\":2,\"v\":2,\"url\":\"https://example.com/a.zip\"}", 0, "v twice");
    check_v2("\"url\":\"https://example.com/a\",\"url\":\"https://example.com/b\"", 0, "url twice");
    check_v2("\"url\":\"https://example.com/a\",\"referrer\":\"https://a.test/\",\"referrer\":\"https://b.test/\"", 0, "referrer twice");
    check_v2("\"url\":\"https://example.com/a\",\"extra\":{\"deep\":[1,2,{\"x\":null}]},\"z\":true,\"q\":\"s\"", 1, "unknown members ignored");
    check_v2("\"url\":\"https://example.com/a\",\"Url\":\"ftp://x\"", 1, "member names are case-sensitive (Url is unknown)");
    /* action */
    check("{\"v\":2,\"action\":\"ping\"}", 1, "ping without a link");
    check_v2("\"action\":\"add\",\"url\":\"https://example.com/a\"", 1, "action add");
    check_v2("\"action\":\"add\"", 0, "add without a link");
    check_v2("\"action\":\"PING\"", 0, "action in capitals");
    check_v2("\"action\":\"remove\",\"url\":\"https://example.com/a\"", 0, "unknown action");
    check_v2("\"action\":1,\"url\":\"https://example.com/a\"", 0, "action as a number");
    check_v2("\"action\":\"ping\",\"url\":\"ftp://example.com/a\"", 0, "ping with a bad link");
    /* kind */
    check_v2("\"kind\":\"auto\",\"url\":\"magnet:?xt=urn:btih:ab\"", 1, "auto magnet");
    check_v2("\"kind\":\"hls\",\"url\":\"https://example.com/v.m3u8\"", 1, "hls https");
    check_v2("\"kind\":\"page\",\"url\":\"http://example.com/watch?v=1\"", 1, "page http");
    check_v2("\"kind\":\"hls\",\"url\":\"magnet:?xt=urn:btih:ab\"", 0, "hls with a magnet");
    check_v2("\"kind\":\"page\",\"url\":\"magnet:?xt=urn:btih:ab\"", 0, "page with a magnet");
    check_v2("\"kind\":\"HLS\",\"url\":\"https://example.com/v.m3u8\"", 0, "kind in capitals");
    check_v2("\"kind\":\"\",\"url\":\"https://example.com/a\"", 0, "empty kind");
    check_v2("\"kind\":null,\"url\":\"https://example.com/a\"", 0, "kind null");
    /* url */
    check_v2("\"url\":\"\"", 0, "empty link");
    check_v2("\"url\":7", 0, "link as a number");
    check_v2("\"url\":\"https://example.com/a\\u00a0b\"", 0, "link with a no-break space");
    check_v2("\"url\":\"https://example.com/a\\u2028b\"", 0, "link with a line separator");
    check_v2("\"url\":\"https://example.com/a\\u3000b\"", 0, "link with an ideographic space");
    check_v2("\"url\":\"https://example.com/a\\u0085b\"", 0, "link with a C1 control");
    check_v2("\"url\":\"https://example.com/a\\ufeffb\"", 0, "link with a byte order mark");
    check_v2("\"url\":\"https:///a\"", 0, "link without a host");
    check_v2("\"url\":\"https://\"", 0, "scheme only");
    check_v2("\"url\":\"https://[::1]:8080/a\"", 1, "IPv6 host");
    /* referrer */
    check_v2("\"url\":\"https://example.com/a\",\"referrer\":\"https://example.com/page?q=1\"", 1, "referrer");
    check_v2("\"url\":\"https://example.com/a\",\"referrer\":\"\"", 0, "empty referrer");
    check_v2("\"url\":\"https://example.com/a\",\"referrer\":\"ftp://example.com/\"", 0, "referrer ftp");
    check_v2("\"url\":\"https://example.com/a\",\"referrer\":\"https://u:p@example.com/\"", 0, "referrer with credentials");
    check_v2("\"url\":\"https://example.com/a\",\"referrer\":\"https://example.com/\\r\\nX-Evil: 1\"", 0, "referrer header injection");
    check_v2("\"url\":\"https://example.com/a\",\"referrer\":null", 0, "referrer null");
    check_v2("\"url\":\"https://example.com/a\",\"referrer\":[\"https://example.com/\"]", 0, "referrer as an array");
    /* userAgent */
    check_v2("\"url\":\"https://example.com/a\",\"userAgent\":\"Mozilla/5.0 (Windows NT 10.0; Win64; x64) Chrome/158.0\"", 1, "user agent");
    check_v2("\"url\":\"https://example.com/a\",\"userAgent\":\"\"", 0, "empty user agent");
    check_repeat("{\"v\":2,\"url\":\"https://example.com/a\",\"userAgent\":\"", 'u', 1024, "\"}", 1, "user agent 1024 characters");
    check_repeat("{\"v\":2,\"url\":\"https://example.com/a\",\"userAgent\":\"", 'u', 1025, "\"}", 0, "user agent 1025 characters");
    check_v2("\"url\":\"https://example.com/a\",\"userAgent\":\"Mozilla \\u00e9\"", 0, "user agent not ASCII");
    check_v2("\"url\":\"https://example.com/a\",\"userAgent\":\"Mozilla\\t5\"", 0, "user agent with a tab");
    check_v2("\"url\":\"https://example.com/a\",\"userAgent\":\"Mozilla\x7f\"", 0, "user agent with DEL");
    check_v2("\"url\":\"https://example.com/a\",\"userAgent\":\"Mozilla\\r\\nX-Evil: 1\"", 0, "user agent header injection");
    check_v2("\"url\":\"https://example.com/a\",\"userAgent\":5", 0, "user agent as a number");
    /* filename */
    check_v2("\"url\":\"https://example.com/a\",\"filename\":\"Report (final).pdf\"", 1, "file name");
    check_v2("\"url\":\"https://example.com/a\",\"filename\":\"..\\\\..\\\\evil.exe\"", 1, "file name with separators (the engine keeps the last part)");
    check_v2("\"url\":\"https://example.com/a\",\"filename\":\"\"", 0, "empty file name");
    check_repeat("{\"v\":2,\"url\":\"https://example.com/a\",\"filename\":\"", 'n', 255, "\"}", 1, "file name 255 characters");
    check_repeat("{\"v\":2,\"url\":\"https://example.com/a\",\"filename\":\"", 'n', 256, "\"}", 0, "file name 256 characters");
    check_v2("\"url\":\"https://example.com/a\",\"filename\":true", 0, "file name as a boolean");
    /* title */
    check_v2("\"url\":\"https://example.com/a\",\"title\":\"\"", 1, "empty title");
    check_repeat("{\"v\":2,\"url\":\"https://example.com/a\",\"title\":\"", 't', 300, "\"}", 1, "title 300 characters");
    check_repeat("{\"v\":2,\"url\":\"https://example.com/a\",\"title\":\"", 't', 301, "\"}", 0, "title 301 characters");
    check_v2("\"url\":\"https://example.com/a\",\"title\":{}", 0, "title as an object");
    /* size */
    check_v2("\"url\":\"https://example.com/a\",\"size\":0", 1, "size 0");
    check_v2("\"url\":\"https://example.com/a\",\"size\":1234567", 1, "size");
    check_v2("\"url\":\"https://example.com/a\",\"size\":9007199254740992", 1, "size 2^53");
    check_v2("\"url\":\"https://example.com/a\",\"size\":1e16", 0, "size above 2^53");
    check_v2("\"url\":\"https://example.com/a\",\"size\":-1", 0, "negative size");
    check_v2("\"url\":\"https://example.com/a\",\"size\":\"12\"", 0, "size as a string");
    check_v2("\"url\":\"https://example.com/a\",\"size\":1e999", 0, "size overflowing to infinity");
    /* source */
    const char *sources[] = { "menu", "popup", "capture", "media", "overlay", "magnet-click" };
    for (int i = 0; i < 6; ++i) {
        char members[128], name[64];
        snprintf(members, sizeof(members), "\"url\":\"https://example.com/a\",\"source\":\"%s\"", sources[i]);
        snprintf(name, sizeof(name), "source %s", sources[i]);
        check_v2(members, 1, name);
    }
    check_v2("\"url\":\"https://example.com/a\",\"source\":\"Capture\"", 0, "source in capitals");
    check_v2("\"url\":\"https://example.com/a\",\"source\":\"\"", 0, "empty source");
    check_v2("\"url\":\"https://example.com/a\",\"source\":5", 0, "source as a number");
}

/* The format a stream or page video is saved as (2.2). */
static int parsed_format(const char *json) {
    DDRequest request;
    int format = request_parse_utf8(json, strlen(json), &request) ? request.format : -1;
    request_free(&request);
    return format;
}

static void formats(void) {
    const char *names[] = { "best", "2160p", "1440p", "1080p", "720p", "480p", "360p", "mp3" };
    const int heights[] = { 0, 2160, 1440, 1080, 720, 480, 360, 0 };
    char json[256], name[64];
    for (int i = 0; i < 8; ++i) {
        snprintf(json, sizeof(json), "{\"v\":2,\"kind\":\"page\",\"url\":\"https://example.com/watch?v=1\",\"format\":\"%s\"}", names[i]);
        snprintf(name, sizeof(name), "page format %s", names[i]);
        expect(parsed_format(json) == i, name);
        snprintf(json, sizeof(json), "{\"v\":2,\"kind\":\"hls\",\"url\":\"https://example.com/v.m3u8\",\"format\":\"%s\"}", names[i]);
        snprintf(name, sizeof(name), "hls format %s", names[i]);
        expect(parsed_format(json) == i, name);
        snprintf(name, sizeof(name), "format table %s", names[i]);
        wchar_t wide[16];
        swprintf(wide, 16, L"%hs", names[i]);
        expect(request_format_parse(wide) == i && !wcscmp(request_format_name(i), wide) && request_format_height(i) == heights[i], name);
    }
    expect(parsed_format("{\"v\":2,\"kind\":\"page\",\"url\":\"https://example.com/watch?v=1\"}") == DD_FORMAT_BEST, "format absent = best");
    expect(request_format_parse(L"MP3") == -1 && request_format_parse(L"") == -1 && request_format_parse(NULL) == -1
        && !request_format_name(-1) && !request_format_name(DD_FORMAT_COUNT) && request_format_height(DD_FORMAT_COUNT) == 0, "format table edges");
    check_v2("\"kind\":\"page\",\"url\":\"https://example.com/a\",\"format\":\"MP3\"", 0, "format in capitals");
    check_v2("\"kind\":\"page\",\"url\":\"https://example.com/a\",\"format\":\"1080\"", 0, "format without the p");
    check_v2("\"kind\":\"page\",\"url\":\"https://example.com/a\",\"format\":\"4k\"", 0, "format 4k");
    check_v2("\"kind\":\"page\",\"url\":\"https://example.com/a\",\"format\":\"m4a\"", 0, "format m4a");
    check_v2("\"kind\":\"page\",\"url\":\"https://example.com/a\",\"format\":\"\"", 0, "empty format");
    check_v2("\"kind\":\"page\",\"url\":\"https://example.com/a\",\"format\":720", 0, "format as a number");
    check_v2("\"kind\":\"page\",\"url\":\"https://example.com/a\",\"format\":null", 0, "format null");
    check_v2("\"kind\":\"page\",\"url\":\"https://example.com/a\",\"format\":[\"mp3\"]", 0, "format as a list");
    check_v2("\"kind\":\"page\",\"url\":\"https://example.com/a\",\"format\":\"mp3\",\"format\":\"best\"", 0, "two format members");
    /* other kinds ignore a known format and still refuse an unknown one */
    expect(parsed_format("{\"v\":2,\"url\":\"https://example.com/a.zip\",\"format\":\"mp3\"}") == DD_FORMAT_BEST, "auto ignores the format");
    check_v2("\"url\":\"https://example.com/a.zip\",\"format\":\"flac\"", 0, "auto refuses an unknown format");
    check("{\"url\":\"https://example.com/a.zip\",\"format\":\"flac\"}", 1, "protocol 1: format not read");
}

#define COOKIE(fields) "\"url\":\"https://example.com/a\",\"cookies\":[{" fields "}]"

static void cookies(void) {
    check_v2(COOKIE("\"name\":\"sid\",\"value\":\"abc\",\"domain\":\".example.com\",\"path\":\"/\",\"secure\":true,\"hostOnly\":false,\"httpOnly\":true,\"expires\":1767225600.5"), 1, "cookie, all members");
    check_v2(COOKIE("\"name\":\"sid\",\"value\":\"abc\",\"domain\":\"example.com\""), 1, "cookie, required members only");
    check_v2(COOKIE("\"name\":\"sid\",\"value\":\"abc\",\"domain\":\"example.com\",\"sameSite\":\"lax\",\"storeId\":\"0\",\"session\":true,\"expirationDate\":1767225600"), 1, "cookie, Chrome's other members ignored");
    check_v2("\"url\":\"https://example.com/a\",\"cookies\":[]", 1, "empty cookie list");
    check_v2(COOKIE("\"value\":\"abc\",\"domain\":\"example.com\""), 0, "cookie without a name");
    check_v2(COOKIE("\"name\":\"sid\",\"domain\":\"example.com\""), 0, "cookie without a value");
    check_v2(COOKIE("\"name\":\"sid\",\"value\":\"abc\""), 0, "cookie without a domain");
    check_v2(COOKIE("\"name\":\"\",\"value\":\"abc\",\"domain\":\"example.com\""), 0, "empty cookie name");
    check_v2(COOKIE("\"name\":\"a;b\",\"value\":\"abc\",\"domain\":\"example.com\""), 0, "cookie name with a semicolon");
    check_v2(COOKIE("\"name\":\"a=b\",\"value\":\"abc\",\"domain\":\"example.com\""), 0, "cookie name with an equals sign");
    check_v2(COOKIE("\"name\":\"a\\u0001\",\"value\":\"abc\",\"domain\":\"example.com\""), 0, "cookie name with a control");
    check_v2(COOKIE("\"name\":\"a\\r\\nX-Evil: 1\",\"value\":\"abc\",\"domain\":\"example.com\""), 0, "cookie name header injection");
    check_v2(COOKIE("\"name\":\"sid\",\"value\":\"\",\"domain\":\"example.com\""), 1, "empty cookie value");
    check_v2(COOKIE("\"name\":\"sid\",\"value\":\"a;b\",\"domain\":\"example.com\""), 0, "cookie value with a semicolon");
    check_v2(COOKIE("\"name\":\"sid\",\"value\":\"a\\r\\nX-Evil: 1\",\"domain\":\"example.com\""), 0, "cookie value header injection");
    check_v2(COOKIE("\"name\":\"sid\",\"value\":\"a\\u007f\",\"domain\":\"example.com\""), 0, "cookie value with DEL");
    check_v2(COOKIE("\"name\":\"sid\",\"value\":\"a\\tb\",\"domain\":\"example.com\""), 0, "cookie value with a tab");
    check_v2(COOKIE("\"name\":\"sid\",\"value\":\"a \\\"b\\\" =c\",\"domain\":\"example.com\""), 1, "cookie value with spaces, quotes and equals");
    check_v2(COOKIE("\"name\":\"sid\",\"value\":\"caf\\u00e9\",\"domain\":\"example.com\""), 1, "cookie value not ASCII (valid; the engine leaves it out)");
    check_v2(COOKIE("\"name\":\"sid\",\"value\":\"a\\u0085b\",\"domain\":\"example.com\""), 1, "cookie value with a C1 character (as the extension filters)");
    check_repeat("{\"v\":2,\"url\":\"https://e.com/a\",\"cookies\":[{\"domain\":\"e.com\",\"value\":\"v\",\"name\":\"", 'n', 4096, "\"}]}", 1, "cookie name 4096 characters");
    check_repeat("{\"v\":2,\"url\":\"https://e.com/a\",\"cookies\":[{\"domain\":\"e.com\",\"value\":\"v\",\"name\":\"", 'n', 4097, "\"}]}", 0, "cookie name 4097 characters");
    check_repeat("{\"v\":2,\"url\":\"https://e.com/a\",\"cookies\":[{\"domain\":\"e.com\",\"name\":\"n\",\"value\":\"", 'v', 8192, "\"}]}", 1, "cookie value 8192 characters");
    check_repeat("{\"v\":2,\"url\":\"https://e.com/a\",\"cookies\":[{\"domain\":\"e.com\",\"name\":\"n\",\"value\":\"", 'v', 8193, "\"}]}", 0, "cookie value 8193 characters");
    check_v2(COOKIE("\"name\":\"sid\",\"value\":\"abc\",\"domain\":\"\""), 0, "empty cookie domain");
    check_v2(COOKIE("\"name\":\"sid\",\"value\":\"abc\",\"domain\":\".\""), 0, "cookie domain only a dot");
    check_v2(COOKIE("\"name\":\"sid\",\"value\":\"abc\",\"domain\":\"exa_mple.com\""), 0, "cookie domain with an underscore");
    check_v2(COOKIE("\"name\":\"sid\",\"value\":\"abc\",\"domain\":\"exam ple.com\""), 0, "cookie domain with a space");
    check_v2(COOKIE("\"name\":\"sid\",\"value\":\"abc\",\"domain\":\"[::1]\""), 0, "cookie domain IPv6 literal");
    check_v2(COOKIE("\"name\":\"sid\",\"value\":\"abc\",\"domain\":\"127.0.0.1\""), 1, "cookie domain IPv4");
    check_repeat("{\"v\":2,\"url\":\"https://e.com/a\",\"cookies\":[{\"name\":\"n\",\"value\":\"v\",\"domain\":\"", 'd', 255, "\"}]}", 1, "cookie domain 255 characters");
    check_repeat("{\"v\":2,\"url\":\"https://e.com/a\",\"cookies\":[{\"name\":\"n\",\"value\":\"v\",\"domain\":\"", 'd', 256, "\"}]}", 0, "cookie domain 256 characters");
    check_v2(COOKIE("\"name\":\"sid\",\"value\":\"abc\",\"domain\":\"example.com\",\"path\":\"/a/b\""), 1, "cookie path");
    check_v2(COOKIE("\"name\":\"sid\",\"value\":\"abc\",\"domain\":\"example.com\",\"path\":\"a\""), 0, "cookie path without a slash");
    check_v2(COOKIE("\"name\":\"sid\",\"value\":\"abc\",\"domain\":\"example.com\",\"path\":\"\""), 0, "empty cookie path");
    check_v2(COOKIE("\"name\":\"sid\",\"value\":\"abc\",\"domain\":\"example.com\",\"path\":\"/a\\tb\""), 0, "cookie path with a tab");
    check_repeat("{\"v\":2,\"url\":\"https://e.com/a\",\"cookies\":[{\"name\":\"n\",\"value\":\"v\",\"domain\":\"e.com\",\"path\":\"/", 'p', 1023, "\"}]}", 1, "cookie path 1024 characters");
    check_repeat("{\"v\":2,\"url\":\"https://e.com/a\",\"cookies\":[{\"name\":\"n\",\"value\":\"v\",\"domain\":\"e.com\",\"path\":\"/", 'p', 1024, "\"}]}", 0, "cookie path 1025 characters");
    check_v2(COOKIE("\"name\":\"sid\",\"value\":\"abc\",\"domain\":\"example.com\",\"secure\":\"true\""), 0, "secure as a string");
    check_v2(COOKIE("\"name\":\"sid\",\"value\":\"abc\",\"domain\":\"example.com\",\"hostOnly\":1"), 0, "hostOnly as a number");
    check_v2(COOKIE("\"name\":\"sid\",\"value\":\"abc\",\"domain\":\"example.com\",\"httpOnly\":null"), 0, "httpOnly null");
    check_v2(COOKIE("\"name\":\"sid\",\"value\":\"abc\",\"domain\":\"example.com\",\"expires\":0"), 1, "session cookie");
    check_v2(COOKIE("\"name\":\"sid\",\"value\":\"abc\",\"domain\":\"example.com\",\"expires\":-1"), 0, "negative expiry");
    check_v2(COOKIE("\"name\":\"sid\",\"value\":\"abc\",\"domain\":\"example.com\",\"expires\":\"0\""), 0, "expiry as a string");
    check_v2(COOKIE("\"name\":\"sid\",\"value\":\"abc\",\"domain\":\"example.com\",\"expires\":1e300"), 0, "expiry beyond 2^53");
    check_v2(COOKIE("\"name\":\"sid\",\"name\":\"other\",\"value\":\"abc\",\"domain\":\"example.com\""), 0, "cookie name twice");
    check_v2("\"url\":\"https://example.com/a\",\"cookies\":{}", 0, "cookies as an object");
    check_v2("\"url\":\"https://example.com/a\",\"cookies\":\"sid=abc\"", 0, "cookies as a string");
    check_v2("\"url\":\"https://example.com/a\",\"cookies\":null", 0, "cookies null");
    check_v2("\"url\":\"https://example.com/a\",\"cookies\":[1]", 0, "cookie as a number");
    check_v2("\"url\":\"https://example.com/a\",\"cookies\":[[]]", 0, "cookie as an array");
    check_v2("\"url\":\"https://example.com/a\",\"cookies\":[{\"name\":\"a\",\"value\":\"1\",\"domain\":\"e.com\"},{\"name\":\"b\"}]", 0, "one bad cookie spoils the list");
    /* 300 cookies are accepted, 301 are not */
    for (int count = 300; count <= 301; ++count) {
        size_t capacity = 64 + (size_t)count * 64;
        char *json = malloc(capacity);
        if (!json) exit(2);
        size_t used = (size_t)snprintf(json, capacity, "{\"v\":2,\"url\":\"https://example.com/a\",\"cookies\":[");
        for (int i = 0; i < count; ++i) used += (size_t)snprintf(json + used, capacity - used, "%s{\"name\":\"c%d\",\"value\":\"v\",\"domain\":\"example.com\"}", i ? "," : "", i);
        snprintf(json + used, capacity - used, "]}");
        check(json, count == 300, count == 300 ? "300 cookies" : "301 cookies");
        free(json);
    }
}

static void torrent_files(void) {
    wchar_t temp[MAX_PATH], folder[MAX_PATH], path[MAX_PATH + 64];
    GetTempPathW(MAX_PATH, temp);
    swprintf(folder, MAX_PATH, L"%lsdelta-request-test-%lu", temp, (unsigned long)GetCurrentProcessId());
    CreateDirectoryW(folder, NULL);
    swprintf(path, MAX_PATH + 64, L"%ls\\one byte.torrent", folder);
    expect(write_bytes(path, 1), "test file written");
    check_torrent_path(path, 1, "torrent file of 1 byte, path with a space");
    swprintf(path, MAX_PATH + 64, L"%ls\\UPPER.TORRENT", folder);
    write_bytes(path, 100);
    check_torrent_path(path, 1, "extension in capitals");
    swprintf(path, MAX_PATH + 64, L"%ls\\empty.torrent", folder);
    write_bytes(path, 0);
    check_torrent_path(path, 0, "empty torrent file");
    swprintf(path, MAX_PATH + 64, L"%ls\\max.torrent", folder);
    write_bytes(path, DD_TORRENT_FILE_MAX);
    check_torrent_path(path, 1, "torrent file of 8 MiB");
    swprintf(path, MAX_PATH + 64, L"%ls\\big.torrent", folder);
    write_bytes(path, DD_TORRENT_FILE_MAX + 1);
    check_torrent_path(path, 0, "torrent file over 8 MiB");
    swprintf(path, MAX_PATH + 64, L"%ls\\folder.torrent", folder);
    CreateDirectoryW(path, NULL);
    check_torrent_path(path, 0, "folder named .torrent");
    swprintf(path, MAX_PATH + 64, L"%ls\\missing.torrent", folder);
    check_torrent_path(path, 0, "missing torrent file");
    swprintf(path, MAX_PATH + 64, L"%ls\\notes.txt", folder);
    write_bytes(path, 10);
    check_torrent_path(path, 0, "file that is not .torrent");
    swprintf(path, MAX_PATH + 64, L"%ls\\notes.txt:evil.torrent", folder);
    check_torrent_path(path, 0, "NTFS stream named .torrent");
    check_torrent_path(L"one byte.torrent", 0, "relative path");
    check_torrent_path(L"\\\\server\\share\\x.torrent", 0, "network path");
    check_torrent_path(L"\\\\?\\C:\\x.torrent", 0, "long-path prefix");
    check_torrent_path(L"C:/x/y.torrent", 0, "drive with a forward slash");
    check_torrent_path(L"C:\\.torrent", 0, "no name before .torrent");
    check_torrent_path(L"C:\\a\"b.torrent", 0, "quote in the path");
    check_torrent_path(L"C:\\a|b.torrent", 0, "pipe in the path");
    check_torrent_path(L"1:\\a.torrent", 0, "drive that is not a letter");
    {
        wchar_t long_path[1100];
        swprintf(long_path, 1100, L"C:\\%ls", L"");
        for (int i = 3; i < 1016; ++i) long_path[i] = L'a';
        wcscpy(long_path + 1016, L".torrent");
        check_torrent_path(long_path, 0, "path of 1024 characters");
    }
    swprintf(path, MAX_PATH + 64, L"%ls\\one byte.torrent", folder);
    {
        char escaped[4096], json[5000];
        json_path(path, escaped, sizeof(escaped));
        snprintf(json, sizeof(json), "{\"v\":2,\"url\":\"%s\"}", escaped);
        check(json, 0, "local path with kind auto");
        snprintf(json, sizeof(json), "{\"v\":2,\"kind\":\"hls\",\"url\":\"%s\"}", escaped);
        check(json, 0, "local path with kind hls");
    }
    const wchar_t *names[] = { L"one byte.torrent", L"UPPER.TORRENT", L"empty.torrent", L"max.torrent", L"big.torrent", L"notes.txt" };
    for (int i = 0; i < 6; ++i) { swprintf(path, MAX_PATH + 64, L"%ls\\%ls", folder, names[i]); DeleteFileW(path); }
    swprintf(path, MAX_PATH + 64, L"%ls\\folder.torrent", folder);
    RemoveDirectoryW(path);
    RemoveDirectoryW(folder);
}

static void round_trip(void) {
    const char *full = "{\"v\":2,\"action\":\"add\",\"kind\":\"auto\",\"url\":\"https://example.com/f\\u00e9.zip\","
        "\"referrer\":\"https://example.com/page\",\"userAgent\":\"Mozilla/5.0 \\\"quoted\\\" \\\\ agent\","
        "\"filename\":\"a \\\"b\\\" \\\\ c\\u0001\\u2028.zip\",\"title\":\"T\\u00edtle \\ud83d\\ude00\",\"size\":123456789,"
        "\"source\":\"capture\",\"unknown\":[1,2,3],\"cookies\":[{\"name\":\"sid\",\"value\":\"x \\\"y\\\" \\\\z\","
        "\"domain\":\".example.com\",\"path\":\"/dl\",\"secure\":true,\"hostOnly\":false,\"httpOnly\":true,\"expires\":1767225600.25},"
        "{\"name\":\"b\",\"value\":\"\",\"domain\":\"example.com\"}]}";
    DDRequest first, second;
    int parsed = request_parse_utf8(full, strlen(full), &first);
    expect(parsed, "full request parses");
    if (!parsed) return;
    wchar_t *text = request_serialize(&first);
    expect(text && !wcsstr(text, L"unknown"), "serialized without unknown members");
    int again = text && request_parse(text, &second);
    expect(again, "serialized request parses again");
    if (again) {
        int same = second.version == 2 && second.action == DD_ACTION_ADD && second.kind == DD_REQUEST_AUTO
            && second.source == DD_SOURCE_CAPTURE && !wcscmp(second.url, first.url) && !wcscmp(second.referrer, first.referrer)
            && !wcscmp(second.user_agent, first.user_agent) && !wcscmp(second.filename, first.filename)
            && !wcscmp(second.title, first.title) && second.size == 123456789 && second.cookie_count == 2;
        for (int i = 0; same && i < 2; ++i) {
            const DDCookie *a = &first.cookies[i], *b = &second.cookies[i];
            same = !wcscmp(a->name, b->name) && !wcscmp(a->value, b->value) && !wcscmp(a->domain, b->domain)
                && !wcscmp(a->path, b->path) && a->secure == b->secure && a->host_only == b->host_only
                && a->http_only == b->http_only && a->expires == b->expires;
        }
        expect(same, "every member survives the round trip");
        expect(!wcscmp(second.cookies[1].path, L"/") && second.cookies[1].host_only && !second.cookies[1].secure
            && second.cookies[1].expires == 0, "cookie defaults: path /, host-only without a leading dot, session");
        expect(!wcscmp(first.filename, L"a \"b\" \\ c\x0001\x2028.zip"), "escapes decoded exactly");
        DDAddOptions options;
        request_add_options(&second, &options);
        expect(options.rename_if_exists && options.cookie_count == 2 && options.cookies == second.cookies
            && options.referrer == second.referrer && options.user_agent == second.user_agent
            && options.filename == second.filename && options.title == second.title, "protocol 2 add options");
        request_free(&second);
    }
    free(text);
    request_free(&first);
    const char *old = "{\"url\":\"magnet:?xt=urn:btih:ab&dn=x\",\"ignored\":true}";
    expect(request_parse_utf8(old, strlen(old), &first), "protocol 1 parses");
    text = request_serialize(&first);
    expect(text && !wcscmp(text, L"{\"url\":\"magnet:?xt=urn:btih:ab&dn=x\"}"), "protocol 1 serializes as {\"url\": ...}");
    DDAddOptions options;
    request_add_options(&first, &options);
    expect(!options.rename_if_exists && !options.cookies && !options.referrer && !options.filename, "protocol 1 has no add options");
    free(text);
    request_free(&first);
    /* the format travels to the window with a stream or page video, and only with one */
    const char *video = "{\"v\":2,\"kind\":\"page\",\"url\":\"https://www.youtube.com/watch?v=jNQXAC9IVRw\",\"format\":\"720p\"}";
    expect(request_parse_utf8(video, strlen(video), &first), "page video with a format parses");
    text = request_serialize(&first);
    expect(text && wcsstr(text, L"\"format\":\"720p\"") && request_parse(text, &second) && second.format == DD_FORMAT_720, "format survives the round trip");
    request_add_options(&second, &options);
    expect(options.format == DD_FORMAT_720, "format reaches the add options");
    request_free(&second);
    free(text);
    request_free(&first);
    const char *best = "{\"v\":2,\"kind\":\"page\",\"url\":\"https://example.com/watch\",\"format\":\"best\"}";
    expect(request_parse_utf8(best, strlen(best), &first), "page video with format best parses");
    text = request_serialize(&first);
    expect(text && !wcsstr(text, L"format"), "best is the default and is not written");
    free(text);
    request_free(&first);
    const char *file = "{\"v\":2,\"url\":\"https://example.com/a.zip\",\"format\":\"mp3\"}";
    expect(request_parse_utf8(file, strlen(file), &first), "file with a format parses");
    text = request_serialize(&first);
    expect(text && !wcsstr(text, L"format"), "a file does not carry the format on");
    request_add_options(&first, &options);
    expect(options.format == DD_FORMAT_BEST, "a file's add options have no format");
    free(text);
    request_free(&first);
    const char *ping = "{\"v\":2,\"action\":\"ping\"}";
    expect(request_parse_utf8(ping, strlen(ping), &first) && first.action == DD_ACTION_PING && !first.url, "ping parses");
    request_free(&first);
    /* the window side gets UTF-16 text: raw lone surrogates and embedded controls are refused there too */
    expect(!request_parse(L"{\"v\":2,\"url\":\"https://example.com/\xd800\"}", &first), "UTF-16 raw lone high surrogate");
    expect(!request_parse(L"{\"v\":2,\"url\":\"https://example.com/\xdc00\"}", &first), "UTF-16 raw lone low surrogate");
    expect(request_parse(L"{\"v\":2,\"url\":\"https://example.com/\xd83d\xde00\"}", &first), "UTF-16 raw surrogate pair");
    request_free(&first);
    expect(!request_parse(L"{\"v\":2,\"url\":\"https://example.com/\x0001\"}", &first), "UTF-16 raw control");
    expect(!request_parse(NULL, &first) && !first.tree, "no text");
}

int main(void) {
    protocol_one();
    hostile_json();
    members();
    formats();
    cookies();
    torrent_files();
    round_trip();
    if (failures) {
        fprintf(stderr, "%d of %d request validator checks failed\n", failures, checks);
        return 1;
    }
    printf("PASS %d request validator checks (protocol 1 and 2, hostile input, formats, cookies, torrent files, round trip)\n", checks);
    return 0;
}
