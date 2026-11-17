#include "../src/engine.c"
#include <winioctl.h>

static int failures, checks;
static void check(int passed, const char *name) {
    ++checks;
    printf("%s %s\n", passed ? "PASS" : "FAIL", name);
    if (!passed) ++failures;
}
static void filename_case(const wchar_t *header, const wchar_t *expected, const char *name) {
    wchar_t actual[DD_NAME_LEN];
    content_disposition_filename(header, actual, DD_NAME_LEN);
    check(!wcscmp(actual, expected), name);
}
static int junction(const wchar_t *link, const wchar_t *target) {
    typedef struct {
        DWORD tag;
        WORD length, reserved, substitute_offset, substitute_length, print_offset, print_length;
        wchar_t buffer[DD_PATH_LEN * 2];
    } MountPoint;
    MountPoint data;
    ZeroMemory(&data, sizeof(data));
    wchar_t nt[DD_PATH_LEN];
    swprintf(nt, DD_PATH_LEN, L"\\??\\%ls", target);
    data.tag = IO_REPARSE_TAG_MOUNT_POINT;
    data.substitute_length = (WORD)(wcslen(nt) * sizeof(wchar_t));
    data.print_offset = data.substitute_length + sizeof(wchar_t);
    data.print_length = (WORD)(wcslen(target) * sizeof(wchar_t));
    memcpy(data.buffer, nt, data.substitute_length);
    memcpy((unsigned char *)data.buffer + data.print_offset, target, data.print_length);
    data.length = (WORD)(8 + data.print_offset + data.print_length + sizeof(wchar_t));
    if (!CreateDirectoryW(link, NULL)) return 0;
    HANDLE handle = CreateFileW(link, GENERIC_WRITE, 0, NULL, OPEN_EXISTING,
        FILE_FLAG_OPEN_REPARSE_POINT | FILE_FLAG_BACKUP_SEMANTICS, NULL);
    if (handle == INVALID_HANDLE_VALUE) return 0;
    DWORD returned;
    int ok = DeviceIoControl(handle, FSCTL_SET_REPARSE_POINT, &data, 8 + data.length, NULL, 0, &returned, NULL);
    if (!ok) printf("junction_error=%lu bytes=%u\n", (unsigned long)GetLastError(), data.length);
    CloseHandle(handle);
    return ok;
}
static int unit(const wchar_t *root) {
    filename_case(L"attachment; filename=plain.zip", L"plain.zip", "plain filename");
    filename_case(L"attachment; filename = \"file name.zip\"", L"file name.zip", "quoted spaces");
    filename_case(L"attachment; filename=old.zip; filename*=UTF-8''%CE%94%20new.zip", L"\u0394 new.zip", "UTF8 extended preference");
    filename_case(L"attachment; filename*=UTF-8'en'%E2%82%AC.pdf", L"\u20ac.pdf", "extended language tag");
    filename_case(L"attachment; filename=old.zip; filename*=UTF-8''bad%XZ", L"old.zip", "invalid extended fallback");
    filename_case(L"attachment; filename=old.zip; filename*=UTF-8''%C0%AF", L"old.zip", "invalid UTF8 fallback");
    filename_case(L"attachment; xfilename=wrong.zip", L"", "parameter boundary");
    filename_case(L"attachment; filename=../../CON.txt", L"_CON.txt", "traversal and device name safety");
    filename_case(L"attachment; filename=\"name;part.zip\"", L"name;part.zip", "quoted semicolon");
    filename_case(L"attachment; filename=\"tail. \"", L"tail", "trailing dot and space");
    filename_case(L"attachment; filename=\"unterminated", L"", "malformed quote rejected");
    check(dd_proxy_valid(L"") && dd_proxy_valid(L"http://127.0.0.1:8080") && dd_proxy_valid(L"[::1]:8080"), "valid HTTP proxies");
    check(!dd_proxy_valid(L"socks://host:1") && !dd_proxy_valid(L"https://host:2") && !dd_proxy_valid(L"user:pass@host:1") && !dd_proxy_valid(L"host:1/path"), "unsupported proxy forms rejected");
    check(loopback_host(L"127.0.0.1") && loopback_host(L"127.255.1.2") && loopback_host(L"LOCALHOST") && loopback_host(L"[::1]"), "literal loopback destinations detected");
    check(!loopback_host(L"127.example.com") && !loopback_host(L"127.0.0.256") && !loopback_host(L"127.0.0.1.example") && !loopback_host(L"128.0.0.1"), "external hosts never match loopback prefix");
    check(dd_init(root), "engine init");
    HINTERNET session = g_session;
    DDSettings settings;
    dd_get_settings(&settings);
    settings.speed_limit_kbps = 32;
    dd_set_settings(&settings);
    g_tokens = 1234;
    ULONGLONG token_time = g_token_time;
    settings.max_parallel = 4;
    settings.clipboard_monitor = 1;
    dd_set_settings(&settings);
    check(g_tokens == 1234 && g_token_time == token_time, "unrelated settings preserve token credit");
    settings.speed_limit_kbps = 64;
    dd_set_settings(&settings);
    check(g_tokens == 0, "effective rate change resets token credit");
    check(g_session == session, "settings preserve shared session");
    wchar_t formatted[64];
    dd_format_bytes(1024, formatted, 64);
    check(!wcscmp(formatted, L"1.0 KiB"), "binary byte units");
    wchar_t physical[DD_PATH_LEN], alias[DD_PATH_LEN], first[DD_PATH_LEN], second[DD_PATH_LEN], error[DD_ERROR_LEN];
    join_path(physical, DD_PATH_LEN, root, L"physical");
    join_path(alias, DD_PATH_LEN, root, L"junction");
    make_directory(physical);
    check(junction(alias, physical), "create isolated junction fixture");
    join_path(first, DD_PATH_LEN, physical, L"collision.bin");
    join_path(second, DD_PATH_LEN, alias, L"collision.bin");
    int id = dd_add(L"http://example.invalid/file", first, 0, error, DD_ERROR_LEN);
    check(id != 0 && find_job((uint32_t)id) != NULL, "indexed job lookup");
    check(!dd_add(L"http://example.invalid/other", second, 0, error, DD_ERROR_LEN), "junction destination collision rejected");
    dd_remove((uint32_t)id);
    check(find_job((uint32_t)id) == NULL, "removed ID absent from index");
    uint32_t collision_id = g_next_id;
    int collision_first = dd_add(L"http://example.invalid/one", first, 0, error, DD_ERROR_LEN);
    g_next_id = collision_id + DD_INDEX_SIZE;
    join_path(second, DD_PATH_LEN, physical, L"second.bin");
    int collision_second = dd_add(L"http://example.invalid/two", second, 0, error, DD_ERROR_LEN);
    check(collision_first && collision_second && find_job((uint32_t)collision_first)
        && find_job((uint32_t)collision_second), "ID hash collision preserves both entries");
    dd_remove((uint32_t)collision_first);
    check(find_job((uint32_t)collision_second) != NULL, "ID removal preserves collided entry");
    dd_remove((uint32_t)collision_second);
    join_path(first, DD_PATH_LEN, physical, L"\u03a3-file.bin");
    join_path(second, DD_PATH_LEN, physical, L"\u03c3-file.bin");
    id = dd_add(L"http://example.invalid/unicode", first, 0, error, DD_ERROR_LEN);
    check(id && !dd_add(L"http://example.invalid/unicode-two", second, 0, error, DD_ERROR_LEN), "Windows Unicode filename case collision rejected");
    dd_remove((uint32_t)id);
    DDAddOptions options = {0};
    options.connections = 9;
    check(!dd_add_ex(L"http://example.invalid/file", first, 0, &options, error, DD_ERROR_LEN), "invalid connection override rejected");
    options.connections = 2;
    copy_text(options.expected_hash, DD_HASH_LEN, L"not a hash");
    check(!dd_add_ex(L"http://example.invalid/file", first, 0, &options, error, DD_ERROR_LEN), "invalid hash rejected");
    dd_shutdown();
    check(g_session == NULL, "shared session closed after workers");
    RemoveDirectoryW(alias);
    printf("%d/%d passed\n", checks - failures, checks);
    return failures != 0;
}
static int write_legacy(const wchar_t *root) {
    if (!make_directory(root)) return 2;
    wchar_t path[DD_PATH_LEN];
    join_path(path, DD_PATH_LEN, root, L"downloads.bin");
    LegacyDiskHeader header;
    LegacyDiskJob job;
    ZeroMemory(&header, sizeof(header));
    ZeroMemory(&job, sizeof(job));
    memcpy(header.magic, "DELTADL", 7);
    header.version = 3;
    header.item_size = sizeof(job);
    header.count = 1;
    header.next_id = 42;
    copy_text(header.settings.download_dir, DD_PATH_LEN, root);
    header.settings.connections = 7;
    header.settings.max_parallel = 2;
    header.settings.speed_limit_kbps = 256;
    job.pub.id = 41;
    copy_text(job.pub.url, DD_URL_LEN, L"http://example.invalid/legacy");
    join_path(job.pub.path, DD_PATH_LEN, root, L"legacy.bin");
    copy_text(job.pub.name, DD_NAME_LEN, L"legacy.bin");
    job.pub.status = DD_PAUSED;
    job.pub.connections = 3;
    job.size_known = 1;
    header.checksum = checksum(&header.settings, sizeof(header.settings), 1469598103934665603ULL);
    header.checksum = checksum(&job, sizeof(job), header.checksum);
    FILE *file = _wfopen(path, L"wb");
    if (!file) return 2;
    int ok = fwrite(&header, sizeof(header), 1, file) == 1 && fwrite(&job, sizeof(job), 1, file) == 1;
    fclose(file);
    return ok ? 0 : 2;
}
int wmain(int argc, wchar_t **argv) {
    if (argc < 3) return 2;
    if (!wcscmp(argv[1], L"unit")) return unit(argv[2]);
    if (!wcscmp(argv[1], L"legacy-write")) return write_legacy(argv[2]);
    if (!dd_init(argv[2])) return 2;
    if (!wcscmp(argv[1], L"timeouts")) {
        HINTERNET session = g_session;
        for (int attempt = 0; attempt < 3; ++attempt) {
            HttpRequest request;
            DWORD error, timeout = 0, bytes = sizeof(timeout);
            int ok = request_http(argv[3], L"HEAD", NULL, &request, &error, attempt);
            check(ok, "actual request succeeds");
            if (ok) {
                check(WinHttpQueryOption(request.request, WINHTTP_OPTION_RECEIVE_TIMEOUT, &timeout, &bytes)
                    && timeout == (5000U << attempt), "request has progressive receive timeout");
                close_http(&request);
            }
            check(g_session == session, "requests reuse shared session");
        }
        dd_shutdown();
        return failures != 0;
    }
    if (!wcscmp(argv[1], L"options")) {
        HINTERNET connection = WinHttpConnect(g_session, L"127.0.0.1", 80, 0);
        HINTERNET request = WinHttpOpenRequest(connection, L"GET", L"/", NULL, WINHTTP_NO_REFERER, WINHTTP_DEFAULT_ACCEPT_TYPES, 0);
        WINHTTP_PROXY_INFO proxy = {WINHTTP_ACCESS_TYPE_NO_PROXY, NULL, NULL};
        DWORD timeout = 10000;
        int ok = WinHttpSetOption(request, WINHTTP_OPTION_PROXY, &proxy, sizeof(proxy));
        printf("proxy=%d error=%lu\n", ok, ok ? 0UL : (unsigned long)GetLastError());
        ok = WinHttpSetOption(request, WINHTTP_OPTION_RECEIVE_TIMEOUT, &timeout, sizeof(timeout));
        printf("receive=%d error=%lu\n", ok, ok ? 0UL : (unsigned long)GetLastError());
        ok = WinHttpSetTimeouts(request, 5000, 8000, 8000, 10000);
        printf("timeouts=%d error=%lu\n", ok, ok ? 0UL : (unsigned long)GetLastError());
        WinHttpCloseHandle(request);
        WinHttpCloseHandle(connection);
        dd_shutdown();
        return 0;
    }
    if (!wcscmp(argv[1], L"legacy-read")) {
        DDJob job;
        DDSettings settings;
        dd_get_settings(&settings);
        int count = dd_snapshot(&job, 1);
        int ok = count == 1 && job.id == 41 && job.connections == 3 && !job.requested_connections
            && !job.expected_hash[0] && settings.connections == 7 && settings.speed_limit_kbps == 256
            && !settings.proxy[0] && !settings.clipboard_monitor;
        dd_shutdown();
        printf("legacy_migration=%d\n", ok);
        return !ok;
    }
    if (argc < 6) { dd_shutdown(); return 2; }
    DDSettings settings;
    dd_get_settings(&settings);
    settings.schedule_enabled = 0;
    settings.connections = 6;
    if (argc > 7) copy_text(settings.proxy, DD_PROXY_LEN, argv[7]);
    dd_set_settings(&settings);
    DDAddOptions options = {0};
    options.connections = _wtoi(argv[5]);
    if (argc > 6 && wcscmp(argv[6], L"-")) copy_text(options.expected_hash, DD_HASH_LEN, argv[6]);
    wchar_t error[DD_ERROR_LEN];
    const wchar_t *destination = wcscmp(argv[4], L"-") ? argv[4] : NULL;
    if (!wcscmp(argv[1], L"resume")) dd_start_all();
    else if (!dd_add_ex(argv[3], destination, 0, &options, error, DD_ERROR_LEN)) {
        wprintf(L"add_failed=%ls\n", error);
        dd_shutdown();
        return 2;
    } else if (!wcscmp(argv[1], L"prepare")) {
        dd_shutdown();
        return 0;
    } else dd_start_all();
    DDJob job;
    ULONGLONG start = GetTickCount64();
    for (;;) {
        dd_tick();
        if (dd_snapshot(&job, 1) != 1) { dd_shutdown(); return 2; }
        if (job.status == DD_COMPLETED || job.status == DD_ERROR || GetTickCount64() - start > 30000) break;
        Sleep(25);
    }
    wprintf(L"status=%ls connections=%d requested=%d verified=%d name=%ls path=%ls error=%ls\n",
        dd_status_name(job.status), job.connections, job.requested_connections, job.hash_verified, job.name, job.path, job.error);
    int result = job.status == DD_COMPLETED ? 0 : 1;
    dd_shutdown();
    return result;
}
