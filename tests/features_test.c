#include "../src/delta.h"
#include "../src/features.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <wchar.h>

static DDJob originals[2];
static DDJob imported[DD_MAX_JOBS];
static int imported_count, checks, failures;

int dd_snapshot(DDJob *out, int capacity) {
    int count = capacity < 2 ? capacity : 2;
    memcpy(out, originals, (size_t)count * sizeof(*out));
    return count;
}

int dd_add_ex(const wchar_t *url, const wchar_t *destination, int start_now,
              const DDAddOptions *options, wchar_t *error, size_t count) {
    if (start_now || imported_count >= DD_MAX_JOBS || wcsstr(url, L"conflict")) return 0;
    DDJob *job = &imported[imported_count++];
    wcscpy(job->url, url);
    wcscpy(job->path, destination ? destination : L"");
    wcscpy(job->expected_hash, options->expected_hash);
    job->requested_connections = options->connections;
    if (error && count) error[0] = 0;
    return imported_count;
}

static void check(int passed, const char *label) {
    ++checks;
    if (!passed) ++failures;
    printf("%s %s\n", passed ? "PASS" : "FAIL", label);
}

static int write_bytes(const wchar_t *path, const char *value) {
    FILE *file = _wfopen(path, L"wb");
    if (!file) return 0;
    size_t length = strlen(value);
    int ok = fwrite(value, 1, length, file) == length;
    return fclose(file) == 0 && ok;
}

static void invalid(const wchar_t *path, const char *data, const char *label) {
    wchar_t error[512];
    imported_count = 0;
    check(write_bytes(path, data) && dd_import_list(path, error, 512) == -1 &&
        !imported_count && error[0], label);
}

int wmain(int argc, wchar_t **argv) {
    if (argc != 2) return 2;
    CreateDirectoryW(argv[1], NULL);
    wchar_t path[DD_PATH_LEN], error[512];
    wcscpy(originals[0].url, L"https://example.test/file?q=one,two&name=\"value\"");
    wcscpy(originals[0].path, L"E:\\Downloads\\Unicode \x0394 \xD83D\xDE80,file.bin");
    wcscpy(originals[0].expected_hash, L"0123456789abcdef0123456789abcdef0123456789abcdef0123456789abcdef");
    originals[0].requested_connections = 8;
    wcscpy(originals[1].url, L"http://example.test/two");
    wcscpy(originals[1].path, L"E:\\Downloads\\second.bin");
    for (int csv = 0; csv < 2; ++csv) {
        swprintf(path, DD_PATH_LEN, L"%ls\\roundtrip.%ls", argv[1], csv ? L"csv" : L"json");
        check(dd_export_list(path, error, 512), csv ? "CSV UTF8 export" : "JSON UTF8 export");
        imported_count = 0;
        int count = dd_import_list(path, error, 512);
        check(count == 2 && !error[0], csv ? "CSV paused import" : "JSON paused import");
        check(count == 2 && !wcscmp(imported[0].url, originals[0].url) &&
            !wcscmp(imported[0].path, originals[0].path) &&
            !wcscmp(imported[0].expected_hash, originals[0].expected_hash) &&
            imported[0].requested_connections == 8 && imported[1].requested_connections == 0,
            csv ? "CSV preserves quotes comma Unicode hash and overrides" : "JSON preserves quotes comma Unicode hash and overrides");
        check(dd_export_list(path, error, 512), csv ? "CSV atomic replacement" : "JSON atomic replacement");
    }
    swprintf(path, DD_PATH_LEN, L"%ls\\input.json", argv[1]);
    invalid(path, "{\"format\":\"delta-downloader-list\",\"version\":1,\"downloads\":[{\"url\":\"https://x/a\"},{\"url\":\"https://x/b\",\"connections\":9}]}", "invalid late row causes no imports");
    invalid(path, "{\"format\":\"delta-downloader-list\",\"version\":1,\"downloads\":[{\"url\":\"https://x/a\"},{\"url\":\"https://\"}]}", "hostless late URL causes no imports");
    invalid(path, "{\"format\":\"delta-downloader-list\",\"version\":1,\"downloads\":[{\"url\":\"https://x/a\"},{\"url\":\"https://user:pass@x/b\"}]}", "credential-bearing late URL causes no imports");
    invalid(path, "{\"format\":\"delta-downloader-list\",\"version\":1,\"downloads\":[{\"url\":\"https://x/\\uD800\"}]}", "unpaired JSON surrogate rejected");
    invalid(path, "{\"format\":\"delta-downloader-list\",\"version\":1,\"downloads\":[{\"url\":\"https://x/\\u0000hidden\"}]}", "escaped NUL rejected");
    invalid(path, "{\"format\":\"delta-downloader-list\",\"version\":1,\"version\":1,\"downloads\":[]}", "duplicate JSON field rejected");
    invalid(path, "{\"format\":\"delta-downloader-list\",\"version\":2,\"downloads\":[]}", "unknown list version rejected");
    invalid(path, "{\"format\":\"delta-downloader-list\",\"version\":1,\"downloads\":[],}", "JSON trailing comma rejected");
    invalid(path, "{\"format\":\"delta-downloader-list\",\"version\":1,\"downloads\":[{\"url\":\"https://x/\\tbad\"}]}", "URL control escape rejected");
    invalid(path, "url,destination,connections,expected_hash\r\n\"https://x/a\",\"unterminated,0,\r\n", "unterminated CSV quote rejected");
    invalid(path, "url,destination,connections,expected_hash\r\nhttps://x/a,E:\\a,0,,extra\r\n", "extra CSV columns rejected");
    invalid(path, "url,destination,connections,expected_hash\r\nhttps://x/a,E:\\a,0,abc\r\n", "invalid expected digest rejected");
    invalid(path, "\xff\xfeinvalid", "invalid UTF8 rejected");
    check(write_bytes(path, "\xef\xbb\xbf{\"format\":\"delta-downloader-list\",\"version\":1,\"downloads\":[{\"url\":\"https://x/\\ud83d\\ude80\"}]}"), "write UTF8 BOM fixture");
    imported_count = 0;
    check(dd_import_list(path, error, 512) == 1 && wcsstr(imported[0].url, L"\xD83D\xDE80"), "UTF8 BOM and JSON surrogate pair accepted");
    check(write_bytes(path, "{\"format\":\"delta-downloader-list\",\"version\":1,\"downloads\":[{\"url\":\"https://x/good\"},{\"url\":\"https://x/conflict\"}]}"), "write partial conflict fixture");
    imported_count = 0;
    check(dd_import_list(path, error, 512) == 1 && imported_count == 1 && error[0], "partial conflicts report actual import count");
    printf("RESULT %d/%d checks passed\n", checks - failures, checks);
    return failures ? 1 : 0;
}
