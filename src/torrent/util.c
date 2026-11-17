/* Small shared helpers: SHA-1, random, string and file utilities, address parsing. */
#include "tor_internal.h"
#include <bcrypt.h>

/* ------------------------------------------------------------------ SHA-1 */

static uint32_t rotate_left(uint32_t value, int bits)
{
    return (value << bits) | (value >> (32 - bits));
}

static void sha1_process_block(uint32_t state[5], const uint8_t block[64])
{
    uint32_t w[80];
    for (int i = 0; i < 16; i++) {
        w[i] = ((uint32_t)block[i * 4] << 24) | ((uint32_t)block[i * 4 + 1] << 16) |
               ((uint32_t)block[i * 4 + 2] << 8) | (uint32_t)block[i * 4 + 3];
    }
    for (int i = 16; i < 80; i++) {
        w[i] = rotate_left(w[i - 3] ^ w[i - 8] ^ w[i - 14] ^ w[i - 16], 1);
    }
    uint32_t a = state[0], b = state[1], c = state[2], d = state[3], e = state[4];
    for (int i = 0; i < 80; i++) {
        uint32_t f, k;
        if (i < 20) {
            f = (b & c) | (~b & d);
            k = 0x5A827999u;
        } else if (i < 40) {
            f = b ^ c ^ d;
            k = 0x6ED9EBA1u;
        } else if (i < 60) {
            f = (b & c) | (b & d) | (c & d);
            k = 0x8F1BBCDCu;
        } else {
            f = b ^ c ^ d;
            k = 0xCA62C1D6u;
        }
        uint32_t temp = rotate_left(a, 5) + f + e + k + w[i];
        e = d;
        d = c;
        c = rotate_left(b, 30);
        b = a;
        a = temp;
    }
    state[0] += a;
    state[1] += b;
    state[2] += c;
    state[3] += d;
    state[4] += e;
}

void sha1_init(Sha1Ctx *ctx)
{
    ctx->state[0] = 0x67452301u;
    ctx->state[1] = 0xEFCDAB89u;
    ctx->state[2] = 0x98BADCFEu;
    ctx->state[3] = 0x10325476u;
    ctx->state[4] = 0xC3D2E1F0u;
    ctx->total_bytes = 0;
    ctx->block_used = 0;
}

void sha1_update(Sha1Ctx *ctx, const void *data, size_t length)
{
    const uint8_t *bytes = (const uint8_t *)data;
    ctx->total_bytes += length;
    while (length > 0) {
        if (ctx->block_used == 0 && length >= 64) {
            sha1_process_block(ctx->state, bytes);
            bytes += 64;
            length -= 64;
            continue;
        }
        size_t room = 64 - ctx->block_used;
        size_t take = length < room ? length : room;
        memcpy(ctx->block + ctx->block_used, bytes, take);
        ctx->block_used += take;
        bytes += take;
        length -= take;
        if (ctx->block_used == 64) {
            sha1_process_block(ctx->state, ctx->block);
            ctx->block_used = 0;
        }
    }
}

void sha1_final(Sha1Ctx *ctx, uint8_t out[20])
{
    uint64_t bit_count = ctx->total_bytes * 8;
    uint8_t pad = 0x80;
    sha1_update(ctx, &pad, 1);
    pad = 0;
    while (ctx->block_used != 56) {
        sha1_update(ctx, &pad, 1);
    }
    uint8_t length_bytes[8];
    for (int i = 0; i < 8; i++) {
        length_bytes[i] = (uint8_t)(bit_count >> (56 - 8 * i));
    }
    sha1_update(ctx, length_bytes, 8);
    for (int i = 0; i < 5; i++) {
        out[i * 4] = (uint8_t)(ctx->state[i] >> 24);
        out[i * 4 + 1] = (uint8_t)(ctx->state[i] >> 16);
        out[i * 4 + 2] = (uint8_t)(ctx->state[i] >> 8);
        out[i * 4 + 3] = (uint8_t)ctx->state[i];
    }
}

void sha1_buffer(const void *data, size_t length, uint8_t out[20])
{
    Sha1Ctx ctx;
    sha1_init(&ctx);
    sha1_update(&ctx, data, length);
    sha1_final(&ctx, out);
}

/* ----------------------------------------------------------------- random */

void random_bytes(void *buffer, size_t length)
{
    NTSTATUS status = BCryptGenRandom(NULL, (PUCHAR)buffer, (ULONG)length, BCRYPT_USE_SYSTEM_PREFERRED_RNG);
    if (status != 0) {
        /* Extremely unlikely; fall back to a time based mix so we never leave the buffer uninitialised. */
        uint8_t *bytes = (uint8_t *)buffer;
        uint64_t seed = GetTickCount64() ^ ((uint64_t)GetCurrentThreadId() << 32);
        for (size_t i = 0; i < length; i++) {
            seed = seed * 6364136223846793005ull + 1442695040888963407ull;
            bytes[i] = (uint8_t)(seed >> 33);
        }
    }
}

uint32_t random_u32(void)
{
    uint32_t value = 0;
    random_bytes(&value, sizeof(value));
    return value;
}

uint64_t now_ms(void)
{
    return GetTickCount64();
}

/* ---------------------------------------------------------------- strings */

void tor_wcslcpy(wchar_t *dest, size_t capacity, const wchar_t *source)
{
    if (capacity == 0) {
        return;
    }
    size_t i = 0;
    if (source != NULL) {
        for (; i + 1 < capacity && source[i] != 0; i++) {
            dest[i] = source[i];
        }
    }
    dest[i] = 0;
}

void tor_strlcpy(char *dest, size_t capacity, const char *source)
{
    if (capacity == 0) {
        return;
    }
    size_t i = 0;
    if (source != NULL) {
        for (; i + 1 < capacity && source[i] != 0; i++) {
            dest[i] = source[i];
        }
    }
    dest[i] = 0;
}

void tor_wformat(wchar_t *dest, size_t capacity, const wchar_t *format, ...)
{
    if (capacity == 0) {
        return;
    }
    va_list args;
    va_start(args, format);
    _vsnwprintf(dest, capacity, format, args);
    va_end(args);
    dest[capacity - 1] = 0;
}

void tor_format(char *dest, size_t capacity, const char *format, ...)
{
    if (capacity == 0) {
        return;
    }
    va_list args;
    va_start(args, format);
    vsnprintf(dest, capacity, format, args);
    va_end(args);
    dest[capacity - 1] = 0;
}

size_t tor_utf8_to_wide(const uint8_t *text, size_t length, wchar_t *dest, size_t capacity)
{
    if (capacity == 0) {
        return 0;
    }
    dest[0] = 0;
    if (text == NULL || length == 0) {
        return 0;
    }
    if (length > 0x3FFFFFFF) {
        length = 0x3FFFFFFF;
    }
    UINT code_page = CP_UTF8;
    DWORD flags = MB_ERR_INVALID_CHARS;
    int needed = MultiByteToWideChar(code_page, flags, (const char *)text, (int)length, NULL, 0);
    if (needed <= 0) {
        /* Invalid UTF-8: fall back to the ANSI code page. */
        code_page = CP_ACP;
        flags = 0;
        needed = MultiByteToWideChar(code_page, flags, (const char *)text, (int)length, NULL, 0);
        if (needed <= 0) {
            return 0;
        }
    }
    wchar_t *temp = (wchar_t *)malloc(((size_t)needed + 1) * sizeof(wchar_t));
    if (temp == NULL) {
        return 0;
    }
    int written = MultiByteToWideChar(code_page, flags, (const char *)text, (int)length, temp, needed);
    if (written < 0) {
        written = 0;
    }
    temp[written] = 0;
    tor_wcslcpy(dest, capacity, temp);
    free(temp);
    return wcslen(dest);
}

void tor_hex(const uint8_t *bytes, size_t count, char *dest)
{
    static const char digits[] = "0123456789abcdef";
    for (size_t i = 0; i < count; i++) {
        dest[i * 2] = digits[bytes[i] >> 4];
        dest[i * 2 + 1] = digits[bytes[i] & 15];
    }
    dest[count * 2] = 0;
}

static int hex_value(int c)
{
    if (c >= '0' && c <= '9') {
        return c - '0';
    }
    if (c >= 'a' && c <= 'f') {
        return c - 'a' + 10;
    }
    if (c >= 'A' && c <= 'F') {
        return c - 'A' + 10;
    }
    return -1;
}

int tor_unhex(const char *text, size_t chars, uint8_t *dest)
{
    if (chars % 2 != 0) {
        return 0;
    }
    for (size_t i = 0; i < chars; i += 2) {
        int high = hex_value((unsigned char)text[i]);
        int low = hex_value((unsigned char)text[i + 1]);
        if (high < 0 || low < 0) {
            return 0;
        }
        dest[i / 2] = (uint8_t)(high * 16 + low);
    }
    return 1;
}

int tor_add_u64(uint64_t a, uint64_t b, uint64_t *result)
{
    if (a > UINT64_MAX - b) {
        return 0;
    }
    *result = a + b;
    return 1;
}

int tor_mul_u64(uint64_t a, uint64_t b, uint64_t *result)
{
    if (a != 0 && b > UINT64_MAX / a) {
        return 0;
    }
    *result = a * b;
    return 1;
}

/* ------------------------------------------------------------------ files */

int tor_path_exists(const wchar_t *path)
{
    return GetFileAttributesW(path) != INVALID_FILE_ATTRIBUTES;
}

int tor_make_dirs(const wchar_t *path)
{
    wchar_t work[TOR_PATH_LEN];
    tor_wcslcpy(work, TOR_PATH_LEN, path);
    size_t length = wcslen(work);
    while (length > 0 && (work[length - 1] == L'\\' || work[length - 1] == L'/')) {
        work[--length] = 0;
    }
    for (size_t i = 1; i <= length; i++) {
        if (work[i] == L'\\' || work[i] == L'/' || work[i] == 0) {
            wchar_t saved = work[i];
            work[i] = 0;
            /* Skip drive letters ("C:") and UNC prefixes that cannot be created. */
            if (!(i == 2 && work[1] == L':')) {
                if (!CreateDirectoryW(work, NULL)) {
                    DWORD code = GetLastError();
                    if (code != ERROR_ALREADY_EXISTS && code != ERROR_ACCESS_DENIED) {
                        if (saved == 0) {
                            return 0;
                        }
                    }
                }
            }
            work[i] = saved;
            if (saved == 0) {
                break;
            }
        }
    }
    DWORD attributes = GetFileAttributesW(work);
    return attributes != INVALID_FILE_ATTRIBUTES && (attributes & FILE_ATTRIBUTE_DIRECTORY) != 0;
}

uint8_t *tor_read_file(const wchar_t *path, size_t max_bytes, size_t *size)
{
    HANDLE file = CreateFileW(path, GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE, NULL, OPEN_EXISTING,
                              FILE_ATTRIBUTE_NORMAL, NULL);
    if (file == INVALID_HANDLE_VALUE) {
        return NULL;
    }
    LARGE_INTEGER file_size;
    if (!GetFileSizeEx(file, &file_size) || file_size.QuadPart < 0 || (uint64_t)file_size.QuadPart > max_bytes) {
        CloseHandle(file);
        return NULL;
    }
    size_t length = (size_t)file_size.QuadPart;
    uint8_t *buffer = (uint8_t *)malloc(length + 1);
    if (buffer == NULL) {
        CloseHandle(file);
        return NULL;
    }
    size_t done = 0;
    while (done < length) {
        DWORD got = 0;
        if (!ReadFile(file, buffer + done, (DWORD)(length - done), &got, NULL) || got == 0) {
            break;
        }
        done += got;
    }
    CloseHandle(file);
    if (done != length) {
        free(buffer);
        return NULL;
    }
    buffer[length] = 0;
    *size = length;
    return buffer;
}

int tor_write_file_atomic(const wchar_t *path, const void *data, size_t size)
{
    wchar_t temp[TOR_PATH_LEN];
    tor_wformat(temp, TOR_PATH_LEN, L"%ls.tmp", path);
    HANDLE file = CreateFileW(temp, GENERIC_WRITE, 0, NULL, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, NULL);
    if (file == INVALID_HANDLE_VALUE) {
        return 0;
    }
    const uint8_t *bytes = (const uint8_t *)data;
    size_t done = 0;
    int ok = 1;
    while (done < size) {
        DWORD chunk = (DWORD)((size - done) > 0x1000000 ? 0x1000000 : (size - done));
        DWORD written = 0;
        if (!WriteFile(file, bytes + done, chunk, &written, NULL) || written == 0) {
            ok = 0;
            break;
        }
        done += written;
    }
    CloseHandle(file);
    if (!ok) {
        DeleteFileW(temp);
        return 0;
    }
    if (!MoveFileExW(temp, path, MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH)) {
        DeleteFileW(temp);
        return 0;
    }
    return 1;
}

/* -------------------------------------------------------------- addresses */

void tor_addr_to_string(const TorAddr *address, char *dest, size_t capacity)
{
    const uint8_t *octets = (const uint8_t *)&address->ip;
    tor_format(dest, capacity, "%u.%u.%u.%u:%u", octets[0], octets[1], octets[2], octets[3], address->port);
}

int tor_addr_equal(const TorAddr *a, const TorAddr *b)
{
    return a->ip == b->ip && a->port == b->port;
}

int tor_addr_usable(const TorAddr *address)
{
    if (address->port == 0) {
        return 0;
    }
    const uint8_t *octets = (const uint8_t *)&address->ip;
    if (octets[0] == 0 || octets[0] >= 224) {
        return 0;
    }
    if (octets[0] == 127) {
        return tor_loopback_mode();
    }
    return 1;
}

int tor_parse_host_port(const char *text, TorAddr *address)
{
    char host[256];
    const char *colon = strrchr(text, ':');
    if (colon == NULL || colon == text || (size_t)(colon - text) >= sizeof(host)) {
        return 0;
    }
    memcpy(host, text, (size_t)(colon - text));
    host[colon - text] = 0;
    char *end = NULL;
    long port = strtol(colon + 1, &end, 10);
    if (end == colon + 1 || *end != 0 || port <= 0 || port > 65535) {
        return 0;
    }
    struct addrinfo hints;
    struct addrinfo *found = NULL;
    memset(&hints, 0, sizeof(hints));
    hints.ai_family = AF_INET;
    hints.ai_socktype = SOCK_STREAM;
    if (getaddrinfo(host, NULL, &hints, &found) != 0 || found == NULL) {
        return 0;
    }
    int ok = 0;
    if (found->ai_addr != NULL && found->ai_addr->sa_family == AF_INET) {
        const struct sockaddr_in *v4 = (const struct sockaddr_in *)found->ai_addr;
        address->ip = v4->sin_addr.s_addr;
        address->port = (uint16_t)port;
        ok = 1;
    }
    freeaddrinfo(found);
    return ok;
}

int tor_parse_compact_peers(const uint8_t *data, size_t length, TorAddr *out, int capacity)
{
    int count = 0;
    for (size_t offset = 0; offset + 6 <= length && count < capacity; offset += 6) {
        TorAddr address;
        memcpy(&address.ip, data + offset, 4);
        address.port = (uint16_t)((data[offset + 4] << 8) | data[offset + 5]);
        if (tor_addr_usable(&address)) {
            out[count++] = address;
        }
    }
    return count;
}
