/* Unit tests for src/ytdlp.c: quoting (CommandLineToArgvW round trips), arguments, tool lookup in a fake
 * WinGet tree, version cache, cookies.txt, the output parser, and the process runner against
 * ytdlp-stub.exe (built next to this program). Work files go to tests\runs\grab-media-ytdlp-<time>
 * (or --work <dir>); removed when every check passes.
 * --write-cookies <path> only writes the sample cookies file (for the Python cookiejar check). */
#include "../src/ytdlp.h"
#include <shellapi.h>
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

static wchar_t g_work[MAX_PATH], g_stub[MAX_PATH];

/* ------------------------------------------------------------------ files and environment */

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
static int write_bytes(const wchar_t *path, const void *data, size_t size) {
    HANDLE file = CreateFileW(path, GENERIC_WRITE, 0, NULL, CREATE_ALWAYS, 0, NULL);
    DWORD written = 0;
    if (file == INVALID_HANDLE_VALUE) return 0;
    int ok = WriteFile(file, data, (DWORD)size, &written, NULL) && written == size;
    CloseHandle(file);
    return ok;
}
/* Writes wide text as UTF-8. */
static int write_text(const wchar_t *path, const wchar_t *text) {
    int n = WideCharToMultiByte(CP_UTF8, 0, text, -1, NULL, 0, NULL, NULL);
    char *bytes = malloc((size_t)n);
    WideCharToMultiByte(CP_UTF8, 0, text, -1, bytes, n, NULL, NULL);
    int ok = write_bytes(path, bytes, strlen(bytes));
    free(bytes);
    return ok;
}
static unsigned char *read_file(const wchar_t *path, size_t *size) {
    *size = 0;
    HANDLE file = CreateFileW(path, GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE, NULL, OPEN_EXISTING, 0, NULL);
    if (file == INVALID_HANDLE_VALUE) return NULL;
    DWORD length = GetFileSize(file, NULL), got = 0;
    unsigned char *data = malloc((size_t)length + 2);
    if (data && ReadFile(file, data, length, &got, NULL)) {
        *size = got;
        data[got] = 0;
        data[got + 1] = 0;
    } else {
        free(data);
        data = NULL;
    }
    CloseHandle(file);
    return data;
}
static int file_exists(const wchar_t *path) {
    DWORD attributes = GetFileAttributesW(path);
    return attributes != INVALID_FILE_ATTRIBUTES && !(attributes & FILE_ATTRIBUTE_DIRECTORY);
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
typedef struct { const wchar_t *name; wchar_t *value; int set; } Saved;
static Saved g_saved[] = { { L"PATH", NULL, 0 }, { L"LOCALAPPDATA", NULL, 0 }, { L"DELTA_YTDLP", NULL, 0 }, { L"DELTA_FFMPEG", NULL, 0 },
    { L"DELTA_DENO", NULL, 0 }, { L"DELTA_NODE", NULL, 0 },
    { L"DELTA_STUB_SCRIPT", NULL, 0 }, { L"DELTA_STUB_COUNTER", NULL, 0 }, { L"DELTA_STUB_VERSION", NULL, 0 } };
static void save_environment(void) {
    for (size_t i = 0; i < sizeof(g_saved) / sizeof(g_saved[0]); ++i) {
        DWORD n = GetEnvironmentVariableW(g_saved[i].name, NULL, 0);
        g_saved[i].set = n > 0;
        if (n) {
            g_saved[i].value = malloc((size_t)n * sizeof(wchar_t));
            GetEnvironmentVariableW(g_saved[i].name, g_saved[i].value, n);
        }
    }
}
static void restore_environment(void) {
    for (size_t i = 0; i < sizeof(g_saved) / sizeof(g_saved[0]); ++i) {
        SetEnvironmentVariableW(g_saved[i].name, g_saved[i].set ? g_saved[i].value : NULL);
        free(g_saved[i].value);
        g_saved[i].value = NULL;
    }
}

/* ------------------------------------------------------------------ quoting */

static void test_quoting(void) {
    static const wchar_t *const tricky[] = {
        L"", L"plain", L"with space", L"tab\there", L"quote\"inside", L"trailing\\", L"trailing\\\\", L"back\\\"slash",
        L"\\\\server\\share\\", L"C:\\Program Files\\yt-dlp\\", L"\"", L"\\\"", L"a\\\\\"b", L"ends with quote\"", L"\"\"",
        L"unicode \u00e9\u65e5\U0001F3AC", L"-starts-with-dash", L"https://x.test/watch?v=a&b=c|d^e%PATH%",
        L"%(title).150B [%(id)s].%(ext)s", L"line\nbreak", L"vertical\vtab", L"  leading and trailing  ", L"\\", L"\\\\\\", L"a b\\", L"*?<>",
    };
    int count = (int)(sizeof(tricky) / sizeof(tricky[0]));
    wchar_t *line = ytdlp_command_line(L"C:\\Tools\\yt-dlp.exe", tricky, count);
    int argc = 0;
    wchar_t **argv = line ? CommandLineToArgvW(line, &argc) : NULL;
    CHECK(argv && argc == count + 1 && !wcscmp(argv[0], L"C:\\Tools\\yt-dlp.exe"), "quoting: program name survives");
    int same = argv && argc == count + 1;
    for (int i = 0; same && i < count; ++i) if (wcscmp(argv[i + 1], tricky[i])) {
        fwprintf(stderr, L"  round trip %d: [%ls] -> [%ls]\n", i, tricky[i], argv[i + 1]);
        same = 0;
    }
    CHECK(same, "quoting: CommandLineToArgvW gives every tricky argument back");
    LocalFree(argv);
    free(line);

    static const wchar_t alphabet[] = { L'a', L' ', L'\t', L'"', L'\\', 0x00E9, L'\n', L'-', L'%' };
    unsigned seed = 12345;
    int all = 1;
    for (int round = 0; round < 3000 && all; ++round) {
        wchar_t storage[6][12];
        const wchar_t *list[6];
        int n = 1 + (int)((seed = seed * 1103515245u + 12345u) >> 16) % 6;
        for (int a = 0; a < n; ++a) {
            int length = (int)((seed = seed * 1103515245u + 12345u) >> 16) % 11;
            for (int c = 0; c < length; ++c) storage[a][c] = alphabet[((seed = seed * 1103515245u + 12345u) >> 16) % 9];
            storage[a][length] = 0;
            list[a] = storage[a];
        }
        line = ytdlp_command_line(L"C:\\x\\y.exe", list, n);
        argv = line ? CommandLineToArgvW(line, &argc) : NULL;
        if (!argv || argc != n + 1) all = 0;
        for (int a = 0; all && a < n; ++a) if (wcscmp(argv[a + 1], list[a])) all = 0;
        LocalFree(argv);
        free(line);
    }
    CHECK(all, "quoting: 3000 random argument lists round-trip");

    wchar_t out[64];
    CHECK(ytdlp_quote(L"plain", out, 64) == 5 && !wcscmp(out, L"plain"), "quote: plain stays bare");
    CHECK(ytdlp_quote(L"", out, 64) == 2 && !wcscmp(out, L"\"\""), "quote: empty argument");
    CHECK(ytdlp_quote(L"a\"b", out, 64) && !wcscmp(out, L"\"a\\\"b\""), "quote: inner quote escaped");
    CHECK(ytdlp_quote(L"C:\\dir\\", out, 64) && !wcscmp(out, L"C:\\dir\\"), "quote: bare backslashes untouched");
    CHECK(ytdlp_quote(L"a b\\", out, 64) && !wcscmp(out, L"\"a b\\\\\""), "quote: trailing backslash doubled before the closing quote");
    CHECK(ytdlp_quote(L"a\\\\\"b", out, 64) && !wcscmp(out, L"\"a\\\\\\\\\\\"b\""), "quote: backslashes before a quote doubled plus one");
    CHECK(!ytdlp_quote(L"with space", out, 5), "quote: too small buffer");
    wchar_t *huge = malloc(13000 * sizeof(wchar_t));
    for (int i = 0; i < 12000; ++i) huge[i] = L'a';
    huge[12000] = 0;
    const wchar_t *three[] = { huge, huge, huge };
    line = ytdlp_command_line(L"C:\\x\\y.exe", three, 3);
    CHECK(!line, "command line over 32767 characters refused");
    free(line);
    line = ytdlp_command_line(L"C:\\x\\y.exe", three, 2);
    CHECK(line && wcslen(line) < YT_COMMAND_MAX, "command line under the limit accepted");
    free(line);
    free(huge);
    CHECK(!ytdlp_command_line(L"C:\\a\"b.exe", NULL, 0), "program name with a quote refused");
}

/* ------------------------------------------------------------------ arguments */

static const wchar_t *const TEMPLATE =
    L"download:[delta] %(progress.status)s|%(progress.downloaded_bytes)s|%(progress.total_bytes)s|%(progress.total_bytes_estimate)s|%(progress.speed)s|%(progress.eta)s";

static const wchar_t *const STEP = L"post_process:[delta-step] %(requested_formats&merge|single)s";

static int same_list(const YtArgv *argv, const wchar_t *const *expected, int count) {
    if (argv->count != count) {
        fprintf(stderr, "  argument count %d, expected %d\n", argv->count, count);
        return 0;
    }
    for (int i = 0; i < count; ++i) if (wcscmp(argv->argv[i], expected[i])) {
        fwprintf(stderr, L"  argument %d: [%ls] expected [%ls]\n", i, argv->argv[i], expected[i]);
        return 0;
    }
    return 1;
}
static void test_arguments(void) {
    YtArgv argv;
    const wchar_t *const full[] = {
        L"--ignore-config", L"--no-playlist", L"--newline", L"--no-colors", L"--encoding", L"utf-8", L"--progress", L"--no-simulate",
        L"--continue", L"--no-mtime", L"--windows-filenames", L"--trim-filenames", L"160", L"-f", L"bv*+ba/b", L"-S", L"res,fps,ext:mp4:m4a",
        L"--merge-output-format", L"mp4/mkv", L"--ffmpeg-location", L"C:\\ffmpeg\\bin", L"-P", L"D:\\Videos", L"-P", L"temp:C:\\State\\parts\\job-7",
        L"-o", L"%(title).150B [%(id)s].%(ext)s", L"--progress-template", TEMPLATE, L"--print", L"before_dl:[delta-title] %(title)s",
        L"--print", STEP, L"--print", L"after_move:[delta-file] %(filepath)s", L"--referer", L"https://page.example/watch", L"--user-agent",
        L"Mozilla/5.0 (Windows NT 10.0; Win64; x64)", L"--cookies", L"C:\\State\\parts\\job-7\\cookies.txt", L"--", L"-https://weird.example/",
    };
    YtArgs args = { L"-https://weird.example/", L"D:\\Videos", L"C:\\State\\parts\\job-7", L"C:\\ffmpeg\\bin\\ffmpeg.exe",
        L"https://page.example/watch", L"Mozilla/5.0 (Windows NT 10.0; Win64; x64)", L"C:\\State\\parts\\job-7\\cookies.txt", NULL, 0, 0 };
    CHECK(ytdlp_arguments(&args, &argv) && same_list(&argv, full, (int)(sizeof(full) / sizeof(full[0]))), "arguments with ffmpeg and every option");
    const wchar_t *const plain[] = {
        L"--ignore-config", L"--no-playlist", L"--newline", L"--no-colors", L"--encoding", L"utf-8", L"--progress", L"--no-simulate",
        L"--continue", L"--no-mtime", L"--windows-filenames", L"--trim-filenames", L"160", L"-f", L"b", L"-S", L"res,fps,ext:mp4:m4a",
        L"-P", L"D:\\Videos", L"-P", L"temp:C:\\State\\parts\\job-7", L"-o", L"%(title).150B [%(id)s].%(ext)s", L"--progress-template", TEMPLATE,
        L"--print", L"before_dl:[delta-title] %(title)s", L"--print", STEP, L"--print", L"after_move:[delta-file] %(filepath)s", L"--", L"https://video.example/v/1",
    };
    YtArgs bare = { L"https://video.example/v/1", L"D:\\Videos", L"C:\\State\\parts\\job-7", NULL, L"", NULL, NULL, NULL, 0, 0 };
    CHECK(ytdlp_arguments(&bare, &argv) && same_list(&argv, plain, (int)(sizeof(plain) / sizeof(plain[0]))), "arguments without ffmpeg: -f b, no merge options");

    /* formats (2.2): a height limit only changes the sort; MP3 swaps the format choice for audio extraction */
    const wchar_t *const tall[] = {
        L"--ignore-config", L"--no-playlist", L"--newline", L"--no-colors", L"--encoding", L"utf-8", L"--progress", L"--no-simulate",
        L"--continue", L"--no-mtime", L"--windows-filenames", L"--trim-filenames", L"160", L"-f", L"bv*+ba/b", L"-S", L"res:720,fps,ext:mp4:m4a",
        L"--merge-output-format", L"mp4/mkv", L"--ffmpeg-location", L"C:\\ffmpeg\\bin", L"-P", L"D:\\Videos", L"-P", L"temp:C:\\State\\parts\\job-7",
        L"-o", L"%(title).150B [%(id)s].%(ext)s", L"--progress-template", TEMPLATE, L"--print", L"before_dl:[delta-title] %(title)s",
        L"--print", STEP, L"--print", L"after_move:[delta-file] %(filepath)s", L"--", L"https://video.example/v/1",
    };
    YtArgs capped = bare;
    capped.ffmpeg_path = L"C:\\ffmpeg\\bin\\ffmpeg.exe";
    capped.max_height = 720;
    CHECK(ytdlp_arguments(&capped, &argv) && same_list(&argv, tall, (int)(sizeof(tall) / sizeof(tall[0]))), "arguments: 720p limit sorts by res:720");
    capped.ffmpeg_path = NULL;
    capped.max_height = 2160;
    CHECK(ytdlp_arguments(&capped, &argv) && argv.count == (int)(sizeof(plain) / sizeof(plain[0])) && !wcscmp(argv.argv[14], L"b")
        && !wcscmp(argv.argv[16], L"res:2160,fps,ext:mp4:m4a"), "arguments: height limit without ffmpeg keeps -f b");
    const wchar_t *const mp3[] = {
        L"--ignore-config", L"--no-playlist", L"--newline", L"--no-colors", L"--encoding", L"utf-8", L"--progress", L"--no-simulate",
        L"--continue", L"--no-mtime", L"--windows-filenames", L"--trim-filenames", L"160", L"-f", L"ba/b", L"-x", L"--audio-format", L"mp3",
        L"--audio-quality", L"0", L"--embed-metadata", L"--embed-thumbnail", L"--convert-thumbnails", L"jpg", L"--ffmpeg-location", L"C:\\ffmpeg\\bin",
        L"-P", L"D:\\Videos", L"-P", L"temp:C:\\State\\parts\\job-7", L"-o", L"%(title).150B [%(id)s].%(ext)s", L"--progress-template", TEMPLATE,
        L"--print", L"before_dl:[delta-title] %(title)s", L"--print", STEP, L"--print", L"after_move:[delta-file] %(filepath)s",
        L"--js-runtimes", L"node:C:\\node\\node.exe", L"--", L"https://video.example/v/1",
    };
    YtArgs audio = bare;
    audio.ffmpeg_path = L"C:\\ffmpeg\\bin\\ffmpeg.exe";
    audio.js_runtime = L"node:C:\\node\\node.exe";
    audio.audio_mp3 = 1;
    audio.max_height = 480;   /* ignored for the sound alone */
    CHECK(ytdlp_arguments(&audio, &argv) && same_list(&argv, mp3, (int)(sizeof(mp3) / sizeof(mp3[0]))), "arguments: MP3 with tags and cover art");
    audio.ffmpeg_path = NULL;
    CHECK(!ytdlp_arguments(&audio, &argv) && argv.count == 0, "arguments: MP3 without ffmpeg refused");
    audio.ffmpeg_path = L"";
    CHECK(!ytdlp_arguments(&audio, &argv), "arguments: MP3 with an empty ffmpeg path refused");
    capped = bare;
    capped.max_height = -1;
    CHECK(!ytdlp_arguments(&capped, &argv), "arguments: negative height refused");
    capped.max_height = 100000;
    CHECK(!ytdlp_arguments(&capped, &argv), "arguments: absurd height refused");
    YtArgs missing = bare;
    missing.url = L"";
    CHECK(!ytdlp_arguments(&missing, &argv) && argv.count == 0, "arguments: no link refused");
    missing = bare;
    missing.temp_dir = NULL;
    CHECK(!ytdlp_arguments(&missing, &argv), "arguments: no temp folder refused");
    wchar_t *long_url = malloc(5000 * sizeof(wchar_t));
    wcscpy(long_url, L"https://h/");
    for (int i = 10; i < 4999; ++i) long_url[i] = L'a';
    long_url[4999] = 0;
    missing = bare;
    missing.url = long_url;
    CHECK(!ytdlp_arguments(&missing, &argv), "arguments: link over 4095 characters refused");
    free(long_url);
}

/* ------------------------------------------------------------------ lookup */

static void touch(const wchar_t *path) {
    wchar_t folder[MAX_PATH];
    wcscpy(folder, path);
    wchar_t *slash = wcsrchr(folder, L'\\');
    if (slash) { *slash = 0; make_dirs(folder); }
    write_bytes(path, "MZ", 2);
}
static void test_lookup(void) {
    wchar_t root[MAX_PATH], path1[MAX_PATH], path2[MAX_PATH], local[MAX_PATH], found[YT_PATH_LEN], value[4 * MAX_PATH], file[MAX_PATH];
    work_path(root, L"lookup");
    swprintf(path1, MAX_PATH, L"%ls\\path one", root);
    swprintf(path2, MAX_PATH, L"%ls\\path2", root);
    swprintf(local, MAX_PATH, L"%ls\\local", root);
    make_dirs(path1);
    swprintf(file, MAX_PATH, L"%ls\\yt-dlp.exe", path2); touch(file);
    swprintf(file, MAX_PATH, L"%ls\\Microsoft\\WinGet\\Links\\yt-dlp.exe", local); touch(file);
    swprintf(file, MAX_PATH, L"%ls\\Microsoft\\WinGet\\Packages\\b.pkg\\yt-dlp.exe", local); touch(file);
    swprintf(file, MAX_PATH, L"%ls\\Microsoft\\WinGet\\Packages\\a.pkg\\nested\\bin\\yt-dlp.exe", local); touch(file);
    swprintf(file, MAX_PATH, L"%ls\\Microsoft\\WinGet\\Packages\\Gyan.FFmpeg_Microsoft.Winget.Source_8wekyb3d8bbwe\\ffmpeg-8.0-full_build\\bin\\ffmpeg.exe", local); touch(file);
    swprintf(file, MAX_PATH, L"%ls\\Microsoft\\WinGet\\Packages\\z.dir\\ffmpeg.exe", local); make_dirs(file);
    swprintf(file, MAX_PATH, L"%ls\\override\\yt-dlp.exe", root); touch(file);
    swprintf(file, MAX_PATH, L"%ls\\relative", root); make_dirs(file);
    swprintf(file, MAX_PATH, L"%ls\\relative\\yt-dlp.exe", root); touch(file);

    SetEnvironmentVariableW(L"DELTA_YTDLP", NULL);
    SetEnvironmentVariableW(L"DELTA_FFMPEG", NULL);
    SetEnvironmentVariableW(L"LOCALAPPDATA", local);
    SetCurrentDirectoryW(root);
    swprintf(value, 4 * MAX_PATH, L"relative; \"%ls\" ;;%ls", path1, path2);
    SetEnvironmentVariableW(L"PATH", value);
    swprintf(file, MAX_PATH, L"%ls\\yt-dlp.exe", path2);
    CHECK(ytdlp_find(YT_TOOL_YTDLP, found, YT_PATH_LEN) && !_wcsicmp(found, file), "lookup: PATH (relative entry skipped, quotes and spaces trimmed)");
    swprintf(file, MAX_PATH, L"%ls\\override\\yt-dlp.exe", root);
    SetEnvironmentVariableW(L"DELTA_YTDLP", file);
    CHECK(ytdlp_find(YT_TOOL_YTDLP, found, YT_PATH_LEN) && !_wcsicmp(found, file), "lookup: DELTA_YTDLP first");
    swprintf(file, MAX_PATH, L"%ls\\override\\missing.exe", root);
    SetEnvironmentVariableW(L"DELTA_YTDLP", file);
    CHECK(!ytdlp_find(YT_TOOL_YTDLP, found, YT_PATH_LEN) && !found[0], "lookup: DELTA_YTDLP set to a missing file finds nothing");
    SetEnvironmentVariableW(L"DELTA_YTDLP", NULL);
    SetEnvironmentVariableW(L"PATH", path1);
    swprintf(file, MAX_PATH, L"%ls\\Microsoft\\WinGet\\Links\\yt-dlp.exe", local);
    CHECK(ytdlp_find(YT_TOOL_YTDLP, found, YT_PATH_LEN) && !_wcsicmp(found, file), "lookup: WinGet Links");
    DeleteFileW(file);
    swprintf(file, MAX_PATH, L"%ls\\Microsoft\\WinGet\\Packages\\b.pkg\\yt-dlp.exe", local);
    CHECK(ytdlp_find(YT_TOOL_YTDLP, found, YT_PATH_LEN) && !_wcsicmp(found, file), "lookup: WinGet Packages one level");
    DeleteFileW(file);
    CHECK(!ytdlp_find(YT_TOOL_YTDLP, found, YT_PATH_LEN), "lookup: yt-dlp is not looked for in Packages\\*\\*\\bin");
    swprintf(file, MAX_PATH, L"%ls\\Microsoft\\WinGet\\Packages\\Gyan.FFmpeg_Microsoft.Winget.Source_8wekyb3d8bbwe\\ffmpeg-8.0-full_build\\bin\\ffmpeg.exe", local);
    CHECK(ytdlp_find(YT_TOOL_FFMPEG, found, YT_PATH_LEN) && !_wcsicmp(found, file), "lookup: ffmpeg in Packages\\*\\*\\bin (a folder named ffmpeg.exe skipped)");
    SetEnvironmentVariableW(L"DELTA_FFMPEG", path1);
    CHECK(!ytdlp_find(YT_TOOL_FFMPEG, found, YT_PATH_LEN), "lookup: DELTA_FFMPEG naming a folder finds nothing");
    SetEnvironmentVariableW(L"DELTA_FFMPEG", NULL);
    SetEnvironmentVariableW(L"LOCALAPPDATA", NULL);
    CHECK(!ytdlp_find(YT_TOOL_FFMPEG, found, YT_PATH_LEN), "lookup: without LOCALAPPDATA only PATH counts");
    SetEnvironmentVariableW(L"LOCALAPPDATA", L"relative\\local");
    CHECK(!ytdlp_find(YT_TOOL_FFMPEG, found, YT_PATH_LEN), "lookup: relative LOCALAPPDATA ignored");
    YtTools tools;
    SetEnvironmentVariableW(L"LOCALAPPDATA", local);
    ytdlp_tools(&tools, 0);
    CHECK(!tools.ytdlp_found && tools.ffmpeg_found && !tools.ytdlp_version[0], "tools status without yt-dlp");
    wchar_t hint[YT_MESSAGE_LEN];
    ytdlp_install_hint(0, hint, YT_MESSAGE_LEN);
    CHECK(!wcscmp(hint, L"Install yt-dlp: winget install yt-dlp.yt-dlp"), "install hint");
    ytdlp_install_hint(1, hint, YT_MESSAGE_LEN);
    CHECK(wcsstr(hint, L"winget install Gyan.FFmpeg") != NULL, "install hint with ffmpeg");
    SetCurrentDirectoryW(g_work);
}

static void test_version(void) {
    wchar_t copy[MAX_PATH], counter[MAX_PATH], version[YT_VERSION_LEN];
    size_t size;
    work_path(copy, L"version");
    make_dirs(copy);
    work_path(copy, L"version\\yt-dlp.exe");
    work_path(counter, L"version\\calls.txt");
    CHECK(CopyFileW(g_stub, copy, FALSE), "version: stub copied");
    SetEnvironmentVariableW(L"DELTA_STUB_COUNTER", counter);
    SetEnvironmentVariableW(L"DELTA_STUB_VERSION", L"2099.01.01-test");
    CHECK(ytdlp_version(copy, version, YT_VERSION_LEN) && !wcscmp(version, L"2099.01.01-test"), "version: yt-dlp --version");
    CHECK(ytdlp_version(copy, version, YT_VERSION_LEN) && !wcscmp(version, L"2099.01.01-test"), "version: second call");
    free(read_file(counter, &size));
    CHECK(size == 1, "version: second call answered from the cache");
    SetEnvironmentVariableW(L"DELTA_YTDLP", copy);
    YtTools tools;
    ytdlp_tools(&tools, 0);
    CHECK(tools.ytdlp_found && !wcscmp(tools.ytdlp_version, L"2099.01.01-test") && !_wcsicmp(tools.ytdlp_path, copy), "tools status uses the cached version");
    HANDLE file = CreateFileW(copy, FILE_WRITE_ATTRIBUTES, FILE_SHARE_READ, NULL, OPEN_EXISTING, 0, NULL);
    FILETIME later;
    GetSystemTimeAsFileTime(&later);
    ULARGE_INTEGER moved = { { later.dwLowDateTime, later.dwHighDateTime } };
    moved.QuadPart += 600000000ULL;
    later.dwLowDateTime = moved.LowPart;
    later.dwHighDateTime = moved.HighPart;
    SetFileTime(file, NULL, NULL, &later);
    CloseHandle(file);
    SetEnvironmentVariableW(L"DELTA_STUB_VERSION", L"2100.02.02");
    ytdlp_tools(&tools, 0);
    CHECK(tools.ytdlp_found && !tools.ytdlp_version[0], "tools status without version never starts a process");
    ytdlp_tools(&tools, 1);
    free(read_file(counter, &size));
    CHECK(!wcscmp(tools.ytdlp_version, L"2100.02.02") && size == 2, "version asked again after the file changed");
    file = CreateFileW(copy, FILE_WRITE_ATTRIBUTES, FILE_SHARE_READ, NULL, OPEN_EXISTING, 0, NULL);
    moved.QuadPart += 600000000ULL;
    later.dwLowDateTime = moved.LowPart;
    later.dwHighDateTime = moved.HighPart;
    SetFileTime(file, NULL, NULL, &later);
    CloseHandle(file);
    SetEnvironmentVariableW(L"DELTA_STUB_VERSION", L"bad version!");
    CHECK(!ytdlp_version(copy, version, YT_VERSION_LEN) && !version[0], "version: unexpected output refused");
    CHECK(!ytdlp_version(L"C:\\nowhere\\yt-dlp.exe", version, YT_VERSION_LEN), "version: missing program");
    SetEnvironmentVariableW(L"DELTA_STUB_COUNTER", NULL);
    SetEnvironmentVariableW(L"DELTA_STUB_VERSION", NULL);
    SetEnvironmentVariableW(L"DELTA_YTDLP", NULL);
}

/* ------------------------------------------------------------------ cookies */

static const YtCookie SAMPLE_COOKIES[] = {
    { L"sid", L"abc123", L"example.com", L"/", 1, 1, 1, 1767225600.75 },
    { L"pref", L"a=b; c", L".example.com", L"/videos", 0, 0, 0, 0 },
    { L"lang", L"\u00e9t\u00e9", L"sub.example.org", NULL, 0, 0, 0, 2e10 },
    { L"bad\tname", L"x", L"example.com", L"/", 0, 1, 0, 0 },
    { L"v", L"line\nbreak", L"example.com", L"/", 0, 1, 0, 0 },
    { L"d", L"x", L"exa mple.com", L"/", 0, 1, 0, 0 },
    { L"p", L"x", L"example.com", L"relative", 0, 1, 0, 0 },
    { L"", L"x", L"example.com", L"/", 0, 1, 0, 0 },
    { L"e", L"x", L".", L"/", 0, 0, 0, 0 },
    { L"neg", L"", L"example.com", L"/", 0, 1, 0, -5 },
};
static const char *const SAMPLE_TEXT =
    "# Netscape HTTP Cookie File\n# Written by Delta Downloader for one yt-dlp run; deleted when it ends.\n\n"
    "example.com\tFALSE\t/\tTRUE\t1767225600\tsid\tabc123\n"
    ".example.com\tTRUE\t/videos\tFALSE\t0\tpref\ta=b; c\n"
    ".sub.example.org\tTRUE\t/\tFALSE\t20000000000\tlang\t\xC3\xA9t\xC3\xA9\n"
    "example.com\tFALSE\t/\tFALSE\t0\tneg\t\n";

static void test_cookies(void) {
    wchar_t path[MAX_PATH];
    size_t size;
    int skipped = -1;
    work_path(path, L"cookies.txt");
    CHECK(ytdlp_write_cookies(path, SAMPLE_COOKIES, (int)(sizeof(SAMPLE_COOKIES) / sizeof(SAMPLE_COOKIES[0])), &skipped), "cookies: file written");
    unsigned char *text = read_file(path, &size);
    CHECK(text && size == strlen(SAMPLE_TEXT) && !memcmp(text, SAMPLE_TEXT, size), "cookies: Netscape format, host-only and domain rules, UTF-8");
    if (text && strcmp((char *)text, SAMPLE_TEXT)) fprintf(stderr, "  got:\n%s\n", (char *)text);
    free(text);
    CHECK(skipped == 6, "cookies: invalid cookies skipped");
    CHECK(ytdlp_write_cookies(path, NULL, 0, &skipped) && skipped == 0, "cookies: empty list still writes the header");
    CHECK(!ytdlp_write_cookies(L"", SAMPLE_COOKIES, 1, NULL), "cookies: no path");
}

/* ------------------------------------------------------------------ temporary folder */

static int make_junction(const wchar_t *link, const wchar_t *target) {
    wchar_t command[3 * MAX_PATH];
    STARTUPINFOW startup;
    PROCESS_INFORMATION process;
    DWORD code = 1;
    memset(&startup, 0, sizeof(startup));
    startup.cb = sizeof(startup);
    swprintf(command, 3 * MAX_PATH, L"cmd.exe /d /c mklink /J \"%ls\" \"%ls\" >NUL", link, target);
    if (!CreateProcessW(NULL, command, NULL, NULL, FALSE, CREATE_NO_WINDOW, NULL, NULL, &startup, &process)) return 0;
    WaitForSingleObject(process.hProcess, 10000);
    GetExitCodeProcess(process.hProcess, &code);
    CloseHandle(process.hThread);
    CloseHandle(process.hProcess);
    return code == 0;
}
static void test_clear_temp(void) {
    wchar_t job[MAX_PATH], path[MAX_PATH], outside[MAX_PATH], keep[MAX_PATH];
    work_path(job, L"clear\\parts\\job-42");
    make_dirs(job);
    swprintf(path, MAX_PATH, L"%ls\\Clip [abc].f137.mp4.part", job); write_bytes(path, "v", 1);
    swprintf(path, MAX_PATH, L"%ls\\Clip [abc].f140.m4a.ytdl", job); write_bytes(path, "a", 1);
    swprintf(path, MAX_PATH, L"%ls\\locked.part", job); write_bytes(path, "r", 1);
    SetFileAttributesW(path, FILE_ATTRIBUTE_READONLY);
    swprintf(path, MAX_PATH, L"%ls\\fragments", job); make_dirs(path);
    swprintf(path, MAX_PATH, L"%ls\\fragments\\Frag1", job); write_bytes(path, "f", 1);
    work_path(outside, L"clear\\outside");
    make_dirs(outside);
    swprintf(keep, MAX_PATH, L"%ls\\keep.txt", outside);
    write_bytes(keep, "keep", 4);
    swprintf(path, MAX_PATH, L"%ls\\linked", job);
    int junction = make_junction(path, outside);
    CHECK(ytdlp_clear_temp(job) && GetFileAttributesW(job) == INVALID_FILE_ATTRIBUTES, "clear temp: files, read-only files and one folder level removed");
    if (junction) CHECK(file_exists(keep), "clear temp: a link inside is removed, not followed");
    else printf("  (mklink /J unavailable here; link case skipped)\n");
    CHECK(ytdlp_clear_temp(job), "clear temp: already gone counts as done");
    work_path(path, L"clear\\outside");
    CHECK(!ytdlp_clear_temp(path) && file_exists(keep), "clear temp: refuses a folder not named job-*");
    CHECK(!ytdlp_clear_temp(L"parts\\job-1") && !ytdlp_clear_temp(L"") && !ytdlp_clear_temp(NULL), "clear temp: relative or empty paths refused");
}

/* ------------------------------------------------------------------ output parser */

static int parse(YtState *state, const char *line) {
    return ytdlp_parse_line(state, line, strlen(line));
}
static void test_parser(void) {
    YtState s;
    char line[1200];
    ytdlp_state_init(&s);
    CHECK(parse(&s, "[delta-title] \xC3\x9Cn\xC3\xAF" "c\xC3\xB6" "d\xC3\xA9 \xE6\x97\xA5\xE6\x9C\xAC \xF0\x9F\x8E\xAC  ") == YT_LINE_TITLE
        && !wcscmp(s.title, L"\u00dcn\u00efc\u00f6d\u00e9 \u65e5\u672c \U0001F3AC"), "parser: UTF-8 title");
    CHECK(parse(&s, "[delta] downloading|1024|4096|NA|512.5|6") == YT_LINE_PROGRESS && s.bytes == 1024 && s.size == 4096
        && s.speed == 512.5 && s.eta == 6 && !s.size_estimated && !strcmp(s.status, "downloading"), "parser: progress");
    CHECK(parse(&s, "[delta] downloading|2048|NA|8000.0|NA|NA") == YT_LINE_PROGRESS && s.bytes == 2048 && s.size == 8000 && s.size_estimated
        && s.speed < 0 && s.eta < 0, "parser: estimate and NA fields");
    CHECK(parse(&s, "[delta] finished|4096|4096|NA|NA|NA") == YT_LINE_PROGRESS && s.bytes == 4096 && s.size == 4096 && s.downloads_finished == 1,
        "parser: finished download");
    CHECK(parse(&s, "[delta] finished|4096|4096|NA|NA|NA") == YT_LINE_PROGRESS && s.bytes == 4096 && s.downloads_finished == 1, "parser: repeated finish not counted twice");
    CHECK(parse(&s, "[delta] downloading|100|1000|NA|1.5e-05|NA") == YT_LINE_PROGRESS && s.bytes == 4196 && s.size == 5096
        && s.speed > 1.4e-05 && s.speed < 1.6e-05, "parser: the sound download adds to the video");
    CHECK(parse(&s, "[Merger] Merging formats into \"C:\\x.mp4\"") == YT_LINE_MERGING && s.merging, "parser: merging");
    CHECK(parse(&s, "[FixupM3u8] Fixing MPEG-TS in MP4 container") == YT_LINE_MERGING, "parser: fixup step");
    CHECK(parse(&s, "[ExtractAudio] Destination: a.m4a") == YT_LINE_MERGING && parse(&s, "[VideoRemuxer] Remuxing") == YT_LINE_MERGING, "parser: other steps");
    {
        YtState step;
        ytdlp_state_init(&step);
        CHECK(parse(&step, "[delta-step] single\r") == YT_LINE_MERGING && step.merging && !step.joining, "parser: step without merging (MP3, one file)");
        CHECK(parse(&step, "[delta-step] merge") == YT_LINE_MERGING && step.merging && step.joining, "parser: step merging video and sound");
        ytdlp_state_init(&step);
        CHECK(parse(&step, "[Merger] Merging formats into \"C:\\x.mp4\"") == YT_LINE_MERGING && step.joining, "parser: [Merger] joins too");
        ytdlp_state_init(&step);
        CHECK(parse(&step, "[ExtractAudio] Destination: a.mp3") == YT_LINE_MERGING && step.merging && !step.joining, "parser: audio extraction is not a join");
        CHECK(parse(&step, "[delta-step]") == YT_LINE_OTHER, "parser: bare step marker ignored");
    }
    CHECK(parse(&s, "[delta-file] C:\\Videos\\\xC3\x9Cn [abc].mp4\r") == YT_LINE_FILE && !wcscmp(s.file, L"C:\\Videos\\\u00dcn [abc].mp4"), "parser: file");
    CHECK(parse(&s, "ERROR: [youtube] abc: Video unavailable\r") == YT_LINE_ERROR && !wcscmp(s.error, L"[youtube] abc: Video unavailable"), "parser: error");
    CHECK(parse(&s, "ERROR: second") == YT_LINE_ERROR && !wcscmp(s.error, L"second"), "parser: last error kept");
    strcpy(line, "ERROR: ");
    memset(line + 7, 'x', 400);
    line[407] = 0;
    CHECK(parse(&s, line) == YT_LINE_ERROR && wcslen(s.error) == 300, "parser: error cut to 300 characters");
    strcpy(line, "ERROR: ");
    memset(line + 7, 'a', 299);
    strcpy(line + 306, "\xF0\x9F\x8E\xAC tail");
    CHECK(parse(&s, line) == YT_LINE_ERROR && wcslen(s.error) == 299, "parser: cut never splits a surrogate pair");
    CHECK(parse(&s, "ERROR:   ") == YT_LINE_OTHER && wcslen(s.error) == 299, "parser: empty error ignored");
    CHECK(parse(&s, "[download]  50.0% of 10.00MiB at 1.00MiB/s ETA 00:05") == YT_LINE_OTHER, "parser: yt-dlp's own progress ignored");
    CHECK(parse(&s, "[delta] downloading|1|2|3") == YT_LINE_OTHER && parse(&s, "[delta] downloading|1|2|3|4|5|6") == YT_LINE_OTHER, "parser: wrong field count");
    YtState u;
    ytdlp_state_init(&u);
    CHECK(parse(&u, "[delta] downloading|-5|abc|NA|inf|nan") == YT_LINE_PROGRESS && u.downloaded < 0 && u.total < 0 && u.speed < 0 && u.bytes == 0 && u.size == 0,
        "parser: nonsense numbers are unknown");
    CHECK(parse(&u, "[delta] downloading|1e400|NA|NA|NA|NA") == YT_LINE_PROGRESS && u.downloaded < 0, "parser: huge exponent is unknown");
    CHECK(parse(&u, "[delta] downloading|12.5e2|2.5E+3|NA|NA|NA") == YT_LINE_PROGRESS && u.bytes == 1250 && u.size == 2500, "parser: exponents");
    strcpy(line, "[delta-file] C:\\");
    memset(line + 16, 'p', 1100);
    line[1116] = 0;
    CHECK(parse(&u, line) == YT_LINE_OTHER && !u.file[0], "parser: path too long ignored");
    CHECK(parse(&u, "WARNING: [youtube] something") == YT_LINE_OTHER && parse(&u, "") == YT_LINE_OTHER && parse(&u, "[delta-title]") == YT_LINE_OTHER,
        "parser: other lines ignored");
    CHECK(ytdlp_parse_line(&u, "[delta] downloading|5|10|NA|NA|NA|garbage", 33) == YT_LINE_PROGRESS && u.bytes == 5 && u.size == 10, "parser: length is respected");
}

/* ------------------------------------------------------------------ process runner with the stub */

typedef struct {
    int updates, progress, merging, files, errors;
    uint64_t bytes, size;
    wchar_t title[YT_TITLE_LEN];
    volatile LONG cancel_after_progress;
} Watch;
static void on_update(void *context, const YtState *state, int kind) {
    Watch *watch = context;
    ++watch->updates;
    if (kind == YT_LINE_PROGRESS) { ++watch->progress; watch->bytes = state->bytes; watch->size = state->size; }
    if (kind == YT_LINE_MERGING) ++watch->merging;
    if (kind == YT_LINE_FILE) ++watch->files;
    if (kind == YT_LINE_ERROR) ++watch->errors;
    if (kind == YT_LINE_TITLE) wcscpy(watch->title, state->title);
}
static int on_cancel(void *context) {
    Watch *watch = context;
    return watch->cancel_after_progress && watch->progress >= watch->cancel_after_progress;
}
static void use_script(const wchar_t *name, const wchar_t *text) {
    wchar_t path[MAX_PATH];
    swprintf(path, MAX_PATH, L"%ls\\scripts\\%ls.txt", g_work, name);
    write_text(path, text);
    SetEnvironmentVariableW(L"DELTA_STUB_SCRIPT", path);
}
static int run_job(const wchar_t *name, Watch *watch, YtOutcome *outcome, const YtCookie *cookies, int cookie_count, ULONGLONG *elapsed) {
    wchar_t download[MAX_PATH], temp[MAX_PATH];
    swprintf(download, MAX_PATH, L"%ls\\downloads\\%ls", g_work, name);
    swprintf(temp, MAX_PATH, L"%ls\\state\\parts\\%ls", g_work, name);
    make_dirs(download);
    YtJob job = { L"https://video.example/watch?v=abc", download, temp, NULL, NULL, cookies, cookie_count, on_update, on_cancel, watch, 0, 0 };
    ULONGLONG start = GetTickCount64();
    int result = ytdlp_download(&job, outcome);
    if (elapsed) *elapsed = GetTickCount64() - start;
    return result;
}
static int process_gone(const wchar_t *pid_file) {
    size_t size;
    char *text = (char *)read_file(pid_file, &size);
    if (!text) return 0;
    DWORD pid = (DWORD)strtoul(text, NULL, 10);
    free(text);
    HANDLE process = OpenProcess(SYNCHRONIZE, FALSE, pid);
    if (!process) return 1;
    int gone = WaitForSingleObject(process, 5000) == WAIT_OBJECT_0;
    CloseHandle(process);
    return gone;
}
typedef struct { const wchar_t *name; int result; ULONGLONG elapsed; } Parallel;
static DWORD WINAPI parallel_job(void *argument) {
    Parallel *job = argument;
    Watch watch;
    YtOutcome outcome;
    memset(&watch, 0, sizeof(watch));
    job->result = run_job(job->name, &watch, &outcome, NULL, 0, &job->elapsed);
    return 0;
}
static void test_runner(void) {
    wchar_t path[MAX_PATH], expected[MAX_PATH], ffmpeg[MAX_PATH];
    Watch watch;
    YtOutcome outcome;
    ULONGLONG elapsed;
    work_path(path, L"scripts");
    make_dirs(path);
    work_path(ffmpeg, L"tools\\ffmpeg.exe");
    work_path(path, L"tools");
    make_dirs(path);
    write_bytes(ffmpeg, "MZ", 2);
    SetEnvironmentVariableW(L"DELTA_YTDLP", g_stub);
    SetEnvironmentVariableW(L"DELTA_FFMPEG", ffmpeg);
    /* No JavaScript runtime for the runner cases, whatever this PC has installed (the argument lists below assume none). */
    SetEnvironmentVariableW(L"DELTA_DENO", L"C:\\nowhere\\deno.exe");
    SetEnvironmentVariableW(L"DELTA_NODE", L"C:\\nowhere\\node.exe");

    use_script(L"normal",
        L"out [delta-title] Test Vid\u00e9o \u65e5\u672c\n"
        L"out [delta] downloading|0|1000|NA|NA|NA\n"
        L"out [delta] downloading|500|1000|NA|250.0|2\n"
        L"err WARNING: stderr is read too\n"
        L"out [delta] finished|1000|1000|NA|NA|NA\n"
        L"out [delta] downloading|100|300|NA|50.0|4\n"
        L"out [delta] finished|300|300|NA|NA|NA\n"
        L"out [Merger] Merging formats into \"{dir}\\Test Vid\u00e9o [abc].mp4\"\n"
        L"file Test Vid\u00e9o [abc].mp4 1300\n"
        L"out [delta-file] {dir}\\Test Vid\u00e9o [abc].mp4\n"
        L"exit 0\n");
    memset(&watch, 0, sizeof(watch));
    CHECK(run_job(L"normal", &watch, &outcome, NULL, 0, NULL) == YT_DONE && outcome.result == YT_DONE && outcome.exit_code == 0, "run: completed");
    swprintf(expected, MAX_PATH, L"%ls\\downloads\\normal\\Test Vid\u00e9o [abc].mp4", g_work);
    CHECK(!wcscmp(outcome.file, expected) && file_exists(outcome.file), "run: final file from [delta-file] (UTF-8 path)");
    CHECK(!wcscmp(outcome.title, L"Test Vid\u00e9o \u65e5\u672c") && !wcscmp(watch.title, outcome.title), "run: title");
    CHECK(watch.progress == 5 && watch.bytes == 1300 && watch.size == 1300 && watch.merging == 1 && watch.files == 1, "run: progress, merging and file reported");

    use_script(L"error",
        L"out [delta-title] x\nerr ERROR: [generic] first problem\nout WARNING: ignored\n"
        L"err ERROR: [youtube] abc: Sign in to confirm you\u2019re not a bot\nexit 1\n");
    memset(&watch, 0, sizeof(watch));
    CHECK(run_job(L"error", &watch, &outcome, NULL, 0, NULL) == YT_FAILED && outcome.exit_code == 1
        && !wcscmp(outcome.message, L"[youtube] abc: Sign in to confirm you\u2019re not a bot"), "run: last ERROR line is the message");
    use_script(L"code", L"exit 3\n");
    CHECK(run_job(L"code", &watch, &outcome, NULL, 0, NULL) == YT_FAILED && !wcscmp(outcome.message, L"yt-dlp stopped (exit code 3)"), "run: exit code message");
    use_script(L"nofile", L"out [delta] finished|10|10|NA|NA|NA\nexit 0\n");
    CHECK(run_job(L"nofile", &watch, &outcome, NULL, 0, NULL) == YT_FAILED && !wcscmp(outcome.message, L"yt-dlp finished but saved no file."),
        "run: exit 0 without a file is not done");
    use_script(L"missing", L"out [delta-file] {dir}\\never-written.mp4\nexit 0\n");
    CHECK(run_job(L"missing", &watch, &outcome, NULL, 0, NULL) == YT_FAILED && !wcscmp(outcome.message, L"yt-dlp finished but saved no file."),
        "run: reported file must exist");

    /* cancel: the job object takes the grandchild with it */
    use_script(L"cancel", L"spawn {temp}\\child.pid\nout [delta] downloading|1|100|NA|NA|NA\nhang\n");
    memset(&watch, 0, sizeof(watch));
    watch.cancel_after_progress = 1;
    CHECK(run_job(L"cancel", &watch, &outcome, NULL, 0, &elapsed) == YT_CANCELLED && elapsed < 5000, "run: cancel terminates the job object");
    swprintf(path, MAX_PATH, L"%ls\\state\\parts\\cancel\\child.pid", g_work);
    CHECK(file_exists(path) && process_gone(path), "run: process started by yt-dlp ended with it");

    /* a process yt-dlp left behind holds the pipe open: ended about a second after yt-dlp exits */
    use_script(L"straggler", L"spawnpipe {temp}\\straggler.pid\nfile s.mp4 3\nout [delta-file] {dir}\\s.mp4\nexit 0\n");
    memset(&watch, 0, sizeof(watch));
    CHECK(run_job(L"straggler", &watch, &outcome, NULL, 0, &elapsed) == YT_DONE && elapsed >= 900 && elapsed < 4000,
        "run: leftover process holding the pipe is ended after about a second");
    swprintf(path, MAX_PATH, L"%ls\\state\\parts\\straggler\\straggler.pid", g_work);
    CHECK(file_exists(path) && process_gone(path), "run: leftover process ended");

    /* arguments as the child's C runtime reads them, cookies file seen by the child and removed after */
    use_script(L"args", L"args {temp}\\args.bin\ncookies {temp}\\seen-cookies.txt\nexit 0\n");
    wchar_t download[MAX_PATH], temp[MAX_PATH], cookies_path[MAX_PATH];
    swprintf(download, MAX_PATH, L"%ls\\downloads\\args with \"spaces\" \u00e9\\", g_work);
    swprintf(temp, MAX_PATH, L"%ls\\state\\parts\\job 9\\", g_work);
    make_dirs(download);
    YtJob job = { L"https://ex.example/watch?v=a&list=b\"q\" z", download, temp, L"https://page.example/\u00e9", L"Agent \"quoted\" \\ end\\",
        SAMPLE_COOKIES, 3, on_update, on_cancel, &watch, 0, 0 };
    memset(&watch, 0, sizeof(watch));
    ytdlp_download(&job, &outcome);
    swprintf(cookies_path, MAX_PATH, L"%lscookies.txt", temp);
    YtArgs args = { job.url, download, temp, ffmpeg, job.referrer, job.user_agent, cookies_path, NULL, 0, 0 };
    YtArgv argv;
    CHECK(ytdlp_arguments(&args, &argv), "args: expected list built");
    swprintf(path, MAX_PATH, L"%lsargs.bin", temp);
    size_t size;
    wchar_t *dump = (wchar_t *)read_file(path, &size);
    int same = dump != NULL, index = 0;
    for (size_t at = 0; same && at < size / sizeof(wchar_t); ++index) {
        if (index >= argv.count || wcscmp(dump + at, argv.argv[index])) {
            fwprintf(stderr, L"  child argument %d: [%ls]\n", index, dump + at);
            same = 0;
            break;
        }
        at += wcslen(dump + at) + 1;
    }
    CHECK(same && index == argv.count, "args: the child receives exactly the built arguments");
    {
        /* an MP3 job hands yt-dlp the extraction options (ffmpeg from DELTA_FFMPEG) */
        wchar_t mp3_temp[MAX_PATH], mp3_args[MAX_PATH];
        swprintf(mp3_temp, MAX_PATH, L"%ls\\state\\parts\\mp3 job\\", g_work);
        use_script(L"mp3-args", L"args {temp}\\args.bin\nexit 0\n");
        YtJob audio = { L"https://ex.example/watch?v=m", download, mp3_temp, NULL, NULL, NULL, 0, on_update, on_cancel, &watch, 720, 1 };
        memset(&watch, 0, sizeof(watch));
        ytdlp_download(&audio, &outcome);
        swprintf(mp3_args, MAX_PATH, L"%lsargs.bin", mp3_temp);
        size_t mp3_size;
        wchar_t *mp3_dump = (wchar_t *)read_file(mp3_args, &mp3_size);
        int extract = 0, mp3_format = 0, audio_only = 0, thumbnail = 0, sorted = 0;
        for (size_t at = 0; mp3_dump && at < mp3_size / sizeof(wchar_t); at += wcslen(mp3_dump + at) + 1) {
            const wchar_t *arg = mp3_dump + at;
            extract |= !wcscmp(arg, L"-x");
            mp3_format |= !wcscmp(arg, L"mp3");
            audio_only |= !wcscmp(arg, L"ba/b");
            thumbnail |= !wcscmp(arg, L"--embed-thumbnail");
            sorted |= !wcscmp(arg, L"-S");
        }
        CHECK(mp3_dump && extract && mp3_format && audio_only && thumbnail && !sorted, "args: an MP3 job asks yt-dlp for the sound as an MP3");
        free(mp3_dump);
    }
    free(dump);
    swprintf(path, MAX_PATH, L"%lsseen-cookies.txt", temp);
    unsigned char *seen = read_file(path, &size);
    const char *first = "# Netscape HTTP Cookie File\n";
    CHECK(seen && !memcmp(seen, first, strlen(first)) && strstr((char *)seen, "\tsid\tabc123\n") && strstr((char *)seen, "lang\t\xC3\xA9t\xC3\xA9"),
        "cookies: the child read the cookies file");
    free(seen);
    CHECK(!file_exists(cookies_path), "cookies: file deleted after the run");

    /* CR-only lines, an over-long line, a flood, and a last line without a line end */
    use_script(L"flood",
        L"raw [delta-title] cr title\\r[delta] downloading|5|10|NA|NA|NA\\r\n"
        L"long 40000\nflood 3000\nfile flood.mp4 10\nraw [delta-file] {dir}\\\\flood.mp4\nexit 0\n");
    memset(&watch, 0, sizeof(watch));
    CHECK(run_job(L"flood", &watch, &outcome, NULL, 0, NULL) == YT_DONE && !wcscmp(watch.title, L"cr title") && watch.progress == 3001,
        "run: CR line ends, long line, 3000 lines, unterminated last line");

    use_script(L"closed", L"close\nsleep 300\nexit 7\n");
    CHECK(run_job(L"closed", &watch, &outcome, NULL, 0, NULL) == YT_FAILED && outcome.exit_code == 7, "run: output closed before the process ended");

    /* four jobs at once: each finishes on its own schedule */
    use_script(L"parallel", L"sleep 300\nfile c.mp4 5\nout [delta-file] {dir}\\c.mp4\nexit 0\n");
    Parallel jobs[4] = { { L"p1", -1, 0 }, { L"p2", -1, 0 }, { L"p3", -1, 0 }, { L"p4", -1, 0 } };
    HANDLE threads[4];
    for (int i = 0; i < 4; ++i) threads[i] = CreateThread(NULL, 0, parallel_job, &jobs[i], 0, NULL);
    WaitForMultipleObjects(4, threads, TRUE, 30000);
    int parallel_ok = 1;
    for (int i = 0; i < 4; ++i) {
        CloseHandle(threads[i]);
        if (jobs[i].result != YT_DONE || jobs[i].elapsed > 5000) parallel_ok = 0;
    }
    CHECK(parallel_ok, "run: four parallel jobs complete");

    /* timeout and start failures through ytdlp_run itself */
    use_script(L"hang", L"hang\n");
    DWORD code;
    wchar_t error[YT_MESSAGE_LEN];
    YtRunOptions run = { g_stub, NULL, 0, NULL, NULL, NULL, NULL, 500 };
    ULONGLONG start = GetTickCount64();
    CHECK(ytdlp_run(&run, &code, error, YT_MESSAGE_LEN) == YT_RUN_TIMEOUT && GetTickCount64() - start < 4000, "runner: timeout");
    run.program = L"C:\\Windows\\System32\\cmd.bat";
    CHECK(ytdlp_run(&run, &code, error, YT_MESSAGE_LEN) == YT_RUN_FAILED && error[0], "runner: only .exe programs");
    run.program = L"C:\\nowhere\\yt-dlp.exe";
    CHECK(ytdlp_run(&run, &code, error, YT_MESSAGE_LEN) == YT_RUN_FAILED && wcsstr(error, L"Could not start yt-dlp"), "runner: missing program");

    SetEnvironmentVariableW(L"DELTA_YTDLP", L"C:\\nowhere\\yt-dlp.exe");
    CHECK(run_job(L"tool", &watch, &outcome, NULL, 0, NULL) == YT_NEEDS_TOOL && wcsstr(outcome.message, L"winget install yt-dlp.yt-dlp")
        && !wcsstr(outcome.message, L"FFmpeg"), "needs tool: yt-dlp missing");
    SetEnvironmentVariableW(L"DELTA_FFMPEG", L"C:\\nowhere\\ffmpeg.exe");
    CHECK(run_job(L"tool", &watch, &outcome, NULL, 0, NULL) == YT_NEEDS_TOOL && wcsstr(outcome.message, L"Gyan.FFmpeg"), "needs tool: both missing");
    {
        /* an MP3 needs ffmpeg as well: refused before yt-dlp starts, with the install command */
        wchar_t download[MAX_PATH], temp[MAX_PATH];
        swprintf(download, MAX_PATH, L"%ls\\downloads\\mp3-tool", g_work);
        swprintf(temp, MAX_PATH, L"%ls\\state\\parts\\mp3-tool", g_work);
        make_dirs(download);
        SetEnvironmentVariableW(L"DELTA_YTDLP", g_stub);
        use_script(L"mp3-tool", L"spawn {temp}\\should-not-run.pid\nexit 0\n");
        YtJob audio = { L"https://video.example/watch?v=abc", download, temp, NULL, NULL, NULL, 0, on_update, on_cancel, &watch, 0, 1 };
        memset(&watch, 0, sizeof(watch));
        CHECK(ytdlp_download(&audio, &outcome) == YT_NEEDS_TOOL && !wcscmp(outcome.message, YT_MP3_NEEDS_FFMPEG), "needs tool: MP3 without ffmpeg");
        swprintf(download, MAX_PATH, L"%ls\\should-not-run.pid", temp);
        CHECK(!file_exists(download), "needs tool: yt-dlp not started for an MP3 without ffmpeg");
    }
    SetEnvironmentVariableW(L"DELTA_STUB_SCRIPT", NULL);
}

/* ------------------------------------------------------------------ JavaScript runtime (YouTube) */

static void test_js_runtime(void) {
    CHECK(ytdlp_is_youtube(L"https://www.youtube.com/watch?v=LD4bcdqw32Y&t=560s"), "youtube: www.youtube.com");
    CHECK(ytdlp_is_youtube(L"https://youtu.be/jNQXAC9IVRw"), "youtube: youtu.be");
    CHECK(ytdlp_is_youtube(L"https://music.youtube.com/watch?v=x") && ytdlp_is_youtube(L"https://m.youtube.com/watch?v=x"), "youtube: subdomains");
    CHECK(ytdlp_is_youtube(L"https://www.youtube-nocookie.com/embed/x") && ytdlp_is_youtube(L"https://YouTube.COM:443/watch?v=x"), "youtube: nocookie host, case and port");
    CHECK(!ytdlp_is_youtube(L"https://notyoutube.com/watch") && !ytdlp_is_youtube(L"https://youtube.com.evil.example/") && !ytdlp_is_youtube(L"https://vimeo.com/1"),
          "youtube: look-alike and other hosts are not YouTube");
    CHECK(!ytdlp_is_youtube(L"https://youtube.com@evil.example/") && ytdlp_is_youtube(L"https://user@www.youtube.com/watch"), "youtube: the host after a user name counts");
    CHECK(!ytdlp_is_youtube(NULL) && !ytdlp_is_youtube(L"youtube.com/watch"), "youtube: no scheme or no link");

    YtArgv argv;
    YtArgs args = { L"https://www.youtube.com/watch?v=x", L"D:\\Videos", L"C:\\State\\parts\\job-7", NULL, NULL, NULL, L"C:\\cookies.txt",
        L"node:C:\\Program Files\\nodejs\\node.exe", 0, 0 };
    int ok = ytdlp_arguments(&args, &argv);
    int at = -1;
    for (int i = 0; ok && i + 1 < argv.count; ++i) if (!wcscmp(argv.argv[i], L"--js-runtimes")) at = i;
    CHECK(ok && at >= 0 && !wcscmp(argv.argv[at + 1], L"node:C:\\Program Files\\nodejs\\node.exe") && at + 3 < argv.count
          && !wcscmp(argv.argv[argv.count - 2], L"--"), "arguments: --js-runtimes with its value, before the -- and the link");
    args.js_runtime = NULL;
    ok = ytdlp_arguments(&args, &argv);
    int none = 1;
    for (int i = 0; ok && i < argv.count; ++i) if (!wcscmp(argv.argv[i], L"--js-runtimes")) none = 0;
    CHECK(ok && none, "arguments: no runtime, no --js-runtimes");

    wchar_t root[MAX_PATH], node[MAX_PATH], deno[MAX_PATH], runtime[YT_PATH_LEN + 8], found[YT_PATH_LEN];
    work_path(root, L"runtime");
    swprintf(node, MAX_PATH, L"%ls\\nodejs\\node.exe", root);
    swprintf(deno, MAX_PATH, L"%ls\\deno\\deno.exe", root);
    touch(node);
    touch(deno);
    SetEnvironmentVariableW(L"DELTA_NODE", node);
    SetEnvironmentVariableW(L"DELTA_DENO", L"C:\\nowhere\\deno.exe");
    CHECK(ytdlp_find(YT_TOOL_NODE, found, YT_PATH_LEN) && !_wcsicmp(found, node), "lookup: DELTA_NODE override finds node.exe");
    CHECK(ytdlp_js_runtime(runtime, YT_PATH_LEN + 8) && !wcsncmp(runtime, L"node:", 5) && !_wcsicmp(runtime + 5, node), "runtime: node:<path> when only Node.js is there");
    SetEnvironmentVariableW(L"DELTA_DENO", deno);
    CHECK(ytdlp_js_runtime(runtime, YT_PATH_LEN + 8) && !wcsncmp(runtime, L"deno:", 5) && !_wcsicmp(runtime + 5, deno), "runtime: Deno preferred when both are there");
    SetEnvironmentVariableW(L"DELTA_NODE", L"C:\\nowhere\\node.exe");
    SetEnvironmentVariableW(L"DELTA_DENO", L"C:\\nowhere\\deno.exe");
    CHECK(!ytdlp_js_runtime(runtime, YT_PATH_LEN + 8) && runtime[0] == 0, "runtime: none found gives an empty value");
    CHECK(!ytdlp_find(99, found, YT_PATH_LEN) && !ytdlp_find(-1, found, YT_PATH_LEN), "lookup: unknown tool refused");
    SetEnvironmentVariableW(L"DELTA_NODE", NULL);
    SetEnvironmentVariableW(L"DELTA_DENO", NULL);
}

int wmain(int argc, wchar_t **argv) {
    const wchar_t *work = NULL;
    for (int i = 1; i < argc; ++i) {
        if (!wcscmp(argv[i], L"--write-cookies") && i + 1 < argc) {
            int skipped;
            return ytdlp_write_cookies(argv[i + 1], SAMPLE_COOKIES, (int)(sizeof(SAMPLE_COOKIES) / sizeof(SAMPLE_COOKIES[0])), &skipped) ? 0 : 1;
        }
        if (!wcscmp(argv[i], L"--work") && i + 1 < argc) work = argv[++i];
    }
    GetModuleFileNameW(NULL, g_stub, MAX_PATH);
    wchar_t *slash = wcsrchr(g_stub, L'\\');
    if (slash) wcscpy(slash + 1, L"ytdlp-stub.exe");
    if (!file_exists(g_stub)) { fwprintf(stderr, L"Missing %ls\n", g_stub); return 2; }
    if (work) GetFullPathNameW(work, MAX_PATH, g_work, NULL);
    else {
        wchar_t root[MAX_PATH];
        SYSTEMTIME now;
        GetModuleFileNameW(NULL, root, MAX_PATH);
        for (int up = 0; up < 3; ++up) { wchar_t *cut = wcsrchr(root, L'\\'); if (cut) *cut = 0; }
        GetLocalTime(&now);
        swprintf(g_work, MAX_PATH, L"%ls\\tests\\runs\\grab-media-ytdlp-%04d%02d%02d-%02d%02d%02d-%lu", root, now.wYear, now.wMonth, now.wDay,
            now.wHour, now.wMinute, now.wSecond, (unsigned long)GetCurrentProcessId());
    }
    if (!make_dirs(g_work)) { fwprintf(stderr, L"Could not create %ls\n", g_work); return 2; }
    wchar_t previous[MAX_PATH];
    GetCurrentDirectoryW(MAX_PATH, previous);
    SetCurrentDirectoryW(g_work);
    save_environment();
    static const struct { const char *name; void (*run)(void); } sections[] = {
        { "quoting", test_quoting }, { "arguments", test_arguments }, { "js runtime", test_js_runtime }, { "lookup", test_lookup }, { "version", test_version },
        { "cookies", test_cookies }, { "clear", test_clear_temp }, { "parser", test_parser }, { "runner", test_runner },
    };
    for (size_t i = 0; i < sizeof(sections) / sizeof(sections[0]); ++i) {
        ULONGLONG start = GetTickCount64();
        sections[i].run();
        printf("  %-10s %6llu ms\n", sections[i].name, (unsigned long long)(GetTickCount64() - start));
    }
    restore_environment();
    SetCurrentDirectoryW(previous);
    printf("ytdlp-test: %d checks, %d failed\n", checks, failures);
    if (!failures) delete_tree(g_work);
    else fwprintf(stderr, L"work files kept in %ls\n", g_work);
    return failures ? 1 : 0;
}
