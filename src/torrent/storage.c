/* File storage: sparse part files, 32-handle LRU, skip scratch file, sealing (rename) of finished files. */
#include "tor_internal.h"
#include <winioctl.h>

#define PART_SUFFIX L".delta-part"

struct Storage {
    const Meta *meta;
    wchar_t root[TOR_PATH_LEN];
    wchar_t scratch_path[TOR_PATH_LEN];
    wchar_t **final_paths;
    wchar_t **part_paths;
    uint8_t *wanted;
    uint8_t *sealed;
    uint8_t *on_disk;             /* 0 nothing, 1 part file, 2 final-named file */
    HANDLE *handles;
    uint64_t *last_used;
    uint64_t use_clock;
    int open_count;
    HANDLE scratch;
    int disowned;                 /* the destination belongs to someone else: purge must not delete any data file */
};

static void free_path_array(wchar_t **paths, int count)
{
    if (paths == NULL) {
        return;
    }
    for (int i = 0; i < count; i++) {
        free(paths[i]);
    }
    free(paths);
}

Storage *storage_create(const Meta *meta, const wchar_t *save_dir, const wchar_t *state_dir,
                        uint32_t job_id, wchar_t *error, size_t error_count)
{
    Storage *storage = (Storage *)calloc(1, sizeof(Storage));
    if (storage == NULL) {
        tor_wcslcpy(error, error_count, L"Out of memory.");
        return NULL;
    }
    storage->meta = meta;
    int count = meta->file_count;
    storage->final_paths = (wchar_t **)calloc((size_t)count, sizeof(wchar_t *));
    storage->part_paths = (wchar_t **)calloc((size_t)count, sizeof(wchar_t *));
    storage->wanted = (uint8_t *)calloc((size_t)count, 1);
    storage->sealed = (uint8_t *)calloc((size_t)count, 1);
    storage->on_disk = (uint8_t *)calloc((size_t)count, 1);
    storage->handles = (HANDLE *)calloc((size_t)count, sizeof(HANDLE));
    storage->last_used = (uint64_t *)calloc((size_t)count, sizeof(uint64_t));
    storage->scratch = INVALID_HANDLE_VALUE;
    if (!storage->final_paths || !storage->part_paths || !storage->wanted || !storage->sealed ||
        !storage->on_disk || !storage->handles || !storage->last_used) {
        tor_wcslcpy(error, error_count, L"Out of memory.");
        storage_destroy(storage);
        return NULL;
    }
    for (int i = 0; i < count; i++) {
        storage->handles[i] = INVALID_HANDLE_VALUE;
        storage->wanted[i] = meta->files[i].pad ? 0 : 1;
    }
    wchar_t full_save[TOR_PATH_LEN];
    DWORD full_length = GetFullPathNameW(save_dir, TOR_PATH_LEN, full_save, NULL);
    if (full_length == 0 || full_length >= TOR_PATH_LEN) {
        tor_wcslcpy(error, error_count, L"The download folder path is not valid.");
        storage_destroy(storage);
        return NULL;
    }
    size_t save_length = wcslen(full_save);
    while (save_length > 3 && (full_save[save_length - 1] == L'\\' || full_save[save_length - 1] == L'/')) {
        full_save[--save_length] = 0;
    }
    if (save_length + 1 + wcslen(meta->name) >= TOR_PATH_LEN - 32) {
        tor_wcslcpy(error, error_count, L"The download folder path is too long for this torrent.");
        storage_destroy(storage);
        return NULL;
    }
    if (full_save[save_length - 1] == L'\\') {
        tor_wformat(storage->root, TOR_PATH_LEN, L"%ls%ls", full_save, meta->name);
    } else {
        tor_wformat(storage->root, TOR_PATH_LEN, L"%ls\\%ls", full_save, meta->name);
    }
    tor_wformat(storage->scratch_path, TOR_PATH_LEN, L"%ls\\job-%u.skip", state_dir, (unsigned)job_id);
    size_t root_length = wcslen(storage->root);
    for (int i = 0; i < count; i++) {
        const wchar_t *relative = meta->files[i].path;
        size_t path_length = meta->multi_file ? root_length + 1 + wcslen(relative) : root_length;
        if (path_length > TOR_PATH_LEN - 32) {
            tor_wcslcpy(error, error_count, L"A file path in this torrent is too long for the destination folder.");
            storage_destroy(storage);
            return NULL;
        }
        size_t bytes = (path_length + wcslen(PART_SUFFIX) + 2) * sizeof(wchar_t);
        storage->final_paths[i] = (wchar_t *)malloc(bytes);
        storage->part_paths[i] = (wchar_t *)malloc(bytes);
        if (storage->final_paths[i] == NULL || storage->part_paths[i] == NULL) {
            tor_wcslcpy(error, error_count, L"Out of memory.");
            storage_destroy(storage);
            return NULL;
        }
        if (meta->multi_file) {
            _snwprintf(storage->final_paths[i], path_length + 2, L"%ls\\%ls", storage->root, relative);
        } else {
            _snwprintf(storage->final_paths[i], path_length + 2, L"%ls", storage->root);
        }
        storage->final_paths[i][path_length] = 0;
        _snwprintf(storage->part_paths[i], path_length + wcslen(PART_SUFFIX) + 1, L"%ls%ls",
                   storage->final_paths[i], PART_SUFFIX);
        storage->part_paths[i][path_length + wcslen(PART_SUFFIX)] = 0;
    }
    return storage;
}

void storage_close_all(Storage *storage)
{
    for (int i = 0; i < storage->meta->file_count; i++) {
        if (storage->handles[i] != INVALID_HANDLE_VALUE) {
            CloseHandle(storage->handles[i]);
            storage->handles[i] = INVALID_HANDLE_VALUE;
        }
    }
    storage->open_count = 0;
    if (storage->scratch != INVALID_HANDLE_VALUE) {
        CloseHandle(storage->scratch);
        storage->scratch = INVALID_HANDLE_VALUE;
    }
}

void storage_destroy(Storage *storage)
{
    if (storage == NULL) {
        return;
    }
    if (storage->handles != NULL) {
        storage_close_all(storage);
    }
    int count = storage->meta->file_count;
    free_path_array(storage->final_paths, count);
    free_path_array(storage->part_paths, count);
    free(storage->wanted);
    free(storage->sealed);
    free(storage->on_disk);
    free(storage->handles);
    free(storage->last_used);
    free(storage);
}

const wchar_t *storage_root(const Storage *storage)
{
    return storage->root;
}

int storage_root_exists(const Storage *storage)
{
    return tor_path_exists(storage->root);
}

void storage_disown(Storage *storage)
{
    storage->disowned = 1;
}

void storage_set_wanted(Storage *storage, int file, int wanted)
{
    if (file >= 0 && file < storage->meta->file_count && !storage->meta->files[file].pad) {
        storage->wanted[file] = wanted ? 1 : 0;
    }
}

void storage_scan_disk(Storage *storage)
{
    for (int i = 0; i < storage->meta->file_count; i++) {
        if (storage->meta->files[i].pad) {
            continue;
        }
        if (tor_path_exists(storage->final_paths[i])) {
            storage->on_disk[i] = 2;
        } else if (tor_path_exists(storage->part_paths[i])) {
            storage->on_disk[i] = 1;
        } else {
            storage->on_disk[i] = 0;
        }
    }
}

int storage_file_on_disk(const Storage *storage, int file)
{
    return storage->on_disk[file];
}

int storage_scratch_exists(const Storage *storage)
{
    return tor_path_exists(storage->scratch_path);
}

int storage_file_sealed(const Storage *storage, int file)
{
    return storage->sealed[file];
}

void storage_mark_sealed(Storage *storage, int file)
{
    storage->sealed[file] = 1;
}

static void set_error_from_win32(wchar_t *error, size_t error_count, const wchar_t *what, DWORD code)
{
    if (error == NULL) {
        return;
    }
    if (code == ERROR_DISK_FULL || code == ERROR_HANDLE_DISK_FULL) {
        tor_wformat(error, error_count, L"The disk is full while writing %ls.", what);
    } else {
        tor_wformat(error, error_count, L"Could not write %ls (Windows error %lu).", what, (unsigned long)code);
    }
}

static void evict_one_handle(Storage *storage)
{
    int oldest = -1;
    for (int i = 0; i < storage->meta->file_count; i++) {
        if (storage->handles[i] != INVALID_HANDLE_VALUE &&
            (oldest < 0 || storage->last_used[i] < storage->last_used[oldest])) {
            oldest = i;
        }
    }
    if (oldest >= 0) {
        CloseHandle(storage->handles[oldest]);
        storage->handles[oldest] = INVALID_HANDLE_VALUE;
        storage->open_count--;
    }
}

static void make_parent_dirs(const wchar_t *path)
{
    wchar_t parent[TOR_PATH_LEN];
    tor_wcslcpy(parent, TOR_PATH_LEN, path);
    wchar_t *slash = wcsrchr(parent, L'\\');
    if (slash != NULL) {
        *slash = 0;
        tor_make_dirs(parent);
    }
}

static HANDLE open_with_sparse(const wchar_t *path, int create, DWORD *code)
{
    HANDLE handle = CreateFileW(path, GENERIC_READ | GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE, NULL,
                                create ? OPEN_ALWAYS : OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, NULL);
    if (handle == INVALID_HANDLE_VALUE) {
        *code = GetLastError();
        return handle;
    }
    if (create && GetLastError() != ERROR_ALREADY_EXISTS) {
        DWORD returned = 0;
        DeviceIoControl(handle, FSCTL_SET_SPARSE, NULL, 0, NULL, 0, &returned, NULL);   /* failure is fine */
    }
    return handle;
}

/* Returns the (cached) handle of a file's data, creating it when allowed. */
static HANDLE file_handle(Storage *storage, int file, int create, DWORD *code)
{
    if (storage->handles[file] != INVALID_HANDLE_VALUE) {
        storage->last_used[file] = ++storage->use_clock;
        return storage->handles[file];
    }
    if (!create && storage->on_disk[file] == 0) {
        *code = ERROR_FILE_NOT_FOUND;
        return INVALID_HANDLE_VALUE;
    }
    if (storage->open_count >= STORAGE_MAX_OPEN) {
        evict_one_handle(storage);
    }
    const wchar_t *path = storage->on_disk[file] == 2 ? storage->final_paths[file] : storage->part_paths[file];
    if (storage->on_disk[file] == 0) {
        make_parent_dirs(path);
    }
    HANDLE handle = open_with_sparse(path, storage->on_disk[file] == 0, code);
    if (handle == INVALID_HANDLE_VALUE) {
        return handle;
    }
    if (storage->on_disk[file] == 0) {
        storage->on_disk[file] = 1;
    }
    storage->handles[file] = handle;
    storage->open_count++;
    storage->last_used[file] = ++storage->use_clock;
    return handle;
}

static int write_at(HANDLE handle, uint64_t offset, const uint8_t *data, size_t length, DWORD *code)
{
    while (length > 0) {
        OVERLAPPED position;
        memset(&position, 0, sizeof(position));
        position.Offset = (DWORD)(offset & 0xFFFFFFFFu);
        position.OffsetHigh = (DWORD)(offset >> 32);
        DWORD chunk = (DWORD)(length > 0x1000000 ? 0x1000000 : length);
        DWORD written = 0;
        if (!WriteFile(handle, data, chunk, &written, &position) || written == 0) {
            *code = GetLastError();
            return 0;
        }
        data += written;
        offset += written;
        length -= written;
    }
    return 1;
}

/* Reads up to length bytes; bytes beyond the end of the file read as zero. */
static int read_at(HANDLE handle, uint64_t offset, uint8_t *data, size_t length)
{
    size_t done = 0;
    while (done < length) {
        OVERLAPPED position;
        memset(&position, 0, sizeof(position));
        uint64_t at = offset + done;
        position.Offset = (DWORD)(at & 0xFFFFFFFFu);
        position.OffsetHigh = (DWORD)(at >> 32);
        size_t remaining = length - done;
        DWORD chunk = (DWORD)(remaining > 0x1000000 ? 0x1000000 : remaining);
        DWORD got = 0;
        if (!ReadFile(handle, data + done, chunk, &got, &position)) {
            DWORD code = GetLastError();
            if (code != ERROR_HANDLE_EOF) {
                return 0;
            }
            got = 0;
        }
        if (got == 0) {
            memset(data + done, 0, remaining);
            return 1;
        }
        done += got;
    }
    return 1;
}

static HANDLE scratch_handle(Storage *storage, int create, DWORD *code)
{
    if (storage->scratch != INVALID_HANDLE_VALUE) {
        return storage->scratch;
    }
    if (!create && !tor_path_exists(storage->scratch_path)) {
        *code = ERROR_FILE_NOT_FOUND;
        return INVALID_HANDLE_VALUE;
    }
    storage->scratch = open_with_sparse(storage->scratch_path, create, code);
    return storage->scratch;
}

/* Index of the file containing the byte at offset (files are sorted by offset); -1 if past the end. */
static int find_file(const Storage *storage, uint64_t offset)
{
    int low = 0;
    int high = storage->meta->file_count - 1;
    int found = -1;
    while (low <= high) {
        int middle = low + (high - low) / 2;
        const MetaFile *file = &storage->meta->files[middle];
        if (file->offset + file->size <= offset) {
            low = middle + 1;
        } else {
            found = middle;
            high = middle - 1;
        }
    }
    if (found >= 0 && storage->meta->files[found].offset > offset) {
        return -1;
    }
    return found;
}

int storage_write(Storage *storage, uint64_t offset, const uint8_t *data, size_t length, wchar_t *error, size_t error_count)
{
    uint64_t end;
    if (!tor_add_u64(offset, length, &end) || end > storage->meta->total_size) {
        tor_wcslcpy(error, error_count, L"Internal error: write outside the torrent.");
        return 0;
    }
    while (length > 0) {
        int index = find_file(storage, offset);
        if (index < 0) {
            return 0;
        }
        const MetaFile *file = &storage->meta->files[index];
        uint64_t in_file = offset - file->offset;
        uint64_t room = file->size - in_file;
        size_t chunk = (uint64_t)length < room ? length : (size_t)room;
        DWORD code = 0;
        if (file->pad || storage->sealed[index]) {
            /* Padding is virtual and finished files are never touched again. */
        } else if (storage->wanted[index]) {
            HANDLE handle = file_handle(storage, index, 1, &code);
            if (handle == INVALID_HANDLE_VALUE || !write_at(handle, in_file, data, chunk, &code)) {
                set_error_from_win32(error, error_count, file->path, code);
                return 0;
            }
        } else {
            HANDLE handle = scratch_handle(storage, 1, &code);
            if (handle == INVALID_HANDLE_VALUE || !write_at(handle, offset, data, chunk, &code)) {
                set_error_from_win32(error, error_count, L"the skip scratch file", code);
                return 0;
            }
        }
        data += chunk;
        offset += chunk;
        length -= chunk;
    }
    return 1;
}

int storage_read(Storage *storage, uint64_t offset, uint8_t *data, size_t length)
{
    uint64_t end;
    if (!tor_add_u64(offset, length, &end) || end > storage->meta->total_size) {
        return 0;
    }
    while (length > 0) {
        int index = find_file(storage, offset);
        if (index < 0) {
            return 0;
        }
        const MetaFile *file = &storage->meta->files[index];
        uint64_t in_file = offset - file->offset;
        uint64_t room = file->size - in_file;
        size_t chunk = (uint64_t)length < room ? length : (size_t)room;
        DWORD code = 0;
        if (file->pad) {
            memset(data, 0, chunk);
        } else if (storage->on_disk[index] != 0 || storage->handles[index] != INVALID_HANDLE_VALUE) {
            HANDLE handle = file_handle(storage, index, 0, &code);
            if (handle == INVALID_HANDLE_VALUE || !read_at(handle, in_file, data, chunk)) {
                return 0;
            }
        } else {
            HANDLE handle = scratch_handle(storage, 0, &code);
            if (handle == INVALID_HANDLE_VALUE) {
                memset(data, 0, chunk);          /* nothing stored: reads as zeros, hash check will reject */
            } else if (!read_at(handle, offset, data, chunk)) {
                return 0;
            }
        }
        data += chunk;
        offset += chunk;
        length -= chunk;
    }
    return 1;
}

int64_t storage_file_disk_size(Storage *storage, int file)
{
    const wchar_t *path = NULL;
    if (storage->on_disk[file] == 2) {
        path = storage->final_paths[file];
    } else if (storage->on_disk[file] == 1) {
        path = storage->part_paths[file];
    } else {
        return -1;
    }
    WIN32_FILE_ATTRIBUTE_DATA data;
    if (!GetFileAttributesExW(path, GetFileExInfoStandard, &data)) {
        return -1;
    }
    return (int64_t)(((uint64_t)data.nFileSizeHigh << 32) | data.nFileSizeLow);
}

int storage_seal_file(Storage *storage, int file, wchar_t *error, size_t error_count)
{
    const MetaFile *meta_file = &storage->meta->files[file];
    if (meta_file->pad || storage->sealed[file]) {
        return 1;
    }
    if (storage->handles[file] != INVALID_HANDLE_VALUE) {
        /* Make sure the length is exact even if the last bytes were never written. */
        LARGE_INTEGER size;
        if (GetFileSizeEx(storage->handles[file], &size) && (uint64_t)size.QuadPart < meta_file->size) {
            LARGE_INTEGER target;
            target.QuadPart = (LONGLONG)meta_file->size;
            if (SetFilePointerEx(storage->handles[file], target, NULL, FILE_BEGIN)) {
                SetEndOfFile(storage->handles[file]);
            }
        }
        CloseHandle(storage->handles[file]);
        storage->handles[file] = INVALID_HANDLE_VALUE;
        storage->open_count--;
    }
    if (storage->on_disk[file] == 0) {
        /* Zero-length file (or data that lives only in a final-named file we never created). */
        make_parent_dirs(storage->final_paths[file]);
        HANDLE created = CreateFileW(storage->final_paths[file], GENERIC_WRITE, FILE_SHARE_READ, NULL, CREATE_NEW,
                                     FILE_ATTRIBUTE_NORMAL, NULL);
        if (created == INVALID_HANDLE_VALUE) {
            if (GetLastError() != ERROR_FILE_EXISTS) {
                tor_wformat(error, error_count, L"Could not create %ls.", meta_file->path);
                return 0;
            }
        } else {
            if (meta_file->size > 0) {
                LARGE_INTEGER target;
                target.QuadPart = (LONGLONG)meta_file->size;
                if (SetFilePointerEx(created, target, NULL, FILE_BEGIN)) {
                    SetEndOfFile(created);
                }
            }
            CloseHandle(created);
        }
        storage->on_disk[file] = 2;
    } else if (storage->on_disk[file] == 1) {
        if (!MoveFileExW(storage->part_paths[file], storage->final_paths[file], MOVEFILE_WRITE_THROUGH)) {
            tor_wformat(error, error_count, L"Could not rename the finished file %ls (Windows error %lu).",
                        meta_file->path, (unsigned long)GetLastError());
            return 0;
        }
        storage->on_disk[file] = 2;
    }
    storage->sealed[file] = 1;
    return 1;
}

int storage_free_space_ok(const wchar_t *directory, uint64_t needed, wchar_t *error, size_t error_count)
{
    ULARGE_INTEGER available;
    if (!GetDiskFreeSpaceExW(directory, &available, NULL, NULL)) {
        return 1;                                /* cannot tell; do not block the download */
    }
    if (needed > available.QuadPart) {
        tor_wformat(error, error_count, L"Not enough free disk space: %llu MB needed, %llu MB available.",
                    (unsigned long long)(needed >> 20), (unsigned long long)(available.QuadPart >> 20));
        return 0;
    }
    return 1;
}

static void remove_empty_parents(const Storage *storage, const wchar_t *file_path)
{
    wchar_t path[TOR_PATH_LEN];
    tor_wcslcpy(path, TOR_PATH_LEN, file_path);
    size_t root_length = wcslen(storage->root);
    for (;;) {
        wchar_t *slash = wcsrchr(path, L'\\');
        if (slash == NULL || (size_t)(slash - path) < root_length) {
            break;
        }
        *slash = 0;
        if (!RemoveDirectoryW(path)) {
            break;
        }
        if ((size_t)(slash - path) <= root_length) {
            break;
        }
    }
}

void storage_purge(Storage *storage, int delete_partial)
{
    storage_close_all(storage);
    DeleteFileW(storage->scratch_path);
    if (!delete_partial || storage->disowned) {
        return;
    }
    /* Only "<name>.delta-part" files are created by this job for unfinished data. A final-named file that is not
     * sealed was either already there (the user's own data) or was completed earlier and lost its seal when a
     * boundary piece had to be fetched again; neither may be deleted. */
    for (int i = 0; i < storage->meta->file_count; i++) {
        if (storage->meta->files[i].pad || storage->sealed[i]) {
            continue;
        }
        DeleteFileW(storage->part_paths[i]);
        if (storage->meta->multi_file) {
            remove_empty_parents(storage, storage->final_paths[i]);
        }
    }
    if (storage->meta->multi_file) {
        RemoveDirectoryW(storage->root);
    }
}
