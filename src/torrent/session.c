/* Torrent session: public API, worker thread, resume data, file accounting, metadata download (BEP 9). */
#include "session.h"

#define RESUME_MAGIC 0x52544444u        /* "DDTR" little endian */
#define RESUME_VERSION 1u
#define RESUME_INTERVAL_MS 10000
#define PUBLISH_INTERVAL_MS 250
#define WARNING_NO_PEERS L"No peers found yet. Still searching trackers and DHT."

/* ================================================================ helpers */

static uint32_t bit_count_bytes(uint32_t pieces)
{
    return (pieces + 7) / 8;
}

uint64_t session_piece_offset(const TorSession *session, uint32_t piece)
{
    return (uint64_t)piece * session->geometry.piece_length;
}

int session_should_stop(TorSession *session)
{
    return InterlockedCompareExchange(&session->stop_requested, 0, 0) != 0;
}

void session_set_warning(TorSession *session, const wchar_t *text)
{
    EnterCriticalSection(&session->lock);
    if (session->stats.state != TOR_FAILED) {
        tor_wcslcpy(session->stats.error, TOR_ERROR_LEN, text);
    }
    LeaveCriticalSection(&session->lock);
}

void session_fail(TorSession *session, const wchar_t *text)
{
    EnterCriticalSection(&session->lock);
    if (session->stats.state != TOR_FAILED) {
        tor_wcslcpy(session->stats.error, TOR_ERROR_LEN, text);
        session->stats.state = TOR_FAILED;
    }
    LeaveCriticalSection(&session->lock);
    InterlockedExchange(&session->stop_requested, 1);
}

void session_mark_resume_dirty(TorSession *session)
{
    session->resume_dirty = 1;
}

static TorState current_state(TorSession *session)
{
    EnterCriticalSection(&session->lock);
    TorState state = session->stats.state;
    LeaveCriticalSection(&session->lock);
    return state;
}

static void set_state(TorSession *session, TorState state)
{
    EnterCriticalSection(&session->lock);
    if (session->stats.state != TOR_FAILED) {
        session->stats.state = state;
    }
    LeaveCriticalSection(&session->lock);
}

/* ============================================================ file mapping */

static int first_file_at(const TorSession *session, uint64_t offset)
{
    int low = 0;
    int high = session->meta.file_count - 1;
    int found = session->meta.file_count;
    while (low <= high) {
        int middle = low + (high - low) / 2;
        const MetaFile *file = &session->meta.files[middle];
        if (file->offset + file->size <= offset) {
            low = middle + 1;
        } else {
            found = middle;
            high = middle - 1;
        }
    }
    return found;
}

void session_adjust_piece_files(TorSession *session, uint32_t piece, int sign)
{
    uint64_t start = session_piece_offset(session, piece);
    uint64_t end = start + geometry_piece_size(&session->geometry, piece);
    for (int i = first_file_at(session, start); i < session->meta.file_count; i++) {
        const MetaFile *file = &session->meta.files[i];
        if (file->offset >= end) {
            break;
        }
        if (file->size == 0) {
            continue;
        }
        uint64_t low = file->offset > start ? file->offset : start;
        uint64_t file_end = file->offset + file->size;
        uint64_t high = file_end < end ? file_end : end;
        if (high <= low) {
            continue;
        }
        if (sign > 0) {
            session->file_done[i] += high - low;
        } else if (session->file_done[i] >= high - low) {
            session->file_done[i] -= high - low;
        } else {
            session->file_done[i] = 0;
        }
    }
}

static void recompute_file_done(TorSession *session)
{
    memset(session->file_done, 0, (size_t)session->meta.file_count * sizeof(uint64_t));
    for (uint32_t p = 0; p < session->geometry.piece_count; p++) {
        if (session->have[p]) {
            session_adjust_piece_files(session, p, 1);
        }
    }
}

static int file_is_wanted(TorSession *session, int file)
{
    return !session->meta.files[file].pad && session->file_wanted[file];
}

static void seal_completed_files(TorSession *session)
{
    for (int i = 0; i < session->meta.file_count; i++) {
        const MetaFile *file = &session->meta.files[i];
        if (file->pad || !file_is_wanted(session, i) || storage_file_sealed(session->storage, i)) {
            continue;
        }
        if (session->file_done[i] != file->size) {
            continue;
        }
        wchar_t error[TOR_ERROR_LEN];
        error[0] = 0;
        if (storage_file_on_disk(session->storage, i) == 2 && file->size > 0) {
            storage_mark_sealed(session->storage, i);
        } else if (!storage_seal_file(session->storage, i, error, TOR_ERROR_LEN)) {
            session_set_warning(session, error);
            storage_mark_sealed(session->storage, i);      /* do not retry forever */
        }
    }
}

void session_after_piece_verified(TorSession *session, uint32_t piece)
{
    session->resume_dirty = 1;
    uint64_t start = session_piece_offset(session, piece);
    uint64_t end = start + geometry_piece_size(&session->geometry, piece);
    for (int i = first_file_at(session, start); i < session->meta.file_count; i++) {
        const MetaFile *file = &session->meta.files[i];
        if (file->offset >= end) {
            break;
        }
        if (file->size == 0 || file->pad || !file_is_wanted(session, i) || storage_file_sealed(session->storage, i)) {
            continue;
        }
        if (session->file_done[i] == file->size) {
            wchar_t error[TOR_ERROR_LEN];
            error[0] = 0;
            if (!storage_seal_file(session->storage, i, error, TOR_ERROR_LEN)) {
                session_set_warning(session, error);
                storage_mark_sealed(session->storage, i);
            }
        }
    }
}

/* Recomputes which pieces are wanted from the (lock protected) per-file flags. */
void session_recompute_wanted(TorSession *session)
{
    EnterCriticalSection(&session->lock);
    for (int i = 0; i < session->meta.file_count; i++) {
        storage_set_wanted(session->storage, i, session->file_wanted[i]);
    }
    LeaveCriticalSection(&session->lock);
    memset(session->piece_wanted, 0, session->geometry.piece_count);
    for (int i = 0; i < session->meta.file_count; i++) {
        const MetaFile *file = &session->meta.files[i];
        if (file->pad || file->size == 0 || !session->file_wanted[i]) {
            continue;
        }
        uint64_t first = file->offset / session->geometry.piece_length;
        uint64_t last = (file->offset + file->size - 1) / session->geometry.piece_length;
        for (uint64_t p = first; p <= last && p < session->geometry.piece_count; p++) {
            session->piece_wanted[p] = 1;
        }
    }
    int needed = 0;
    for (uint32_t p = 0; p < session->geometry.piece_count; p++) {
        if (session->piece_wanted[p] && !session->have[p]) {
            needed++;
        }
    }
    session->needed_pieces = needed;
}

static void clear_piece_have(TorSession *session, uint32_t piece)
{
    if (session->have[piece]) {
        session->have[piece] = 0;
        session->pieces_done--;
        session_adjust_piece_files(session, piece, -1);
    }
}

/* Files newly selected after being skipped: their boundary pieces only exist in the scratch file. */
static void apply_wanted_changes(TorSession *session, uint8_t *previous)
{
    EnterCriticalSection(&session->lock);
    uint8_t *current = (uint8_t *)malloc((size_t)session->meta.file_count);
    if (current != NULL) {
        memcpy(current, session->file_wanted, (size_t)session->meta.file_count);
    }
    LeaveCriticalSection(&session->lock);
    if (current == NULL) {
        return;
    }
    for (int i = 0; i < session->meta.file_count; i++) {
        const MetaFile *file = &session->meta.files[i];
        if (file->pad || file->size == 0 || !current[i] || previous[i] || storage_file_sealed(session->storage, i)) {
            continue;
        }
        uint64_t first = file->offset / session->geometry.piece_length;
        uint64_t last = (file->offset + file->size - 1) / session->geometry.piece_length;
        for (uint64_t p = first; p <= last && p < session->geometry.piece_count; p++) {
            clear_piece_have(session, (uint32_t)p);
        }
    }
    memcpy(previous, current, (size_t)session->meta.file_count);
    free(current);
    session_recompute_wanted(session);
    peers_forget_wanted_change(session);
    seal_completed_files(session);
    session->resume_dirty = 1;
}

/* ========================================================== resume record */

typedef struct {
    uint8_t *data;
    size_t used;
    size_t capacity;
    int failed;
} ByteBuffer;

static void buffer_put(ByteBuffer *buffer, const void *bytes, size_t count)
{
    if (buffer->failed) {
        return;
    }
    if (buffer->used + count > buffer->capacity) {
        size_t capacity = buffer->capacity == 0 ? 4096 : buffer->capacity;
        while (capacity < buffer->used + count) {
            capacity *= 2;
        }
        uint8_t *grown = (uint8_t *)realloc(buffer->data, capacity);
        if (grown == NULL) {
            buffer->failed = 1;
            return;
        }
        buffer->data = grown;
        buffer->capacity = capacity;
    }
    memcpy(buffer->data + buffer->used, bytes, count);
    buffer->used += count;
}

static void buffer_u16(ByteBuffer *buffer, uint16_t value)
{
    uint8_t bytes[2] = { (uint8_t)value, (uint8_t)(value >> 8) };
    buffer_put(buffer, bytes, 2);
}

static void buffer_u32(ByteBuffer *buffer, uint32_t value)
{
    uint8_t bytes[4] = { (uint8_t)value, (uint8_t)(value >> 8), (uint8_t)(value >> 16), (uint8_t)(value >> 24) };
    buffer_put(buffer, bytes, 4);
}

static void buffer_u64(ByteBuffer *buffer, uint64_t value)
{
    buffer_u32(buffer, (uint32_t)value);
    buffer_u32(buffer, (uint32_t)(value >> 32));
}

typedef struct {
    const uint8_t *data;
    size_t length;
    size_t position;
    int failed;
} Reader;

static uint32_t reader_u32(Reader *reader)
{
    if (reader->failed || reader->length - reader->position < 4) {
        reader->failed = 1;
        return 0;
    }
    const uint8_t *p = reader->data + reader->position;
    reader->position += 4;
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

static uint64_t reader_u64(Reader *reader)
{
    uint64_t low = reader_u32(reader);
    uint64_t high = reader_u32(reader);
    return low | (high << 32);
}

static uint16_t reader_u16(Reader *reader)
{
    if (reader->failed || reader->length - reader->position < 2) {
        reader->failed = 1;
        return 0;
    }
    const uint8_t *p = reader->data + reader->position;
    reader->position += 2;
    return (uint16_t)(p[0] | (p[1] << 8));
}

static const uint8_t *reader_bytes(Reader *reader, size_t count)
{
    if (reader->failed || reader->length - reader->position < count) {
        reader->failed = 1;
        return NULL;
    }
    const uint8_t *p = reader->data + reader->position;
    reader->position += count;
    return p;
}

static void write_resume(TorSession *session)
{
    ByteBuffer buffer;
    memset(&buffer, 0, sizeof(buffer));
    buffer_u32(&buffer, RESUME_MAGIC);
    buffer_u32(&buffer, RESUME_VERSION);
    buffer_put(&buffer, session->info_hash, 20);
    uint32_t pieces = session->have_meta ? session->geometry.piece_count : 0;
    uint32_t files = session->have_meta ? (uint32_t)session->meta.file_count : 0;
    buffer_u32(&buffer, pieces);
    buffer_u32(&buffer, files);
    buffer_u64(&buffer, session->base_downloaded + session->session_downloaded);
    buffer_u64(&buffer, session->base_uploaded + session->session_uploaded);
    uint32_t bytes = bit_count_bytes(pieces);
    buffer_u32(&buffer, bytes);
    if (bytes > 0) {
        uint8_t *bits = (uint8_t *)calloc(bytes, 1);
        if (bits == NULL) {
            free(buffer.data);
            return;
        }
        for (uint32_t i = 0; i < pieces; i++) {
            if (session->have[i]) {
                bits[i >> 3] |= (uint8_t)(0x80u >> (i & 7));
            }
        }
        buffer_put(&buffer, bits, bytes);
        free(bits);
    }
    EnterCriticalSection(&session->lock);
    for (uint32_t i = 0; i < files; i++) {
        uint8_t flags[2];
        flags[0] = session->file_wanted[i] ? 1 : 0;
        flags[1] = session->storage != NULL && storage_file_sealed(session->storage, (int)i) ? 1 : 0;
        buffer_put(&buffer, flags, 2);
    }
    LeaveCriticalSection(&session->lock);
    const MetaTracker *trackers = session->have_meta ? session->meta.trackers : session->magnet.trackers;
    int tracker_count = session->have_meta ? session->meta.tracker_count : session->magnet.tracker_count;
    buffer_u16(&buffer, (uint16_t)tracker_count);
    for (int i = 0; i < tracker_count; i++) {
        size_t length = strlen(trackers[i].url);
        buffer_u16(&buffer, (uint16_t)length);
        buffer_put(&buffer, trackers[i].url, length);
    }
    char name_utf8[TOR_NAME_LEN * 3];
    int name_length = WideCharToMultiByte(CP_UTF8, 0, session->have_meta ? session->meta.name : session->magnet.display_name,
                                          -1, name_utf8, sizeof(name_utf8), NULL, NULL);
    if (name_length <= 0) {
        name_length = 1;
        name_utf8[0] = 0;
    }
    buffer_u16(&buffer, (uint16_t)(name_length - 1));
    buffer_put(&buffer, name_utf8, (size_t)(name_length - 1));
    uint8_t digest[20];
    if (!buffer.failed) {
        sha1_buffer(buffer.data, buffer.used, digest);
        buffer_put(&buffer, digest, 20);
    }
    if (!buffer.failed) {
        tor_write_file_atomic(session->resume_path, buffer.data, buffer.used);
    }
    free(buffer.data);
    session->resume_dirty = 0;
    session->resume_written = now_ms();
}

typedef struct {
    int valid;
    uint32_t pieces;
    uint32_t files;
    uint64_t downloaded;
    uint64_t uploaded;
    uint8_t *bitfield;
    uint8_t *flags;                   /* 2 bytes per file */
    MetaTracker trackers[TOR_MAX_TRACKERS];
    int tracker_count;
    wchar_t name[TOR_NAME_LEN];
    uint8_t info_hash[20];
} ResumeRecord;

static void resume_free(ResumeRecord *record)
{
    free(record->bitfield);
    free(record->flags);
    memset(record, 0, sizeof(*record));
}

static void resume_read(const wchar_t *path, ResumeRecord *record)
{
    memset(record, 0, sizeof(*record));
    size_t size = 0;
    uint8_t *data = tor_read_file(path, 64u * 1024u * 1024u, &size);
    if (data == NULL || size < 20 + 8) {
        free(data);
        return;
    }
    uint8_t digest[20];
    sha1_buffer(data, size - 20, digest);
    if (memcmp(digest, data + size - 20, 20) != 0) {
        free(data);
        return;
    }
    Reader reader;
    reader.data = data;
    reader.length = size - 20;
    reader.position = 0;
    reader.failed = 0;
    if (reader_u32(&reader) != RESUME_MAGIC || reader_u32(&reader) != RESUME_VERSION) {
        free(data);
        return;
    }
    const uint8_t *hash = reader_bytes(&reader, 20);
    if (hash != NULL) {
        memcpy(record->info_hash, hash, 20);
    }
    record->pieces = reader_u32(&reader);
    record->files = reader_u32(&reader);
    record->downloaded = reader_u64(&reader);
    record->uploaded = reader_u64(&reader);
    uint32_t bytes = reader_u32(&reader);
    if (reader.failed || record->pieces > TOR_MAX_METADATA / 20 || record->files > TOR_MAX_FILES ||
        bytes != bit_count_bytes(record->pieces)) {
        free(data);
        return;
    }
    const uint8_t *bits = reader_bytes(&reader, bytes);
    if (bits != NULL && bytes > 0) {
        record->bitfield = (uint8_t *)malloc(bytes);
        if (record->bitfield == NULL) {
            free(data);
            return;
        }
        memcpy(record->bitfield, bits, bytes);
    }
    const uint8_t *flags = reader_bytes(&reader, (size_t)record->files * 2);
    if (flags != NULL && record->files > 0) {
        record->flags = (uint8_t *)malloc((size_t)record->files * 2);
        if (record->flags == NULL) {
            free(record->bitfield);
            record->bitfield = NULL;
            free(data);
            return;
        }
        memcpy(record->flags, flags, (size_t)record->files * 2);
    }
    uint16_t tracker_count = reader_u16(&reader);
    for (uint16_t i = 0; i < tracker_count && !reader.failed; i++) {
        uint16_t length = reader_u16(&reader);
        const uint8_t *text = reader_bytes(&reader, length);
        int printable = text != NULL && length > 0;
        for (uint16_t k = 0; printable && k < length; k++) {
            printable = text[k] >= 0x21 && text[k] <= 0x7E;      /* same rule as meta_add_tracker */
        }
        if (printable && length < TOR_TRACKER_URL_LEN && record->tracker_count < TOR_MAX_TRACKERS) {
            memcpy(record->trackers[record->tracker_count].url, text, length);
            record->trackers[record->tracker_count].url[length] = 0;
            record->tracker_count++;
        }
    }
    uint16_t name_length = reader_u16(&reader);
    const uint8_t *name = reader_bytes(&reader, name_length);
    if (name != NULL) {
        tor_utf8_to_wide(name, name_length, record->name, TOR_NAME_LEN);
    }
    record->valid = !reader.failed;
    free(data);
    if (!record->valid) {
        resume_free(record);
    }
}

/* ===================================================== metadata -> session */

static void unwind_meta_arrays(TorSession *session)
{
    free(session->have);
    free(session->piece_wanted);
    free(session->availability);
    free(session->file_done);
    free(session->active_map);
    free(session->pub_have);
    free(session->file_wanted);
    free(session->visible_index);
    free(session->pub_files);
    session->have = NULL;
    session->piece_wanted = NULL;
    session->availability = NULL;
    session->file_done = NULL;
    session->active_map = NULL;
    session->pub_have = NULL;
    session->file_wanted = NULL;
    session->visible_index = NULL;
    session->pub_files = NULL;
}

/* Allocates every per-piece / per-file structure once metadata exists. Takes ownership of *meta. */
static int session_init_meta(TorSession *session, Meta *meta, wchar_t *error, size_t error_count)
{
    session->meta = *meta;
    memset(meta, 0, sizeof(*meta));
    session->geometry.piece_count = session->meta.piece_count;
    session->geometry.piece_length = session->meta.piece_length;
    session->geometry.total_size = session->meta.total_size;
    session->is_private = session->meta.is_private;
    size_t pieces = session->meta.piece_count;
    size_t files = (size_t)session->meta.file_count;
    session->have = (uint8_t *)calloc(pieces + 1, 1);
    session->piece_wanted = (uint8_t *)calloc(pieces + 1, 1);
    session->availability = (uint16_t *)calloc(pieces + 1, sizeof(uint16_t));
    session->file_done = (uint64_t *)calloc(files + 1, sizeof(uint64_t));
    session->active_map = (ActivePiece **)calloc(pieces + 1, sizeof(ActivePiece *));
    session->pub_have = (uint8_t *)calloc(pieces + 1, 1);
    session->file_wanted = (uint8_t *)calloc(files + 1, 1);
    session->visible_index = (int *)calloc(files + 1, sizeof(int));
    if (!session->have || !session->piece_wanted || !session->availability || !session->file_done ||
        !session->active_map || !session->pub_have || !session->file_wanted || !session->visible_index) {
        tor_wcslcpy(error, error_count, L"Out of memory.");
        unwind_meta_arrays(session);
        return 0;
    }
    int visible = 0;
    for (int i = 0; i < session->meta.file_count; i++) {
        if (!session->meta.files[i].pad) {
            session->file_wanted[i] = 1;
            session->visible_index[visible++] = i;
        }
    }
    session->visible_count = visible;
    session->pub_files = (TorFileInfo *)calloc((size_t)visible + 1, sizeof(TorFileInfo));
    if (session->pub_files == NULL) {
        tor_wcslcpy(error, error_count, L"Out of memory.");
        unwind_meta_arrays(session);
        return 0;
    }
    for (int v = 0; v < visible; v++) {
        const MetaFile *file = &session->meta.files[session->visible_index[v]];
        tor_wcslcpy(session->pub_files[v].path, TOR_PATH_LEN, file->path);
        session->pub_files[v].size = file->size;
        session->pub_files[v].wanted = 1;
    }
    session->storage = storage_create(&session->meta, session->save_dir, session->state_dir, session->job_id, error, error_count);
    if (session->storage == NULL) {
        unwind_meta_arrays(session);
        return 0;
    }
    EnterCriticalSection(&session->lock);
    session->have_meta = 1;                    /* published under the lock: tor_get_* read it there */
    session->stats.have_metadata = 1;
    tor_wcslcpy(session->stats.name, TOR_NAME_LEN, session->meta.name);
    tor_wcslcpy(session->stats.root, TOR_PATH_LEN, storage_root(session->storage));
    session->stats.total_size = session->meta.total_size;
    session->stats.file_count = visible;
    session->stats.pieces_total = (int)session->meta.piece_count;
    LeaveCriticalSection(&session->lock);
    return 1;
}

/* ================================================================ prepare */

static int piece_data_present(TorSession *session, uint32_t piece)
{
    uint64_t start = session_piece_offset(session, piece);
    uint64_t end = start + geometry_piece_size(&session->geometry, piece);
    for (int i = first_file_at(session, start); i < session->meta.file_count; i++) {
        const MetaFile *file = &session->meta.files[i];
        if (file->offset >= end) {
            break;
        }
        if (file->pad || file->size == 0) {
            continue;
        }
        if (session->file_wanted[i] && storage_file_on_disk(session->storage, i) == 0) {
            return 0;
        }
        if (!session->file_wanted[i] && storage_file_on_disk(session->storage, i) == 0 &&
            !storage_scratch_exists(session->storage)) {
            return 0;
        }
    }
    return 1;
}

static int full_recheck(TorSession *session)
{
    set_state(session, TOR_CHECKING);
    uint32_t count = session->geometry.piece_count;
    uint8_t *buffer = (uint8_t *)malloc(session->geometry.piece_length);
    if (buffer == NULL) {
        session_fail(session, L"Out of memory.");
        return 0;
    }
    uint64_t last_publish = 0;
    for (uint32_t p = 0; p < count; p++) {
        if (session_should_stop(session)) {
            free(buffer);
            return 0;
        }
        if (session->piece_wanted[p] && piece_data_present(session, p)) {
            uint32_t size = geometry_piece_size(&session->geometry, p);
            if (storage_read(session->storage, session_piece_offset(session, p), buffer, size)) {
                uint8_t digest[20];
                sha1_buffer(buffer, size, digest);
                if (memcmp(digest, session->meta.pieces + (size_t)p * 20, 20) == 0) {
                    session->have[p] = 1;
                    session->pieces_done++;
                }
            }
        }
        uint64_t now = now_ms();
        if (now - last_publish > 100) {
            last_publish = now;
            EnterCriticalSection(&session->lock);
            session->stats.checking_percent = (int)((uint64_t)p * 100 / count);
            LeaveCriticalSection(&session->lock);
        }
    }
    free(buffer);
    EnterCriticalSection(&session->lock);
    session->stats.checking_percent = 100;
    LeaveCriticalSection(&session->lock);
    return 1;
}

/* Trust a resume record, but only as far as the files on disk back it up. */
static void validate_resume_against_disk(TorSession *session)
{
    uint32_t count = session->geometry.piece_count;
    recompute_file_done(session);
    int scratch = storage_scratch_exists(session->storage);
    for (int i = 0; i < session->meta.file_count; i++) {
        const MetaFile *file = &session->meta.files[i];
        if (file->pad || file->size == 0) {
            continue;
        }
        uint64_t first = file->offset / session->geometry.piece_length;
        uint64_t last = (file->offset + file->size - 1) / session->geometry.piece_length;
        int bad = 0;
        if (session->file_wanted[i]) {
            if (session->file_done[i] > 0) {
                int64_t disk_size = storage_file_disk_size(session->storage, i);
                if (disk_size < 0) {
                    bad = 1;
                } else {
                    /* Highest verified byte inside this file. */
                    uint64_t needed = 0;
                    for (uint64_t p = last + 1; p > first; p--) {
                        uint32_t piece = (uint32_t)(p - 1);
                        if (session->have[piece]) {
                            uint64_t piece_end = session_piece_offset(session, piece) + geometry_piece_size(&session->geometry, piece);
                            uint64_t file_end = file->offset + file->size;
                            uint64_t high = piece_end < file_end ? piece_end : file_end;
                            needed = high - file->offset;
                            break;
                        }
                    }
                    if ((uint64_t)disk_size < needed) {
                        bad = 1;
                    }
                }
            }
        } else if (!scratch) {
            bad = session->file_done[i] > 0;
        }
        if (bad) {
            for (uint64_t p = first; p <= last && p < count; p++) {
                clear_piece_have(session, (uint32_t)p);
            }
        }
    }
}

/* Runs once per session when metadata is available and a worker starts. Returns 0 after setting a failure. */
static int prepare_storage(TorSession *session, ResumeRecord *resume)
{
    wchar_t error[TOR_ERROR_LEN];
    error[0] = 0;
    storage_scan_disk(session->storage);
    if (session->fresh && storage_root_exists(session->storage)) {
        storage_disown(session->storage);              /* never delete anything in a folder this job did not create */
        DeleteFileW(session->torrent_path);            /* the job never started: keep nothing that could adopt the folder */
        session_fail(session, L"The destination already exists. Choose another folder; existing files are never overwritten.");
        return 0;
    }
    if (!tor_make_dirs(session->save_dir)) {
        session_fail(session, L"The download folder could not be created.");
        return 0;
    }
    /* tor_open may have preloaded the stored piece map for display; build the real one from scratch. */
    memset(session->have, 0, session->geometry.piece_count);
    session->pieces_done = 0;
    int recheck = 0;
    if (resume != NULL && resume->valid && resume->pieces == session->geometry.piece_count &&
        resume->files == (uint32_t)session->meta.file_count && memcmp(resume->info_hash, session->info_hash, 20) == 0) {
        uint32_t count = session->geometry.piece_count;
        int spare_ok = 1;
        if (count % 8 != 0 && count > 0 && (resume->bitfield[count / 8] & (0xFFu >> (count % 8))) != 0) {
            spare_ok = 0;
        }
        if (spare_ok) {
            for (uint32_t p = 0; p < count; p++) {
                if ((resume->bitfield[p >> 3] >> (7 - (p & 7))) & 1) {
                    session->have[p] = 1;
                    session->pieces_done++;
                }
            }
            session_recompute_wanted(session);
            validate_resume_against_disk(session);
        } else {
            recheck = 1;
        }
    } else if (!session->fresh) {
        recheck = 1;
    }
    session_recompute_wanted(session);
    if (recheck) {
        memset(session->have, 0, session->geometry.piece_count);
        session->pieces_done = 0;
        if (!full_recheck(session)) {
            return 0;
        }
    }
    recompute_file_done(session);
    session_recompute_wanted(session);
    uint64_t remaining = 0;
    for (int i = 0; i < session->meta.file_count; i++) {
        if (file_is_wanted(session, i) && !storage_file_sealed(session->storage, i)) {
            uint64_t size = session->meta.files[i].size;
            remaining += size > session->file_done[i] ? size - session->file_done[i] : 0;
        }
    }
    if (remaining > 0 && !storage_free_space_ok(session->save_dir, remaining, error, TOR_ERROR_LEN)) {
        session_fail(session, error);
        return 0;
    }
    seal_completed_files(session);
    session->fresh = 0;
    session->resume_dirty = 1;
    return 1;
}

/* =========================================================== metadata fetch */

void session_note_metadata_size(TorSession *session, int64_t size)
{
    if (session->have_meta || size <= 0 || size > (int64_t)TOR_MAX_METADATA) {
        return;
    }
    if (session->md_buffer != NULL) {
        return;                         /* first advertised size wins; peers with other sizes are ignored */
    }
    int pieces = (int)((size + TOR_METADATA_PIECE - 1) / TOR_METADATA_PIECE);
    session->md_buffer = (uint8_t *)calloc((size_t)size, 1);
    session->md_state = (uint8_t *)calloc((size_t)pieces, 1);
    session->md_requested_at = (uint64_t *)calloc((size_t)pieces, sizeof(uint64_t));
    if (session->md_buffer == NULL || session->md_state == NULL || session->md_requested_at == NULL) {
        free(session->md_buffer);
        free(session->md_state);
        free(session->md_requested_at);
        session->md_buffer = NULL;
        session->md_state = NULL;
        session->md_requested_at = NULL;
        return;
    }
    session->md_size = size;
    session->md_piece_count = pieces;
    session->md_received = 0;
    session->md_progress_at = now_ms();
}

static void reset_metadata_fetch(TorSession *session);
static void publish_selection(TorSession *session);

int session_next_metadata_request(TorSession *session, Peer *peer)
{
    uint64_t now = now_ms();
    if (peer->metadata_size <= 0 || peer->metadata_rejected || peer->ext_metadata_id <= 0) {
        return 0;
    }
    /* A hostile peer could advertise a bogus size first. If nothing arrived for a while, follow another size. */
    if (session->md_buffer != NULL && peer->metadata_size != session->md_size && session->md_received == 0 &&
        now - session->md_progress_at > 20000) {
        reset_metadata_fetch(session);
    }
    if (session->md_buffer == NULL) {
        session_note_metadata_size(session, peer->metadata_size);
    }
    if (session->md_buffer == NULL || peer->metadata_size != session->md_size) {
        return 0;
    }
    if (peer->metadata_request_piece >= 0 && now - peer->metadata_request_time < 15000) {
        return 0;
    }
    for (int i = 0; i < session->md_piece_count; i++) {
        int missing = session->md_state[i] == 0 || (session->md_state[i] == 1 && now - session->md_requested_at[i] > 10000);
        if (missing) {
            char payload[64];
            int length = snprintf(payload, sizeof(payload), "d8:msg_typei0e5:piecei%dee", i);
            peer_send_ext(peer, peer->ext_metadata_id, (const uint8_t *)payload, (size_t)length);
            session->md_state[i] = 1;
            session->md_requested_at[i] = now;
            peer->metadata_request_piece = i;
            peer->metadata_request_time = now;
            return 1;
        }
    }
    return 0;
}

static void reset_metadata_fetch(TorSession *session)
{
    free(session->md_buffer);
    free(session->md_state);
    free(session->md_requested_at);
    session->md_buffer = NULL;
    session->md_state = NULL;
    session->md_requested_at = NULL;
    session->md_size = 0;
    session->md_piece_count = 0;
    session->md_received = 0;
    for (int i = 0; i < session->peer_count; i++) {
        session->peers[i]->metadata_request_piece = -1;
    }
}

/* All metadata pieces arrived: verify the hash, parse, persist and switch to downloading. */
static void finish_metadata(TorSession *session)
{
    uint8_t digest[20];
    sha1_buffer(session->md_buffer, (size_t)session->md_size, digest);
    wchar_t error[TOR_ERROR_LEN];
    error[0] = 0;
    Meta meta;
    if (memcmp(digest, session->info_hash, 20) != 0) {
        session_set_warning(session, L"Received metadata did not match the info hash; trying other peers.");
        for (int i = 0; i < session->md_piece_count; i++) {
            session->md_state[i] = 0;
        }
        session->md_received = 0;
        for (int i = 0; i < session->peer_count; i++) {
            session->peers[i]->metadata_request_piece = -1;
            if (session->peers[i]->metadata_size == session->md_size) {
                session->peers[i]->metadata_rejected = 1;      /* do not ask the same suspects again */
            }
        }
        return;
    }
    if (!meta_parse_info(session->md_buffer, (size_t)session->md_size, &meta, error, TOR_ERROR_LEN)) {
        session_fail(session, error);
        return;
    }
    for (int i = 0; i < session->magnet.tracker_count; i++) {
        meta_add_tracker(&meta, session->magnet.trackers[i].url);
    }
    size_t file_size = 0;
    uint8_t *torrent_file = meta_build_torrent_file(meta.info_raw, meta.info_length, meta.trackers, meta.tracker_count, &file_size);
    if (torrent_file != NULL) {
        tor_write_file_atomic(session->torrent_path, torrent_file, file_size);
        free(torrent_file);
    }
    reset_metadata_fetch(session);
    if (!session_init_meta(session, &meta, error, TOR_ERROR_LEN)) {
        meta_free(&meta);
        session_fail(session, error);
        return;
    }
    if (InterlockedCompareExchange(&session->hold, 0, 0)) {
        /* Only the list was asked for: publish it and stop before any content moves. */
        session_recompute_wanted(session);
        publish_selection(session);
        InterlockedExchange(&session->stop_requested, 1);
        return;
    }
    if (!prepare_storage(session, NULL)) {
        return;
    }
    session->prepared = 1;
    peers_on_metadata_ready(session);
    set_state(session, TOR_DOWNLOADING);
}

void session_on_metadata_message(TorSession *session, Peer *peer, const MetadataMsg *msg)
{
    if (session->have_meta || session->md_buffer == NULL || msg->piece < 0 || msg->piece >= session->md_piece_count) {
        return;
    }
    if (msg->msg_type == 2) {
        peer->metadata_rejected = 1;
        peer->metadata_request_piece = -1;
        if (session->md_state[msg->piece] == 1) {
            session->md_state[msg->piece] = 0;
        }
        return;
    }
    if (msg->msg_type != 1) {
        return;
    }
    size_t expected = TOR_METADATA_PIECE;
    if (msg->piece == session->md_piece_count - 1) {
        expected = (size_t)(session->md_size - (int64_t)msg->piece * TOR_METADATA_PIECE);
    }
    if (msg->data_length != expected) {
        peer->dead = 1;
        return;
    }
    peer->metadata_request_piece = -1;
    if (session->md_state[msg->piece] != 2) {
        memcpy(session->md_buffer + (size_t)msg->piece * TOR_METADATA_PIECE, msg->data, expected);
        session->md_state[msg->piece] = 2;
        session->md_received++;
        session->md_progress_at = now_ms();
        if (session->md_received == session->md_piece_count) {
            finish_metadata(session);
        }
    }
}

void session_serve_metadata(TorSession *session, Peer *peer, const MetadataMsg *msg)
{
    if (peer->ext_metadata_id <= 0) {
        return;
    }
    char header[96];
    int pieces = session->have_meta ? (int)((session->meta.info_length + TOR_METADATA_PIECE - 1) / TOR_METADATA_PIECE) : 0;
    if (!session->have_meta || msg->piece < 0 || msg->piece >= pieces) {
        int length = snprintf(header, sizeof(header), "d8:msg_typei2e5:piecei%dee", msg->piece);
        peer_send_ext(peer, peer->ext_metadata_id, (const uint8_t *)header, (size_t)length);
        return;
    }
    size_t offset = (size_t)msg->piece * TOR_METADATA_PIECE;
    size_t chunk = session->meta.info_length - offset;
    if (chunk > TOR_METADATA_PIECE) {
        chunk = TOR_METADATA_PIECE;
    }
    int header_length = snprintf(header, sizeof(header), "d8:msg_typei1e5:piecei%de10:total_sizei%uee", msg->piece,
                                 (unsigned)session->meta.info_length);
    uint8_t *payload = (uint8_t *)malloc((size_t)header_length + chunk);
    if (payload == NULL) {
        return;
    }
    memcpy(payload, header, (size_t)header_length);
    memcpy(payload + header_length, session->meta.info_raw + offset, chunk);
    peer_send_ext(peer, peer->ext_metadata_id, payload, (size_t)header_length + chunk);
    free(payload);
}

int session_ext_handshake_payload(TorSession *session, uint8_t *dest, size_t capacity)
{
    char text[256];
    int used = snprintf(text, sizeof(text), "d1:md11:ut_metadatai%de6:ut_pexi%dee", OUR_UT_METADATA, OUR_UT_PEX);
    if (session->have_meta) {
        used += snprintf(text + used, sizeof(text) - (size_t)used, "13:metadata_sizei%ue", (unsigned)session->meta.info_length);
    }
    if (session->bound_port > 0) {
        used += snprintf(text + used, sizeof(text) - (size_t)used, "1:pi%de", session->bound_port);
    }
    used += snprintf(text + used, sizeof(text) - (size_t)used, "4:reqqi250e1:v20:Delta Downloader 2.0e");
    if (used <= 0 || (size_t)used > capacity || (size_t)used >= sizeof(text)) {
        return 0;
    }
    memcpy(dest, text, (size_t)used);
    return used;
}

/* ============================================================ callbacks */

static void tracker_stats_callback(void *context, TrackerStats *stats)
{
    TorSession *session = (TorSession *)context;
    EnterCriticalSection(&session->lock);
    stats->uploaded = session->stats.uploaded;
    stats->downloaded = session->stats.downloaded;
    if (session->have_meta) {
        stats->left = session->stats.total_wanted > session->stats.done_wanted ?
                      session->stats.total_wanted - session->stats.done_wanted : 0;
    } else {
        stats->left = 1;
    }
    LeaveCriticalSection(&session->lock);
}

static void queue_peers(TorSession *session, const TorAddr *peers, int count)
{
    EnterCriticalSection(&session->lock);
    for (int i = 0; i < count && session->peer_queue_count < MAX_PEER_QUEUE; i++) {
        session->peer_queue[session->peer_queue_count++] = peers[i];
    }
    LeaveCriticalSection(&session->lock);
}

static void tracker_peers_callback(void *context, const TorAddr *peers, int count)
{
    queue_peers((TorSession *)context, peers, count);
}

static void dht_peers_callback(void *context, const TorAddr *peers, int count)
{
    queue_peers((TorSession *)context, peers, count);
}

int session_accept_incoming(TorSession *session, SOCKET socket_handle, const TorAddr *address, const uint8_t handshake[68])
{
    int taken = 0;
    EnterCriticalSection(&session->lock);
    if (InterlockedCompareExchange(&session->worker_running, 0, 0) && session->incoming_queue_count < MAX_INCOMING_QUEUE) {
        IncomingConn *entry = &session->incoming_queue[session->incoming_queue_count++];
        entry->socket_handle = socket_handle;
        entry->addr = *address;
        memcpy(entry->handshake, handshake, 68);
        taken = 1;
    }
    LeaveCriticalSection(&session->lock);
    return taken;
}

void tor_test_add_peer(TorSession *session, TorAddr address)
{
    EnterCriticalSection(&session->lock);
    if (session->injected_queue_count < 16) {
        session->injected_queue[session->injected_queue_count++] = address;
    }
    LeaveCriticalSection(&session->lock);
}

static void start_dht_and_trackers(TorSession *session)
{
    const MetaTracker *list = session->have_meta ? session->meta.trackers : session->magnet.trackers;
    int count = session->have_meta ? session->meta.tracker_count : session->magnet.tracker_count;
    for (int i = 0; i < count && session->tracker_count < TOR_MAX_TRACKERS; i++) {
        TrackerClient *client = tracker_start(list[i].url, session->info_hash, session->peer_id,
                                              session->bound_port > 0 ? session->bound_port : 6881,
                                              tracker_stats_callback, tracker_peers_callback, session);
        if (client != NULL) {
            session->trackers[session->tracker_count++] = client;
        }
    }
    if (!session->is_private && dht_start(tor_loopback_mode())) {
        dht_set_state_dir(session->state_dir);
        session->dht_search = dht_search_add(session->info_hash, session->bound_port, dht_peers_callback, session);
    }
}

static void stop_trackers_and_dht(TorSession *session)
{
    for (int i = 0; i < session->tracker_count; i++) {
        tracker_request_stop(session->trackers[i]);
    }
    uint64_t deadline = now_ms() + 2500;
    for (int i = 0; i < session->tracker_count; i++) {
        uint64_t now = now_ms();
        DWORD wait = deadline > now ? (DWORD)(deadline - now) : 0;
        tracker_wait_stopped(session->trackers[i], wait);
    }
    for (int i = 0; i < session->tracker_count; i++) {
        tracker_destroy(session->trackers[i]);
        session->trackers[i] = NULL;
    }
    session->tracker_count = 0;
    if (session->dht_search != NULL) {
        dht_search_remove(session->dht_search);
        session->dht_search = NULL;
    }
}

/* ============================================================== publishing */

static void publish_stats(TorSession *session, uint64_t now)
{
    TrackerStatus statuses[TOR_MAX_TRACKERS];
    int tracker_count = session->tracker_count;
    for (int i = 0; i < tracker_count; i++) {
        tracker_get_status(session->trackers[i], &statuses[i]);          /* outside the session lock */
    }
    int seeds = 0;
    int ready = peers_count_ready(session, &seeds);
    peers_publish(session);
    EnterCriticalSection(&session->lock);
    TorStats *stats = &session->stats;
    stats->downloaded = session->base_downloaded + session->session_downloaded;
    stats->uploaded = session->base_uploaded + session->session_uploaded;
    stats->down_rate = session->down_rate;
    stats->up_rate = session->up_rate;
    stats->peers_connected = ready;
    stats->seeds_connected = seeds;
    stats->peers_known = session->known_count;
    stats->pieces_done = session->pieces_done;
    stats->trackers_total = session->have_meta ? session->meta.tracker_count : session->magnet.tracker_count;
    int working = 0;
    for (int i = 0; i < tracker_count && i < TOR_MAX_TRACKERS; i++) {
        TorTrackerInfo *info = &session->pub_trackers[i];
        const MetaTracker *list = session->have_meta ? session->meta.trackers : session->magnet.trackers;
        tor_strlcpy(info->url, sizeof(info->url), list[i].url);
        info->state = statuses[i].state;
        info->peers = statuses[i].peers;
        tor_strlcpy(info->message, sizeof(info->message), statuses[i].message);
        if (statuses[i].state == 1) {
            working++;
        }
    }
    session->pub_tracker_count = tracker_count;
    stats->trackers_working = working;
    stats->dht_nodes = session->dht_search != NULL ? dht_search_nodes(session->dht_search) : 0;
    if (session->have_meta) {
        uint64_t total_wanted = 0;
        uint64_t done_wanted = 0;
        for (int v = 0; v < session->visible_count; v++) {
            int index = session->visible_index[v];
            uint64_t size = session->meta.files[index].size;
            session->pub_files[v].done = session->file_done[index] > size ? size : session->file_done[index];
            session->pub_files[v].wanted = session->file_wanted[index];
            if (session->file_wanted[index]) {
                total_wanted += size;
                done_wanted += session->pub_files[v].done;
            }
        }
        stats->total_wanted = total_wanted;
        stats->done_wanted = done_wanted;
        memcpy(session->pub_have, session->have, session->geometry.piece_count);
    }
    LeaveCriticalSection(&session->lock);
    session->last_publish = now;
}

static void update_session_rates(TorSession *session, uint64_t now)
{
    uint64_t elapsed = now - session->rate_window_start;
    if (elapsed >= 500) {
        double seconds = (double)elapsed / 1000.0;
        double down = (double)(session->session_downloaded - session->rate_down_mark) / seconds;
        double up = (double)(session->session_uploaded - session->rate_up_mark) / seconds;
        session->down_rate = session->down_rate * 0.6 + down * 0.4;
        session->up_rate = session->up_rate * 0.6 + up * 0.4;
        session->rate_down_mark = session->session_downloaded;
        session->rate_up_mark = session->session_uploaded;
        session->rate_window_start = now;
    }
}

/* ============================================================== worker */

static void drain_queues(TorSession *session)
{
    TorAddr peers[MAX_PEER_QUEUE];
    TorAddr injected[16];
    IncomingConn incoming[MAX_INCOMING_QUEUE];
    int peer_count, injected_count, incoming_count;
    EnterCriticalSection(&session->lock);
    peer_count = session->peer_queue_count;
    memcpy(peers, session->peer_queue, (size_t)peer_count * sizeof(TorAddr));
    session->peer_queue_count = 0;
    injected_count = session->injected_queue_count;
    memcpy(injected, session->injected_queue, (size_t)injected_count * sizeof(TorAddr));
    session->injected_queue_count = 0;
    incoming_count = session->incoming_queue_count;
    memcpy(incoming, session->incoming_queue, (size_t)incoming_count * sizeof(IncomingConn));
    session->incoming_queue_count = 0;
    LeaveCriticalSection(&session->lock);
    for (int i = 0; i < peer_count; i++) {
        known_add(session, &peers[i], 0);
    }
    for (int i = 0; i < injected_count; i++) {
        known_add(session, &injected[i], 1);
    }
    for (int i = 0; i < incoming_count; i++) {
        peers_add_incoming(session, incoming[i].socket_handle, &incoming[i].addr, incoming[i].handshake);
    }
}

static int seeding_goal_reached(TorSession *session)
{
    if (session->seed_ratio < 0) {
        return 0;
    }
    if (session->seed_ratio == 0) {
        return 1;
    }
    uint64_t total_wanted;
    EnterCriticalSection(&session->lock);
    total_wanted = session->stats.total_wanted;
    LeaveCriticalSection(&session->lock);
    uint64_t uploaded = session->base_uploaded + session->session_uploaded;
    uint64_t target = 0;
    if (!tor_mul_u64(total_wanted, (uint64_t)session->seed_ratio, &target)) {
        return 0;                                 /* the goal does not fit in 64 bits: never reached */
    }
    return uploaded >= target / 100 + (target % 100 != 0 ? 1 : 0);     /* uploaded * 100 >= target, without overflow */
}

static DWORD WINAPI worker_main(LPVOID parameter)
{
    TorSession *session = (TorSession *)parameter;
    uint64_t last_tick = 0;
    int finished = 0;
    uint8_t *previous_wanted = NULL;
    ResumeRecord resume;
    memset(&resume, 0, sizeof(resume));
    InterlockedExchange(&session->worker_running, 1);
    if (session->bound_port == 0 && session->listen_port > 0) {
        session->bound_port = global_ensure_listener(session->listen_port);
        if (session->bound_port == 0) {
            session_set_warning(session, L"Could not listen for incoming connections; using outgoing connections only.");
        }
    }
    global_register_session(session, session->info_hash);
    if (session->have_meta) {
        if (!session->prepared) {
            resume_read(session->resume_path, &resume);
            if (resume.valid && memcmp(resume.info_hash, session->info_hash, 20) != 0) {
                resume_free(&resume);
            }
            EnterCriticalSection(&session->lock);
            /* Flags from the stored run apply only when the caller has not chosen files itself. */
            if (resume.valid && !session->user_wanted_set && resume.files == (uint32_t)session->meta.file_count) {
                for (uint32_t i = 0; i < resume.files; i++) {
                    if (!session->meta.files[i].pad) {
                        session->file_wanted[i] = (resume.flags[i * 2] != 0) ? 1 : 0;
                    }
                }
            }
            LeaveCriticalSection(&session->lock);
            session_recompute_wanted(session);
            if (prepare_storage(session, &resume)) {
                session->prepared = 1;
                if (resume.valid) {
                    session->base_downloaded = resume.downloaded;
                    session->base_uploaded = resume.uploaded;
                }
            }
            resume_free(&resume);
        }
        if (current_state(session) != TOR_FAILED && !session_should_stop(session)) {
            set_state(session, TOR_DOWNLOADING);
        }
    } else {
        set_state(session, TOR_METADATA);
    }
    if (current_state(session) != TOR_FAILED && !session_should_stop(session)) {
        start_dht_and_trackers(session);
        if (session->have_meta) {
            previous_wanted = (uint8_t *)malloc((size_t)session->meta.file_count);
            if (previous_wanted != NULL) {
                EnterCriticalSection(&session->lock);
                memcpy(previous_wanted, session->file_wanted, (size_t)session->meta.file_count);
                LeaveCriticalSection(&session->lock);
            }
        }
    }
    uint64_t now = now_ms();
    session->rate_window_start = now;
    session->last_publish = 0;
    session->no_peers_since = now;
    while (!session_should_stop(session)) {
        now = now_ms();
        drain_queues(session);
        if (session->have_meta && previous_wanted == NULL) {
            previous_wanted = (uint8_t *)malloc((size_t)session->meta.file_count);
            if (previous_wanted != NULL) {
                EnterCriticalSection(&session->lock);
                memcpy(previous_wanted, session->file_wanted, (size_t)session->meta.file_count);
                LeaveCriticalSection(&session->lock);
            }
        }
        if (session->have_meta && previous_wanted != NULL && InterlockedExchange(&session->wanted_dirty, 0)) {
            apply_wanted_changes(session, previous_wanted);
        }
        peers_poll(session, 20);
        if (session_should_stop(session)) {
            break;
        }
        now = now_ms();
        if (now - last_tick >= 20) {
            last_tick = now;
            peers_tick(session, now);
        }
        update_session_rates(session, now);

        int ready = peers_count_ready(session, NULL);
        if (ready > 0) {
            session->no_peers_since = now;
            if (session->warned_no_peers) {
                session->warned_no_peers = 0;
                EnterCriticalSection(&session->lock);
                if (wcscmp(session->stats.error, WARNING_NO_PEERS) == 0) {
                    session->stats.error[0] = 0;
                }
                LeaveCriticalSection(&session->lock);
            }
        } else if (!session->seeding && now - session->no_peers_since > 20000 && !session->warned_no_peers) {
            session->warned_no_peers = 1;
            session_set_warning(session, WARNING_NO_PEERS);
        }
        int starving = ready < 5 && !session->seeding;
        if (session->dht_search != NULL) {
            dht_search_urgent(session->dht_search, starving);
        }
        if (starving && ready == 0 && now - session->no_peers_since > 10000) {
            for (int i = 0; i < session->tracker_count; i++) {
                tracker_poke(session->trackers[i]);
            }
        }

        if (session->have_meta && session->prepared) {
            if (session->needed_pieces == 0) {
                if (!session->seeding) {
                    session->seeding = 1;
                    seal_completed_files(session);
                    write_resume(session);
                    if (!session->completed_announced) {
                        session->completed_announced = 1;
                        for (int i = 0; i < session->tracker_count; i++) {
                            tracker_notify_completed(session->trackers[i]);
                        }
                    }
                    publish_stats(session, now);
                }
                if (seeding_goal_reached(session)) {
                    finished = 1;                 /* goal already met: never show Seeding, go on to Finished */
                    break;
                }
                set_state(session, TOR_SEEDING);
            } else {
                if (session->seeding) {
                    session->seeding = 0;
                    session->completed_announced = 0;
                }
                if (current_state(session) != TOR_CHECKING) {
                    set_state(session, TOR_DOWNLOADING);
                }
            }
        }
        if (now - session->last_publish >= PUBLISH_INTERVAL_MS) {
            publish_stats(session, now);
        }
        if (session->have_meta && session->resume_dirty && now - session->resume_written >= RESUME_INTERVAL_MS) {
            write_resume(session);
        }
    }

    /* Shutdown sequence: announce stopped, close sockets, flush files, write resume data. */
    stop_trackers_and_dht(session);
    global_unregister_session(session);
    peers_free_all(session);
    active_free_all(session);
    EnterCriticalSection(&session->lock);
    for (int i = 0; i < session->incoming_queue_count; i++) {
        closesocket(session->incoming_queue[i].socket_handle);
    }
    session->incoming_queue_count = 0;
    LeaveCriticalSection(&session->lock);
    if (session->storage != NULL) {
        storage_close_all(session->storage);
    }
    publish_stats(session, now_ms());
    if (session->have_meta && session->prepared) {
        write_resume(session);
    } else if (!session->have_meta) {
        write_resume(session);
    }
    free(previous_wanted);
    reset_metadata_fetch(session);
    TorState state = current_state(session);
    if (state != TOR_FAILED) {
        set_state(session, finished ? TOR_FINISHED : TOR_STOPPED);
    }
    EnterCriticalSection(&session->lock);
    session->stats.down_rate = 0;
    session->stats.up_rate = 0;
    session->stats.peers_connected = 0;
    session->stats.seeds_connected = 0;
    session->pub_peer_count = 0;
    LeaveCriticalSection(&session->lock);
    InterlockedExchange(&session->worker_running, 0);
    return 0;
}

/* =================================================================== API */

static void make_peer_id(uint8_t peer_id[20])
{
    static const char alphabet[] = "abcdefghijklmnopqrstuvwxyz0123456789";
    memcpy(peer_id, "-DD2000-", 8);
    uint8_t random[12];
    random_bytes(random, sizeof(random));
    for (int i = 0; i < 12; i++) {
        peer_id[8 + i] = (uint8_t)alphabet[random[i] % (sizeof(alphabet) - 1)];
    }
}

static void build_default_pub_trackers(TorSession *session, const MetaTracker *list, int count)
{
    session->pub_tracker_count = count;
    for (int i = 0; i < count && i < TOR_MAX_TRACKERS; i++) {
        memset(&session->pub_trackers[i], 0, sizeof(session->pub_trackers[i]));
        tor_strlcpy(session->pub_trackers[i].url, sizeof(session->pub_trackers[i].url), list[i].url);
    }
    session->stats.trackers_total = count;
}

/* Publishes the file selection and progress totals. Used while no worker is running; a running
   worker publishes the same fields itself in publish_stats. */
static void publish_selection(TorSession *session)
{
    EnterCriticalSection(&session->lock);
    uint64_t total_wanted = 0;
    uint64_t done_wanted = 0;
    for (int v = 0; v < session->visible_count; v++) {
        int index = session->visible_index[v];
        uint64_t size = session->meta.files[index].size;
        session->pub_files[v].done = session->file_done[index] > size ? size : session->file_done[index];
        session->pub_files[v].wanted = session->file_wanted[index];
        if (session->file_wanted[index]) {
            total_wanted += size;
            done_wanted += session->pub_files[v].done;
        }
    }
    session->stats.total_wanted = total_wanted;
    session->stats.done_wanted = done_wanted;
    session->stats.pieces_done = session->pieces_done;
    session->stats.downloaded = session->base_downloaded + session->session_downloaded;
    session->stats.uploaded = session->base_uploaded + session->session_uploaded;
    memcpy(session->pub_have, session->have, session->geometry.piece_count);
    LeaveCriticalSection(&session->lock);
}

/* Loads the stored file selection and verified-piece map at open time, so a session that has
   not been started yet already reports its real progress and choices. The worker still
   validates the map against the disk when it starts (prepare_storage). */
static void preload_resume(TorSession *session)
{
    ResumeRecord resume;
    memset(&resume, 0, sizeof(resume));
    resume_read(session->resume_path, &resume);
    uint32_t count = session->geometry.piece_count;
    int usable = resume.valid && memcmp(resume.info_hash, session->info_hash, 20) == 0 &&
                 resume.pieces == count && resume.files == (uint32_t)session->meta.file_count;
    if (usable && count % 8 != 0 && count > 0 && (resume.bitfield[count / 8] & (0xFFu >> (count % 8))) != 0) {
        usable = 0;                                /* spare bits set: the record is not trustworthy */
    }
    if (usable) {
        EnterCriticalSection(&session->lock);
        for (uint32_t i = 0; i < resume.files; i++) {
            if (!session->meta.files[i].pad) {
                session->file_wanted[i] = (resume.flags[i * 2] != 0) ? 1 : 0;
            }
        }
        LeaveCriticalSection(&session->lock);
        for (uint32_t p = 0; p < count; p++) {
            if ((resume.bitfield[p >> 3] >> (7 - (p & 7))) & 1) {
                session->have[p] = 1;
                session->pieces_done++;
            }
        }
        session->base_downloaded = resume.downloaded;
        session->base_uploaded = resume.uploaded;
    }
    resume_free(&resume);
    session_recompute_wanted(session);
    storage_scan_disk(session->storage);           /* the validation below needs to know which files exist */
    validate_resume_against_disk(session);         /* never show progress the files on disk do not back */
    session_recompute_wanted(session);
    publish_selection(session);
}

TorSession *tor_open(const TorConfig *config, wchar_t *error, size_t error_count)
{
    wchar_t scratch[TOR_ERROR_LEN];
    if (error == NULL || error_count == 0) {
        error = scratch;
        error_count = TOR_ERROR_LEN;
    }
    error[0] = 0;
    if (config == NULL || config->state_dir == NULL || config->save_dir == NULL) {
        tor_wcslcpy(error, error_count, L"Invalid torrent configuration.");
        return NULL;
    }
    if (!tor_global_init()) {
        tor_wcslcpy(error, error_count, L"Network initialisation failed.");
        return NULL;
    }
    TorSession *session = (TorSession *)calloc(1, sizeof(TorSession));
    if (session == NULL) {
        tor_wcslcpy(error, error_count, L"Out of memory.");
        return NULL;
    }
    InitializeCriticalSection(&session->lock);
    tor_wcslcpy(session->state_dir, TOR_PATH_LEN, config->state_dir);
    size_t state_length = wcslen(session->state_dir);
    while (state_length > 3 && (session->state_dir[state_length - 1] == L'\\' || session->state_dir[state_length - 1] == L'/')) {
        session->state_dir[--state_length] = 0;
    }
    tor_wcslcpy(session->save_dir, TOR_PATH_LEN, config->save_dir);
    session->job_id = config->job_id;
    session->listen_port = config->listen_port > 0 && config->listen_port < 65536 ? config->listen_port : 0;
    session->max_peers = config->max_peers > 0 ? (config->max_peers > 400 ? 400 : config->max_peers) : 60;
    session->seed_ratio = config->seed_ratio_percent;
    session->host = config->host;
    session->hold = config->hold_after_metadata ? 1 : 0;
    session->known = (Known *)calloc(MAX_KNOWN_PEERS, sizeof(Known));
    if (session->known == NULL) {
        tor_wcslcpy(error, error_count, L"Out of memory.");
        DeleteCriticalSection(&session->lock);
        free(session);
        return NULL;
    }
    tor_wformat(session->torrent_path, TOR_PATH_LEN, L"%ls\\job-%u.torrent", session->state_dir, (unsigned)session->job_id);
    tor_wformat(session->resume_path, TOR_PATH_LEN, L"%ls\\job-%u.resume", session->state_dir, (unsigned)session->job_id);
    make_peer_id(session->peer_id);

    size_t stored_size = 0;
    uint8_t *stored = tor_read_file(session->torrent_path, TOR_MAX_METADATA + 4096, &stored_size);
    int resume_exists = tor_path_exists(session->resume_path);
    Meta meta;
    memset(&meta, 0, sizeof(meta));
    int have_meta = 0;
    int ok = 1;
    if (config->torrent != NULL && config->torrent_size > 0) {
        have_meta = meta_parse_torrent(config->torrent, config->torrent_size, &meta, error, error_count);
        ok = have_meta;
        if (ok) {
            int same_stored = 0;
            if (stored != NULL) {
                Meta old;
                wchar_t ignored[TOR_ERROR_LEN];
                if (meta_parse_torrent(stored, stored_size, &old, ignored, TOR_ERROR_LEN)) {
                    same_stored = memcmp(old.info_hash, meta.info_hash, 20) == 0;
                    meta_free(&old);
                }
            }
            if (!same_stored) {
                DeleteFileW(session->resume_path);
                wchar_t skip_path[TOR_PATH_LEN];
                tor_wformat(skip_path, TOR_PATH_LEN, L"%ls\\job-%u.skip", session->state_dir, (unsigned)session->job_id);
                DeleteFileW(skip_path);
                session->fresh = 1;
                if (!tor_write_file_atomic(session->torrent_path, config->torrent, config->torrent_size)) {
                    tor_wcslcpy(error, error_count, L"Could not write the job state folder.");
                    ok = 0;
                }
            }
        }
    } else if (config->magnet != NULL && config->magnet[0] != 0) {
        ok = magnet_parse(config->magnet, &session->magnet, error, error_count);
        if (ok) {
            if (stored != NULL) {
                Meta old;
                wchar_t ignored[TOR_ERROR_LEN];
                if (meta_parse_torrent(stored, stored_size, &old, ignored, TOR_ERROR_LEN) &&
                    memcmp(old.info_hash, session->magnet.info_hash, 20) == 0) {
                    meta = old;
                    have_meta = 1;
                } else {
                    meta_free(&old);
                    DeleteFileW(session->torrent_path);
                    DeleteFileW(session->resume_path);
                    session->fresh = 1;
                }
            } else {
                ResumeRecord record;
                resume_read(session->resume_path, &record);
                if (!record.valid || memcmp(record.info_hash, session->magnet.info_hash, 20) != 0) {
                    DeleteFileW(session->resume_path);
                    session->fresh = 1;
                }
                resume_free(&record);
            }
        }
    } else if (stored != NULL) {
        have_meta = meta_parse_torrent(stored, stored_size, &meta, error, error_count);
        ok = have_meta;
    } else {
        ResumeRecord record;
        resume_read(session->resume_path, &record);
        if (record.valid && record.pieces == 0) {
            memcpy(session->magnet.info_hash, record.info_hash, 20);
            for (int i = 0; i < record.tracker_count; i++) {
                session->magnet.trackers[i] = record.trackers[i];
            }
            session->magnet.tracker_count = record.tracker_count;
            tor_wcslcpy(session->magnet.display_name, TOR_NAME_LEN, record.name);
            resume_free(&record);
        } else {
            resume_free(&record);
            tor_wcslcpy(error, error_count, L"No torrent, magnet link or stored job state was supplied.");
            ok = 0;
        }
    }
    (void)resume_exists;
    free(stored);
    if (ok && have_meta) {
        memcpy(session->info_hash, meta.info_hash, 20);
        for (int i = 0; i < session->magnet.tracker_count; i++) {
            meta_add_tracker(&meta, session->magnet.trackers[i].url);
        }
        ok = session_init_meta(session, &meta, error, error_count);
        if (!ok) {
            meta_free(&meta);
        } else {
            build_default_pub_trackers(session, session->meta.trackers, session->meta.tracker_count);
            if (session->fresh) {
                session_recompute_wanted(session);
                publish_selection(session);
            } else {
                preload_resume(session);
            }
        }
    } else if (ok) {
        memcpy(session->info_hash, session->magnet.info_hash, 20);
        tor_wcslcpy(session->stats.name, TOR_NAME_LEN, session->magnet.display_name);
        build_default_pub_trackers(session, session->magnet.trackers, session->magnet.tracker_count);
    }
    if (!ok) {
        meta_free(&meta);
        meta_free(&session->meta);                 /* session_init_meta took ownership before it failed */
        free(session->known);
        DeleteCriticalSection(&session->lock);
        free(session);
        return NULL;
    }
    memcpy(session->stats.info_hash, session->info_hash, 20);
    session->stats.state = TOR_STOPPED;
    return session;
}

int tor_start(TorSession *session)
{
    if (session == NULL) {
        return 0;
    }
    if (InterlockedCompareExchange(&session->worker_running, 0, 0)) {
        return 1;
    }
    if (current_state(session) == TOR_FAILED) {
        return 0;
    }
    if (session->thread != NULL) {
        WaitForSingleObject(session->thread, INFINITE);
        CloseHandle(session->thread);
        session->thread = NULL;
    }
    InterlockedExchange(&session->stop_requested, 0);
    InterlockedExchange(&session->worker_running, 1);
    session->thread = CreateThread(NULL, 1024 * 1024, worker_main, session, 0, NULL);
    if (session->thread == NULL) {
        InterlockedExchange(&session->worker_running, 0);
        return 0;
    }
    return 1;
}

void tor_stop(TorSession *session)
{
    if (session != NULL) {
        InterlockedExchange(&session->stop_requested, 1);
    }
}

int tor_wait_stopped(TorSession *session, DWORD milliseconds)
{
    if (session == NULL || session->thread == NULL) {
        return 1;
    }
    return WaitForSingleObject(session->thread, milliseconds) == WAIT_OBJECT_0;
}

static void join_worker(TorSession *session)
{
    tor_stop(session);
    if (session->thread != NULL) {
        WaitForSingleObject(session->thread, INFINITE);
        CloseHandle(session->thread);
        session->thread = NULL;
    }
}

static void destroy_session(TorSession *session)
{
    free(session->md_buffer);
    free(session->md_state);
    free(session->md_requested_at);
    if (session->storage != NULL) {
        storage_destroy(session->storage);
    }
    meta_free(&session->meta);
    unwind_meta_arrays(session);
    free(session->known);
    free(session->peers);
    DeleteCriticalSection(&session->lock);
    free(session);
}

void tor_close(TorSession *session)
{
    if (session == NULL) {
        return;
    }
    join_worker(session);
    destroy_session(session);
}

void tor_close_and_purge(TorSession *session, int delete_partial_files)
{
    if (session == NULL) {
        return;
    }
    join_worker(session);
    if (session->storage != NULL) {
        storage_purge(session->storage, delete_partial_files);
    }
    DeleteFileW(session->torrent_path);
    DeleteFileW(session->resume_path);
    wchar_t skip_path[TOR_PATH_LEN];
    tor_wformat(skip_path, TOR_PATH_LEN, L"%ls\\job-%u.skip", session->state_dir, (unsigned)session->job_id);
    DeleteFileW(skip_path);
    destroy_session(session);
}

void tor_get_stats(TorSession *session, TorStats *out)
{
    EnterCriticalSection(&session->lock);
    *out = session->stats;
    LeaveCriticalSection(&session->lock);
}

int tor_get_files(TorSession *session, TorFileInfo *out, int capacity)
{
    EnterCriticalSection(&session->lock);
    int count = session->have_meta ? session->visible_count : 0;
    if (count > capacity) {
        count = capacity;
    }
    for (int i = 0; i < count; i++) {
        out[i] = session->pub_files[i];
    }
    LeaveCriticalSection(&session->lock);
    return count;
}

int tor_get_peers(TorSession *session, TorPeerInfo *out, int capacity)
{
    EnterCriticalSection(&session->lock);
    int count = session->pub_peer_count < capacity ? session->pub_peer_count : capacity;
    for (int i = 0; i < count; i++) {
        out[i] = session->pub_peers[i];
    }
    LeaveCriticalSection(&session->lock);
    return count;
}

int tor_get_trackers(TorSession *session, TorTrackerInfo *out, int capacity)
{
    EnterCriticalSection(&session->lock);
    int count = session->pub_tracker_count < capacity ? session->pub_tracker_count : capacity;
    for (int i = 0; i < count; i++) {
        out[i] = session->pub_trackers[i];
    }
    LeaveCriticalSection(&session->lock);
    return count;
}

int tor_get_piece_map(TorSession *session, unsigned char *out, int capacity)
{
    if (capacity <= 0) {
        return 0;
    }
    EnterCriticalSection(&session->lock);
    uint64_t pieces = session->have_meta ? session->geometry.piece_count : 0;
    if (pieces == 0) {
        LeaveCriticalSection(&session->lock);
        return 0;
    }
    for (int cell = 0; cell < capacity; cell++) {
        uint64_t first = (uint64_t)cell * pieces / (uint64_t)capacity;
        uint64_t last = (uint64_t)(cell + 1) * pieces / (uint64_t)capacity;
        if (last <= first) {
            last = first + 1;
        }
        if (last > pieces) {
            last = pieces;
            if (first >= last) {
                first = last - 1;
            }
        }
        uint64_t have = 0;
        for (uint64_t p = first; p < last; p++) {
            have += session->pub_have[p] ? 1 : 0;
        }
        out[cell] = (unsigned char)(have * 255 / (last - first));
    }
    LeaveCriticalSection(&session->lock);
    return capacity;
}

int tor_set_file_wanted(TorSession *session, int index, int wanted)
{
    int ok = 0;
    EnterCriticalSection(&session->lock);
    if (session->have_meta && index >= 0 && index < session->visible_count) {
        int internal = session->visible_index[index];
        session->file_wanted[internal] = wanted ? 1 : 0;
        session->pub_files[index].wanted = wanted ? 1 : 0;
        session->user_wanted_set = 1;
        ok = 1;
    }
    LeaveCriticalSection(&session->lock);
    if (ok) {
        InterlockedExchange(&session->wanted_dirty, 1);
        if (!InterlockedCompareExchange(&session->worker_running, 0, 0)) {
            /* No worker is running to react. A file selected after being skipped has its boundary
               pieces only in the scratch file, so those pieces must be fetched again. */
            session_recompute_wanted(session);
            storage_scan_disk(session->storage);
            validate_resume_against_disk(session);
            session_recompute_wanted(session);
            publish_selection(session);
            write_resume(session);                 /* keep the choice if the app closes before the job runs */
        }
    }
    return ok;
}

void tor_set_hold(TorSession *session, int hold)
{
    if (session != NULL) {
        InterlockedExchange(&session->hold, hold ? 1 : 0);
    }
}

void tor_set_limits(TorSession *session, int max_peers, int seed_ratio_percent)
{
    session->max_peers = max_peers > 0 ? (max_peers > 400 ? 400 : max_peers) : 60;
    session->seed_ratio = seed_ratio_percent;
}
