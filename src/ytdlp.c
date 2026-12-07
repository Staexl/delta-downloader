/* Page videos through yt-dlp: lookup, arguments, cookies file, process runner, output parser. See ytdlp.h. */
#include "ytdlp.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <wchar.h>
#include <wctype.h>

#define VERSION_TIMEOUT 20000
#define VERSION_CACHE 4
#define MAX_FOLDERS 4096
#define READ_BUFFER 65536

static void copy_text(wchar_t *dst, size_t capacity, const wchar_t *src) {
    if (!dst || !capacity) return;
    size_t i = 0;
    if (src) for (; i + 1 < capacity && src[i]; ++i) dst[i] = src[i];
    dst[i] = 0;
}
static void windows_message(wchar_t *out, size_t count, const wchar_t *action, DWORD code) {
    wchar_t detail[256] = L"";
    if (!out || !count) return;
    FormatMessageW(FORMAT_MESSAGE_FROM_SYSTEM | FORMAT_MESSAGE_IGNORE_INSERTS, NULL, code, 0, detail, 256, NULL);
    for (size_t i = wcslen(detail); i && iswspace(detail[i - 1]); --i) detail[i - 1] = 0;
    swprintf(out, count, L"%ls (Windows error %lu)%ls%ls", action, (unsigned long)code, detail[0] ? L": " : L"", detail);
}
static int has_text(const wchar_t *text) { return text && text[0]; }
static int absolute_path(const wchar_t *path) {
    return (((path[0] >= L'A' && path[0] <= L'Z') || (path[0] >= L'a' && path[0] <= L'z')) && path[1] == L':' && (path[2] == L'\\' || path[2] == L'/'))
        || (path[0] == L'\\' && path[1] == L'\\');
}
static int make_directory(const wchar_t *path) {
    wchar_t temp[YT_PATH_LEN];
    size_t n = wcslen(path), first = 3;
    if (!n || n >= YT_PATH_LEN) return 0;
    copy_text(temp, YT_PATH_LEN, path);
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

/* ------------------------------------------------------------------ lookup */

/* 1 when path names an existing file. Follows links: WinGet\Links holds symbolic links. */
static int file_present(const wchar_t *path, BY_HANDLE_FILE_INFORMATION *info) {
    HANDLE file = CreateFileW(path, FILE_READ_ATTRIBUTES, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, NULL,
        OPEN_EXISTING, FILE_FLAG_BACKUP_SEMANTICS, NULL);
    if (file == INVALID_HANDLE_VALUE) return 0;
    BY_HANDLE_FILE_INFORMATION data;
    int ok = GetFileInformationByHandle(file, &data) && !(data.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY);
    CloseHandle(file);
    if (ok && info) *info = data;
    return ok;
}
static int try_file(const wchar_t *folder, const wchar_t *name, wchar_t *out, size_t count) {
    wchar_t candidate[YT_PATH_LEN];
    size_t n = wcslen(folder);
    int written = swprintf(candidate, YT_PATH_LEN, L"%ls%ls%ls", folder, n && folder[n - 1] != L'\\' && folder[n - 1] != L'/' ? L"\\" : L"", name);
    if (written <= 0 || written >= YT_PATH_LEN || !file_present(candidate, NULL)) return 0;
    DWORD length = GetFullPathNameW(candidate, (DWORD)(count > YT_PATH_LEN ? YT_PATH_LEN : count), out, NULL);
    if (!length || length >= count) { out[0] = 0; return 0; }
    return 1;
}
static int search_path(const wchar_t *name, wchar_t *out, size_t count) {
    DWORD size = GetEnvironmentVariableW(L"PATH", NULL, 0);
    if (!size) return 0;
    wchar_t *value = malloc((size_t)size * sizeof(wchar_t));
    if (!value) return 0;
    DWORD got = GetEnvironmentVariableW(L"PATH", value, size);
    int found = 0;
    if (got && got < size) {
        for (wchar_t *entry = value; entry && !found; ) {
            wchar_t *next = wcschr(entry, L';');
            if (next) *next++ = 0;
            while (*entry == L' ' || *entry == L'\t') ++entry;
            size_t length = wcslen(entry);
            while (length && (entry[length - 1] == L' ' || entry[length - 1] == L'\t')) entry[--length] = 0;
            if (length >= 2 && entry[0] == L'"' && entry[length - 1] == L'"') { entry[length - 1] = 0; ++entry; }
            /* Relative entries would depend on the current folder: never used. */
            if (*entry && absolute_path(entry)) found = try_file(entry, name, out, count);
            entry = next;
        }
    }
    free(value);
    return found;
}
static int compare_names(const void *a, const void *b) {
    return _wcsicmp(*(const wchar_t *const *)a, *(const wchar_t *const *)b);
}
static wchar_t **list_folders(const wchar_t *folder, int *count) {
    wchar_t pattern[YT_PATH_LEN];
    WIN32_FIND_DATAW data;
    wchar_t **names = NULL;
    int used = 0, capacity = 0;
    *count = 0;
    if (swprintf(pattern, YT_PATH_LEN, L"%ls\\*", folder) <= 0) return NULL;
    HANDLE find = FindFirstFileExW(pattern, FindExInfoBasic, &data, FindExSearchLimitToDirectories, NULL, 0);
    if (find == INVALID_HANDLE_VALUE) return NULL;
    do {
        if (!(data.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) || !wcscmp(data.cFileName, L".") || !wcscmp(data.cFileName, L"..")) continue;
        if (used == capacity) {
            int next = capacity ? capacity * 2 : 32;
            wchar_t **grown = realloc(names, (size_t)next * sizeof(*names));
            if (!grown) break;
            names = grown;
            capacity = next;
        }
        if (!(names[used] = _wcsdup(data.cFileName))) break;
        ++used;
    } while (used < MAX_FOLDERS && FindNextFileW(find, &data));
    FindClose(find);
    if (used) qsort(names, (size_t)used, sizeof(*names), compare_names);
    *count = used;
    return names;
}
static void free_folders(wchar_t **names, int count) {
    for (int i = 0; i < count; ++i) free(names[i]);
    free(names);
}
/* Packages\*\name, and with bin also Packages\*\*\bin\name. */
static int search_packages(const wchar_t *packages, const wchar_t *name, int bin, wchar_t *out, size_t count) {
    wchar_t folder[YT_PATH_LEN];
    int packages_count, found = 0;
    wchar_t **list = list_folders(packages, &packages_count);
    for (int i = 0; i < packages_count && !found; ++i)
        found = swprintf(folder, YT_PATH_LEN, L"%ls\\%ls", packages, list[i]) > 0 && try_file(folder, name, out, count);
    for (int i = 0; bin && i < packages_count && !found; ++i) {
        int inner_count;
        if (swprintf(folder, YT_PATH_LEN, L"%ls\\%ls", packages, list[i]) <= 0) continue;
        wchar_t **inner = list_folders(folder, &inner_count);
        for (int j = 0; j < inner_count && !found; ++j) {
            wchar_t nested[YT_PATH_LEN];
            found = swprintf(nested, YT_PATH_LEN, L"%ls\\%ls\\%ls\\bin", packages, list[i], inner[j]) > 0 && try_file(nested, name, out, count);
        }
        free_folders(inner, inner_count);
    }
    free_folders(list, packages_count);
    return found;
}
int ytdlp_find(int tool, wchar_t *path, size_t count) {
    static const wchar_t *const names[] = { L"yt-dlp.exe", L"ffmpeg.exe", L"deno.exe", L"node.exe" };
    static const wchar_t *const overrides[] = { L"DELTA_YTDLP", L"DELTA_FFMPEG", L"DELTA_DENO", L"DELTA_NODE" };
    if (tool < YT_TOOL_YTDLP || tool > YT_TOOL_NODE) return 0;
    const wchar_t *name = names[tool], *override = overrides[tool];
    wchar_t value[YT_PATH_LEN], folder[YT_PATH_LEN];
    if (!path || !count) return 0;
    path[0] = 0;
    DWORD n = GetEnvironmentVariableW(override, value, YT_PATH_LEN);
    if (n >= YT_PATH_LEN) return 0;
    if (n) {
        if (!file_present(value, NULL)) return 0;
        DWORD length = GetFullPathNameW(value, (DWORD)(count > YT_PATH_LEN ? YT_PATH_LEN : count), path, NULL);
        if (!length || length >= count) { path[0] = 0; return 0; }
        return 1;
    }
    if (search_path(name, path, count)) return 1;
    n = GetEnvironmentVariableW(L"LOCALAPPDATA", value, YT_PATH_LEN);
    if (!n || n >= YT_PATH_LEN || !absolute_path(value)) return 0;
    if (swprintf(folder, YT_PATH_LEN, L"%ls\\Microsoft\\WinGet\\Links", value) > 0 && try_file(folder, name, path, count)) return 1;
    return swprintf(folder, YT_PATH_LEN, L"%ls\\Microsoft\\WinGet\\Packages", value) > 0
        && search_packages(folder, name, tool == YT_TOOL_FFMPEG, path, count);
}
int ytdlp_js_runtime(wchar_t *out, size_t count) {
    wchar_t path[YT_PATH_LEN];
    if (!out || !count) return 0;
    out[0] = 0;
    /* Deno is yt-dlp's default runtime; Node.js (often already installed) works when named. */
    if (ytdlp_find(YT_TOOL_DENO, path, YT_PATH_LEN)) return swprintf(out, count, L"deno:%ls", path) > 0;
    if (ytdlp_find(YT_TOOL_NODE, path, YT_PATH_LEN)) return swprintf(out, count, L"node:%ls", path) > 0;
    return 0;
}
int ytdlp_is_youtube(const wchar_t *url) {
    const wchar_t *start = url ? wcsstr(url, L"://") : NULL;
    if (!start) return 0;
    start += 3;
    size_t length = wcscspn(start, L"/?#:");
    const wchar_t *at = wmemchr(start, L'@', length);
    if (at) { length -= (size_t)(at + 1 - start); start = at + 1; }
    static const wchar_t *const hosts[] = { L"youtube.com", L"youtu.be", L"youtube-nocookie.com" };
    for (size_t i = 0; i < sizeof(hosts) / sizeof(hosts[0]); ++i) {
        size_t n = wcslen(hosts[i]);
        if (length == n && !_wcsnicmp(start, hosts[i], n)) return 1;
        if (length > n && start[length - n - 1] == L'.' && !_wcsnicmp(start + length - n, hosts[i], n)) return 1;
    }
    return 0;
}

typedef struct {
    wchar_t path[YT_PATH_LEN];
    DWORD size_high, size_low;
    FILETIME written;
    wchar_t version[YT_VERSION_LEN];
} CachedVersion;
static SRWLOCK g_cache_lock = SRWLOCK_INIT;
static CachedVersion g_cache[VERSION_CACHE];
static int g_cache_next;

static int cache_matches(const CachedVersion *entry, const wchar_t *path, const BY_HANDLE_FILE_INFORMATION *info) {
    return entry->version[0] && !_wcsicmp(entry->path, path) && entry->size_high == info->nFileSizeHigh
        && entry->size_low == info->nFileSizeLow && !CompareFileTime(&entry->written, &info->ftLastWriteTime);
}
static int cached_version(const wchar_t *path, const BY_HANDLE_FILE_INFORMATION *info, wchar_t *version, size_t count) {
    int found = 0;
    AcquireSRWLockShared(&g_cache_lock);
    for (int i = 0; i < VERSION_CACHE && !found; ++i) if (cache_matches(&g_cache[i], path, info)) {
        copy_text(version, count, g_cache[i].version);
        found = 1;
    }
    ReleaseSRWLockShared(&g_cache_lock);
    return found;
}
typedef struct { char text[YT_VERSION_LEN]; int have; } VersionLine;
static void version_line(void *context, const char *line, size_t length) {
    VersionLine *version = context;
    while (length && (line[length - 1] == ' ' || line[length - 1] == '\t')) --length;
    while (length && (*line == ' ' || *line == '\t')) { ++line; --length; }
    if (version->have || !length || length >= YT_VERSION_LEN) return;
    for (size_t i = 0; i < length; ++i) {
        char c = line[i];
        if (!((c >= '0' && c <= '9') || (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || c == '.' || c == '-' || c == '+' || c == '_')) return;
    }
    memcpy(version->text, line, length);
    version->text[length] = 0;
    version->have = 1;
}
int ytdlp_version(const wchar_t *path, wchar_t *version, size_t count) {
    BY_HANDLE_FILE_INFORMATION info;
    wchar_t text[YT_VERSION_LEN], error[YT_MESSAGE_LEN];
    if (version && count) version[0] = 0;
    if (!path || !version || !count || wcslen(path) >= YT_PATH_LEN || !file_present(path, &info)) return 0;
    if (cached_version(path, &info, version, count)) return 1;
    const wchar_t *argv[] = { L"--version" };
    VersionLine line;
    memset(&line, 0, sizeof(line));
    YtRunOptions options = { path, argv, 1, NULL, version_line, NULL, &line, VERSION_TIMEOUT };
    DWORD exit_code = 1;
    if (ytdlp_run(&options, &exit_code, error, YT_MESSAGE_LEN) != YT_RUN_EXITED || exit_code || !line.have) return 0;
    MultiByteToWideChar(CP_UTF8, 0, line.text, -1, text, YT_VERSION_LEN);
    AcquireSRWLockExclusive(&g_cache_lock);
    int slot = -1;
    for (int i = 0; i < VERSION_CACHE && slot < 0; ++i) if (!_wcsicmp(g_cache[i].path, path)) slot = i;
    if (slot < 0) {
        slot = g_cache_next;
        g_cache_next = (g_cache_next + 1) % VERSION_CACHE;
    }
    copy_text(g_cache[slot].path, YT_PATH_LEN, path);
    g_cache[slot].size_high = info.nFileSizeHigh;
    g_cache[slot].size_low = info.nFileSizeLow;
    g_cache[slot].written = info.ftLastWriteTime;
    copy_text(g_cache[slot].version, YT_VERSION_LEN, text);
    ReleaseSRWLockExclusive(&g_cache_lock);
    copy_text(version, count, text);
    return 1;
}
void ytdlp_tools(YtTools *tools, int with_version) {
    BY_HANDLE_FILE_INFORMATION info;
    if (!tools) return;
    memset(tools, 0, sizeof(*tools));
    tools->ytdlp_found = ytdlp_find(YT_TOOL_YTDLP, tools->ytdlp_path, YT_PATH_LEN);
    tools->ffmpeg_found = ytdlp_find(YT_TOOL_FFMPEG, tools->ffmpeg_path, YT_PATH_LEN);
    if (!tools->ytdlp_found) return;
    if (with_version) ytdlp_version(tools->ytdlp_path, tools->ytdlp_version, YT_VERSION_LEN);
    else if (file_present(tools->ytdlp_path, &info)) cached_version(tools->ytdlp_path, &info, tools->ytdlp_version, YT_VERSION_LEN);
}
void ytdlp_install_hint(int ffmpeg_missing, wchar_t *out, size_t count) {
    copy_text(out, count, ffmpeg_missing ? L"Install yt-dlp: winget install yt-dlp.yt-dlp (and ffmpeg: winget install Gyan.FFmpeg)"
        : L"Install yt-dlp: winget install yt-dlp.yt-dlp");
}

/* ------------------------------------------------------------------ arguments */

static int add(YtArgv *out, const wchar_t *argument) {
    if (out->count >= YT_MAX_ARGS) return 0;
    out->argv[out->count++] = argument;
    return 1;
}
int ytdlp_arguments(const YtArgs *args, YtArgv *out) {
    static const wchar_t *const head[] = { L"--ignore-config", L"--no-playlist", L"--newline", L"--no-colors", L"--encoding", L"utf-8",
        L"--progress", L"--no-simulate", L"--continue", L"--no-mtime", L"--windows-filenames", L"--trim-filenames", L"160" };
    if (!out) return 0;
    memset(out, 0, sizeof(*out));
    if (!args || !has_text(args->url) || wcslen(args->url) >= YT_URL_LEN || !has_text(args->download_dir) || wcslen(args->download_dir) >= YT_PATH_LEN
        || !has_text(args->temp_dir) || wcslen(args->temp_dir) >= YT_PATH_LEN || args->max_height < 0 || args->max_height > 99999) return 0;
    int ffmpeg = has_text(args->ffmpeg_path);
    /* yt-dlp needs ffmpeg to turn the sound into an MP3. */
    if (args->audio_mp3 && !ffmpeg) return 0;
    if (ffmpeg) {
        if (wcslen(args->ffmpeg_path) >= YT_PATH_LEN) return 0;
        copy_text(out->ffmpeg_dir, YT_PATH_LEN, args->ffmpeg_path);
        wchar_t *slash = wcsrchr(out->ffmpeg_dir, L'\\'), *other = wcsrchr(out->ffmpeg_dir, L'/');
        if (other && (!slash || other > slash)) slash = other;
        if (slash && slash > out->ffmpeg_dir) *slash = 0;
    }
    swprintf(out->temp, YT_PATH_LEN + 8, L"temp:%ls", args->temp_dir);
    int ok = 1;
    for (size_t i = 0; i < sizeof(head) / sizeof(head[0]); ++i) ok = ok && add(out, head[i]);
    if (args->audio_mp3) {
        /* The best sound alone (or the best whole file when a site has no separate sound), turned into a
           best-quality VBR MP3 that carries the title, artist and date and the cover picture as JPEG. */
        ok = ok && add(out, L"-f") && add(out, L"ba/b") && add(out, L"-x") && add(out, L"--audio-format") && add(out, L"mp3")
            && add(out, L"--audio-quality") && add(out, L"0") && add(out, L"--embed-metadata") && add(out, L"--embed-thumbnail")
            && add(out, L"--convert-thumbnails") && add(out, L"jpg") && add(out, L"--ffmpeg-location") && add(out, out->ffmpeg_dir);
    } else {
        /* res:N makes yt-dlp take the best format no taller than N, or the smallest one when every format is taller. */
        if (args->max_height > 0) swprintf(out->sort, sizeof(out->sort) / sizeof(out->sort[0]), L"res:%d,fps,ext:mp4:m4a", args->max_height);
        else copy_text(out->sort, sizeof(out->sort) / sizeof(out->sort[0]), L"res,fps,ext:mp4:m4a");
        ok = ok && add(out, L"-f") && add(out, ffmpeg ? L"bv*+ba/b" : L"b") && add(out, L"-S") && add(out, out->sort);
        if (ffmpeg) ok = ok && add(out, L"--merge-output-format") && add(out, L"mp4/mkv") && add(out, L"--ffmpeg-location") && add(out, out->ffmpeg_dir);
    }
    ok = ok && add(out, L"-P") && add(out, args->download_dir) && add(out, L"-P") && add(out, out->temp)
        && add(out, L"-o") && add(out, L"%(title).150B [%(id)s].%(ext)s")
        && add(out, L"--progress-template")
        && add(out, L"download:[delta] %(progress.status)s|%(progress.downloaded_bytes)s|%(progress.total_bytes)s|%(progress.total_bytes_estimate)s|%(progress.speed)s|%(progress.eta)s")
        && add(out, L"--print") && add(out, L"before_dl:[delta-title] %(title)s")
        /* --print makes yt-dlp quiet, so its own [Merger] / [ExtractAudio] lines never come: this line says when
           ffmpeg starts and whether it joins separate video and sound. */
        && add(out, L"--print") && add(out, L"post_process:[delta-step] %(requested_formats&merge|single)s")
        && add(out, L"--print") && add(out, L"after_move:[delta-file] %(filepath)s");
    if (has_text(args->referrer)) ok = ok && add(out, L"--referer") && add(out, args->referrer);
    if (has_text(args->user_agent)) ok = ok && add(out, L"--user-agent") && add(out, args->user_agent);
    if (has_text(args->cookies_file)) ok = ok && add(out, L"--cookies") && add(out, args->cookies_file);
    if (has_text(args->js_runtime)) ok = ok && add(out, L"--js-runtimes") && add(out, args->js_runtime);
    ok = ok && add(out, L"--") && add(out, args->url);
    if (!ok) memset(out, 0, sizeof(*out));
    return ok;
}
size_t ytdlp_quote(const wchar_t *argument, wchar_t *out, size_t count) {
    size_t used = 0;
#define EMIT(c) do { if (used + 1 >= count) return 0; out[used++] = (c); } while (0)
    if (!argument || !out || !count) return 0;
    if (argument[0] && !wcspbrk(argument, L" \t\n\v\"")) {
        for (const wchar_t *p = argument; *p; ++p) EMIT(*p);
        out[used] = 0;
        return used;
    }
    EMIT(L'"');
    for (const wchar_t *p = argument; ; ++p) {
        size_t backslashes = 0;
        while (*p == L'\\') { ++p; ++backslashes; }
        if (!*p) {
            /* Doubled so that the closing quote stays a quote. */
            for (size_t i = 0; i < backslashes * 2; ++i) EMIT(L'\\');
            break;
        }
        if (*p == L'"') {
            for (size_t i = 0; i < backslashes * 2 + 1; ++i) EMIT(L'\\');
        } else {
            for (size_t i = 0; i < backslashes; ++i) EMIT(L'\\');
        }
        EMIT(*p);
    }
    EMIT(L'"');
    out[used] = 0;
    return used;
#undef EMIT
}
wchar_t *ytdlp_command_line(const wchar_t *program, const wchar_t *const *argv, int count) {
    if (!program || !program[0] || wcschr(program, L'"') || count < 0 || (count && !argv)) return NULL;
    wchar_t *line = malloc(YT_COMMAND_MAX * sizeof(wchar_t));
    if (!line) return NULL;
    int written = swprintf(line, YT_COMMAND_MAX, L"\"%ls\"", program);
    if (written <= 0) { free(line); return NULL; }
    size_t used = (size_t)written;
    for (int i = 0; i < count; ++i) {
        size_t n;
        if (!argv[i] || used + 2 >= YT_COMMAND_MAX) { free(line); return NULL; }
        line[used++] = L' ';
        if (!(n = ytdlp_quote(argv[i], line + used, YT_COMMAND_MAX - used))) { free(line); return NULL; }
        used += n;
    }
    line[used] = 0;
    wchar_t *shrunk = realloc(line, (used + 1) * sizeof(wchar_t));
    return shrunk ? shrunk : line;
}

/* ------------------------------------------------------------------ cookies */

typedef struct { char *data; size_t used, capacity; int failed; } Text;

static void text_put(Text *text, const char *data, size_t size) {
    if (text->failed) return;
    if (size > text->capacity - text->used) {
        size_t capacity = text->capacity ? text->capacity : 4096;
        while (capacity - text->used < size) capacity *= 2;
        char *grown = realloc(text->data, capacity);
        if (!grown) { text->failed = 1; return; }
        text->data = grown;
        text->capacity = capacity;
    }
    memcpy(text->data + text->used, data, size);
    text->used += size;
}
static void text_wide(Text *text, const wchar_t *value) {
    char buffer[512];
    size_t length = wcslen(value);
    if (!length) return;
    if (length < sizeof(buffer) / 4) {
        int n = WideCharToMultiByte(CP_UTF8, 0, value, (int)length, buffer, (int)sizeof(buffer), NULL, NULL);
        if (n > 0) text_put(text, buffer, (size_t)n);
        else text->failed = 1;
        return;
    }
    int n = WideCharToMultiByte(CP_UTF8, 0, value, (int)length, NULL, 0, NULL, NULL);
    char *big = n > 0 ? malloc((size_t)n) : NULL;
    if (big && WideCharToMultiByte(CP_UTF8, 0, value, (int)length, big, n, NULL, NULL) == n) text_put(text, big, (size_t)n);
    else text->failed = 1;
    free(big);
}
static int clean_field(const wchar_t *text, size_t limit) {
    size_t n = 0;
    if (!text) return 0;
    for (; text[n]; ++n) if (n >= limit || text[n] < 0x20 || text[n] == 0x7F) return 0;
    return 1;
}
static int domain_valid(const wchar_t *domain) {
    if (!domain || wcslen(domain) > 255) return 0;
    const wchar_t *name = domain[0] == L'.' ? domain + 1 : domain;
    if (!name[0]) return 0;
    for (const wchar_t *p = name; *p; ++p)
        if (!((*p >= L'a' && *p <= L'z') || (*p >= L'A' && *p <= L'Z') || (*p >= L'0' && *p <= L'9') || *p == L'.' || *p == L'-')) return 0;
    return 1;
}
int ytdlp_write_cookies(const wchar_t *path, const YtCookie *cookies, int count, int *skipped) {
    static const char header[] = "# Netscape HTTP Cookie File\n# Written by Delta Downloader for one yt-dlp run; deleted when it ends.\n\n";
    Text text = { NULL, 0, 0, 0 };
    int dropped = 0;
    if (skipped) *skipped = 0;
    if (!path || !path[0] || count < 0 || (count && !cookies)) return 0;
    text_put(&text, header, sizeof(header) - 1);
    for (int i = 0; i < count; ++i) {
        const YtCookie *cookie = &cookies[i];
        const wchar_t *cookie_path = has_text(cookie->path) ? cookie->path : L"/";
        if (!has_text(cookie->name) || !clean_field(cookie->name, 4096) || !clean_field(cookie->value ? cookie->value : L"", 8192)
            || !domain_valid(cookie->domain) || cookie_path[0] != L'/' || !clean_field(cookie_path, 1024)) {
            ++dropped;
            continue;
        }
        double expires = cookie->expires;
        unsigned long long seconds = expires >= 1 && expires <= 9007199254740992.0 ? (unsigned long long)expires : 0;
        const wchar_t *domain = cookie->domain[0] == L'.' ? cookie->domain + 1 : cookie->domain;
        char middle[96];
        /* Python's MozillaCookieJar requires "include subdomains" to match the leading dot. */
        if (!cookie->host_only) text_put(&text, ".", 1);
        text_wide(&text, domain);
        int n = snprintf(middle, sizeof(middle), "\t%s\t", cookie->host_only ? "FALSE" : "TRUE");
        text_put(&text, middle, (size_t)n);
        text_wide(&text, cookie_path);
        n = snprintf(middle, sizeof(middle), "\t%s\t%llu\t", cookie->secure ? "TRUE" : "FALSE", seconds);
        text_put(&text, middle, (size_t)n);
        text_wide(&text, cookie->name);
        text_put(&text, "\t", 1);
        if (cookie->value) text_wide(&text, cookie->value);
        text_put(&text, "\n", 1);
    }
    int ok = !text.failed;
    if (ok) {
        HANDLE file = CreateFileW(path, GENERIC_WRITE, 0, NULL, CREATE_ALWAYS, FILE_ATTRIBUTE_TEMPORARY, NULL);
        DWORD written = 0;
        ok = file != INVALID_HANDLE_VALUE && WriteFile(file, text.data, (DWORD)text.used, &written, NULL) && written == text.used;
        if (file != INVALID_HANDLE_VALUE) CloseHandle(file);
        if (!ok) DeleteFileW(path);
    }
    free(text.data);
    if (skipped) *skipped = dropped;
    return ok;
}

/* ------------------------------------------------------------------ process */

typedef struct {
    char *data;
    size_t used;
    int after_cr;
    void (*on_line)(void *context, const char *line, size_t length);
    void *context;
} Lines;

static void lines_emit(Lines *lines) {
    lines->data[lines->used] = 0;
    if (lines->on_line) lines->on_line(lines->context, lines->data, lines->used);
    lines->used = 0;
}
static void lines_feed(Lines *lines, const char *data, size_t size) {
    for (size_t i = 0; i < size; ++i) {
        char c = data[i];
        if (c == '\n' && lines->after_cr) { lines->after_cr = 0; continue; }
        lines->after_cr = c == '\r';
        if (c == '\n' || c == '\r') lines_emit(lines);
        else if (lines->used + 1 < YT_LINE_MAX) lines->data[lines->used++] = c;
    }
}
static int exe_path(const wchar_t *program) {
    size_t n = wcslen(program);
    return n > 4 && !_wcsicmp(program + n - 4, L".exe") && !wcschr(program, L'"');
}
int ytdlp_run(const YtRunOptions *options, DWORD *exit_code, wchar_t *error, size_t error_count) {
    wchar_t message[YT_MESSAGE_LEN] = L"";
    SECURITY_ATTRIBUTES inherit = { sizeof(SECURITY_ATTRIBUTES), NULL, TRUE };
    HANDLE read_end = NULL, write_end = NULL, input = INVALID_HANDLE_VALUE, job = NULL;
    LPPROC_THREAD_ATTRIBUTE_LIST list = NULL;
    SIZE_T list_size = 0;
    PROCESS_INFORMATION process;
    Lines lines;
    char *buffer = NULL;
    int result = YT_RUN_FAILED, list_ready = 0;
    DWORD code = 0;
    memset(&process, 0, sizeof(process));
    memset(&lines, 0, sizeof(lines));
    if (exit_code) *exit_code = 0;
    if (error && error_count) error[0] = 0;
    if (!options || !options->program || !exe_path(options->program) || options->argc < 0 || (options->argc && !options->argv)) {
        copy_text(error, error_count, L"yt-dlp must be a program file (.exe).");
        return YT_RUN_FAILED;
    }
    wchar_t *command = ytdlp_command_line(options->program, options->argv, options->argc);
    if (!command) {
        copy_text(error, error_count, L"The yt-dlp command line is too long.");
        return YT_RUN_FAILED;
    }
    buffer = malloc(READ_BUFFER);
    lines.data = malloc(YT_LINE_MAX);
    lines.on_line = options->on_line;
    lines.context = options->context;
    if (!buffer || !lines.data) {
        copy_text(message, YT_MESSAGE_LEN, L"Not enough memory to run yt-dlp.");
        goto done;
    }
    if (!CreatePipe(&read_end, &write_end, &inherit, 0) || !SetHandleInformation(read_end, HANDLE_FLAG_INHERIT, 0)) {
        windows_message(message, YT_MESSAGE_LEN, L"Could not create the pipe for yt-dlp", GetLastError());
        goto done;
    }
    input = CreateFileW(L"NUL", GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE, &inherit, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, NULL);
    if (input == INVALID_HANDLE_VALUE) {
        windows_message(message, YT_MESSAGE_LEN, L"Could not prepare the input for yt-dlp", GetLastError());
        goto done;
    }
    JOBOBJECT_EXTENDED_LIMIT_INFORMATION limits;
    memset(&limits, 0, sizeof(limits));
    limits.BasicLimitInformation.LimitFlags = JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE | JOB_OBJECT_LIMIT_DIE_ON_UNHANDLED_EXCEPTION;
    job = CreateJobObjectW(NULL, NULL);
    if (!job || !SetInformationJobObject(job, JobObjectExtendedLimitInformation, &limits, sizeof(limits))) {
        windows_message(message, YT_MESSAGE_LEN, L"Could not create the job object for yt-dlp", GetLastError());
        goto done;
    }
    /* Only these two handles reach the child, so two media jobs never inherit each other's pipe. */
    HANDLE inherited[2] = { write_end, input };
    InitializeProcThreadAttributeList(NULL, 1, 0, &list_size);
    list = list_size ? malloc(list_size) : NULL;
    if (!list || !(list_ready = InitializeProcThreadAttributeList(list, 1, 0, &list_size))
        || !UpdateProcThreadAttribute(list, 0, PROC_THREAD_ATTRIBUTE_HANDLE_LIST, inherited, sizeof(inherited), NULL, NULL)) {
        windows_message(message, YT_MESSAGE_LEN, L"Could not prepare the yt-dlp process", GetLastError());
        goto done;
    }
    STARTUPINFOEXW startup;
    memset(&startup, 0, sizeof(startup));
    startup.StartupInfo.cb = sizeof(startup);
    startup.StartupInfo.dwFlags = STARTF_USESTDHANDLES;
    startup.StartupInfo.hStdInput = input;
    startup.StartupInfo.hStdOutput = write_end;
    startup.StartupInfo.hStdError = write_end;
    startup.lpAttributeList = list;
    if (!CreateProcessW(options->program, command, NULL, NULL, TRUE, CREATE_NO_WINDOW | CREATE_SUSPENDED | CREATE_UNICODE_ENVIRONMENT
            | EXTENDED_STARTUPINFO_PRESENT, NULL, options->directory, &startup.StartupInfo, &process)) {
        windows_message(message, YT_MESSAGE_LEN, L"Could not start yt-dlp", GetLastError());
        goto done;
    }
    CloseHandle(write_end);
    write_end = NULL;
    CloseHandle(input);
    input = INVALID_HANDLE_VALUE;
    if (!AssignProcessToJobObject(job, process.hProcess)) {
        DWORD failure = GetLastError();
        TerminateProcess(process.hProcess, 1);
        WaitForSingleObject(process.hProcess, 5000);
        windows_message(message, YT_MESSAGE_LEN, L"Could not control the yt-dlp process", failure);
        goto done;
    }
    ResumeThread(process.hThread);
    ULONGLONG started = GetTickCount64(), checked = 0, exited_at = 0;
    int cancelled = 0, timed_out = 0, exited = 0, stragglers = 0;
    for (;;) {
        ULONGLONG now = GetTickCount64();
        if (!exited && now - checked >= 50) {
            checked = now;
            if (!cancelled && options->cancelled && options->cancelled(options->context)) {
                cancelled = 1;
                TerminateJobObject(job, 1);
            }
            if (!timed_out && options->timeout_ms && now - started >= options->timeout_ms) {
                timed_out = 1;
                TerminateJobObject(job, 1);
            }
        }
        DWORD available = 0;
        if (!PeekNamedPipe(read_end, NULL, 0, NULL, &available, NULL)) break;   /* every writer is gone */
        if (available) {
            DWORD got = 0;
            if (!ReadFile(read_end, buffer, available < READ_BUFFER ? available : READ_BUFFER, &got, NULL) || !got) break;
            lines_feed(&lines, buffer, got);
            continue;
        }
        if (!exited) {
            if (WaitForSingleObject(process.hProcess, 50) == WAIT_OBJECT_0) {
                exited = 1;
                exited_at = GetTickCount64();
            }
        } else {
            /* yt-dlp has exited but something it started still holds the pipe: end it. */
            if (!stragglers && now - exited_at > 1000) {
                stragglers = 1;
                TerminateJobObject(job, 1);
            }
            if (now - exited_at > 5000) break;
            Sleep(20);
        }
    }
    if (lines.used) lines_emit(&lines);
    /* The output ended before the process did. */
    while (WaitForSingleObject(process.hProcess, 50) == WAIT_TIMEOUT) {
        if (!cancelled && options->cancelled && options->cancelled(options->context)) {
            cancelled = 1;
            TerminateJobObject(job, 1);
        } else if (!timed_out && options->timeout_ms && GetTickCount64() - started >= options->timeout_ms) {
            timed_out = 1;
            TerminateJobObject(job, 1);
        }
    }
    GetExitCodeProcess(process.hProcess, &code);
    if (exit_code) *exit_code = code;
    result = cancelled ? YT_RUN_CANCELLED : timed_out ? YT_RUN_TIMEOUT : YT_RUN_EXITED;
done:
    if (result == YT_RUN_FAILED) copy_text(error, error_count, message[0] ? message : L"Could not run yt-dlp.");
    if (process.hThread) CloseHandle(process.hThread);
    if (process.hProcess) CloseHandle(process.hProcess);
    if (job) CloseHandle(job);
    if (read_end) CloseHandle(read_end);
    if (write_end) CloseHandle(write_end);
    if (input != INVALID_HANDLE_VALUE) CloseHandle(input);
    if (list_ready) DeleteProcThreadAttributeList(list);
    free(list);
    free(lines.data);
    free(buffer);
    free(command);
    return result;
}

/* ------------------------------------------------------------------ output */

static int starts(const char *line, size_t length, const char *prefix) {
    size_t n = strlen(prefix);
    return length >= n && !memcmp(line, prefix, n);
}
/* yt-dlp prints numbers as Python does (1234, 1234.5, 1.5e-05) and missing ones as NA. -1 = unknown. */
static double number_field(const char *text, size_t length) {
    while (length && (*text == ' ' || *text == '\t')) { ++text; --length; }
    while (length && (text[length - 1] == ' ' || text[length - 1] == '\t')) --length;
    size_t i = 0;
    int digits = 0;
    double value = 0;
    for (; i < length && text[i] >= '0' && text[i] <= '9'; ++i, ++digits) if (digits < 20) value = value * 10 + (text[i] - '0'); else value *= 10;
    if (i < length && text[i] == '.') {
        double scale = 0.1;
        for (++i; i < length && text[i] >= '0' && text[i] <= '9'; ++i, ++digits) { value += (text[i] - '0') * scale; scale /= 10; }
    }
    if (!digits) return -1;
    if (i < length && (text[i] == 'e' || text[i] == 'E')) {
        int negative = 0, exponent = 0, exponent_digits = 0;
        ++i;
        if (i < length && (text[i] == '+' || text[i] == '-')) negative = text[i++] == '-';
        for (; i < length && text[i] >= '0' && text[i] <= '9'; ++i, ++exponent_digits) if (exponent < 1000) exponent = exponent * 10 + (text[i] - '0');
        if (!exponent_digits || exponent > 300) return -1;
        while (exponent--) value = negative ? value / 10 : value * 10;
    }
    if (i != length || value > 1e18) return -1;
    return value;
}
/* UTF-8 to UTF-16, spaces trimmed, control characters blanked, cut to capacity - 1 when cut is set. */
static void text_field(const char *text, size_t length, wchar_t *out, size_t capacity, int cut) {
    out[0] = 0;
    while (length && (*text == ' ' || *text == '\t')) { ++text; --length; }
    while (length && (text[length - 1] == ' ' || text[length - 1] == '\t')) --length;
    if (!length || length > YT_LINE_MAX) return;
    wchar_t *wide = malloc((length + 1) * sizeof(wchar_t));
    if (!wide) return;
    int n = MultiByteToWideChar(CP_UTF8, 0, text, (int)length, wide, (int)length);
    if (n > 0) {
        size_t used = (size_t)n;
        if (used >= capacity) {
            if (!cut) { free(wide); return; }
            used = capacity - 1;
            if (wide[used - 1] >= 0xD800 && wide[used - 1] <= 0xDBFF) --used;
        }
        for (size_t i = 0; i < used; ++i) out[i] = wide[i] < 0x20 || wide[i] == 0x7F ? L' ' : wide[i];
        out[used] = 0;
    }
    free(wide);
}
static int parse_progress(YtState *state, const char *text, size_t length) {
    const char *field[6];
    size_t size[6], start = 0;
    int count = 0;
    for (size_t i = 0; i <= length; ++i) if (i == length || text[i] == '|') {
        if (count == 6) return YT_LINE_OTHER;
        field[count] = text + start;
        size[count++] = i - start;
        start = i + 1;
    }
    if (count != 6) return YT_LINE_OTHER;
    size_t status_length = size[0] < sizeof(state->status) - 1 ? size[0] : sizeof(state->status) - 1;
    memcpy(state->status, field[0], status_length);
    state->status[status_length] = 0;
    state->downloaded = number_field(field[1], size[1]);
    state->total = number_field(field[2], size[2]);
    state->estimate = number_field(field[3], size[3]);
    state->speed = number_field(field[4], size[4]);
    state->eta = number_field(field[5], size[5]);
    if (!strcmp(state->status, "downloading")) {
        state->current_finished = 0;
        state->merging = 0;
        state->current_bytes = state->downloaded >= 0 ? state->downloaded : 0;
        state->current_size = state->total >= 0 ? state->total : state->estimate;
        state->current_estimated = state->total < 0 && state->estimate >= 0;
    } else if (!strcmp(state->status, "finished") && !state->current_finished) {
        double bytes = state->total >= 0 ? state->total : state->downloaded >= 0 ? state->downloaded
            : state->estimate >= 0 ? state->estimate : state->current_bytes;
        state->finished_bytes += bytes > 0 ? (uint64_t)bytes : 0;
        state->current_finished = 1;
        state->current_bytes = 0;
        state->current_size = -1;
        state->current_estimated = 0;
        state->downloads_finished++;
    }
    state->bytes = state->finished_bytes + (uint64_t)state->current_bytes;
    if (state->current_finished) state->size = state->finished_bytes;
    else state->size = state->current_size >= 0 ? state->finished_bytes + (uint64_t)state->current_size : 0;
    state->size_estimated = !state->current_finished && state->current_estimated;
    return YT_LINE_PROGRESS;
}
void ytdlp_state_init(YtState *state) {
    if (!state) return;
    memset(state, 0, sizeof(*state));
    state->downloaded = state->total = state->estimate = state->speed = state->eta = -1;
    state->current_size = -1;
}
int ytdlp_parse_line(YtState *state, const char *line, size_t length) {
    static const char *const steps[] = { "[Merger]", "[ExtractAudio]", "[VideoConvertor]", "[VideoRemuxer]", "[Fixup" };
    if (!state || !line) return YT_LINE_OTHER;
    while (length && (line[length - 1] == '\r' || line[length - 1] == '\n' || line[length - 1] == ' ' || line[length - 1] == '\t')) --length;
    if (starts(line, length, "[delta] ")) return parse_progress(state, line + 8, length - 8);
    if (starts(line, length, "[delta-title] ")) {
        text_field(line + 14, length - 14, state->title, YT_TITLE_LEN, 1);
        return state->title[0] ? YT_LINE_TITLE : YT_LINE_OTHER;
    }
    if (starts(line, length, "[delta-step] ")) {
        state->merging = 1;
        state->joining = length - 13 >= 5 && !memcmp(line + 13, "merge", 5);
        return YT_LINE_MERGING;
    }
    if (starts(line, length, "[delta-file] ")) {
        text_field(line + 13, length - 13, state->file, YT_PATH_LEN, 0);
        return state->file[0] ? YT_LINE_FILE : YT_LINE_OTHER;
    }
    if (starts(line, length, "ERROR:")) {
        wchar_t error[YT_ERROR_LEN];
        text_field(line + 6, length - 6, error, YT_ERROR_LEN, 1);
        if (!error[0]) return YT_LINE_OTHER;
        copy_text(state->error, YT_ERROR_LEN, error);
        return YT_LINE_ERROR;
    }
    for (size_t i = 0; i < sizeof(steps) / sizeof(steps[0]); ++i) if (starts(line, length, steps[i])) {
        state->merging = 1;
        if (i == 0) state->joining = 1;
        return YT_LINE_MERGING;
    }
    return YT_LINE_OTHER;
}

/* ------------------------------------------------------------------ one run */

typedef struct { const YtJob *job; YtState *state; } Bridge;

static void bridge_line(void *context, const char *line, size_t length) {
    Bridge *bridge = context;
    int kind = ytdlp_parse_line(bridge->state, line, length);
    if (kind != YT_LINE_OTHER && bridge->job->update) bridge->job->update(bridge->job->context, bridge->state, kind);
}
static int bridge_cancelled(void *context) {
    Bridge *bridge = context;
    return bridge->job->cancelled && bridge->job->cancelled(bridge->job->context);
}
int ytdlp_download(const YtJob *job, YtOutcome *outcome) {
    wchar_t program[YT_PATH_LEN], ffmpeg[YT_PATH_LEN], cookies[YT_PATH_LEN + 16], error[YT_MESSAGE_LEN];
    if (!outcome) return YT_FAILED;
    memset(outcome, 0, sizeof(*outcome));
    outcome->result = YT_FAILED;
    if (!job || !has_text(job->url) || !has_text(job->download_dir) || !has_text(job->temp_dir)) {
        copy_text(outcome->message, YT_MESSAGE_LEN, L"The video download is missing its link or folders.");
        return YT_FAILED;
    }
    int have_ffmpeg = ytdlp_find(YT_TOOL_FFMPEG, ffmpeg, YT_PATH_LEN);
    if (!ytdlp_find(YT_TOOL_YTDLP, program, YT_PATH_LEN)) {
        outcome->result = YT_NEEDS_TOOL;
        ytdlp_install_hint(!have_ffmpeg, outcome->message, YT_MESSAGE_LEN);
        return YT_NEEDS_TOOL;
    }
    if (job->audio_mp3 && !have_ffmpeg) {
        outcome->result = YT_NEEDS_TOOL;
        copy_text(outcome->message, YT_MESSAGE_LEN, YT_MP3_NEEDS_FFMPEG);
        return YT_NEEDS_TOOL;
    }
    if (!make_directory(job->temp_dir)) {
        windows_message(outcome->message, YT_MESSAGE_LEN, L"Could not create the folder for the video parts", GetLastError());
        return YT_FAILED;
    }
    /* With the browser's cookies YouTube treats yt-dlp as the signed-in web client, whose formats only a JavaScript
       runtime can unlock; without a runtime it serves images only ("Requested format is not available"). So: name a
       runtime when one is installed, otherwise leave the cookies out for YouTube (public videos still download). */
    wchar_t js_runtime[YT_PATH_LEN + 8];
    int have_runtime = ytdlp_js_runtime(js_runtime, YT_PATH_LEN + 8);
    int use_cookies = job->cookies && job->cookie_count > 0 && (have_runtime || !ytdlp_is_youtube(job->url));
    if (use_cookies) {
        size_t n = wcslen(job->temp_dir);
        int written = swprintf(cookies, YT_PATH_LEN + 16, L"%ls%lscookies.txt", job->temp_dir,
            n && job->temp_dir[n - 1] != L'\\' && job->temp_dir[n - 1] != L'/' ? L"\\" : L"");
        if (written <= 0 || written >= YT_PATH_LEN || !ytdlp_write_cookies(cookies, job->cookies, job->cookie_count, NULL)) {
            copy_text(outcome->message, YT_MESSAGE_LEN, L"Could not write the cookies for yt-dlp.");
            return YT_FAILED;
        }
    }
    YtArgs args = { job->url, job->download_dir, job->temp_dir, have_ffmpeg ? ffmpeg : NULL, job->referrer, job->user_agent,
        use_cookies ? cookies : NULL, have_runtime ? js_runtime : NULL, job->max_height, job->audio_mp3 };
    YtArgv argv;
    if (!ytdlp_arguments(&args, &argv)) {
        if (use_cookies) DeleteFileW(cookies);
        copy_text(outcome->message, YT_MESSAGE_LEN, L"The video link or a folder name is too long for yt-dlp.");
        return YT_FAILED;
    }
    YtState state;
    ytdlp_state_init(&state);
    Bridge bridge = { job, &state };
    YtRunOptions run = { program, argv.argv, argv.count, job->temp_dir, bridge_line, bridge_cancelled, &bridge, 0 };
    int code = ytdlp_run(&run, &outcome->exit_code, error, YT_MESSAGE_LEN);
    if (use_cookies) DeleteFileW(cookies);
    copy_text(outcome->title, YT_TITLE_LEN, state.title);
    if (code == YT_RUN_FAILED) {
        copy_text(outcome->message, YT_MESSAGE_LEN, error);
        return YT_FAILED;
    }
    if (code != YT_RUN_EXITED) {
        outcome->result = YT_CANCELLED;
        return YT_CANCELLED;
    }
    if (!outcome->exit_code && state.file[0] && absolute_path(state.file) && file_present(state.file, NULL)) {
        copy_text(outcome->file, YT_PATH_LEN, state.file);
        outcome->result = YT_DONE;
        return YT_DONE;
    }
    if (!outcome->exit_code) copy_text(outcome->message, YT_MESSAGE_LEN, L"yt-dlp finished but saved no file.");
    else if (state.error[0]) copy_text(outcome->message, YT_MESSAGE_LEN, state.error);
    else swprintf(outcome->message, YT_MESSAGE_LEN, L"yt-dlp stopped (exit code %lu)", (unsigned long)outcome->exit_code);
    return YT_FAILED;
}
/* Deletes the plain files in folder; with depth, also empties and removes its plain subfolders. */
static void clear_folder(const wchar_t *folder, int depth) {
    wchar_t pattern[YT_PATH_LEN], path[YT_PATH_LEN];
    WIN32_FIND_DATAW data;
    if (swprintf(pattern, YT_PATH_LEN, L"%ls\\*", folder) <= 0) return;
    HANDLE find = FindFirstFileW(pattern, &data);
    if (find == INVALID_HANDLE_VALUE) return;
    do {
        if (!wcscmp(data.cFileName, L".") || !wcscmp(data.cFileName, L"..")) continue;
        int written = swprintf(path, YT_PATH_LEN, L"%ls\\%ls", folder, data.cFileName);
        if (written <= 0 || written >= YT_PATH_LEN) continue;
        if (data.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT) {
            /* A link: remove the link itself, never what it points to. */
            if (data.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) RemoveDirectoryW(path);
            else DeleteFileW(path);
        } else if (data.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) {
            if (depth) {
                clear_folder(path, 0);
                RemoveDirectoryW(path);
            }
        } else {
            if (data.dwFileAttributes & FILE_ATTRIBUTE_READONLY) SetFileAttributesW(path, data.dwFileAttributes & ~FILE_ATTRIBUTE_READONLY);
            DeleteFileW(path);
        }
    } while (FindNextFileW(find, &data));
    FindClose(find);
}
int ytdlp_clear_temp(const wchar_t *dir) {
    if (!dir || !absolute_path(dir) || wcslen(dir) + 8 >= YT_PATH_LEN) return 0;
    wchar_t folder[YT_PATH_LEN];
    copy_text(folder, YT_PATH_LEN, dir);
    size_t n = wcslen(folder);
    while (n && (folder[n - 1] == L'\\' || folder[n - 1] == L'/')) folder[--n] = 0;
    const wchar_t *slash = wcsrchr(folder, L'\\'), *other = wcsrchr(folder, L'/');
    if (other && (!slash || other > slash)) slash = other;
    if (!slash || _wcsnicmp(slash + 1, L"job-", 4)) return 0;
    DWORD attributes = GetFileAttributesW(folder);
    if (attributes == INVALID_FILE_ATTRIBUTES) return 1;
    if (!(attributes & FILE_ATTRIBUTE_DIRECTORY) || (attributes & FILE_ATTRIBUTE_REPARSE_POINT)) return 0;
    clear_folder(folder, 1);
    return RemoveDirectoryW(folder) || GetFileAttributesW(folder) == INVALID_FILE_ATTRIBUTES;
}
