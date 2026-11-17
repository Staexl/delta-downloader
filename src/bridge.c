/* Interface bridge. The page sends {"id":n,"cmd":"name",...}; every request gets one reply
 * {"id":n,"ok":true|false,...}. Runs on the UI thread, outside WebView2 callbacks, so
 * commands may open native dialogs. */
#define COBJMACROS
#include "associations.h"
#include "bridge.h"
#include "features.h"
#include "json.h"
#include "torrent/torrent.h"
#include <commdlg.h>
#include <shellapi.h>
#include <shlobj.h>
#include <shlwapi.h>
#include <stdio.h>
#include <stdlib.h>
#include <wchar.h>

#define MAX_TORRENT_FILE (8u * 1024u * 1024u)
#define MAX_LISTED_FILES 4000
#define MAX_LISTED_PEERS 120
#define PIECE_CELLS 240

static DDJob *g_snapshot;                 /* reused buffer; the bridge only runs on the UI thread */
static wchar_t g_own_clipboard[DD_URL_LEN];

/* ------------------------------------------------------------ helpers */

static void copy(wchar_t *target, size_t capacity, const wchar_t *source) {
    wcsncpy(target, source ? source : L"", capacity - 1);
    target[capacity - 1] = 0;
}

static const wchar_t *status_id(DDStatus status) {
    static const wchar_t *names[] = { L"queued", L"connecting", L"downloading", L"paused", L"completed", L"error", L"waiting", L"seeding" };
    return status >= DD_QUEUED && status <= DD_SEEDING ? names[status] : L"paused";
}

static int is_magnet(const wchar_t *text) { return text && !_wcsnicmp(text, L"magnet:?", 8); }

static int is_web_link(const wchar_t *text) {
    return text && (!_wcsnicmp(text, L"http://", 7) || !_wcsnicmp(text, L"https://", 8));
}

static int count_lines(const wchar_t *text) {
    int count = 0;
    for (const wchar_t *cursor = text; *cursor; ) {
        size_t length = wcscspn(cursor, L"\n");
        if (length) ++count;
        cursor += length + (cursor[length] ? 1 : 0);
    }
    return count;
}

static unsigned char *read_file(const wchar_t *path, size_t *size, size_t limit) {
    HANDLE file = CreateFileW(path, GENERIC_READ, FILE_SHARE_READ, NULL, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, NULL);
    if (file == INVALID_HANDLE_VALUE) return NULL;
    LARGE_INTEGER length;
    unsigned char *data = NULL;
    if (GetFileSizeEx(file, &length) && length.QuadPart > 0 && (uint64_t)length.QuadPart <= limit) {
        data = malloc((size_t)length.QuadPart);
        DWORD received = 0;
        if (data && (!ReadFile(file, data, (DWORD)length.QuadPart, &received, NULL) || received != (DWORD)length.QuadPart)) {
            free(data);
            data = NULL;
        }
        if (data) *size = (size_t)length.QuadPart;
    }
    CloseHandle(file);
    return data;
}

static int has_extension(const wchar_t *path, const wchar_t *extension) {
    size_t length = wcslen(path), tail = wcslen(extension);
    return length > tail && !_wcsicmp(path + length - tail, extension);
}

/* Torrent bytes can arrive as base64 ("data", from a file dropped on the page) or as a path
 * ("file", from the native picker or the command line). */
static unsigned char *torrent_bytes(const JsonValue *request, size_t *size, wchar_t *error) {
    const wchar_t *encoded = json_text(request, L"data", NULL);
    const wchar_t *path = json_text(request, L"file", NULL);
    unsigned char *data = NULL;
    if (encoded) {
        data = base64_decode(encoded, size);
        if (data && (*size == 0 || *size > MAX_TORRENT_FILE)) { free(data); data = NULL; }
    } else if (path && has_extension(path, L".torrent")) {
        data = read_file(path, size, MAX_TORRENT_FILE);
    }
    if (!data) copy(error, DD_ERROR_LEN, L"The torrent file could not be read. It must be a .torrent file smaller than 8 MB.");
    return data;
}

static void hex_hash(const unsigned char *hash, wchar_t *out) {
    static const wchar_t digits[] = L"0123456789abcdef";
    for (int i = 0; i < 20; ++i) { out[i * 2] = digits[hash[i] >> 4]; out[i * 2 + 1] = digits[hash[i] & 15]; }
    out[40] = 0;
}

static int set_clipboard(HWND window, const wchar_t *text) {
    size_t bytes = (wcslen(text) + 1) * sizeof(wchar_t);
    HGLOBAL memory = GlobalAlloc(GMEM_MOVEABLE, bytes);
    if (!memory) return 0;
    void *target = GlobalLock(memory);
    if (!target) { GlobalFree(memory); return 0; }
    memcpy(target, text, bytes);
    GlobalUnlock(memory);
    if (!OpenClipboard(window)) { GlobalFree(memory); return 0; }
    EmptyClipboard();
    int ok = SetClipboardData(CF_UNICODETEXT, memory) != NULL;
    CloseClipboard();
    if (!ok) GlobalFree(memory);
    else copy(g_own_clipboard, DD_URL_LEN, text);
    return ok;
}

static int pick_folder(HWND owner, const wchar_t *initial, wchar_t *out) {
    IFileOpenDialog *dialog = NULL;
    int ok = 0;
    if (FAILED(CoCreateInstance(&CLSID_FileOpenDialog, NULL, CLSCTX_INPROC_SERVER, &IID_IFileOpenDialog, (void **)&dialog)) || !dialog) return 0;
    DWORD options = 0;
    IFileOpenDialog_GetOptions(dialog, &options);
    IFileOpenDialog_SetOptions(dialog, options | FOS_PICKFOLDERS | FOS_FORCEFILESYSTEM | FOS_PATHMUSTEXIST);
    IFileOpenDialog_SetTitle(dialog, L"Choose where to save");
    if (initial && *initial) {
        IShellItem *folder = NULL;
        if (SUCCEEDED(SHCreateItemFromParsingName(initial, NULL, &IID_IShellItem, (void **)&folder)) && folder) {
            IFileOpenDialog_SetFolder(dialog, folder);
            IShellItem_Release(folder);
        }
    }
    if (SUCCEEDED(IFileOpenDialog_Show(dialog, owner))) {
        IShellItem *result = NULL;
        if (SUCCEEDED(IFileOpenDialog_GetResult(dialog, &result)) && result) {
            PWSTR path = NULL;
            if (SUCCEEDED(IShellItem_GetDisplayName(result, SIGDN_FILESYSPATH, &path)) && path) {
                if (wcslen(path) < DD_PATH_LEN) { wcscpy(out, path); ok = 1; }
                CoTaskMemFree(path);
            }
            IShellItem_Release(result);
        }
    }
    IFileOpenDialog_Release(dialog);
    return ok;
}

static int pick_file(HWND owner, int save, const wchar_t *title, const wchar_t *filter, const wchar_t *default_extension,
        const wchar_t *suggested, wchar_t *out) {
    OPENFILENAMEW dialog;
    ZeroMemory(&dialog, sizeof(dialog));
    copy(out, DD_PATH_LEN, suggested);
    dialog.lStructSize = sizeof(dialog);
    dialog.hwndOwner = owner;
    dialog.lpstrFilter = filter;
    dialog.lpstrFile = out;
    dialog.nMaxFile = DD_PATH_LEN;
    dialog.lpstrTitle = title;
    dialog.lpstrDefExt = default_extension;
    dialog.Flags = OFN_EXPLORER | OFN_NOCHANGEDIR | OFN_HIDEREADONLY | (save ? OFN_OVERWRITEPROMPT | OFN_PATHMUSTEXIST : OFN_FILEMUSTEXIST);
    return save ? GetSaveFileNameW(&dialog) : GetOpenFileNameW(&dialog);
}

/* Delta is added to the apps Windows can open magnet links and .torrent files with; another
 * program's registration is left alone (see associations.c). */
static int set_association(const wchar_t *kind, int enable) {
    wchar_t executable[DD_PATH_LEN];
    GetModuleFileNameW(NULL, executable, DD_PATH_LEN);
    return assoc_set(kind, enable, executable);
}

static int association_registered(const wchar_t *kind) {
    wchar_t executable[DD_PATH_LEN];
    GetModuleFileNameW(NULL, executable, DD_PATH_LEN);
    return assoc_registered(kind, executable);
}

/* ------------------------------------------------------------ JSON views */

static void write_settings(JsonOut *out) {
    DDSettings settings;
    dd_get_settings(&settings);
    jo_key(out, L"settings");
    jo_begin_object(out);
    jo_kstring(out, L"downloadDir", settings.download_dir);
    jo_kint(out, L"maxParallel", settings.max_parallel);
    jo_kint(out, L"connections", settings.connections);
    jo_kint(out, L"speedLimit", settings.speed_limit_kbps);
    jo_kint(out, L"uploadLimit", settings.upload_limit_kbps);
    jo_kbool(out, L"scheduleEnabled", settings.schedule_enabled);
    jo_kint(out, L"scheduleStart", settings.schedule_start_minute);
    jo_kint(out, L"scheduleEnd", settings.schedule_end_minute);
    jo_kstring(out, L"proxy", settings.proxy);
    jo_kbool(out, L"clipboardMonitor", settings.clipboard_monitor);
    jo_kbool(out, L"autoRetry", settings.auto_retry);
    jo_kint(out, L"retryLimitMinutes", settings.retry_limit_minutes);
    jo_kbool(out, L"resumeOnStart", settings.resume_on_start);
    jo_kint(out, L"torrentPort", settings.torrent_port);
    jo_kbool(out, L"torrentIncoming", settings.torrent_incoming);
    jo_kint(out, L"torrentMaxPeers", settings.torrent_max_peers);
    jo_kint(out, L"seedRatio", settings.seed_ratio_percent);
    jo_kstring(out, L"theme", settings.theme);
    jo_kbool(out, L"magnetHandler", association_registered(L"magnet"));
    jo_kbool(out, L"torrentHandler", association_registered(L"torrent"));
    jo_end_object(out);
}

static void write_job(JsonOut *out, const DDJob *job, ULONGLONG now) {
    jo_begin_object(out);
    jo_kint(out, L"id", job->id);
    jo_kstring(out, L"kind", job->kind == DD_KIND_TORRENT ? L"torrent" : L"http");
    jo_kstring(out, L"name", job->name);
    jo_kstring(out, L"url", job->url);
    jo_kstring(out, L"path", job->path);
    jo_kstring(out, L"category", job->category);
    jo_kstring(out, L"status", status_id(job->status));
    jo_ku64(out, L"total", job->total);
    jo_ku64(out, L"done", job->downloaded);
    jo_knumber(out, L"speed", job->speed);
    jo_kint(out, L"connections", job->connections);
    jo_kbool(out, L"resumable", job->resumable);
    /* FILETIME (100 ns since 1601) to JavaScript milliseconds since 1970. */
    jo_knumber(out, L"added", job->added > 116444736000000000ULL ? (double)((job->added - 116444736000000000ULL) / 10000ULL) : 0);
    jo_kstring(out, L"error", job->error);
    jo_kstring(out, L"detail", job->detail);
    jo_kint(out, L"retries", job->retries);
    jo_kint(out, L"retryIn", job->status == DD_WAITING && job->retry_at > now ? (long long)((job->retry_at - now + 999) / 1000) : 0);
    jo_kbool(out, L"hasHash", job->expected_hash[0] != 0);
    jo_kbool(out, L"hashVerified", job->hash_verified);
    jo_kint(out, L"mirrors", count_lines(job->mirrors));
    jo_kint(out, L"mirrorIndex", job->mirror_index);
    if (job->kind == DD_KIND_TORRENT) {
        jo_ku64(out, L"uploaded", job->uploaded);
        jo_knumber(out, L"upSpeed", job->upload_speed);
        jo_kint(out, L"peers", job->peers);
        jo_kint(out, L"seeds", job->seeds);
        jo_kint(out, L"files", job->file_count);
    }
    jo_end_object(out);
}

static int command_snapshot(JsonOut *out) {
    if (!g_snapshot) g_snapshot = malloc(sizeof(DDJob) * DD_MAX_JOBS);
    if (!g_snapshot) return 0;
    int count = dd_snapshot(g_snapshot, DD_MAX_JOBS);
    ULONGLONG now = GetTickCount64();
    jo_key(out, L"jobs");
    jo_begin_array(out);
    for (int i = 0; i < count; ++i) write_job(out, &g_snapshot[i], now);
    jo_end_array(out);
    DDSettings settings;
    dd_get_settings(&settings);
    ULARGE_INTEGER available;
    wchar_t volume[DD_PATH_LEN];
    copy(volume, DD_PATH_LEN, settings.download_dir);
    /* The download folder may not exist yet; ask about its drive instead. */
    if (PathStripToRootW(volume) && GetDiskFreeSpaceExW(volume, &available, NULL, NULL)) jo_ku64(out, L"diskFree", available.QuadPart);
    jo_kstring(out, L"downloadDir", settings.download_dir);
    jo_kint(out, L"speedLimit", settings.speed_limit_kbps);
    return 1;
}

static int command_detail(const JsonValue *request, JsonOut *out, wchar_t *error) {
    static DDJob job;
    uint32_t id = (uint32_t)json_number(request, L"job", 0);
    if (!dd_get_job(id, &job)) { copy(error, DD_ERROR_LEN, L"That download is no longer in the list."); return 0; }
    jo_kint(out, L"job", job.id);
    jo_kstring(out, L"expectedHash", job.expected_hash);
    if (job.kind == DD_KIND_HTTP) {
        jo_key(out, L"segments");
        jo_begin_array(out);
        for (int i = 0; i < job.connections && i < DD_MAX_SEGMENTS; ++i) {
            jo_begin_object(out);
            jo_ku64(out, L"done", job.segment_done[i]);
            jo_ku64(out, L"size", job.segment_size[i]);
            jo_end_object(out);
        }
        jo_end_array(out);
        jo_kstring(out, L"mirrorList", job.mirrors);
        return 1;
    }
    TorFileInfo *files = malloc(sizeof(TorFileInfo) * MAX_LISTED_FILES);
    TorPeerInfo *peers = malloc(sizeof(TorPeerInfo) * MAX_LISTED_PEERS);
    TorTrackerInfo trackers[64];
    unsigned char cells[PIECE_CELLS];
    if (!files || !peers) { free(files); free(peers); return 0; }
    int file_count = dd_torrent_files(id, files, MAX_LISTED_FILES);
    jo_key(out, L"files");
    jo_begin_array(out);
    for (int i = 0; i < file_count; ++i) {
        jo_begin_object(out);
        jo_kstring(out, L"path", files[i].path);
        jo_ku64(out, L"size", files[i].size);
        jo_ku64(out, L"done", files[i].done);
        jo_kbool(out, L"wanted", files[i].wanted);
        jo_end_object(out);
    }
    jo_end_array(out);
    int peer_count = dd_torrent_peers(id, peers, MAX_LISTED_PEERS);
    jo_key(out, L"peers");
    jo_begin_array(out);
    for (int i = 0; i < peer_count; ++i) {
        jo_begin_object(out);
        jo_key(out, L"address"); jo_string_utf8(out, peers[i].address);
        jo_key(out, L"client"); jo_string_utf8(out, peers[i].client);
        jo_knumber(out, L"down", peers[i].down_rate);
        jo_knumber(out, L"up", peers[i].up_rate);
        jo_kint(out, L"percent", peers[i].percent);
        jo_kint(out, L"flags", peers[i].flags);
        jo_end_object(out);
    }
    jo_end_array(out);
    int tracker_count = dd_torrent_trackers(id, trackers, 64);
    jo_key(out, L"trackers");
    jo_begin_array(out);
    for (int i = 0; i < tracker_count; ++i) {
        jo_begin_object(out);
        jo_key(out, L"url"); jo_string_utf8(out, trackers[i].url);
        jo_kint(out, L"state", trackers[i].state);
        jo_kint(out, L"peers", trackers[i].peers);
        jo_key(out, L"message"); jo_string_utf8(out, trackers[i].message);
        jo_end_object(out);
    }
    jo_end_array(out);
    int cell_count = dd_torrent_piece_map(id, cells, PIECE_CELLS);
    jo_key(out, L"pieces");
    jo_begin_array(out);
    for (int i = 0; i < cell_count; ++i) jo_int(out, cells[i]);
    jo_end_array(out);
    wchar_t hash[41];
    hex_hash(job.info_hash, hash);
    jo_kstring(out, L"infoHash", hash);
    free(files);
    free(peers);
    return 1;
}

/* ------------------------------------------------------------ adding */

static int add_magnet(const wchar_t *magnet, const wchar_t *directory, int start, wchar_t *error) {
    return dd_add_torrent(NULL, 0, magnet, directory, start, NULL, 0, error, DD_ERROR_LEN);
}

int bridge_add_text(const wchar_t *text, wchar_t *error, size_t error_count) {
    wchar_t message[DD_ERROR_LEN] = L"";
    int id = 0;
    if (is_magnet(text)) id = add_magnet(text, NULL, 1, message);
    else if (has_extension(text, L".torrent") && !is_web_link(text)) {
        size_t size = 0;
        unsigned char *data = read_file(text, &size, MAX_TORRENT_FILE);
        if (data) id = dd_add_torrent(data, size, NULL, NULL, 1, NULL, 0, message, DD_ERROR_LEN);
        else copy(message, DD_ERROR_LEN, L"The torrent file could not be read.");
        free(data);
    } else id = dd_add(text, NULL, 1, message, DD_ERROR_LEN);
    if (error && error_count) copy(error, error_count, message);
    return id > 0 ? id : 0;
}

int bridge_external_add(HWND window, const wchar_t *text) {
    (void)window;
    wchar_t error[DD_ERROR_LEN];
    int id = bridge_add_text(text, error, DD_ERROR_LEN);
    JsonOut out;
    jo_init(&out);
    jo_begin_object(&out);
    jo_kstring(&out, L"event", L"external");
    jo_kbool(&out, L"ok", id > 0);
    jo_kint(&out, L"job", id);
    jo_kstring(&out, L"error", error);
    jo_end_object(&out);
    host_post_event(jo_take(&out));
    return id > 0;
}

static int command_add(const JsonValue *request, JsonOut *out, wchar_t *error) {
    const JsonValue *urls = json_member(request, L"urls");
    if (!urls || urls->type != JSON_ARRAY || !urls->count) { copy(error, DD_ERROR_LEN, L"Paste at least one link."); return 0; }
    const wchar_t *directory = json_text(request, L"dir", L"");
    const wchar_t *name = json_text(request, L"name", L"");
    int start = json_flag(request, L"start", 1);
    DDAddOptions options;
    ZeroMemory(&options, sizeof(options));
    options.connections = (int)json_number(request, L"connections", 0);
    copy(options.expected_hash, DD_HASH_LEN, json_text(request, L"hash", L""));
    options.mirrors = json_text(request, L"mirrors", NULL);
    /* A trailing separator tells the engine the destination is a folder even before it exists. */
    wchar_t folder[DD_PATH_LEN], destination[DD_PATH_LEN];
    copy(folder, DD_PATH_LEN - 2, directory);
    size_t length = wcslen(folder);
    if (length && folder[length - 1] != L'\\' && folder[length - 1] != L'/') wcscat(folder, L"\\");
    int added = 0;
    jo_key(out, L"results");
    jo_begin_array(out);
    for (const JsonValue *item = urls->child; item; item = item->next) {
        if (item->type != JSON_STRING) continue;
        wchar_t message[DD_ERROR_LEN] = L"";
        int id;
        if (is_magnet(item->string)) id = add_magnet(item->string, directory, start, message);
        else {
            copy(destination, DD_PATH_LEN, folder);
            int single = urls->count == 1;
            if (single && *name && wcslen(folder) + wcslen(name) < DD_PATH_LEN - 1) wcscat(destination, name);
            id = dd_add_ex(item->string, destination, start, single ? &options : NULL, message, DD_ERROR_LEN);
        }
        if (id > 0) ++added;
        jo_begin_object(out);
        jo_kstring(out, L"url", item->string);
        jo_kint(out, L"job", id > 0 ? id : 0);
        jo_kstring(out, L"error", message);
        jo_end_object(out);
    }
    jo_end_array(out);
    jo_kint(out, L"added", added);
    return 1;
}

#ifdef DD_NO_TORRENT
static int command_inspect_torrent(const JsonValue *request, JsonOut *out, wchar_t *error) {
    (void)request; (void)out;
    copy(error, DD_ERROR_LEN, L"Torrent support is not included in this build.");
    return 0;
}
#else
static int command_inspect_torrent(const JsonValue *request, JsonOut *out, wchar_t *error) {
    const wchar_t *magnet = json_text(request, L"magnet", NULL);
    size_t size = 0;
    unsigned char *data = magnet ? NULL : torrent_bytes(request, &size, error);
    if (!magnet && !data) return 0;
    if (!tor_global_init()) { free(data); copy(error, DD_ERROR_LEN, L"Windows networking could not be started for torrents."); return 0; }
    TorStats summary;
    TorFileInfo *files = NULL;
    int file_count = 0;
    ZeroMemory(&summary, sizeof(summary));
    int ok = tor_inspect(data, size, magnet, &summary, &files, &file_count, error, DD_ERROR_LEN);
    free(data);
    if (!ok) {
        if (!error[0]) copy(error, DD_ERROR_LEN, L"This is not a valid torrent file or magnet link.");
        return 0;
    }
    wchar_t hash[41];
    hex_hash(summary.info_hash, hash);
    jo_kstring(out, L"name", summary.name);
    jo_ku64(out, L"size", summary.total_size);
    jo_kstring(out, L"infoHash", hash);
    jo_kbool(out, L"hasMetadata", summary.have_metadata);
    jo_kint(out, L"fileCount", file_count);
    jo_key(out, L"files");
    jo_begin_array(out);
    for (int i = 0; files && i < file_count && i < MAX_LISTED_FILES; ++i) {
        jo_begin_object(out);
        jo_kstring(out, L"path", files[i].path);
        jo_ku64(out, L"size", files[i].size);
        jo_end_object(out);
    }
    jo_end_array(out);
    tor_free(files);
    return 1;
}
#endif

static int command_add_torrent(const JsonValue *request, JsonOut *out, wchar_t *error) {
    const wchar_t *magnet = json_text(request, L"magnet", NULL);
    size_t size = 0;
    unsigned char *data = magnet ? NULL : torrent_bytes(request, &size, error);
    if (!magnet && !data) return 0;
    const JsonValue *skip = json_member(request, L"skip");
    int skip_count = skip && skip->type == JSON_ARRAY ? skip->count : 0;
    int *indexes = skip_count ? malloc(sizeof(int) * (size_t)skip_count) : NULL;
    int used = 0;
    if (indexes) for (const JsonValue *item = skip->child; item && used < skip_count; item = item->next) {
        if (item->type == JSON_NUMBER) indexes[used++] = (int)item->number;
    }
    int id = dd_add_torrent(data, size, magnet, json_text(request, L"dir", L""), json_flag(request, L"start", 1),
        indexes, used, error, DD_ERROR_LEN);
    free(indexes);
    free(data);
    if (id <= 0) return 0;
    jo_kint(out, L"job", id);
    return 1;
}

/* ------------------------------------------------------------ job actions */

typedef void (*JobAction)(uint32_t id);

static int for_each_job(const JsonValue *request, JobAction action) {
    const JsonValue *ids = json_member(request, L"ids");
    if (!ids || ids->type != JSON_ARRAY) return 0;
    for (const JsonValue *item = ids->child; item; item = item->next) {
        if (item->type == JSON_NUMBER && item->number > 0) action((uint32_t)item->number);
    }
    return 1;
}

static int command_set_url(const JsonValue *request, wchar_t *error) {
    uint32_t id = (uint32_t)json_number(request, L"job", 0);
    const wchar_t *url = json_text(request, L"url", L"");
    dd_pause(id);
    /* The worker needs a moment to wind down before the address can change. */
    int ok = 0;
    for (int attempt = 0; attempt < 80 && !ok; ++attempt) {
        dd_tick();
        ok = dd_set_url(id, url, error, DD_ERROR_LEN);
        if (!ok && !wcsstr(error, L"Pause the download")) return 0;
        if (!ok) Sleep(50);
    }
    if (ok && json_flag(request, L"start", 1)) dd_start(id);
    return ok;
}

static int command_open(HWND window, const JsonValue *request, int reveal, wchar_t *error) {
    static DDJob job;
    if (!dd_get_job((uint32_t)json_number(request, L"job", 0), &job)) { copy(error, DD_ERROR_LEN, L"That download is no longer in the list."); return 0; }
    DWORD attributes = GetFileAttributesW(job.path);
    if (reveal) {
        if (attributes != INVALID_FILE_ATTRIBUTES) {
            wchar_t arguments[DD_PATH_LEN + 16];
            swprintf(arguments, DD_PATH_LEN + 16, L"/select,\"%ls\"", job.path);
            ShellExecuteW(window, L"open", L"explorer.exe", arguments, NULL, SW_SHOWNORMAL);
            return 1;
        }
        wchar_t folder[DD_PATH_LEN];
        copy(folder, DD_PATH_LEN, job.path);
        PathRemoveFileSpecW(folder);
        if ((INT_PTR)ShellExecuteW(window, L"open", folder, NULL, NULL, SW_SHOWNORMAL) > 32) return 1;
        copy(error, DD_ERROR_LEN, L"The download folder could not be opened. Check that the folder is available.");
        return 0;
    }
    if (job.status != DD_COMPLETED && job.status != DD_SEEDING) { copy(error, DD_ERROR_LEN, L"This download is not finished yet."); return 0; }
    if (attributes == INVALID_FILE_ATTRIBUTES) { copy(error, DD_ERROR_LEN, L"The file was moved or deleted after it was downloaded."); return 0; }
    if ((INT_PTR)ShellExecuteW(window, L"open", job.path, NULL, NULL, SW_SHOWNORMAL) > 32) return 1;
    copy(error, DD_ERROR_LEN, L"Windows could not open this file. Use Show in folder to locate it.");
    return 0;
}

static COLORREF parse_color(const wchar_t *text, COLORREF fallback) {
    if (!text || text[0] != L'#' || wcslen(text) != 7) return fallback;
    unsigned long value = wcstoul(text + 1, NULL, 16);
    return RGB((value >> 16) & 255, (value >> 8) & 255, value & 255);
}

static int command_set_settings(const JsonValue *request, wchar_t *error) {
    const JsonValue *values = json_member(request, L"settings");
    if (!values || values->type != JSON_OBJECT) return 0;
    DDSettings settings;
    dd_get_settings(&settings);
    const wchar_t *proxy = json_text(values, L"proxy", settings.proxy);
    if (!dd_proxy_valid(proxy)) { copy(error, DD_ERROR_LEN, L"Enter the proxy as host:port, for example 127.0.0.1:8080, or leave it empty."); return 0; }
    const wchar_t *folder = json_text(values, L"downloadDir", settings.download_dir);
    if (!*folder || wcslen(folder) >= DD_PATH_LEN - 120) { copy(error, DD_ERROR_LEN, L"Choose a shorter download folder path."); return 0; }
    copy(settings.download_dir, DD_PATH_LEN, folder);
    copy(settings.proxy, DD_PROXY_LEN, proxy);
    settings.max_parallel = (int)json_number(values, L"maxParallel", settings.max_parallel);
    settings.connections = (int)json_number(values, L"connections", settings.connections);
    settings.speed_limit_kbps = (int)json_number(values, L"speedLimit", settings.speed_limit_kbps);
    settings.upload_limit_kbps = (int)json_number(values, L"uploadLimit", settings.upload_limit_kbps);
    settings.schedule_enabled = json_flag(values, L"scheduleEnabled", settings.schedule_enabled);
    settings.schedule_start_minute = (int)json_number(values, L"scheduleStart", settings.schedule_start_minute);
    settings.schedule_end_minute = (int)json_number(values, L"scheduleEnd", settings.schedule_end_minute);
    settings.clipboard_monitor = json_flag(values, L"clipboardMonitor", settings.clipboard_monitor);
    settings.auto_retry = json_flag(values, L"autoRetry", settings.auto_retry);
    settings.retry_limit_minutes = (int)json_number(values, L"retryLimitMinutes", settings.retry_limit_minutes);
    settings.resume_on_start = json_flag(values, L"resumeOnStart", settings.resume_on_start);
    settings.torrent_port = (int)json_number(values, L"torrentPort", settings.torrent_port);
    settings.torrent_incoming = json_flag(values, L"torrentIncoming", settings.torrent_incoming);
    settings.torrent_max_peers = (int)json_number(values, L"torrentMaxPeers", settings.torrent_max_peers);
    settings.seed_ratio_percent = (int)json_number(values, L"seedRatio", settings.seed_ratio_percent);
    copy(settings.theme, DD_THEME_LEN, json_text(values, L"theme", settings.theme));
    dd_set_settings(&settings);
    return 1;
}

static int command_exchange(HWND window, int export_list, const JsonValue *request, JsonOut *out, wchar_t *error) {
    wchar_t path[DD_PATH_LEN], message[1024] = L"";
    if (export_list) {
        int csv = !wcscmp(json_text(request, L"format", L"json"), L"csv");
        if (!pick_file(window, 1, L"Export download list", csv ? L"CSV download list (*.csv)\0*.csv\0\0" : L"JSON download list (*.json)\0*.json\0\0",
            csv ? L"csv" : L"json", csv ? L"Delta-downloads.csv" : L"Delta-downloads.json", path)) { jo_kbool(out, L"cancelled", 1); return 1; }
        if (!dd_export_list(path, message, 1024)) { copy(error, DD_ERROR_LEN, message[0] ? message : L"The download list could not be exported."); return 0; }
        jo_kstring(out, L"path", path);
        return 1;
    }
    if (!pick_file(window, 0, L"Import downloads as paused", L"JSON or CSV download list\0*.json;*.csv\0\0", NULL, L"", path)) { jo_kbool(out, L"cancelled", 1); return 1; }
    int imported = dd_import_list(path, message, 1024);
    if (imported < 0) { copy(error, DD_ERROR_LEN, message[0] ? message : L"The download list could not be read."); return 0; }
    jo_kint(out, L"imported", imported);
    jo_kstring(out, L"note", message);
    return 1;
}

/* ------------------------------------------------------------ dispatch */

static int dispatch(HWND window, const wchar_t *command, const JsonValue *request, JsonOut *out, wchar_t *error) {
    if (!wcscmp(command, L"snapshot")) return command_snapshot(out);
    if (!wcscmp(command, L"detail")) return command_detail(request, out, error);
    if (!wcscmp(command, L"init")) {
        jo_kstring(out, L"version", L"" DD_VERSION_TEXT);
        write_settings(out);
        return 1;
    }
    if (!wcscmp(command, L"add")) return command_add(request, out, error);
    if (!wcscmp(command, L"inspectTorrent")) return command_inspect_torrent(request, out, error);
    if (!wcscmp(command, L"addTorrent")) return command_add_torrent(request, out, error);
    if (!wcscmp(command, L"start")) return for_each_job(request, dd_start);
    if (!wcscmp(command, L"pause")) return for_each_job(request, dd_pause);
    if (!wcscmp(command, L"remove")) return for_each_job(request, dd_remove);
    if (!wcscmp(command, L"startAll")) { dd_start_all(); return 1; }
    if (!wcscmp(command, L"pauseAll")) { dd_pause_all(); return 1; }
    if (!wcscmp(command, L"setUrl")) return command_set_url(request, error);
    if (!wcscmp(command, L"setMirrors")) {
        return dd_set_mirrors((uint32_t)json_number(request, L"job", 0), json_text(request, L"mirrors", L""), error, DD_ERROR_LEN);
    }
    if (!wcscmp(command, L"setWanted")) {
        if (dd_torrent_set_wanted((uint32_t)json_number(request, L"job", 0), (int)json_number(request, L"index", -1), json_flag(request, L"wanted", 1))) return 1;
        copy(error, DD_ERROR_LEN, L"The file selection could not be changed.");
        return 0;
    }
    if (!wcscmp(command, L"open")) return command_open(window, request, 0, error);
    if (!wcscmp(command, L"reveal")) return command_open(window, request, 1, error);
    if (!wcscmp(command, L"copy")) {
        if (set_clipboard(window, json_text(request, L"text", L""))) return 1;
        copy(error, DD_ERROR_LEN, L"The clipboard is busy. Try again.");
        return 0;
    }
    if (!wcscmp(command, L"getSettings")) { write_settings(out); return 1; }
    if (!wcscmp(command, L"setSettings")) {
        if (!command_set_settings(request, error)) return 0;
        write_settings(out);
        return 1;
    }
    if (!wcscmp(command, L"pickFolder")) {
        wchar_t path[DD_PATH_LEN];
        if (pick_folder(window, json_text(request, L"current", L""), path)) jo_kstring(out, L"path", path);
        else jo_kbool(out, L"cancelled", 1);
        return 1;
    }
    if (!wcscmp(command, L"pickTorrent")) {
        wchar_t path[DD_PATH_LEN];
        if (pick_file(window, 0, L"Open a torrent file", L"Torrent files (*.torrent)\0*.torrent\0\0", NULL, L"", path)) jo_kstring(out, L"path", path);
        else jo_kbool(out, L"cancelled", 1);
        return 1;
    }
    if (!wcscmp(command, L"export")) return command_exchange(window, 1, request, out, error);
    if (!wcscmp(command, L"import")) return command_exchange(window, 0, request, out, error);
    if (!wcscmp(command, L"theme")) {
        COLORREF caption = parse_color(json_text(request, L"caption", NULL), RGB(7, 20, 38));
        COLORREF text = parse_color(json_text(request, L"text", NULL), RGB(228, 238, 252));
        host_set_caption(caption, text, json_flag(request, L"dark", 1));
        const wchar_t *theme = json_text(request, L"name", NULL);
        if (theme) {
            DDSettings settings;
            dd_get_settings(&settings);
            if (wcscmp(settings.theme, theme)) { copy(settings.theme, DD_THEME_LEN, theme); dd_set_settings(&settings); }
        }
        return 1;
    }
    if (!wcscmp(command, L"openUrl")) {
        const wchar_t *url = json_text(request, L"url", L"");
        if (is_web_link(url)) ShellExecuteW(window, L"open", url, NULL, NULL, SW_SHOWNORMAL);
        return 1;
    }
    if (!wcscmp(command, L"associate")) {
        const wchar_t *kind = json_text(request, L"kind", L"");
        if (wcscmp(kind, L"magnet") && wcscmp(kind, L"torrent")) return 0;
        if (!set_association(kind, json_flag(request, L"on", 1))) { copy(error, DD_ERROR_LEN, L"Windows did not accept the change."); return 0; }
        write_settings(out);
        return 1;
    }
    if (!wcscmp(command, L"devtools")) { host_open_devtools(); return 1; }
    copy(error, DD_ERROR_LEN, L"Unknown request.");
    return 0;
}

wchar_t *bridge_handle(HWND window, const wchar_t *request) {
    JsonValue *root = json_parse(request);
    if (!root || root->type != JSON_OBJECT) { json_free(root); return NULL; }
    const wchar_t *command = json_text(root, L"cmd", L"");
    wchar_t error[DD_ERROR_LEN] = L"";
    JsonOut out;
    jo_init(&out);
    jo_begin_object(&out);
    jo_kint(&out, L"id", (long long)json_number(root, L"id", 0));
    int ok = dispatch(window, command, root, &out, error);
    jo_kbool(&out, L"ok", ok);
    if (!ok) jo_kstring(&out, L"error", error[0] ? error : L"The request could not be completed.");
    jo_end_object(&out);
    json_free(root);
    return jo_take(&out);
}

wchar_t *bridge_clipboard_event(HWND window) {
    DDSettings settings;
    dd_get_settings(&settings);
    if (!settings.clipboard_monitor || !IsClipboardFormatAvailable(CF_UNICODETEXT) || !OpenClipboard(window)) return NULL;
    wchar_t text[DD_URL_LEN] = L"";
    HANDLE handle = GetClipboardData(CF_UNICODETEXT);
    const wchar_t *source = handle ? GlobalLock(handle) : NULL;
    if (source) {
        while (*source == L' ' || *source == L'\t' || *source == L'\r' || *source == L'\n') ++source;
        size_t length = wcscspn(source, L" \t\r\n");
        /* Only a single clean link counts; anything with more text after it is ordinary copying. */
        const wchar_t *rest = source + length;
        while (*rest == L' ' || *rest == L'\t' || *rest == L'\r' || *rest == L'\n') ++rest;
        if (length && length < DD_URL_LEN && !*rest) { wmemcpy(text, source, length); text[length] = 0; }
        GlobalUnlock(handle);
    }
    CloseClipboard();
    if (!text[0] || (!is_web_link(text) && !is_magnet(text)) || !wcscmp(text, g_own_clipboard)) return NULL;
    JsonOut out;
    jo_init(&out);
    jo_begin_object(&out);
    jo_kstring(&out, L"event", L"clipboard");
    jo_kstring(&out, L"text", text);
    jo_end_object(&out);
    return jo_take(&out);
}
