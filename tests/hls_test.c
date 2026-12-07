/* Unit tests for src/hls.c: addresses, playlists, variant choice, AES-128, parts folder, the segment
 * runner (through a fake fetch callback), assembly and naming. Optional: --fixture <base URL> runs the
 * same module end to end against tests/hls_fixture.py through a small WinHTTP fetcher.
 * Work files go to tests\runs\grab-media-hls-<time> (or --work <dir>); removed when every check passes. */
#include "../src/hls.h"
#include <bcrypt.h>
#include <winhttp.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <wchar.h>

static int checks, failures;
#define CHECK(condition, name) check_((condition) != 0, (name), __LINE__)
static void check_(int ok, const char *name, int line) {
    ++checks;
    if (!ok) {
        ++failures;
        fprintf(stderr, "FAIL (line %d): %s\n", line, name);
    }
}

static wchar_t g_work[MAX_PATH];

/* ------------------------------------------------------------------ files */

static int make_dirs(const wchar_t *path) {
    wchar_t temp[MAX_PATH];
    wcsncpy(temp, path, MAX_PATH - 1);
    temp[MAX_PATH - 1] = 0;
    for (size_t i = 3; temp[i]; ++i) if (temp[i] == L'\\') {
        temp[i] = 0;
        CreateDirectoryW(temp, NULL);
        temp[i] = L'\\';
    }
    return CreateDirectoryW(temp, NULL) || GetLastError() == ERROR_ALREADY_EXISTS;
}
static void work_path(wchar_t *out, const wchar_t *name) {
    swprintf(out, MAX_PATH, L"%ls\\%ls", g_work, name);
}
static int file_exists(const wchar_t *path) {
    DWORD attributes = GetFileAttributesW(path);
    return attributes != INVALID_FILE_ATTRIBUTES && !(attributes & FILE_ATTRIBUTE_DIRECTORY);
}
static int dir_exists(const wchar_t *path) {
    DWORD attributes = GetFileAttributesW(path);
    return attributes != INVALID_FILE_ATTRIBUTES && (attributes & FILE_ATTRIBUTE_DIRECTORY);
}
static unsigned char *read_file(const wchar_t *path, size_t *size) {
    *size = 0;
    HANDLE file = CreateFileW(path, GENERIC_READ, FILE_SHARE_READ, NULL, OPEN_EXISTING, 0, NULL);
    if (file == INVALID_HANDLE_VALUE) return NULL;
    LARGE_INTEGER length;
    unsigned char *data = NULL;
    DWORD got = 0;
    if (GetFileSizeEx(file, &length) && length.QuadPart < 512 * 1024 * 1024 && (data = malloc((size_t)length.QuadPart + 1))) {
        if (!ReadFile(file, data, (DWORD)length.QuadPart, &got, NULL) || got != (DWORD)length.QuadPart) { free(data); data = NULL; }
        else *size = got;
    }
    CloseHandle(file);
    return data;
}
static int write_file(const wchar_t *path, const void *data, size_t size) {
    HANDLE file = CreateFileW(path, GENERIC_WRITE, 0, NULL, CREATE_ALWAYS, 0, NULL);
    if (file == INVALID_HANDLE_VALUE) return 0;
    DWORD written = 0;
    int ok = WriteFile(file, data, (DWORD)size, &written, NULL) && written == size;
    CloseHandle(file);
    return ok;
}
static int file_equals(const wchar_t *path, const unsigned char *data, size_t size) {
    size_t got;
    unsigned char *content = read_file(path, &got);
    int same = content && got == size && !memcmp(content, data, size);
    free(content);
    return same;
}
static int count_files(const wchar_t *dir) {
    wchar_t pattern[MAX_PATH];
    WIN32_FIND_DATAW data;
    int count = 0;
    swprintf(pattern, MAX_PATH, L"%ls\\*", dir);
    HANDLE find = FindFirstFileW(pattern, &data);
    if (find == INVALID_HANDLE_VALUE) return 0;
    do if (!(data.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY)) ++count; while (FindNextFileW(find, &data));
    FindClose(find);
    return count;
}
static void delete_tree(const wchar_t *dir) {
    if (!wcsstr(dir, L"\\tests\\runs\\grab-media-")) return;
    wchar_t pattern[MAX_PATH], path[MAX_PATH];
    WIN32_FIND_DATAW data;
    swprintf(pattern, MAX_PATH, L"%ls\\*", dir);
    HANDLE find = FindFirstFileW(pattern, &data);
    if (find != INVALID_HANDLE_VALUE) {
        do {
            if (!wcscmp(data.cFileName, L".") || !wcscmp(data.cFileName, L"..")) continue;
            swprintf(path, MAX_PATH, L"%ls\\%ls", dir, data.cFileName);
            if (data.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) delete_tree(path);
            else DeleteFileW(path);
        } while (FindNextFileW(find, &data));
        FindClose(find);
    }
    RemoveDirectoryW(dir);
}

/* ------------------------------------------------------------------ data */

typedef struct { unsigned char *data; size_t size; } Blob;

static Blob blob_new(size_t size) {
    Blob blob = { calloc(size ? size : 1, 1), size };
    return blob;
}
static void blob_append(Blob *blob, const unsigned char *data, size_t size) {
    blob->data = realloc(blob->data, blob->size + size + 1);
    memcpy(blob->data + blob->size, data, size);
    blob->size += size;
}
/* MPEG-TS-shaped bytes: 188-byte packets, sync byte first, content tied to the segment number. */
static Blob make_ts(int index, int packets) {
    Blob blob = blob_new((size_t)packets * 188);
    for (int p = 0; p < packets; ++p) {
        unsigned char *packet = blob.data + (size_t)p * 188;
        packet[0] = 0x47;
        for (int i = 1; i < 188; ++i) packet[i] = (unsigned char)(index * 31 + p * 7 + i);
    }
    return blob;
}
static Blob make_box(const char *type, int index, size_t size) {
    Blob blob = blob_new(size);
    blob.data[0] = (unsigned char)(size >> 24);
    blob.data[1] = (unsigned char)(size >> 16);
    blob.data[2] = (unsigned char)(size >> 8);
    blob.data[3] = (unsigned char)size;
    memcpy(blob.data + 4, type, 4);
    for (size_t i = 8; i < size; ++i) blob.data[i] = (unsigned char)(index * 13 + i * 3);
    return blob;
}
static int hex_bytes(const char *hex, unsigned char *out) {
    size_t n = strlen(hex);
    for (size_t i = 0; i + 1 < n; i += 2) {
        unsigned value;
        if (sscanf(hex + i, "%2x", &value) != 1) return 0;
        out[i / 2] = (unsigned char)value;
    }
    return (int)(n / 2);
}
/* Reference encryption for test data (BCrypt, PKCS#7 when pad). */
static Blob aes_encrypt(const unsigned char key[16], const unsigned char iv[16], const unsigned char *in, size_t size, int pad) {
    Blob out = blob_new(size + 32);
    BCRYPT_KEY_HANDLE handle;
    unsigned char chain[16];
    ULONG done = 0;
    memcpy(chain, iv, 16);
    if (BCryptGenerateSymmetricKey(BCRYPT_AES_CBC_ALG_HANDLE, &handle, NULL, 0, (PUCHAR)key, 16, 0) < 0) { out.size = 0; return out; }
    if (BCryptEncrypt(handle, (PUCHAR)in, (ULONG)size, NULL, chain, 16, out.data, (ULONG)size + 32, &done, pad ? BCRYPT_BLOCK_PADDING : 0) < 0) done = 0;
    BCryptDestroyKey(handle);
    out.size = done;
    return out;
}
static void sequence_iv(uint64_t sequence, unsigned char iv[16]) {
    memset(iv, 0, 16);
    for (int i = 0; i < 8; ++i) iv[15 - i] = (unsigned char)(sequence >> (8 * i));
}

/* ------------------------------------------------------------------ fake server */

#define MAX_RESOURCES 160
typedef struct {
    wchar_t url[300];
    unsigned char *data;
    size_t size;
    int status;                         /* answer with this non-2xx status */
    int fail_first, fail_status;        /* fail the first requests (fail_status 0 = no response) */
    wchar_t final_url[300];             /* pretend the request was redirected here */
    int ignore_range, short_body;
    volatile LONG calls;
} Resource;
typedef struct {
    Resource items[MAX_RESOURCES];
    int count;
    volatile LONG calls, active, peak;
    int chunk;                          /* bytes per hls_sink_write, 0 = random 1..3000 */
    DWORD delay;
    volatile LONG cancel_at, segments_done;
    uint64_t last_bytes, last_estimate;
    int monotonic, progress_calls, segments_total;
} Server;

static Server *server_new(void) {
    Server *server = calloc(1, sizeof(Server));
    server->monotonic = 1;
    return server;
}
static void server_free(Server *server) {
    for (int i = 0; i < server->count; ++i) free(server->items[i].data);
    free(server);
}
static Resource *serve(Server *server, const wchar_t *url, const unsigned char *data, size_t size) {
    Resource *resource = &server->items[server->count++];
    memset(resource, 0, sizeof(*resource));
    wcsncpy(resource->url, url, 299);
    resource->data = malloc(size ? size : 1);
    memcpy(resource->data, data, size);
    resource->size = size;
    return resource;
}
static Resource *serve_text(Server *server, const wchar_t *url, const char *text) {
    return serve(server, url, (const unsigned char *)text, strlen(text));
}
static Resource *find_resource(Server *server, const wchar_t *url) {
    for (int i = 0; i < server->count; ++i) if (!wcscmp(server->items[i].url, url)) return &server->items[i];
    return NULL;
}
static int serve_request(Server *server, const HlsRequest *request, HlsSink *sink, HlsResponse *response) {
    if (server->delay) Sleep(server->delay);
    Resource *resource = find_resource(server, request->url);
    if (!resource) {
        response->status = 404;
        response->failure = HLS_FAIL_SOURCE;
        return 0;
    }
    LONG call = InterlockedIncrement(&resource->calls);
    if (call <= resource->fail_first) {
        response->status = resource->fail_status;
        response->failure = resource->fail_status ? hls_status_failure(resource->fail_status) : HLS_FAIL_NETWORK;
        if (!resource->fail_status) wcscpy(response->message, L"Could not connect (test).");
        return 0;
    }
    if (resource->status) {
        response->status = resource->status;
        response->failure = hls_status_failure(resource->status);
        return 0;
    }
    if (resource->final_url[0]) wcscpy(response->final_url, resource->final_url);
    const unsigned char *body = resource->data;
    size_t size = resource->size;
    if (request->has_range && !resource->ignore_range) {
        if (request->offset > size || request->length > size - request->offset) {
            response->status = 416;
            response->failure = HLS_FAIL_SOURCE;
            return 0;
        }
        body += request->offset;
        size = (size_t)request->length;
        response->status = 206;
    } else response->status = 200;
    if (resource->short_body && size) --size;
    unsigned seed = (unsigned)call * 2654435761u ^ (unsigned)size;
    while (size) {
        seed = seed * 1103515245u + 12345u;
        size_t n = server->chunk ? (size_t)server->chunk : 1 + (seed >> 8) % 3000;
        if (n > size) n = size;
        if (!hls_sink_write(sink, body, n)) return 0;
        body += n;
        size -= n;
    }
    return 1;
}
static int fake_fetch(void *context, const HlsRequest *request, HlsSink *sink, HlsResponse *response) {
    Server *server = context;
    InterlockedIncrement(&server->calls);
    LONG active = InterlockedIncrement(&server->active);
    for (;;) {
        LONG peak = server->peak;
        if (active <= peak || InterlockedCompareExchange(&server->peak, active, peak) == peak) break;
    }
    int ok = serve_request(server, request, sink, response);
    InterlockedDecrement(&server->active);
    return ok;
}
static void on_progress(void *context, const HlsProgress *progress) {
    Server *server = context;
    server->progress_calls++;
    if (progress->bytes < server->last_bytes) server->monotonic = 0;
    server->last_bytes = progress->bytes;
    server->last_estimate = progress->estimate;
    server->segments_total = progress->segments_total;
    InterlockedExchange(&server->segments_done, progress->segments_done);
}
static int on_cancelled(void *context) {
    Server *server = context;
    LONG at = InterlockedCompareExchange(&server->cancel_at, 0, 0);
    return at && InterlockedCompareExchange(&server->segments_done, 0, 0) >= at;
}
static HlsRunOptions options_for(Server *server, int workers) {
    HlsRunOptions options;
    memset(&options, 0, sizeof(options));
    options.fetch = fake_fetch;
    options.fetch_context = server;
    options.cancelled = on_cancelled;
    options.progress = on_progress;
    options.context = server;
    options.workers = workers;
    options.retry_delay_ms = 5;
    return options;
}
static int parse_text(const char *text, const wchar_t *url, HlsPlaylist *playlist, HlsResult *result) {
    return hls_parse((const unsigned char *)text, strlen(text), url, playlist, result);
}

/* ------------------------------------------------------------------ addresses */

static void test_resolve(void) {
    static const struct { const wchar_t *reference, *expected; } rfc[] = {
        { L"g", L"http://a/b/c/g" }, { L"./g", L"http://a/b/c/g" }, { L"g/", L"http://a/b/c/g/" }, { L"/g", L"http://a/g" },
        { L"//g", L"http://g/" }, { L"?y", L"http://a/b/c/d;p?y" }, { L"g?y", L"http://a/b/c/g?y" }, { L"#s", L"http://a/b/c/d;p?q" },
        { L"g#s", L"http://a/b/c/g" }, { L"g?y#s", L"http://a/b/c/g?y" }, { L";x", L"http://a/b/c/;x" }, { L"g;x", L"http://a/b/c/g;x" },
        { L"g;x?y#s", L"http://a/b/c/g;x?y" }, { L"", L"http://a/b/c/d;p?q" }, { L".", L"http://a/b/c/" }, { L"./", L"http://a/b/c/" },
        { L"..", L"http://a/b/" }, { L"../", L"http://a/b/" }, { L"../g", L"http://a/b/g" }, { L"../..", L"http://a/" },
        { L"../../", L"http://a/" }, { L"../../g", L"http://a/g" },
        { L"../../../g", L"http://a/g" }, { L"../../../../g", L"http://a/g" }, { L"/./g", L"http://a/g" }, { L"/../g", L"http://a/g" },
        { L"g.", L"http://a/b/c/g." }, { L".g", L"http://a/b/c/.g" }, { L"g..", L"http://a/b/c/g.." }, { L"..g", L"http://a/b/c/..g" },
        { L"./../g", L"http://a/b/g" }, { L"./g/.", L"http://a/b/c/g/" }, { L"g/./h", L"http://a/b/c/g/h" }, { L"g/../h", L"http://a/b/c/h" },
        { L"g;x=1/./y", L"http://a/b/c/g;x=1/y" }, { L"g;x=1/../y", L"http://a/b/c/y" }, { L"g?y/./x", L"http://a/b/c/g?y/./x" },
        { L"g?y/../x", L"http://a/b/c/g?y/../x" }, { L"g#s/./x", L"http://a/b/c/g" }, { L"g#s/../x", L"http://a/b/c/g" },
        { L"g:h", NULL }, { L"http:g", NULL },
    };
    wchar_t out[HLS_URL_LEN];
    for (size_t i = 0; i < sizeof(rfc) / sizeof(rfc[0]); ++i) {
        int ok = hls_resolve(L"http://a/b/c/d;p?q", rfc[i].reference, out, HLS_URL_LEN);
        int good = rfc[i].expected ? ok && !wcscmp(out, rfc[i].expected) : !ok;
        if (!good) fwprintf(stderr, L"  resolve \"%ls\" -> \"%ls\" (ok=%d)\n", rfc[i].reference, out, ok);
        CHECK(good, "RFC 3986 5.4 reference resolution");
    }
    static const struct { const wchar_t *reference, *expected; } hls[] = {
        { L"720p/index.m3u8", L"https://cdn.example.com/videos/720p/index.m3u8" },
        { L"../audio/en.m3u8?sig=1&x=2", L"https://cdn.example.com/audio/en.m3u8?sig=1&x=2" },
        { L"//other.example.net/seg.ts", L"https://other.example.net/seg.ts" },
        { L"/root/seg.ts", L"https://cdn.example.com/root/seg.ts" },
        { L"http://plain.example.org:8080/a.ts", L"http://plain.example.org:8080/a.ts" },
        { L"HTTPS://Upper.Example.com/A.ts", L"https://Upper.Example.com/A.ts" },
        { L"?token=xyz", L"https://cdn.example.com/videos/master.m3u8?token=xyz" },
        { L"seg 1.ts", L"https://cdn.example.com/videos/seg%201.ts" },
        { L"séance.ts", L"https://cdn.example.com/videos/s%C3%A9ance.ts" },
        { L"..\\x.ts", L"https://cdn.example.com/x.ts" },
        { L"a.ts?q=a\\b|c", L"https://cdn.example.com/videos/a.ts?q=a%5Cb%7Cc" },
        { L"seg.ts#t=10", L"https://cdn.example.com/videos/seg.ts" },
        { L"http://[::1]:8080/x.ts", L"http://[::1]:8080/x.ts" },
        { L"http://127.0.0.1:65535/x.ts", L"http://127.0.0.1:65535/x.ts" },
        { L"https://user:pw@evil.test/a.ts", NULL }, { L"https://user@evil.test/a.ts", NULL },
        { L"ftp://x/a.ts", NULL }, { L"data:text/plain,abc", NULL }, { L"skd://key", NULL }, { L"javascript:alert(1)", NULL },
        { L"a\tb.ts", NULL }, { L"a\rb.ts", NULL }, { L"http://[::1]:99999/x.ts", NULL }, { L"http://host:12ab/x", NULL },
        { L"http:///x", NULL }, { L"http://:80/x", NULL }, { L"http://[]/x", NULL }, { L"http://a b/x", NULL },
    };
    for (size_t i = 0; i < sizeof(hls) / sizeof(hls[0]); ++i) {
        int ok = hls_resolve(L"https://cdn.example.com/videos/master.m3u8?token=abc", hls[i].reference, out, HLS_URL_LEN);
        int good = hls[i].expected ? ok && !wcscmp(out, hls[i].expected) : !ok;
        if (!good) fwprintf(stderr, L"  resolve \"%ls\" -> \"%ls\" (ok=%d)\n", hls[i].reference, out, ok);
        CHECK(good, "playlist-style reference resolution");
    }
    /* length limit: "http://h/" is 9 characters */
    wchar_t *reference = malloc(5000 * sizeof(wchar_t));
    for (int i = 0; i < 4086; ++i) reference[i] = L'a';
    reference[4086] = 0;
    CHECK(hls_resolve(L"http://h/", reference, out, HLS_URL_LEN) && wcslen(out) == 4095, "address of 4095 characters");
    reference[4086] = L'a';
    reference[4087] = 0;
    CHECK(!hls_resolve(L"http://h/", reference, out, HLS_URL_LEN), "address of 4096 characters refused");
    free(reference);
    CHECK(!hls_resolve(L"not a url", L"seg.ts", out, HLS_URL_LEN), "relative base refused");
    CHECK(!hls_resolve(L"http://a/b", L"seg.ts", out, 8), "small output buffer refused");
}

/* ------------------------------------------------------------------ playlists */

static const char *const MASTER_SEPARATE =
    "#EXTM3U\n"
    "#EXT-X-VERSION:6\n"
    "#EXT-X-INDEPENDENT-SEGMENTS\n"
    "\n"
    "#EXT-X-MEDIA:TYPE=AUDIO,GROUP-ID=\"aud1\",LANGUAGE=\"en\",NAME=\"English\",AUTOSELECT=YES,DEFAULT=YES,CHANNELS=\"2\",URI=\"a1/prog_index.m3u8\"\n"
    "#EXT-X-MEDIA:TYPE=AUDIO,GROUP-ID=\"aud2\",LANGUAGE=\"en\",NAME=\"English\",AUTOSELECT=YES,DEFAULT=YES,CHANNELS=\"6\",URI=\"a2/prog_index.m3u8\"\n"
    "#EXT-X-MEDIA:TYPE=SUBTITLES,GROUP-ID=\"sub1\",LANGUAGE=\"en\",NAME=\"English\",AUTOSELECT=YES,DEFAULT=YES,FORCED=NO,URI=\"s1/en/prog_index.m3u8\"\n"
    "#EXT-X-MEDIA:TYPE=CLOSED-CAPTIONS,GROUP-ID=\"cc1\",LANGUAGE=\"en\",NAME=\"English\",AUTOSELECT=YES,DEFAULT=YES,INSTREAM-ID=\"CC1\"\n"
    "\n"
    "#EXT-X-STREAM-INF:AVERAGE-BANDWIDTH=2168183,BANDWIDTH=2177116,CODECS=\"avc1.640020,mp4a.40.2\",RESOLUTION=960x540,FRAME-RATE=60.000,CLOSED-CAPTIONS=\"cc1\",AUDIO=\"aud1\",SUBTITLES=\"sub1\"\n"
    "v5/prog_index.m3u8\n"
    "#EXT-X-STREAM-INF:AVERAGE-BANDWIDTH=7968416,BANDWIDTH=8001098,CODECS=\"avc1.64002a,mp4a.40.2\",RESOLUTION=1920x1080,FRAME-RATE=60.000,CLOSED-CAPTIONS=\"cc1\",AUDIO=\"aud1\",SUBTITLES=\"sub1\"\n"
    "v9/prog_index.m3u8\n"
    "#EXT-X-I-FRAME-STREAM-INF:AVERAGE-BANDWIDTH=186522,BANDWIDTH=187236,CODECS=\"avc1.64002a\",RESOLUTION=1920x1080,URI=\"v9/iframe_index.m3u8\"\n"
    "#EXT-X-STREAM-INF:AVERAGE-BANDWIDTH=8401098,BANDWIDTH=8434234,CODECS=\"avc1.64002a,ac-3\",RESOLUTION=1920x1080,FRAME-RATE=60.000,CLOSED-CAPTIONS=\"cc1\",AUDIO=\"aud2\",SUBTITLES=\"sub1\"\n"
    "v9/prog_index.m3u8\n";

static const char *const MASTER_MUXED =
    "\xEF\xBB\xBF#EXTM3U\r\n"
    "# a comment line\r\n"
    "#EXT-X-STREAM-INF:PROGRAM-ID=1,BANDWIDTH=232370,CODECS=\"mp4a.40.2, avc1.4d4015\"\r\n"
    "gear1/prog_index.m3u8\r\n"
    "\r\n"
    "#EXT-X-STREAM-INF:PROGRAM-ID=1,BANDWIDTH=649879,CODECS=\"mp4a.40.2, avc1.4d401e\"\r\n"
    "gear2/prog_index.m3u8\r\n"
    "#EXT-X-STREAM-INF:PROGRAM-ID=1,BANDWIDTH=991714,CODECS=\"mp4a.40.2, avc1.4d401e\"\r\n"
    "gear3/prog_index.m3u8\r\n"
    "#EXT-X-STREAM-INF:PROGRAM-ID=1, BANDWIDTH=1927833, CODECS=\"mp4a.40.2, avc1.4d401f\"\r\n"
    "  gear4/prog_index.m3u8  \r\n"
    "#EXT-X-STREAM-INF:PROGRAM-ID=1,BANDWIDTH=41457,CODECS=\"mp4a.40.2\"\r\n"
    "gear0/prog_index.m3u8\r\n";

static void test_master(void) {
    HlsPlaylist p;
    HlsResult r;
    int index;
    wchar_t url[HLS_URL_LEN];
    CHECK(parse_text(MASTER_SEPARATE, L"https://example.com/bipbop/master.m3u8", &p, &r) == HLS_OK, "master with separate audio parses");
    CHECK(p.type == HLS_PLAYLIST_MASTER && p.variant_count == 3 && p.rendition_count == 4, "master: 3 variants (I-frame list ignored), 4 renditions");
    CHECK(p.variant_count == 3 && p.variants[1].bandwidth == 8001098 && p.variants[1].width == 1920 && p.variants[1].height == 1080, "variant attributes");
    CHECK(hls_choose_variant(&p, &index) == HLS_ERR_SEPARATE_AUDIO && index == -1, "every variant keeps its sound separately");
    CHECK(hls_variant_url(&p, 0, url, HLS_URL_LEN) && !wcscmp(url, L"https://example.com/bipbop/v5/prog_index.m3u8"), "variant URL resolves");
    hls_free(&p);

    /* the same master plus one muxed variant with less bandwidth: that one is chosen */
    char *mixed = malloc(strlen(MASTER_SEPARATE) + 200);
    sprintf(mixed, "%s#EXT-X-STREAM-INF:BANDWIDTH=900000,RESOLUTION=640x360,CODECS=\"avc1.4d401e,mp4a.40.2\"\nmuxed/index.m3u8\n", MASTER_SEPARATE);
    CHECK(parse_text(mixed, L"https://example.com/m.m3u8", &p, &r) == HLS_OK, "mixed master parses");
    CHECK(hls_choose_variant(&p, &index) == HLS_OK && index == 3, "muxed variant wins over louder separate ones");
    hls_free(&p);
    free(mixed);

    CHECK(parse_text(MASTER_MUXED, L"http://devimages.example.com/iphone/samples/bipbop/bipbopall.m3u8", &p, &r) == HLS_OK, "BOM, CRLF, comments, spaces");
    CHECK(p.variant_count == 5 && p.variants[4].audio_only && !p.variants[3].audio_only, "audio-only variant recognised from CODECS");
    CHECK(hls_choose_variant(&p, &index) == HLS_OK && index == 3, "highest BANDWIDTH among muxed variants");
    CHECK(hls_variant_url(&p, 3, url, HLS_URL_LEN) && !wcscmp(url, L"http://devimages.example.com/iphone/samples/bipbop/gear4/prog_index.m3u8"),
        "trimmed variant URI resolves");
    hls_free(&p);

    const char *tie =
        "#EXTM3U\n#EXT-X-STREAM-INF:BANDWIDTH=5000000,RESOLUTION=1280x720\nhd.m3u8\n"
        "#EXT-X-STREAM-INF:BANDWIDTH=5000000,RESOLUTION=1920x1080\nfhd.m3u8\n"
        "#EXT-X-STREAM-INF:BANDWIDTH=5000000\nnone.m3u8\n";
    CHECK(parse_text(tie, L"http://h/x.m3u8", &p, &r) == HLS_OK && hls_choose_variant(&p, &index) == HLS_OK && index == 1, "tie broken by larger RESOLUTION");
    hls_free(&p);

    const char *group =
        "#EXTM3U\n"
        "#EXT-X-MEDIA:TYPE=AUDIO,GROUP-ID=\"aac\",NAME=\"English\",DEFAULT=YES,LANGUAGE=\"en\"\n"
        "#EXT-X-MEDIA:TYPE=AUDIO,GROUP-ID=\"aac\",NAME=\"Deutsch\",LANGUAGE=\"de\",URI=\"de.m3u8\"\n"
        "#EXT-X-MEDIA:TYPE=AUDIO,GROUP-ID=\"sep\",NAME=\"English\",DEFAULT=YES,URI=\"en.m3u8\"\n"
        "#EXT-X-STREAM-INF:BANDWIDTH=9000000,AUDIO=\"sep\"\nsep.m3u8\n"
        "#EXT-X-STREAM-INF:BANDWIDTH=1000000,AUDIO=\"aac\"\nv.m3u8\n"
        "#EXT-X-STREAM-INF:BANDWIDTH=2000000,AUDIO=\"missing\"\nw.m3u8\n";
    CHECK(parse_text(group, L"http://h/x.m3u8", &p, &r) == HLS_OK && hls_choose_variant(&p, &index) == HLS_OK && index == 2,
        "group with a URI-less rendition and an empty group both count as muxed");
    hls_free(&p);

    const char *radio =
        "#EXTM3U\n#EXT-X-STREAM-INF:BANDWIDTH=64000,CODECS=\"mp4a.40.5\"\nlow.m3u8\n"
        "#EXT-X-STREAM-INF:BANDWIDTH=128000,CODECS=\"mp4a.40.2\"\nhigh.m3u8\n";
    CHECK(parse_text(radio, L"http://h/x.m3u8", &p, &r) == HLS_OK && hls_choose_variant(&p, &index) == HLS_OK && index == 1, "all audio-only: best audio");
    CHECK(hls_choose_variant_within(&p, 360, &index) == HLS_OK && index == 1, "height limit: audio-only variants keep the best audio");
    hls_free(&p);

    /* height limit (2.2) */
    const char *ladder =
        "#EXTM3U\n#EXT-X-STREAM-INF:BANDWIDTH=800000,RESOLUTION=640x360\nv360.m3u8\n"
        "#EXT-X-STREAM-INF:BANDWIDTH=2500000,RESOLUTION=1280x720\nv720.m3u8\n"
        "#EXT-X-STREAM-INF:BANDWIDTH=2400000,RESOLUTION=1280x720\nv720b.m3u8\n"
        "#EXT-X-STREAM-INF:BANDWIDTH=5000000,RESOLUTION=1920x1080\nv1080.m3u8\n"
        "#EXT-X-STREAM-INF:BANDWIDTH=9000000,RESOLUTION=3840x2160\nv2160.m3u8\n"
        "#EXT-X-STREAM-INF:BANDWIDTH=20000000\nunknown.m3u8\n";
    CHECK(parse_text(ladder, L"http://h/x.m3u8", &p, &r) == HLS_OK && p.variant_count == 6, "ladder parses");
    CHECK(hls_choose_variant(&p, &index) == HLS_OK && index == 5, "no limit: most BANDWIDTH, even without RESOLUTION");
    CHECK(hls_choose_variant_within(&p, 0, &index) == HLS_OK && index == 5, "limit 0 is no limit");
    CHECK(hls_choose_variant_within(&p, 2160, &index) == HLS_OK && index == 4, "limit 2160: the 4K variant");
    CHECK(hls_choose_variant_within(&p, 1080, &index) == HLS_OK && index == 3, "limit 1080: 1080p");
    CHECK(hls_choose_variant_within(&p, 1440, &index) == HLS_OK && index == 3, "limit 1440 without a 1440p variant: 1080p");
    CHECK(hls_choose_variant_within(&p, 720, &index) == HLS_OK && index == 1, "limit 720: the 720p variant with more BANDWIDTH");
    CHECK(hls_choose_variant_within(&p, 480, &index) == HLS_OK && index == 0, "limit 480: 360p");
    CHECK(hls_choose_variant_within(&p, 240, &index) == HLS_OK && index == 0, "limit below every variant: the smallest picture");
    hls_free(&p);
    const char *tall =
        "#EXTM3U\n#EXT-X-STREAM-INF:BANDWIDTH=6000000,RESOLUTION=1920x1080\na.m3u8\n"
        "#EXT-X-STREAM-INF:BANDWIDTH=7000000,RESOLUTION=1920x1080\nb.m3u8\n"
        "#EXT-X-STREAM-INF:BANDWIDTH=9000000,RESOLUTION=2560x1440\nc.m3u8\n";
    CHECK(parse_text(tall, L"http://h/x.m3u8", &p, &r) == HLS_OK && hls_choose_variant_within(&p, 720, &index) == HLS_OK && index == 1,
        "every variant taller: the smallest picture with the most BANDWIDTH");
    hls_free(&p);
    const char *blind =
        "#EXTM3U\n#EXT-X-STREAM-INF:BANDWIDTH=1000000\nlow.m3u8\n#EXT-X-STREAM-INF:BANDWIDTH=3000000\nhigh.m3u8\n";
    CHECK(parse_text(blind, L"http://h/x.m3u8", &p, &r) == HLS_OK && hls_choose_variant_within(&p, 360, &index) == HLS_OK && index == 1,
        "no RESOLUTION anywhere: the limit cannot apply, best BANDWIDTH");
    hls_free(&p);
    CHECK(parse_text(MASTER_SEPARATE, L"https://example.com/m.m3u8", &p, &r) == HLS_OK
        && hls_choose_variant_within(&p, 720, &index) == HLS_ERR_SEPARATE_AUDIO && index == -1, "height limit: separate sound still goes to yt-dlp");
    hls_free(&p);

    const char *broken =
        "#EXTM3U\n#EXT-X-STREAM-INF:BANDWIDTH=1,CODECS=\"unterminated\nlost.m3u8\n"
        "#EXT-X-STREAM-INF:BANDWIDTH=2\nkept.m3u8\n";
    CHECK(parse_text(broken, L"http://h/x.m3u8", &p, &r) == HLS_OK && p.variant_count == 1 && !strcmp(hls_text(&p, p.variants[0].uri), "kept.m3u8"),
        "broken STREAM-INF and its URI are skipped");
    hls_free(&p);
    CHECK(parse_text("#EXTM3U\n#EXT-X-STREAM-INF:BANDWIDTH=1\nv.m3u8\n#EXTINF:4,\nseg.ts\n", L"http://h/x.m3u8", &p, &r) == HLS_ERR_INVALID,
        "master with media segments refused");
    CHECK(parse_text("#EXTM3U\n#EXT-X-STREAM-INF:BANDWIDTH=1,CODECS=\"a\nv.m3u8\n", L"http://h/x.m3u8", &p, &r) == HLS_OK
        && hls_choose_variant(&p, &index) == HLS_ERR_INVALID, "master whose only variant is broken has nothing to choose");
    hls_free(&p);
}

static void test_media(void) {
    HlsPlaylist p;
    HlsResult r;
    wchar_t url[HLS_URL_LEN];
    const char *simple =
        "#EXTM3U\n#EXT-X-VERSION:3\n#EXT-X-TARGETDURATION:10\n#EXT-X-MEDIA-SEQUENCE:7\n#EXT-X-PLAYLIST-TYPE:VOD\n"
        "#EXTINF:9.009,\nfileSequence0.ts\n#EXTINF:9.009, title text\nfileSequence1.ts\n"
        "#EXT-X-DISCONTINUITY\n#EXTINF:3.003,\nhttp://other.example.com/fileSequence2.ts?x=1\n#EXT-X-ENDLIST\n";
    CHECK(parse_text(simple, L"http://h/vod/prog_index.m3u8", &p, &r) == HLS_OK, "simple VOD parses");
    CHECK(p.type == HLS_PLAYLIST_MEDIA && p.segment_count == 3 && p.endlist && p.media_sequence == 7, "simple VOD fields");
    CHECK(p.segment_count == 3 && p.segments[0].sequence == 7 && p.segments[2].sequence == 9, "media sequence numbers");
    CHECK(p.duration > 21.020 && p.duration < 21.022, "durations summed");
    CHECK(hls_check_media(&p) == HLS_OK, "simple VOD saveable");
    CHECK(!wcscmp(hls_output_extension(&p), L".ts"), "MPEG-TS output");
    CHECK(hls_segment_url(&p, 2, url, HLS_URL_LEN) && !wcscmp(url, L"http://other.example.com/fileSequence2.ts?x=1"), "absolute segment URI");
    hls_free(&p);

    const char *live = "#EXTM3U\n#EXT-X-TARGETDURATION:6\n#EXT-X-MEDIA-SEQUENCE:2680\n#EXTINF:6.0,\na.ts\n#EXTINF:6.0,\nb.ts\n";
    CHECK(parse_text(live, L"http://h/live.m3u8", &p, &r) == HLS_OK && hls_check_media(&p) == HLS_ERR_LIVE, "no ENDLIST: live");
    hls_free(&p);
    const char *event = "#EXTM3U\n#EXT-X-PLAYLIST-TYPE:EVENT\n#EXTINF:6.0,\na.ts\n";
    CHECK(parse_text(event, L"http://h/e.m3u8", &p, &r) == HLS_OK && hls_check_media(&p) == HLS_ERR_LIVE, "EVENT playlist without ENDLIST: live");
    hls_free(&p);

    const char *ranges =
        "#EXTM3U\n#EXT-X-VERSION:7\n#EXT-X-MAP:URI=\"main.mp4\",BYTERANGE=\"720@0\"\n"
        "#EXTINF:4,\n#EXT-X-BYTERANGE:1000@720\nmain.mp4\n"
        "#EXTINF:4,\n#EXT-X-BYTERANGE:1500\nmain.mp4\n"
        "#EXT-X-MAP:URI=\"main.mp4\",BYTERANGE=\"720@0\"\n"
        "#EXTINF:4,\n#EXT-X-BYTERANGE:500\nother.mp4\n"
        "#EXTINF:4,\n#EXT-X-BYTERANGE:200\nother.mp4\n#EXT-X-ENDLIST\n";
    CHECK(parse_text(ranges, L"http://h/f/index.m3u8", &p, &r) == HLS_OK && p.segment_count == 4, "byte ranges parse");
    CHECK(p.segment_count == 4 && p.segments[0].offset == 720 && p.segments[0].length == 1000, "explicit offset");
    CHECK(p.segment_count == 4 && p.segments[1].offset == 1720 && p.segments[1].length == 1500, "implicit offset follows the previous range");
    CHECK(p.segment_count == 4 && p.segments[2].offset == 0 && p.segments[3].offset == 500, "implicit offset restarts for another resource");
    CHECK(p.map_count == 1 && p.maps[0].has_range && p.maps[0].length == 720 && p.segments[3].map == 0, "repeated identical MAP is one init section");
    CHECK(p.segment_count == 4 && p.segments[1].uri == p.segments[0].uri, "repeated URI stored once");
    CHECK(!wcscmp(hls_output_extension(&p), L".mp4"), "fMP4 output");
    hls_free(&p);

    const char *keys =
        "#EXTM3U\n#EXT-X-MEDIA-SEQUENCE:5\n"
        "#EXT-X-KEY:METHOD=AES-128,URI=\"key1.bin\",IV=0x000102030405060708090a0b0c0d0e0f\n#EXTINF:4,\ns0.ts\n"
        "#EXT-X-KEY:METHOD=AES-128,URI=\"key1.bin\",IV=0x000102030405060708090a0b0c0d0e0f\n#EXTINF:4,\ns1.ts\n"
        "#EXT-X-KEY:METHOD=AES-128,URI=\"https://keys.example.com/k2?id=9\"\n#EXTINF:4,\ns2.ts\n"
        "#EXT-X-KEY:METHOD=NONE\n#EXTINF:4,\ns3.ts\n"
        "#EXT-X-KEY:METHOD=AES-128,URI=\"key3.bin\",IV=0X1F\n#EXTINF:4,\ns4.ts\n#EXT-X-ENDLIST\n";
    CHECK(parse_text(keys, L"http://h/k/index.m3u8", &p, &r) == HLS_OK && p.segment_count == 5, "keys parse");
    CHECK(p.key_count == 3, "unchanged EXT-X-KEY reuses its entry");
    CHECK(p.segment_count == 5 && p.segments[0].key == 0 && p.segments[1].key == 0 && p.segments[2].key == 1 && p.segments[3].key == -1 && p.segments[4].key == 2,
        "keys in force per segment");
    CHECK(p.key_count == 3 && p.keys[0].has_iv && p.keys[0].iv[15] == 0x0f && !p.keys[1].has_iv && p.keys[2].iv[15] == 0x1f && p.keys[2].iv[14] == 0,
        "IV attribute parsed, short IV right-aligned");
    CHECK(hls_key_url(&p, 1, url, HLS_URL_LEN) && !wcscmp(url, L"https://keys.example.com/k2?id=9"), "key URL resolves");
    CHECK(hls_check_media(&p) == HLS_OK, "AES-128 stream saveable");
    hls_free(&p);

    const char *sample = "#EXTM3U\n#EXT-X-KEY:METHOD=SAMPLE-AES,URI=\"skd://abc\",KEYFORMAT=\"com.apple.streamingkeydelivery\",KEYFORMATVERSIONS=\"1\"\n#EXTINF:4,\ns.ts\n#EXT-X-ENDLIST\n";
    CHECK(parse_text(sample, L"http://h/p.m3u8", &p, &r) == HLS_OK && hls_check_media(&p) == HLS_ERR_PROTECTED, "FairPlay SAMPLE-AES protected");
    hls_free(&p);
    const char *sample_plain = "#EXTM3U\n#EXT-X-KEY:METHOD=SAMPLE-AES,URI=\"k.bin\"\n#EXTINF:4,\ns.ts\n#EXT-X-ENDLIST\n";
    CHECK(parse_text(sample_plain, L"http://h/p.m3u8", &p, &r) == HLS_OK && hls_check_media(&p) == HLS_ERR_PROTECTED, "SAMPLE-AES protected");
    hls_free(&p);
    const char *widevine = "#EXTM3U\n#EXT-X-KEY:METHOD=SAMPLE-AES-CTR,URI=\"data:text/plain;base64,AAAA\",KEYFORMAT=\"urn:uuid:edef8ba9-79d6-4ace-a3c8-27dcd51d21ed\"\n#EXTINF:4,\ns.ts\n#EXT-X-ENDLIST\n";
    CHECK(parse_text(widevine, L"http://h/p.m3u8", &p, &r) == HLS_OK && hls_check_media(&p) == HLS_ERR_PROTECTED, "Widevine key format protected");
    hls_free(&p);
    const char *both = "#EXTM3U\n#EXT-X-KEY:METHOD=SAMPLE-AES,URI=\"skd://x\",KEYFORMAT=\"com.apple.streamingkeydelivery\"\n"
        "#EXT-X-KEY:METHOD=AES-128,URI=\"k.bin\"\n#EXTINF:4,\ns.ts\n#EXT-X-ENDLIST\n";
    CHECK(parse_text(both, L"http://h/p.m3u8", &p, &r) == HLS_OK && hls_check_media(&p) == HLS_OK && p.segments[0].key >= 0
        && p.keys[p.segments[0].key].method == HLS_KEY_AES128, "identity AES-128 key used beside a DRM key");
    hls_free(&p);
    const char *skd = "#EXTM3U\n#EXT-X-KEY:METHOD=AES-128,URI=\"skd://abc\"\n#EXTINF:4,\ns.ts\n#EXT-X-ENDLIST\n";
    CHECK(parse_text(skd, L"http://h/p.m3u8", &p, &r) == HLS_OK && hls_check_media(&p) == HLS_ERR_PROTECTED, "key that is not a web address");
    hls_free(&p);
    const char *protected_live = "#EXTM3U\n#EXT-X-KEY:METHOD=SAMPLE-AES,URI=\"k\"\n#EXTINF:4,\ns.ts\n";
    CHECK(parse_text(protected_live, L"http://h/p.m3u8", &p, &r) == HLS_OK && hls_check_media(&p) == HLS_ERR_PROTECTED, "protected before live");
    hls_free(&p);
    const char *map_no_iv = "#EXTM3U\n#EXT-X-KEY:METHOD=AES-128,URI=\"k\"\n#EXT-X-MAP:URI=\"init.mp4\"\n#EXTINF:4,\ns.m4s\n#EXT-X-ENDLIST\n";
    CHECK(parse_text(map_no_iv, L"http://h/p.m3u8", &p, &r) == HLS_OK && hls_check_media(&p) == HLS_ERR_INVALID, "encrypted init section needs an IV");
    hls_free(&p);
    const char *iframes = "#EXTM3U\n#EXT-X-I-FRAMES-ONLY\n#EXTINF:4,\n#EXT-X-BYTERANGE:100@0\ns.ts\n#EXT-X-ENDLIST\n";
    CHECK(parse_text(iframes, L"http://h/p.m3u8", &p, &r) == HLS_OK && hls_check_media(&p) == HLS_ERR_INVALID, "I-frame playlist not saveable");
    hls_free(&p);
    const char *empty = "#EXTM3U\n#EXT-X-ENDLIST\n";
    CHECK(parse_text(empty, L"http://h/p.m3u8", &p, &r) == HLS_OK && hls_check_media(&p) == HLS_ERR_INVALID, "no segments");
    hls_free(&p);
    const char *gaps = "#EXTM3U\n#EXT-X-MEDIA-SEQUENCE:10\n#EXTINF:4,\na.ts\n#EXT-X-GAP\n#EXTINF:4,\nb.ts\n#EXTINF:4,\nc.ts\n#EXT-X-ENDLIST\n";
    CHECK(parse_text(gaps, L"http://h/g.m3u8", &p, &r) == HLS_OK && p.segment_count == 2 && p.segments[1].sequence == 12, "gap skipped, sequence kept");
    hls_free(&p);
    const char *audio = "#EXTM3U\n#EXTINF:10,\nchunk_0.aac\n#EXTINF:10,\nchunk_1.aac\n#EXT-X-ENDLIST\n";
    CHECK(parse_text(audio, L"http://h/a.m3u8", &p, &r) == HLS_OK && !wcscmp(hls_output_extension(&p), L".aac"), "packed audio keeps .aac");
    hls_free(&p);
    const char *ts_map = "#EXTM3U\n#EXT-X-MAP:URI=\"init.ts?v=2\"\n#EXTINF:4,\na.ts\n#EXT-X-ENDLIST\n";
    CHECK(parse_text(ts_map, L"http://h/a.m3u8", &p, &r) == HLS_OK && !wcscmp(hls_output_extension(&p), L".ts"), "MPEG-TS init section stays .ts");
    hls_free(&p);
    const char *lone_cr = "#EXTM3U\r#EXTINF:4,\ra.ts\r#EXT-X-ENDLIST\r";
    CHECK(parse_text(lone_cr, L"http://h/a.m3u8", &p, &r) == HLS_OK && p.segment_count == 1 && p.endlist, "lone CR line ends");
    hls_free(&p);
    const char *lowercase = "#EXTM3U\n#ext-x-key:METHOD=AES-128,URI=\"k\"\n#extinf:4,\na.ts\n#ext-x-endlist\n";
    CHECK(parse_text(lowercase, L"http://h/a.m3u8", &p, &r) == HLS_OK && p.segment_count == 1 && !p.endlist && p.segments[0].key == -1,
        "lowercase tags are comments (RFC 8216: tags are case-sensitive)");
    hls_free(&p);
    const char *names = "#EXTM3U\n#EXT-X-KEY:method=AES-128,uri=\"k\"\n#EXTINF:4,\na.ts\n#EXT-X-ENDLIST\n";
    CHECK(parse_text(names, L"http://h/a.m3u8", &p, &r) == HLS_OK && p.segment_count == 1 && p.segments[0].key == 0, "attribute names are case-tolerant");
    hls_free(&p);
}

static void test_malformed(void) {
    HlsPlaylist p;
    HlsResult r;
    static const struct { const char *text; int code; const char *name; } cases[] = {
        { "", HLS_ERR_INVALID, "empty" },
        { "\n\n  \n", HLS_ERR_INVALID, "blank lines only" },
        { "seg.ts\n#EXTM3U\n", HLS_ERR_INVALID, "header not first" },
        { "#EXTM3UX\n", HLS_ERR_INVALID, "header with junk" },
        { "<html><body>Sign in</body></html>", HLS_ERR_INVALID, "web page" },
        { "#EXTM3U\n#EXT-X-KEY:URI=\"k\"\n#EXTINF:1,\na.ts\n", HLS_ERR_INVALID, "KEY without METHOD" },
        { "#EXTM3U\n#EXT-X-KEY:METHOD=AES-128\n#EXTINF:1,\na.ts\n", HLS_ERR_INVALID, "AES-128 without URI" },
        { "#EXTM3U\n#EXT-X-KEY:METHOD=AES-128,URI=\"k\",IV=0x\n", HLS_ERR_INVALID, "empty IV" },
        { "#EXTM3U\n#EXT-X-KEY:METHOD=AES-128,URI=\"k\",IV=0x000102030405060708090a0b0c0d0e0f00\n", HLS_ERR_INVALID, "IV over 128 bits" },
        { "#EXTM3U\n#EXT-X-KEY:METHOD=AES-128,URI=\"k\",IV=0xZZ\n", HLS_ERR_INVALID, "IV not hex" },
        { "#EXTM3U\n#EXT-X-KEY:METHOD=AES-128,URI=\"k\n", HLS_ERR_INVALID, "unterminated quote" },
        { "#EXTM3U\n#EXT-X-KEY:METHOD=AES-128,,URI=\"k\"\n", HLS_ERR_INVALID, "empty attribute" },
        { "#EXTM3U\n#EXT-X-MAP:BYTERANGE=\"10@0\"\n", HLS_ERR_INVALID, "MAP without URI" },
        { "#EXTM3U\n#EXT-X-MAP:URI=\"i.mp4\",BYTERANGE=\"x\"\n", HLS_ERR_INVALID, "MAP with a broken range" },
        { "#EXTM3U\n#EXT-X-BYTERANGE:abc\na.ts\n", HLS_ERR_INVALID, "BYTERANGE not a number" },
        { "#EXTM3U\n#EXT-X-BYTERANGE:0@0\na.ts\n", HLS_ERR_INVALID, "empty BYTERANGE" },
        { "#EXTM3U\n#EXT-X-BYTERANGE:10@18446744073709551615\na.ts\n", HLS_ERR_INVALID, "BYTERANGE past 2^64" },
        { "#EXTM3U\n#EXT-X-BYTERANGE:99999999999999999999999\na.ts\n", HLS_ERR_INVALID, "BYTERANGE overflow" },
        { "#EXTM3U\n#EXT-X-MEDIA-SEQUENCE:-1\n", HLS_ERR_INVALID, "negative MEDIA-SEQUENCE" },
        { "#EXTM3U\n#EXT-X-MEDIA-SEQUENCE:x\n", HLS_ERR_INVALID, "MEDIA-SEQUENCE not a number" },
        { "#EXTM3U\n#EXTINF:4,\nftp://h/a.ts\n", HLS_ERR_INVALID, "segment that is not a web address" },
        { "#EXTM3U\n#EXTINF:4,\nhttp://user:pass@h/a.ts\n", HLS_ERR_INVALID, "segment with credentials" },
        { "#EXTM3U\n#EXTINF:4,\na\x01.ts\n", HLS_ERR_INVALID, "control character in a URI" },
        { "#EXTM3U\n#EXT-X-STREAM-INF:BANDWIDTH=1\njavascript:alert(1)\n", HLS_ERR_INVALID, "variant that is not a web address" },
        { "#EXTM3U\n#EXTINF:abc,\na.ts\n#EXT-X-ENDLIST\n", HLS_OK, "unreadable EXTINF tolerated" },
        { "#EXTM3U\n#EXTINF:-1,\na.ts\n#EXT-X-ENDLIST\n", HLS_OK, "negative EXTINF tolerated" },
        { "#EXTM3U\n#EXT-X-UNKNOWN-TAG:whatever=\"\n#EXTINF:1,\na.ts\n#EXT-X-ENDLIST\n", HLS_OK, "unknown tags ignored" },
        { "#EXTM3U\n#EXT-X-MEDIA:TYPE=AUDIO\n#EXT-X-STREAM-INF:BANDWIDTH=1\nv.m3u8\n", HLS_OK, "MEDIA without GROUP-ID ignored" },
    };
    for (size_t i = 0; i < sizeof(cases) / sizeof(cases[0]); ++i) {
        int code = parse_text(cases[i].text, L"http://h/p.m3u8", &p, &r);
        if (code != cases[i].code) fprintf(stderr, "  %s: code %d line %d\n", cases[i].name, code, r.line);
        CHECK(code == cases[i].code, cases[i].name);
        if (code) CHECK(p.segments == NULL && p.text == NULL && p.segment_count == 0 && r.message[0], "failed parse leaves nothing behind");
        hls_free(&p);
    }
    CHECK(parse_text("#EXTM3U\n#EXTINF:1,\na.ts\n#EXT-X-KEY:METHOD=AES-128\n", L"http://h/p.m3u8", &p, &r) == HLS_ERR_INVALID && r.line == 4, "error line number");
    unsigned char nul[] = "#EXTM3U\n#EXTINF:1,\na\0.ts\n";
    CHECK(hls_parse(nul, sizeof(nul) - 1, L"http://h/p.m3u8", &p, &r) == HLS_ERR_INVALID, "NUL byte refused");
    CHECK(parse_text("#EXTM3U\n#EXTINF:1,\na.ts\n", L"relative/base.m3u8", &p, &r) == HLS_ERR_INVALID, "playlist address must be absolute");
    CHECK(hls_parse(NULL, 0, L"http://h/p", &p, &r) == HLS_ERR_INVALID, "no data");

    /* 64 attributes are allowed, 65 are not */
    char attributes[2048] = "#EXTM3U\n#EXT-X-MEDIA:TYPE=AUDIO,GROUP-ID=\"g\"";
    for (int i = 0; i < 62; ++i) sprintf(attributes + strlen(attributes), ",X%d=1", i);
    strcat(attributes, "\n#EXT-X-STREAM-INF:BANDWIDTH=1\nv.m3u8\n");
    CHECK(parse_text(attributes, L"http://h/p.m3u8", &p, &r) == HLS_OK && p.rendition_count == 1, "64 attributes accepted");
    hls_free(&p);
    char *over = strstr(attributes, "\n#EXT-X-STREAM-INF");
    memmove(over + 5, over, strlen(over) + 1);
    memcpy(over, ",Y=12", 5);
    CHECK(parse_text(attributes, L"http://h/p.m3u8", &p, &r) == HLS_OK && p.rendition_count == 0, "65 attributes: tag ignored");
    hls_free(&p);
}

static char *repeat_segments(int count, const char *line) {
    size_t length = strlen(line);
    char *text = malloc((size_t)count * length + 64);
    char *cursor = text + sprintf(text, "#EXTM3U\n");
    for (int i = 0; i < count; ++i) { memcpy(cursor, line, length); cursor += length; }
    strcpy(cursor, "#EXT-X-ENDLIST\n");
    return text;
}
static void test_limits(void) {
    HlsPlaylist p;
    HlsResult r;
    char *text = repeat_segments(HLS_MAX_SEGMENTS, "#EXTINF:1,\ns.ts\n");
    CHECK(parse_text(text, L"http://h/p.m3u8", &p, &r) == HLS_OK && p.segment_count == HLS_MAX_SEGMENTS && hls_check_media(&p) == HLS_OK, "20 000 segments accepted");
    hls_free(&p);
    free(text);
    text = repeat_segments(HLS_MAX_SEGMENTS + 1, "#EXTINF:1,\ns.ts\n");
    CHECK(parse_text(text, L"http://h/p.m3u8", &p, &r) == HLS_ERR_TOO_MANY, "20 001 segments refused");
    CHECK(!wcscmp(r.message, hls_error_text(HLS_ERR_TOO_MANY)), "too many: message");
    free(text);

    /* 8 MiB + 1 byte of comments */
    size_t size = HLS_MAX_PLAYLIST + 1;
    char *big = malloc(size + 1);
    memset(big, ' ', size);
    memcpy(big, "#EXTM3U\n#", 9);
    big[size] = 0;
    CHECK(hls_parse((unsigned char *)big, size, L"http://h/p.m3u8", &p, &r) == HLS_ERR_INVALID, "playlist over 8 MiB refused");
    CHECK(hls_parse((unsigned char *)big, size - 1, L"http://h/p.m3u8", &p, &r) == HLS_OK, "8 MiB playlist of comments accepted");
    hls_free(&p);
    free(big);

    char *line = malloc(HLS_MAX_LINE + 64);
    int at = sprintf(line, "#EXTM3U\n#EXTINF:1,\n");
    memset(line + at, 'a', HLS_MAX_LINE + 1);
    strcpy(line + at + HLS_MAX_LINE + 1, "\n#EXT-X-ENDLIST\n");
    CHECK(parse_text(line, L"http://h/p.m3u8", &p, &r) == HLS_ERR_INVALID, "URI line over 64 KiB refused");
    line[at] = '#';
    CHECK(parse_text(line, L"http://h/p.m3u8", &p, &r) == HLS_OK && p.segment_count == 0, "comment over 64 KiB ignored");
    hls_free(&p);
    memcpy(line + at, "#EXT-X-KEY:", 11);
    CHECK(parse_text(line, L"http://h/p.m3u8", &p, &r) == HLS_ERR_INVALID, "tag line over 64 KiB refused");
    free(line);

    /* a long base and 20 000 one-letter URIs: URIs are stored as written, not resolved */
    wchar_t *base = malloc(HLS_URL_LEN * sizeof(wchar_t));
    wcscpy(base, L"http://h/");
    for (int i = 9; i < 4000; ++i) base[i] = L'b';
    base[4000] = 0;
    text = repeat_segments(HLS_MAX_SEGMENTS, "#EXTINF:1,\na\n");
    ULONGLONG start = GetTickCount64();
    CHECK(parse_text(text, base, &p, &r) == HLS_OK && p.text_used < 64, "repeated URIs share one stored copy");
    CHECK(GetTickCount64() - start < 20000, "long base parse finishes");
    hls_free(&p);
    free(text);
    free(base);

    text = repeat_segments(3000, "#EXT-X-KEY:METHOD=AES-128,URI=\"k\",IV=0x1\n#EXT-X-KEY:METHOD=AES-128,URI=\"k\",IV=0x2\n#EXTINF:1,\na.ts\n");
    CHECK(parse_text(text, L"http://h/p.m3u8", &p, &r) == HLS_OK && p.key_count == 6000, "key rotation tags");
    hls_free(&p);
    free(text);
}

/* Random mutations of valid playlists: the parser must never crash and its output must be consistent. */
static uint32_t fuzz_state = 0x9E3779B9u;
static uint32_t fuzz_next(void) {
    fuzz_state ^= fuzz_state << 13;
    fuzz_state ^= fuzz_state >> 17;
    fuzz_state ^= fuzz_state << 5;
    return fuzz_state;
}
static void test_fuzz(int rounds) {
    static const char *const seeds[] = {
        NULL, NULL,
        "#EXTM3U\n#EXT-X-MAP:URI=\"main.mp4\",BYTERANGE=\"720@0\"\n#EXT-X-KEY:METHOD=AES-128,URI=\"k\",IV=0x0102\n#EXTINF:4,\n#EXT-X-BYTERANGE:1000@720\nmain.mp4\n#EXTINF:4,\n#EXT-X-BYTERANGE:1500\nmain.mp4\n#EXT-X-GAP\n#EXTINF:4,\nx.ts\n#EXT-X-ENDLIST\n",
        "#EXTM3U\n#EXT-X-MEDIA:TYPE=AUDIO,GROUP-ID=\"a\",NAME=\"x\",URI=\"a.m3u8\"\n#EXT-X-STREAM-INF:BANDWIDTH=10,AUDIO=\"a\",RESOLUTION=10x10\nv.m3u8\n#EXT-X-STREAM-INF:BANDWIDTH=5,CODECS=\"mp4a.40.2\"\nw.m3u8\n",
    };
    static const char *const pieces[] = { "#EXT-X-KEY:", "METHOD=AES-128", "METHOD=SAMPLE-AES", "URI=\"", "\"", ",", "@", "#EXT-X-BYTERANGE:",
        "\r", "\n", "\r\n", "0x", "../", "%", "#EXT-X-MAP:", "#EXT-X-STREAM-INF:", "#EXTINF:", "#EXT-X-ENDLIST", "IV=0x", "//", "?",
        "#EXT-X-MEDIA:TYPE=AUDIO,GROUP-ID=\"a\"", "18446744073709551615", "#EXT-X-GAP\n", "\xEF\xBB\xBF", "http://", "\\", " ", "\t" };
    char *seed_media = repeat_segments(6, "#EXTINF:4.5,\nsegment.ts?token=abc\n");
    const char *list[4] = { MASTER_SEPARATE, seed_media, seeds[2], seeds[3] };
    char *buffer = malloc(1 << 16);
    int parsed = 0, consistent = 1;
    for (int round = 0; round < rounds; ++round) {
        const char *seed = list[fuzz_next() % 4];
        size_t length = strlen(seed);
        memcpy(buffer, seed, length);
        int mutations = 1 + (int)(fuzz_next() % 8);
        for (int m = 0; m < mutations; ++m) {
            uint32_t kind = fuzz_next() % 5;
            size_t at = length ? fuzz_next() % (length + 1) : 0;
            if (kind == 0 && length) buffer[at % length] = (char)(fuzz_next() & 0xFF);
            else if (kind == 1 && length) length = at;
            else if (kind == 2) {
                const char *piece = pieces[fuzz_next() % (sizeof(pieces) / sizeof(pieces[0]))];
                size_t n = strlen(piece);
                if (length + n < 60000) {
                    memmove(buffer + at + n, buffer + at, length - at);
                    memcpy(buffer + at, piece, n);
                    length += n;
                }
            } else if (kind == 3 && length > 2) {
                size_t from = fuzz_next() % length, n = 1 + fuzz_next() % 64;
                if (from + n > length) n = length - from;
                if (length + n < 60000) {
                    memmove(buffer + at + n, buffer + at, length - at);
                    memmove(buffer + at, buffer + (from >= at ? from + n : from), n);
                    length += n;
                }
            } else if (kind == 4 && length) {
                size_t n = 1 + fuzz_next() % 16;
                if (at + n > length) n = length - at;
                memmove(buffer + at, buffer + at + n, length - at - n);
                length -= n;
            }
        }
        HlsPlaylist p;
        HlsResult r;
        int code = hls_parse((unsigned char *)buffer, length, L"http://fuzz.example/a/b/list.m3u8?x=1", &p, &r);
        if (code == HLS_OK) {
            ++parsed;
            int index;
            wchar_t url[HLS_URL_LEN];
            hls_check_media(&p);
            hls_choose_variant(&p, &index);
            hls_output_extension(&p);
            if (p.segment_count > HLS_MAX_SEGMENTS || p.variant_count > HLS_MAX_VARIANTS || p.rendition_count > HLS_MAX_RENDITIONS) consistent = 0;
            for (int i = 0; i < p.segment_count; ++i) {
                const HlsSegment *s = &p.segments[i];
                if (s->key < -1 || s->key >= p.key_count || s->map < -1 || s->map >= p.map_count || s->uri >= p.text_used) consistent = 0;
                if (!hls_segment_url(&p, i, url, HLS_URL_LEN)) consistent = 0;
                if (s->has_range && (!s->length || s->offset > UINT64_MAX - s->length)) consistent = 0;
            }
            for (int i = 0; i < p.variant_count; ++i) if (!hls_variant_url(&p, i, url, HLS_URL_LEN)) consistent = 0;
            for (int i = 0; i < p.map_count; ++i) if (!hls_map_url(&p, i, url, HLS_URL_LEN) || p.maps[i].key >= p.key_count) consistent = 0;
        } else if (p.text || p.segments || p.variants) consistent = 0;
        hls_free(&p);
    }
    CHECK(consistent, "fuzzed playlists: output always consistent");
    CHECK(parsed > rounds / 20, "fuzzed playlists: a share still parses");
    printf("fuzz: %d rounds, %d parsed\n", rounds, parsed);
    free(buffer);
    free(seed_media);
}

/* ------------------------------------------------------------------ AES */

static void test_aes(void) {
    unsigned char key[16], iv[16], plain[64], cipher[64], out[96];
    size_t length;
    hex_bytes("2b7e151628aed2a6abf7158809cf4f3c", key);
    hex_bytes("000102030405060708090a0b0c0d0e0f", iv);
    hex_bytes("6bc1bee22e409f96e93d7e117393172aae2d8a571e03ac9c9eb76fac45af8e5130c81c46a35ce411e5fbc1191a0a52eff69f2445df4f9b17ad2b417be66c3710", plain);
    hex_bytes("7649abac8119b246cee98e9b12e9197d5086cb9b507219ee95db113a917678b273bed6b8e3c1743b7116e69e222295163ff1caa1681fac09120eca307586e1a7", cipher);
    CHECK(hls_aes128_decrypt(key, iv, cipher, 64, out, &length, 0) && length == 64 && !memcmp(out, plain, 64), "NIST SP 800-38A F.2.2 CBC-AES128 decrypt");
    CHECK(hls_aes128_decrypt(key, iv, cipher + 16, 16, out, &length, 0) == 1 && memcmp(out, plain + 16, 16), "wrong IV changes the result");
    CHECK(hls_aes128_decrypt(key, cipher, cipher + 16, 48, out, &length, 0) && !memcmp(out, plain + 16, 48), "IV = previous cipher block continues the chain");
    Blob padded = aes_encrypt(key, iv, plain, 64, 1);
    CHECK(padded.size == 80 && !memcmp(padded.data, cipher, 64), "reference encryption matches NIST, adds a padding block");
    CHECK(hls_aes128_decrypt(key, iv, padded.data, padded.size, out, &length, 1) && length == 64 && !memcmp(out, plain, 64), "PKCS#7 full padding block removed");
    for (size_t size = 0; size <= 33; ++size) {
        Blob encrypted = aes_encrypt(key, iv, plain, size, 1);
        int ok = hls_aes128_decrypt(key, iv, encrypted.data, encrypted.size, out, &length, 1) && length == size && !memcmp(out, plain, size);
        CHECK(ok && encrypted.size == (size / 16 + 1) * 16, "PKCS#7 round trip for every length 0..33");
        free(encrypted.data);
    }
    padded.data[79] ^= 0x55;
    CHECK(!hls_aes128_decrypt(key, iv, padded.data, padded.size, out, &length, 1), "damaged padding detected");
    CHECK(!hls_aes128_decrypt(key, iv, cipher, 15, out, &length, 0), "partial block refused");
    CHECK(!hls_aes128_decrypt(key, iv, cipher, 0, out, &length, 1), "empty padded input refused");
    free(padded.data);
}

/* ------------------------------------------------------------------ runner, parts and assembly */

typedef struct { Blob segments[40]; Blob whole; int count; } Stream;

static void stream_free(Stream *stream) {
    for (int i = 0; i < stream->count; ++i) free(stream->segments[i].data);
    free(stream->whole.data);
}
/* Serves an MPEG-TS VOD with count segments at http://test.invalid/<name>/index.m3u8. */
static void serve_ts_stream(Server *server, const char *name, int count, Stream *stream, int sequence) {
    char *playlist = malloc(64 + (size_t)count * 64);
    wchar_t url[300];
    char *cursor = playlist + sprintf(playlist, "#EXTM3U\n#EXT-X-TARGETDURATION:4\n#EXT-X-MEDIA-SEQUENCE:%d\n", sequence);
    memset(stream, 0, sizeof(*stream));
    stream->count = count;
    stream->whole = blob_new(0);
    for (int i = 0; i < count; ++i) {
        stream->segments[i] = make_ts(i, 20 + (i * 7) % 13);
        blob_append(&stream->whole, stream->segments[i].data, stream->segments[i].size);
        cursor += sprintf(cursor, "#EXTINF:4.0,\nseg%d.ts\n", i);
        swprintf(url, 300, L"http://test.invalid/%hs/seg%d.ts", name, i);
        serve(server, url, stream->segments[i].data, stream->segments[i].size);
    }
    strcpy(cursor, "#EXT-X-ENDLIST\n");
    swprintf(url, 300, L"http://test.invalid/%hs/index.m3u8", name);
    serve_text(server, url, playlist);
    free(playlist);
}
static int prepare(Server *server, const char *name, HlsPlaylist *media, int workers) {
    wchar_t url[300];
    HlsResult result;
    HlsRunOptions options = options_for(server, workers);
    swprintf(url, 300, L"http://test.invalid/%hs/index.m3u8", name);
    return hls_prepare(url, &options, media, &result);
}

static void test_run_plain(void) {
    Server *server = server_new();
    Stream stream;
    HlsPlaylist media;
    HlsResult result;
    HlsPartsState state;
    wchar_t parts[MAX_PATH], output[MAX_PATH], final_path[MAX_PATH], plan[MAX_PATH];
    uint64_t size;
    serve_ts_stream(server, "plain", 12, &stream, 0);
    server->delay = 5;
    CHECK(prepare(server, "plain", &media, 4) == HLS_OK && media.segment_count == 12, "plain: prepare");
    work_path(parts, L"plain\\parts\\job-1");
    HlsRunOptions options = options_for(server, 4);
    CHECK(hls_download(&media, parts, &options, &result) == HLS_OK, "plain: download");
    CHECK(server->peak > 1, "plain: segments fetched in parallel");
    CHECK(server->monotonic && server->last_bytes == stream.whole.size && server->last_estimate == stream.whole.size, "plain: progress reaches the real size");
    CHECK(server->segments_done == 12 && server->segments_total == 12, "plain: segment counts");
    swprintf(plan, MAX_PATH, L"%ls\\hls.plan", parts);
    const char *plan_text = "delta-hls 1\nsegments 12\nmaps 0\nvariant 0 0x0\n";
    CHECK(file_equals(plan, (const unsigned char *)plan_text, strlen(plan_text)), "plain: plan file");
    CHECK(hls_parts_scan(parts, &state) && state.segments_done == 12 && state.segments_total == 12 && state.bytes_done == stream.whole.size, "plain: parts scan");
    work_path(output, L"plain\\out\\Video.ts");
    HlsAssembleOptions assemble;
    memset(&assemble, 0, sizeof(assemble));
    assemble.unique = 1;
    CHECK(hls_assemble(parts, &media, output, &assemble, final_path, MAX_PATH, &size, &result) == HLS_OK && size == stream.whole.size, "plain: assemble");
    CHECK(!wcscmp(final_path, output) && file_equals(output, stream.whole.data, stream.whole.size), "plain: output is every segment in order");
    CHECK(hls_assemble(parts, &media, output, &assemble, final_path, MAX_PATH, &size, &result) == HLS_OK, "plain: second assemble");
    work_path(output, L"plain\\out\\Video (2).ts");
    CHECK(!wcscmp(final_path, output) && file_equals(output, stream.whole.data, stream.whole.size), "plain: taken name gets (2)");
    work_path(output, L"plain\\out\\Video.ts");
    assemble.unique = 0;
    CHECK(hls_assemble(parts, &media, output, &assemble, final_path, MAX_PATH, &size, &result) == HLS_ERR_LOCAL, "plain: no overwrite without unique");
    work_path(output, L"plain\\out");
    CHECK(count_files(output) == 2, "plain: no temporary file left beside the output");
    LONG calls = server->calls;
    CHECK(hls_download(&media, parts, &options, &result) == HLS_OK && server->calls == calls, "plain: finished parts are not fetched again");
    hls_parts_clear(parts);
    CHECK(!dir_exists(parts), "plain: parts folder removed");
    hls_free(&media);
    stream_free(&stream);
    server_free(server);
}

static int veto_first(void *context, const wchar_t *path) {
    int *calls = context;
    ++*calls;
    return !wcsstr(path, L" (3)");
}
static void test_run_fmp4(void) {
    Server *server = server_new();
    HlsPlaylist media;
    HlsResult result;
    wchar_t parts[MAX_PATH], output[MAX_PATH], final_path[MAX_PATH];
    uint64_t size;
    /* one resource: init 720 bytes, then segments by byte range; a second init section halfway */
    Blob init = make_box("ftyp", 1, 720), init2 = make_box("ftyp", 2, 600), file = blob_new(0), expected = blob_new(0);
    Blob parts_data[6];
    blob_append(&file, init.data, init.size);
    for (int i = 0; i < 6; ++i) {
        parts_data[i] = make_box("moof", i, 900 + (size_t)i * 100);
        blob_append(&file, parts_data[i].data, parts_data[i].size);
    }
    serve(server, L"http://test.invalid/fmp4/media/main.mp4", file.data, file.size);
    serve(server, L"http://test.invalid/fmp4/media/init2.mp4", init2.data, init2.size);
    char playlist[2048];
    char *cursor = playlist + sprintf(playlist, "#EXTM3U\n#EXT-X-VERSION:7\n#EXT-X-MAP:URI=\"main.mp4\",BYTERANGE=\"720@0\"\n");
    blob_append(&expected, init.data, init.size);
    uint64_t offset = 720;
    for (int i = 0; i < 6; ++i) {
        if (i == 4) {
            cursor += sprintf(cursor, "#EXT-X-DISCONTINUITY\n#EXT-X-MAP:URI=\"init2.mp4\",BYTERANGE=\"600\"\n");
            blob_append(&expected, init2.data, init2.size);
        }
        cursor += i == 0 || i == 4 ? sprintf(cursor, "#EXTINF:4,\n#EXT-X-BYTERANGE:%u@%llu\nmain.mp4\n", (unsigned)parts_data[i].size, (unsigned long long)offset)
            : sprintf(cursor, "#EXTINF:4,\n#EXT-X-BYTERANGE:%u\nmain.mp4\n", (unsigned)parts_data[i].size);
        offset += parts_data[i].size;
        blob_append(&expected, parts_data[i].data, parts_data[i].size);
    }
    strcpy(cursor, "#EXT-X-ENDLIST\n");
    Resource *list = serve_text(server, L"http://test.invalid/fmp4/media/index.m3u8", playlist);
    /* the link redirects: relative URIs resolve against the final address */
    serve_text(server, L"http://test.invalid/fmp4/link.m3u8", playlist);
    wcscpy(server->items[server->count - 1].final_url, L"http://test.invalid/fmp4/media/index.m3u8");
    (void)list;
    HlsRunOptions options = options_for(server, 3);
    CHECK(hls_prepare(L"http://test.invalid/fmp4/link.m3u8", &options, &media, &result) == HLS_OK, "fmp4: prepare through a redirect");
    CHECK(media.map_count == 2 && media.segment_count == 6 && !wcscmp(media.url, L"http://test.invalid/fmp4/media/index.m3u8"), "fmp4: base is the final address");
    CHECK(!wcscmp(hls_output_extension(&media), L".mp4"), "fmp4: .mp4");
    work_path(parts, L"fmp4\\parts");
    CHECK(hls_download(&media, parts, &options, &result) == HLS_OK, "fmp4: download");
    CHECK(server->last_estimate == expected.size, "fmp4: exact total known from byte ranges");
    work_path(output, L"fmp4\\out\\clip.mp4");
    int vetoes = 0;
    HlsAssembleOptions assemble = { 1, veto_first, NULL, &vetoes };
    CHECK(hls_assemble(parts, &media, output, &assemble, final_path, MAX_PATH, &size, &result) == HLS_OK && size == expected.size, "fmp4: assemble");
    CHECK(wcsstr(final_path, L"clip (3).mp4") && vetoes == 3, "fmp4: names vetoed by another job are skipped");
    CHECK(file_equals(final_path, expected.data, expected.size), "fmp4: init sections written before the segments that use them");
    hls_free(&media);
    for (int i = 0; i < 6; ++i) free(parts_data[i].data);
    free(init.data);
    free(init2.data);
    free(file.data);
    free(expected.data);
    server_free(server);
}

static void test_run_encrypted(void) {
    Server *server = server_new();
    HlsPlaylist media;
    HlsResult result;
    wchar_t parts[MAX_PATH], output[MAX_PATH], final_path[MAX_PATH];
    uint64_t size;
    unsigned char key1[16], key2[16], iv[16], explicit_iv[16];
    for (int i = 0; i < 16; ++i) { key1[i] = (unsigned char)(0xA0 + i); key2[i] = (unsigned char)(0x10 * i + 3); explicit_iv[i] = (unsigned char)(0xF0 - i); }
    serve(server, L"http://test.invalid/enc/keys/one.key", key1, 16);
    serve(server, L"https://keys.invalid/two?k=2", key2, 16);
    Blob expected = blob_new(0);
    char playlist[4096];
    char *cursor = playlist + sprintf(playlist, "#EXTM3U\n#EXT-X-MEDIA-SEQUENCE:1000\n#EXT-X-KEY:METHOD=AES-128,URI=\"keys/one.key\"\n");
    for (int i = 0; i < 10; ++i) {
        if (i == 4) cursor += sprintf(cursor, "#EXT-X-KEY:METHOD=AES-128,URI=\"https://keys.invalid/two?k=2\",IV=0xF0EFEEEDECEBEAE9E8E7E6E5E4E3E2E1\n");
        if (i == 8) cursor += sprintf(cursor, "#EXT-X-KEY:METHOD=NONE\n");
        Blob plain = make_ts(i, 15 + i);
        Blob body;
        if (i < 4) { sequence_iv(1000 + (uint64_t)i, iv); body = aes_encrypt(key1, iv, plain.data, plain.size, 1); }
        else if (i < 8) body = aes_encrypt(key2, explicit_iv, plain.data, plain.size, 1);
        else { body = blob_new(plain.size); memcpy(body.data, plain.data, plain.size); }
        wchar_t url[300];
        swprintf(url, 300, L"http://test.invalid/enc/s%d.ts", i);
        serve(server, url, body.data, body.size);
        blob_append(&expected, plain.data, plain.size);
        cursor += sprintf(cursor, "#EXTINF:4,\ns%d.ts\n", i);
        free(plain.data);
        free(body.data);
    }
    strcpy(cursor, "#EXT-X-ENDLIST\n");
    serve_text(server, L"http://test.invalid/enc/index.m3u8", playlist);
    HlsRunOptions options = options_for(server, 4);
    CHECK(hls_prepare(L"http://test.invalid/enc/index.m3u8", &options, &media, &result) == HLS_OK, "aes: prepare");
    work_path(parts, L"enc\\parts");
    CHECK(hls_download(&media, parts, &options, &result) == HLS_OK, "aes: download and decrypt (sequence IV and explicit IV)");
    CHECK(find_resource(server, L"http://test.invalid/enc/keys/one.key")->calls == 1 && find_resource(server, L"https://keys.invalid/two?k=2")->calls == 1,
        "aes: each key fetched once by four workers");
    work_path(output, L"enc\\out.ts");
    CHECK(hls_assemble(parts, &media, output, NULL, final_path, MAX_PATH, &size, &result) == HLS_OK && file_equals(output, expected.data, expected.size),
        "aes: decrypted output (random chunk sizes)");
    hls_free(&media);

    /* every chunk size from 1 to 33 bytes through the streaming decryptor */
    int all = 1;
    for (int chunk = 1; chunk <= 33; ++chunk) {
        server->chunk = chunk;
        CHECK(hls_prepare(L"http://test.invalid/enc/index.m3u8", &options, &media, &result) == HLS_OK, "aes: prepare again");
        hls_parts_clear(parts);
        if (hls_download(&media, parts, &options, &result) != HLS_OK) all = 0;
        DeleteFileW(output);
        if (hls_assemble(parts, &media, output, NULL, final_path, MAX_PATH, &size, &result) != HLS_OK || !file_equals(output, expected.data, expected.size)) all = 0;
        hls_free(&media);
    }
    CHECK(all, "aes: identical output for chunk sizes 1..33");
    server->chunk = 0;

    /* wrong key: padding check fails, retried, then reported as a source problem */
    Resource *key = find_resource(server, L"http://test.invalid/enc/keys/one.key");
    key->data[0] ^= 1;
    CHECK(hls_prepare(L"http://test.invalid/enc/index.m3u8", &options, &media, &result) == HLS_OK, "aes: prepare with a wrong key");
    hls_parts_clear(parts);
    CHECK(hls_download(&media, parts, &options, &result) == HLS_ERR_FETCH && result.failure == HLS_FAIL_SOURCE && wcsstr(result.message, L"decrypted"),
        "aes: wrong key reported");
    key->data[0] ^= 1;
    key->size = 15;
    hls_parts_clear(parts);
    CHECK(hls_download(&media, parts, &options, &result) == HLS_ERR_FETCH && wcsstr(result.message, L"key"), "aes: 15-byte key refused");
    key->size = 16;
    hls_free(&media);
    hls_parts_clear(parts);
    free(expected.data);
    server_free(server);
}

static void test_run_failures(void) {
    Server *server = server_new();
    Stream stream;
    HlsPlaylist media;
    HlsResult result;
    wchar_t parts[MAX_PATH], path[MAX_PATH];
    serve_ts_stream(server, "fail", 8, &stream, 0);
    HlsRunOptions options = options_for(server, 3);
    work_path(parts, L"fail\\parts");

    Resource *flaky = find_resource(server, L"http://test.invalid/fail/seg3.ts");
    flaky->fail_first = 2;
    flaky->fail_status = 503;
    CHECK(prepare(server, "fail", &media, 3) == HLS_OK && hls_download(&media, parts, &options, &result) == HLS_OK && flaky->calls == 3,
        "busy server: retried and recovered");
    hls_parts_clear(parts);

    flaky->calls = 0;
    flaky->fail_first = 4;
    flaky->fail_status = 0;
    CHECK(hls_download(&media, parts, &options, &result) == HLS_ERR_FETCH && result.failure == HLS_FAIL_NETWORK && result.item == 3 && flaky->calls == 4,
        "outage: four attempts, then a network failure (engine parks the job)");
    CHECK(wcsstr(result.message, L"test") != NULL, "outage: fetcher's message kept");
    HlsPartsState state;
    CHECK(hls_parts_scan(parts, &state) && state.segments_done >= 1 && state.segments_done < 8, "outage: finished parts kept");
    flaky->fail_first = 0;
    LONG before = server->calls;
    CHECK(hls_download(&media, parts, &options, &result) == HLS_OK && server->calls - before == 8 - state.segments_done, "outage: resume fetches only what is missing");
    hls_parts_clear(parts);

    flaky->status = 404;
    CHECK(hls_download(&media, parts, &options, &result) == HLS_ERR_FETCH && result.failure == HLS_FAIL_SOURCE && result.status == 404 && result.item == 3,
        "missing segment: source failure with status");
    flaky->status = 0;
    hls_parts_clear(parts);

    Resource *page = find_resource(server, L"http://test.invalid/fail/seg5.ts");
    unsigned char *saved = page->data;
    size_t saved_size = page->size;
    page->data = (unsigned char *)"\r\n<!DOCTYPE html><html><body>Please sign in</body></html>";
    page->size = strlen((char *)page->data);
    CHECK(hls_download(&media, parts, &options, &result) == HLS_ERR_FETCH && wcsstr(result.message, L"web page"), "web page instead of video refused");
    page->size = 0;
    hls_parts_clear(parts);
    CHECK(hls_download(&media, parts, &options, &result) == HLS_ERR_FETCH && wcsstr(result.message, L"empty"), "empty segment refused");
    page->data = saved;
    page->size = saved_size;
    hls_parts_clear(parts);

    /* the parts folder cannot be created: a file is in the way */
    work_path(path, L"fail\\blocked");
    write_file(path, "x", 1);
    wchar_t blocked[MAX_PATH];
    swprintf(blocked, MAX_PATH, L"%ls\\job-7", path);
    CHECK(hls_download(&media, blocked, &options, &result) == HLS_ERR_LOCAL && result.failure == HLS_FAIL_LOCAL, "parts folder not creatable: local failure");

    /* a stale temporary file and an unknown file */
    make_dirs(parts);
    swprintf(path, MAX_PATH, L"%ls\\seg-00002.tmp", parts);
    write_file(path, "stale", 5);
    swprintf(path, MAX_PATH, L"%ls\\notes.txt", parts);
    write_file(path, "keep", 4);
    CHECK(hls_download(&media, parts, &options, &result) == HLS_OK, "download beside stale files");
    swprintf(path, MAX_PATH, L"%ls\\seg-00002.tmp", parts);
    CHECK(!file_exists(path), "stale temporary file removed");
    hls_parts_clear(parts);
    swprintf(path, MAX_PATH, L"%ls\\notes.txt", parts);
    CHECK(file_exists(path) && dir_exists(parts), "clear leaves files it does not own (and so the folder)");
    DeleteFileW(path);
    hls_parts_clear(parts);
    CHECK(!dir_exists(parts), "clear removes the empty folder");

    /* missing part at assembly time */
    CHECK(hls_download(&media, parts, &options, &result) == HLS_OK, "download for the assembly checks");
    swprintf(path, MAX_PATH, L"%ls\\seg-00006.part", parts);
    DeleteFileW(path);
    wchar_t output[MAX_PATH], final_path[MAX_PATH];
    uint64_t size;
    work_path(output, L"fail\\out\\missing.ts");
    CHECK(hls_assemble(parts, &media, output, NULL, final_path, MAX_PATH, &size, &result) == HLS_ERR_LOCAL && !file_exists(output) && !final_path[0],
        "missing part: nothing committed");
    work_path(path, L"fail\\out");
    CHECK(count_files(path) == 0, "missing part: temporary output removed");
    hls_parts_clear(parts);
    hls_free(&media);

    /* playlist problems */
    CHECK(hls_prepare(L"http://test.invalid/nowhere.m3u8", &options, &media, &result) == HLS_ERR_FETCH && result.failure == HLS_FAIL_SOURCE && result.status == 404,
        "playlist 404");
    Resource *busy = serve_text(server, L"http://test.invalid/busy.m3u8", "#EXTM3U\n");
    busy->status = 503;
    CHECK(hls_prepare(L"http://test.invalid/busy.m3u8", &options, &media, &result) == HLS_ERR_FETCH && result.failure == HLS_FAIL_NETWORK && busy->calls == 4,
        "playlist 503: four attempts, network failure");
    serve_text(server, L"http://test.invalid/page.m3u8", "<html>login</html>");
    CHECK(hls_prepare(L"http://test.invalid/page.m3u8", &options, &media, &result) == HLS_ERR_INVALID, "web page instead of a playlist");
    CHECK(hls_prepare(L"ftp://test.invalid/x.m3u8", &options, &media, &result) == HLS_ERR_INVALID, "non-web link refused before fetching");
    stream_free(&stream);
    server_free(server);
}

static void test_run_ranges(void) {
    Server *server = server_new();
    HlsPlaylist media;
    HlsResult result;
    wchar_t parts[MAX_PATH];
    Blob file = make_box("moof", 3, 5000);
    serve(server, L"http://test.invalid/range/all.mp4", file.data, file.size);
    serve_text(server, L"http://test.invalid/range/index.m3u8",
        "#EXTM3U\n#EXTINF:1,\n#EXT-X-BYTERANGE:2000@0\nall.mp4\n#EXTINF:1,\n#EXT-X-BYTERANGE:3000\nall.mp4\n#EXT-X-ENDLIST\n");
    HlsRunOptions options = options_for(server, 2);
    work_path(parts, L"range\\parts");
    CHECK(hls_prepare(L"http://test.invalid/range/index.m3u8", &options, &media, &result) == HLS_OK, "ranges: prepare");
    Resource *resource = find_resource(server, L"http://test.invalid/range/all.mp4");
    resource->ignore_range = 1;
    CHECK(hls_download(&media, parts, &options, &result) == HLS_ERR_FETCH && result.failure == HLS_FAIL_SOURCE, "server that ignores ranges: refused");
    resource->ignore_range = 0;
    resource->short_body = 1;
    hls_parts_clear(parts);
    CHECK(hls_download(&media, parts, &options, &result) == HLS_ERR_FETCH && wcsstr(result.message, L"wrong part"), "short range body refused");
    resource->short_body = 0;
    hls_parts_clear(parts);
    CHECK(hls_download(&media, parts, &options, &result) == HLS_OK, "ranges: download");
    hls_parts_clear(parts);
    hls_free(&media);
    free(file.data);
    server_free(server);
}

static void test_run_cancel_resume(void) {
    Server *server = server_new();
    Stream stream;
    HlsPlaylist media;
    HlsResult result;
    HlsPartsState state;
    wchar_t parts[MAX_PATH];
    serve_ts_stream(server, "cancel", 30, &stream, 0);
    server->delay = 4;
    HlsRunOptions options = options_for(server, 4);
    work_path(parts, L"cancel\\parts");
    CHECK(prepare(server, "cancel", &media, 4) == HLS_OK, "cancel: prepare");
    InterlockedExchange(&server->cancel_at, 6);
    CHECK(hls_download(&media, parts, &options, &result) == HLS_ERR_CANCELLED, "cancel: run stops");
    CHECK(hls_parts_scan(parts, &state) && state.segments_done >= 6 && state.segments_done < 30, "cancel: finished parts kept");
    unsigned char kept[30] = { 0 };
    for (int i = 0; i < 30; ++i) {
        wchar_t path[MAX_PATH];
        swprintf(path, MAX_PATH, L"%ls\\seg-%05d.part", parts, i);
        kept[i] = (unsigned char)file_exists(path);
    }
    CHECK(count_files(parts) == state.segments_done + 1, "cancel: no temporary files left");
    InterlockedExchange(&server->cancel_at, 0);
    CHECK(hls_download(&media, parts, &options, &result) == HLS_OK, "resume: completes");
    int again = 0;
    for (int i = 0; i < 30; ++i) {
        wchar_t url[300];
        swprintf(url, 300, L"http://test.invalid/cancel/seg%d.ts", i);
        if (kept[i] && find_resource(server, url)->calls != 1) again = 1;
    }
    CHECK(!again, "resume: finished segments skipped by index");
    hls_free(&media);

    /* the playlist changed its segment count: start over */
    Resource *list = find_resource(server, L"http://test.invalid/cancel/index.m3u8");
    char *text = (char *)list->data;
    char *last = strstr(text, "#EXTINF:4.0,\nseg29.ts\n");
    memmove(last, "#EXT-X-ENDLIST\n", 16);
    list->size = strlen(text);
    CHECK(prepare(server, "cancel", &media, 4) == HLS_OK && media.segment_count == 29, "changed: 29 segments now");
    HlsPartsState before;
    CHECK(hls_parts_prepare(parts, &media, &before, &result) == HLS_OK && before.fresh && before.segments_done == 0, "changed: old parts deleted");
    LONG calls = find_resource(server, L"http://test.invalid/cancel/seg0.ts")->calls;
    CHECK(hls_download(&media, parts, &options, &result) == HLS_OK && find_resource(server, L"http://test.invalid/cancel/seg0.ts")->calls == calls + 1,
        "changed: everything fetched again");
    CHECK(hls_parts_prepare(parts, &media, &before, &result) == HLS_OK && !before.fresh && before.segments_done == 29, "same plan: parts kept");
    media.bandwidth = 2500000;
    media.width = 1280;
    media.height = 720;
    CHECK(hls_parts_prepare(parts, &media, &before, &result) == HLS_OK && before.fresh && before.segments_done == 0,
        "another variant with the same segment count: start over");
    CHECK(hls_parts_scan(parts, &before) && before.segments_total == 29 && before.segments_done == 0, "scan after the restart");
    hls_parts_clear(parts);
    hls_free(&media);
    stream_free(&stream);
    server_free(server);
}

static void test_prepare_master(void) {
    Server *server = server_new();
    Stream stream;
    HlsPlaylist media;
    HlsResult result;
    serve_ts_stream(server, "multi/hi", 3, &stream, 0);
    Resource *low = serve_text(server, L"http://test.invalid/multi/lo/index.m3u8", "#EXTM3U\n#EXTINF:4,\nx.ts\n#EXT-X-ENDLIST\n");
    serve_text(server, L"http://test.invalid/multi/master.m3u8",
        "#EXTM3U\n#EXT-X-STREAM-INF:BANDWIDTH=300000,RESOLUTION=640x360\nlo/index.m3u8\n"
        "#EXT-X-STREAM-INF:BANDWIDTH=3000000,RESOLUTION=1920x1080,CODECS=\"avc1.640028,mp4a.40.2\"\nhi/index.m3u8\n");
    HlsRunOptions options = options_for(server, 2);
    CHECK(hls_prepare(L"http://test.invalid/multi/master.m3u8", &options, &media, &result) == HLS_OK, "master: prepare picks a variant");
    CHECK(!wcscmp(media.url, L"http://test.invalid/multi/hi/index.m3u8") && !wcscmp(media.master_url, L"http://test.invalid/multi/master.m3u8")
        && media.bandwidth == 3000000 && media.height == 1080 && media.segment_count == 3, "master: chosen variant recorded");
    CHECK(low->calls == 0, "master: only the chosen variant is fetched");
    hls_free(&media);
    serve_text(server, L"http://test.invalid/sep/master.m3u8", MASTER_SEPARATE);
    CHECK(hls_prepare(L"http://test.invalid/sep/master.m3u8", &options, &media, &result) == HLS_ERR_SEPARATE_AUDIO
        && !wcscmp(result.message, hls_error_text(HLS_ERR_SEPARATE_AUDIO)), "master: separate sound reported distinctly");
    serve_text(server, L"http://test.invalid/live/index.m3u8", "#EXTM3U\n#EXTINF:6,\na.ts\n");
    CHECK(hls_prepare(L"http://test.invalid/live/index.m3u8", &options, &media, &result) == HLS_ERR_LIVE && !wcscmp(result.message, L"Live streams can't be saved."),
        "live stream refused with the contract message");
    serve_text(server, L"http://test.invalid/drm/index.m3u8", "#EXTM3U\n#EXT-X-KEY:METHOD=SAMPLE-AES,URI=\"skd://a\"\n#EXTINF:6,\na.ts\n#EXT-X-ENDLIST\n");
    CHECK(hls_prepare(L"http://test.invalid/drm/index.m3u8", &options, &media, &result) == HLS_ERR_PROTECTED
        && !wcscmp(result.message, L"This stream is protected and can't be saved."), "protected stream refused with the contract message");
    serve_text(server, L"http://test.invalid/nested/master.m3u8", "#EXTM3U\n#EXT-X-STREAM-INF:BANDWIDTH=1\nagain.m3u8\n");
    serve_text(server, L"http://test.invalid/nested/again.m3u8", "#EXTM3U\n#EXT-X-STREAM-INF:BANDWIDTH=1\nagain.m3u8\n");
    CHECK(hls_prepare(L"http://test.invalid/nested/master.m3u8", &options, &media, &result) == HLS_ERR_INVALID, "master pointing at a master refused");
    stream_free(&stream);
    server_free(server);
}

static void test_names(void) {
    wchar_t out[400], expected[400];
    hls_output_name(L"My Holiday: Day 1 / Part \"2\"?", NULL, L".ts", out, 400);
    CHECK(!wcscmp(out, L"My Holiday_ Day 1 _ Part _2__.ts"), "title sanitized");
    hls_output_name(L"  spaced \t\r\n  out...  ", NULL, L".mp4", out, 400);
    CHECK(!wcscmp(out, L"spaced out.mp4"), "whitespace collapsed, trailing dots dropped");
    hls_output_name(L"CON", NULL, L".ts", out, 400);
    CHECK(!wcscmp(out, L"_CON.ts"), "reserved device name");
    hls_output_name(L"lpt1.part", NULL, L".ts", out, 400);
    CHECK(!wcscmp(out, L"_lpt1.part.ts"), "reserved device name with an extension");
    wchar_t long_title[400];
    for (int i = 0; i < 300; ++i) long_title[i] = L'x';
    long_title[300] = 0;
    hls_output_name(long_title, NULL, L".ts", out, 400);
    CHECK(wcslen(out) == HLS_NAME_CHARS + 3, "long title cut to 150 characters");
    for (int i = 0; i < 149; ++i) long_title[i] = L'y';
    long_title[149] = 0xD83C;
    long_title[150] = 0xDFAC;
    long_title[151] = 0;
    hls_output_name(long_title, NULL, L".ts", out, 400);
    CHECK(wcslen(out) == 149 + 3 && out[148] == L'y', "cut never splits a surrogate pair");
    hls_output_name(L"Film 日本 \U0001F3AC", NULL, L".ts", out, 400);
    CHECK(!wcscmp(out, L"Film 日本 \U0001F3AC.ts"), "unicode title kept");
    hls_output_name(NULL, L"https://cdn.example.com/v/master.m3u8?token=abc", L".ts", out, 400);
    CHECK(!wcscmp(out, L"master.ts"), "name from the playlist address");
    hls_output_name(L"   ", L"https://cdn.example.com/v/Caf%C3%A9%20Show.M3U8", L".mp4", out, 400);
    CHECK(!wcscmp(out, L"Café Show.mp4"), "percent-encoded UTF-8 playlist name");
    hls_output_name(NULL, L"https://cdn.example.com/", L".ts", out, 400);
    CHECK(!wcscmp(out, L"video.ts"), "fallback name");
    hls_output_name(NULL, L"https://cdn.example.com/a%2F..%5Cb%00c.m3u", L".ts", out, 400);
    swprintf(expected, 400, L"a_.._b_c.ts");
    CHECK(!wcscmp(out, expected), "decoded separators and NUL neutralized");
    hls_output_name(L"x", NULL, L".ts", out, 3);
    CHECK(out[0] == 0, "too small buffer gives an empty name");
}

/* ------------------------------------------------------------------ fixture mode (WinHTTP fetcher) */

typedef struct { HINTERNET session; } Http;

/* Sends one GET; returns the request handle with the response received, or NULL. */
static HINTERNET http_open(HINTERNET session, const wchar_t *url, const wchar_t *headers, HINTERNET *connect) {
    URL_COMPONENTS parts;
    wchar_t host[256], resource[HLS_URL_LEN + 8];
    *connect = NULL;
    memset(&parts, 0, sizeof(parts));
    parts.dwStructSize = sizeof(parts);
    parts.lpszHostName = host;
    parts.dwHostNameLength = 256;
    parts.dwUrlPathLength = parts.dwExtraInfoLength = (DWORD)-1;
    if (!WinHttpCrackUrl(url, 0, 0, &parts) || parts.dwUrlPathLength + parts.dwExtraInfoLength >= HLS_URL_LEN) return NULL;
    swprintf(resource, HLS_URL_LEN + 8, L"%.*ls%.*ls", (int)parts.dwUrlPathLength, parts.lpszUrlPath, (int)parts.dwExtraInfoLength, parts.lpszExtraInfo);
    if (!resource[0]) wcscpy(resource, L"/");
    *connect = WinHttpConnect(session, host, parts.nPort, 0);
    HINTERNET handle = *connect ? WinHttpOpenRequest(*connect, L"GET", resource, NULL, WINHTTP_NO_REFERER, WINHTTP_DEFAULT_ACCEPT_TYPES,
        parts.nScheme == INTERNET_SCHEME_HTTPS ? WINHTTP_FLAG_SECURE : 0) : NULL;
    if (handle && WinHttpSendRequest(handle, headers && headers[0] ? headers : WINHTTP_NO_ADDITIONAL_HEADERS, headers && headers[0] ? (DWORD)-1 : 0,
        WINHTTP_NO_REQUEST_DATA, 0, 0, 0) && WinHttpReceiveResponse(handle, NULL)) return handle;
    if (handle) WinHttpCloseHandle(handle);
    if (*connect) WinHttpCloseHandle(*connect);
    *connect = NULL;
    return NULL;
}
static int http_fetch(void *context, const HlsRequest *request, HlsSink *sink, HlsResponse *response) {
    Http *http = context;
    HINTERNET connect;
    wchar_t headers[160] = L"";
    if (request->has_range)
        swprintf(headers, 160, L"Range: bytes=%llu-%llu\r\n", (unsigned long long)request->offset, (unsigned long long)(request->offset + request->length - 1));
    HINTERNET handle = http_open(http->session, request->url, headers, &connect);
    if (!handle) {
        response->failure = HLS_FAIL_NETWORK;
        swprintf(response->message, HLS_MESSAGE_LEN, L"Could not connect to the fixture (error %lu).", (unsigned long)GetLastError());
        return 0;
    }
    DWORD status = 0, bytes = sizeof(status), length = sizeof(response->final_url);
    int ok = 1;
    WinHttpQueryHeaders(handle, WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER, WINHTTP_HEADER_NAME_BY_INDEX, &status, &bytes, WINHTTP_NO_HEADER_INDEX);
    response->status = (int)status;
    if (WinHttpQueryOption(handle, WINHTTP_OPTION_URL, response->final_url, &length) && !wcscmp(response->final_url, request->url)) response->final_url[0] = 0;
    if (status < 200 || status > 299 || (request->has_range && status != 206)) {
        response->failure = hls_status_failure((int)status);
        ok = 0;
    }
    unsigned char buffer[16384];
    while (ok) {
        DWORD received = 0;
        if (!WinHttpReadData(handle, buffer, sizeof(buffer), &received)) { response->failure = HLS_FAIL_NETWORK; ok = 0; break; }
        if (!received) break;
        if (!hls_sink_write(sink, buffer, received)) ok = 0;
    }
    WinHttpCloseHandle(handle);
    WinHttpCloseHandle(connect);
    return ok;
}
static unsigned char *http_get(HINTERNET session, const wchar_t *url, size_t *size) {
    HINTERNET connect;
    HINTERNET handle = http_open(session, url, NULL, &connect);
    unsigned char *content = NULL, buffer[16384];
    DWORD received;
    *size = 0;
    if (!handle) return NULL;
    while (WinHttpReadData(handle, buffer, sizeof(buffer), &received) && received) {
        content = realloc(content, *size + received);
        memcpy(content + *size, buffer, received);
        *size += received;
    }
    WinHttpCloseHandle(handle);
    WinHttpCloseHandle(connect);
    return content;
}
static void run_fixture(const wchar_t *base) {
    static const struct { const wchar_t *path; int code; const char *name; const wchar_t *expected; } cases[] = {
        { L"/ts/master.m3u8", HLS_OK, "fixture: TS master picks the best muxed variant", L"/expected/ts" },
        { L"/ts/hi/index.m3u8", HLS_OK, "fixture: TS media playlist", L"/expected/ts" },
        { L"/fmp4/index.m3u8", HLS_OK, "fixture: fMP4 with init section and byte ranges", L"/expected/fmp4" },
        { L"/aes/index.m3u8", HLS_OK, "fixture: AES-128 (sequence IV, explicit IV, key rotation)", L"/expected/aes" },
        { L"/redirect/master.m3u8", HLS_OK, "fixture: redirected master resolves against the final address", L"/expected/ts" },
        { L"/separate/master.m3u8", HLS_ERR_SEPARATE_AUDIO, "fixture: separate sound reported", NULL },
        { L"/live/index.m3u8", HLS_ERR_LIVE, "fixture: live playlist refused", NULL },
        { L"/protected/index.m3u8", HLS_ERR_PROTECTED, "fixture: SAMPLE-AES refused", NULL },
        { L"/missing/index.m3u8", HLS_ERR_FETCH, "fixture: missing segment fails", NULL },
        { L"/flaky/index.m3u8", HLS_OK, "fixture: segments that answer 503 twice are retried", L"/expected/flaky" },
        { L"/html/index.m3u8", HLS_ERR_FETCH, "fixture: web page instead of a segment fails", NULL },
        { L"/big/index.m3u8", HLS_ERR_TOO_MANY, "fixture: 20 001 segments refused", NULL },
        { L"/cookie/index.m3u8", HLS_ERR_FETCH, "fixture: sign-in stream without its cookie fails", NULL },
    };
    Http http;
    http.session = WinHttpOpen(L"DeltaDownloader-hls-test", WINHTTP_ACCESS_TYPE_NO_PROXY, WINHTTP_NO_PROXY_NAME, WINHTTP_NO_PROXY_BYPASS, 0);
    CHECK(http.session != NULL, "fixture: WinHTTP session");
    if (!http.session) return;
    for (size_t i = 0; i < sizeof(cases) / sizeof(cases[0]); ++i) {
        wchar_t url[HLS_URL_LEN], parts[MAX_PATH], output[MAX_PATH], final_path[MAX_PATH];
        unsigned char *expected = NULL;
        size_t expected_size = 0;
        HlsPlaylist media;
        HlsResult result;
        HlsRunOptions options;
        uint64_t size;
        if (cases[i].expected) {
            swprintf(url, HLS_URL_LEN, L"%ls%ls", base, cases[i].expected);
            expected = http_get(http.session, url, &expected_size);
            CHECK(expected && expected_size > 0, "fixture: expected bytes fetched");
        }
        memset(&options, 0, sizeof(options));
        options.fetch = http_fetch;
        options.fetch_context = &http;
        options.workers = 4;
        options.retry_delay_ms = 50;
        swprintf(url, HLS_URL_LEN, L"%ls%ls", base, cases[i].path);
        int code = hls_prepare(url, &options, &media, &result);
        if (code == HLS_OK) {
            swprintf(parts, MAX_PATH, L"%ls\\fixture\\case-%zu", g_work, i);
            code = hls_download(&media, parts, &options, &result);
            if (code == HLS_OK) {
                swprintf(output, MAX_PATH, L"%ls\\fixture\\case-%zu-out%ls", g_work, i, hls_output_extension(&media));
                code = hls_assemble(parts, &media, output, NULL, final_path, MAX_PATH, &size, &result);
                if (code == HLS_OK) CHECK(expected && file_equals(output, expected, expected_size), cases[i].name);
                hls_parts_clear(parts);
            }
            hls_free(&media);
        }
        if (code != cases[i].code) fwprintf(stderr, L"  %hs: code %d (%ls)\n", cases[i].name, code, result.message);
        CHECK(code == cases[i].code, cases[i].name);
        free(expected);
    }
    WinHttpCloseHandle(http.session);
}

int wmain(int argc, wchar_t **argv) {
    const wchar_t *fixture = NULL, *work = NULL;
    int rounds = 30000;
    for (int i = 1; i < argc; ++i) {
        if (!wcscmp(argv[i], L"--fixture") && i + 1 < argc) fixture = argv[++i];
        else if (!wcscmp(argv[i], L"--work") && i + 1 < argc) work = argv[++i];
        else if (!wcscmp(argv[i], L"--fuzz") && i + 1 < argc) rounds = _wtoi(argv[++i]);
    }
    if (work) GetFullPathNameW(work, MAX_PATH, g_work, NULL);
    else {
        wchar_t exe[MAX_PATH];
        SYSTEMTIME now;
        GetModuleFileNameW(NULL, exe, MAX_PATH);
        for (int up = 0; up < 3; ++up) { wchar_t *slash = wcsrchr(exe, L'\\'); if (slash) *slash = 0; }
        GetLocalTime(&now);
        swprintf(g_work, MAX_PATH, L"%ls\\tests\\runs\\grab-media-hls-%04d%02d%02d-%02d%02d%02d-%lu", exe, now.wYear, now.wMonth, now.wDay,
            now.wHour, now.wMinute, now.wSecond, (unsigned long)GetCurrentProcessId());
    }
    if (!make_dirs(g_work)) { fwprintf(stderr, L"Could not create %ls\n", g_work); return 2; }
    if (fixture) {
        run_fixture(fixture);
    } else {
        test_resolve();
        test_master();
        test_media();
        test_malformed();
        test_limits();
        test_fuzz(rounds);
        test_aes();
        test_run_plain();
        test_run_fmp4();
        test_run_encrypted();
        test_run_failures();
        test_run_ranges();
        test_run_cancel_resume();
        test_prepare_master();
        test_names();
    }
    printf("hls-test%s: %d checks, %d failed\n", fixture ? " (fixture)" : "", checks, failures);
    if (!failures) delete_tree(g_work);
    else fwprintf(stderr, L"work files kept in %ls\n", g_work);
    return failures ? 1 : 0;
}
