#include "delta.h"
#include "features.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <wchar.h>
#include <wctype.h>
#include <io.h>
#include <winhttp.h>

#define DD_LIST_MAX_BYTES (8u * 1024u * 1024u)
#define DD_LIST_FIELDS 4

typedef struct {
    wchar_t url[DD_URL_LEN];
    wchar_t destination[DD_PATH_LEN];
    DDAddOptions options;
} ListEntry;

typedef struct { const wchar_t *cursor; } JsonReader;

static void message(wchar_t *out, size_t count, const wchar_t *value) {
    if (out && count) {
        wcsncpy(out, value, count - 1);
        out[count - 1] = 0;
    }
}

static void whitespace(JsonReader *reader) {
    while (wcschr(L" \t\r\n", *reader->cursor) && *reader->cursor) ++reader->cursor;
}

static int consume(JsonReader *reader, wchar_t expected) {
    whitespace(reader);
    if (*reader->cursor != expected) return 0;
    ++reader->cursor;
    return 1;
}

static int hex(wchar_t c) {
    if (c >= L'0' && c <= L'9') return c - L'0';
    if (c >= L'a' && c <= L'f') return c - L'a' + 10;
    if (c >= L'A' && c <= L'F') return c - L'A' + 10;
    return -1;
}

static int escaped_unit(JsonReader *reader, wchar_t *value) {
    unsigned unit = 0;
    for (int i = 0; i < 4; ++i) {
        int digit = hex(*reader->cursor);
        if (digit < 0) return 0;
        ++reader->cursor;
        unit = unit * 16 + (unsigned)digit;
    }
    if (!unit) return 0;
    *value = (wchar_t)unit;
    return 1;
}

static int json_string(JsonReader *reader, wchar_t *out, size_t capacity) {
    size_t length = 0;
    if (!consume(reader, L'"')) return 0;
    while (*reader->cursor && *reader->cursor != L'"') {
        wchar_t c = *reader->cursor++;
        if (c < 32) return 0;
        if (c == L'\\') {
            c = *reader->cursor++;
            if (c == L'u') {
                if (!escaped_unit(reader, &c)) return 0;
            } else {
                switch (c) {
                    case L'"': case L'\\': case L'/': break;
                    case L'b': c = L'\b'; break;
                    case L'f': c = L'\f'; break;
                    case L'n': c = L'\n'; break;
                    case L'r': c = L'\r'; break;
                    case L't': c = L'\t'; break;
                    default: return 0;
                }
            }
        }
        if (length + 1 >= capacity) return 0;
        out[length++] = c;
        if (c >= 0xd800 && c <= 0xdbff) {
            wchar_t low;
            if (reader->cursor[0] == L'\\' && reader->cursor[1] == L'u') {
                reader->cursor += 2;
                if (!escaped_unit(reader, &low)) return 0;
            } else {
                low = *reader->cursor;
                if (low) ++reader->cursor;
            }
            if (low < 0xdc00 || low > 0xdfff || length + 1 >= capacity) return 0;
            out[length++] = low;
        } else if (c >= 0xdc00 && c <= 0xdfff) return 0;
    }
    out[length] = 0;
    if (*reader->cursor != L'"') return 0;
    ++reader->cursor;
    return 1;
}

static int integer(JsonReader *reader, int *value) {
    whitespace(reader);
    if (*reader->cursor < L'0' || *reader->cursor > L'9') return 0;
    int result = *reader->cursor++ - L'0';
    if (!result && *reader->cursor >= L'0' && *reader->cursor <= L'9') return 0;
    while (*reader->cursor >= L'0' && *reader->cursor <= L'9') {
        if (result > 100000) return 0;
        result = result * 10 + *reader->cursor++ - L'0';
    }
    *value = result;
    return 1;
}

static int entry_valid(const ListEntry *entry) {
    if (_wcsnicmp(entry->url, L"https://", 8) && _wcsnicmp(entry->url, L"http://", 7)) return 0;
    for (const wchar_t *p = entry->url; *p; ++p) if (*p <= 32 || *p == L'\\') return 0;
    for (const wchar_t *p = entry->destination; *p; ++p) if (*p < 32) return 0;
    URL_COMPONENTS parts = {0};
    parts.dwStructSize = sizeof(parts);
    parts.dwHostNameLength = parts.dwUserNameLength = parts.dwPasswordLength = (DWORD)-1;
    if (!WinHttpCrackUrl(entry->url, 0, 0, &parts) || !parts.dwHostNameLength ||
        parts.dwUserNameLength || parts.dwPasswordLength ||
        (parts.nScheme != INTERNET_SCHEME_HTTP && parts.nScheme != INTERNET_SCHEME_HTTPS)) return 0;
    size_t length = wcslen(entry->options.expected_hash);
    if (length && length != 32 && length != 64) return 0;
    for (size_t i = 0; i < length; ++i) if (hex(entry->options.expected_hash[i]) < 0) return 0;
    return entry->options.connections >= 0 && entry->options.connections <= DD_MAX_SEGMENTS;
}

static int json_entry(JsonReader *reader, ListEntry *entry) {
    unsigned seen = 0;
    if (!consume(reader, L'{')) return 0;
    do {
        wchar_t key[32];
        unsigned bit;
        if (!json_string(reader, key, 32) || !consume(reader, L':')) return 0;
        if (!wcscmp(key, L"url")) {
            bit = 1;
            if (!json_string(reader, entry->url, DD_URL_LEN)) return 0;
        } else if (!wcscmp(key, L"destination")) {
            bit = 2;
            if (!json_string(reader, entry->destination, DD_PATH_LEN)) return 0;
        } else if (!wcscmp(key, L"connections")) {
            bit = 4;
            if (!integer(reader, &entry->options.connections)) return 0;
        } else if (!wcscmp(key, L"expected_hash")) {
            bit = 8;
            if (!json_string(reader, entry->options.expected_hash, 65)) return 0;
        } else return 0;
        if (seen & bit) return 0;
        seen |= bit;
        whitespace(reader);
        if (*reader->cursor != L',') break;
        ++reader->cursor;
    } while (1);
    return consume(reader, L'}') && (seen & 1) && entry_valid(entry);
}

static int parse_json(const wchar_t *data, ListEntry *entries) {
    JsonReader reader = {data};
    unsigned seen = 0;
    int length = 0;
    if (!consume(&reader, L'{')) return -1;
    do {
        wchar_t key[32];
        unsigned bit;
        if (!json_string(&reader, key, 32) || !consume(&reader, L':')) return -1;
        if (!wcscmp(key, L"format")) {
            wchar_t format[40];
            bit = 1;
            if (!json_string(&reader, format, 40) || wcscmp(format, L"delta-downloader-list")) return -1;
        } else if (!wcscmp(key, L"version")) {
            int version;
            bit = 2;
            if (!integer(&reader, &version) || version != 1) return -1;
        } else if (!wcscmp(key, L"downloads")) {
            bit = 4;
            if (!consume(&reader, L'[')) return -1;
            whitespace(&reader);
            if (*reader.cursor != L']') do {
                if (length == DD_MAX_JOBS || !json_entry(&reader, &entries[length++])) return -1;
                whitespace(&reader);
                if (*reader.cursor != L',') break;
                ++reader.cursor;
            } while (1);
            if (!consume(&reader, L']')) return -1;
        } else return -1;
        if (seen & bit) return -1;
        seen |= bit;
        whitespace(&reader);
        if (*reader.cursor != L',') break;
        ++reader.cursor;
    } while (1);
    if (seen != 7 || !consume(&reader, L'}')) return -1;
    whitespace(&reader);
    return *reader.cursor ? -1 : length;
}

static int csv_field(const wchar_t **cursor, wchar_t *out, size_t capacity, int *delimiter) {
    const wchar_t *p = *cursor;
    size_t length = 0;
    int quoted = *p == L'"';
    if (quoted) ++p;
    for (;;) {
        wchar_t c = *p;
        if (quoted && c == L'"') {
            ++p;
            if (*p == L'"') ++p;
            else {
                if (*p && *p != L',' && *p != L'\r' && *p != L'\n') return 0;
                break;
            }
        } else {
            if (!c) {
                if (quoted) return 0;
                break;
            }
            if (!quoted && (c == L',' || c == L'\r' || c == L'\n')) break;
            if (!quoted && c == L'"') return 0;
            ++p;
        }
        if (length + 1 >= capacity) return 0;
        out[length++] = c;
    }
    out[length] = 0;
    *delimiter = *p == L',' ? 1 : *p ? 2 : 0;
    if (*p == L'\r' && p[1] == L'\n') p += 2;
    else if (*p) ++p;
    *cursor = p;
    return 1;
}

static int parse_csv(const wchar_t *data, ListEntry *entries) {
    const wchar_t *cursor = data;
    const wchar_t *headers[] = {L"url", L"destination", L"connections", L"expected_hash"};
    int delimiter;
    wchar_t field[DD_URL_LEN];
    for (int i = 0; i < DD_LIST_FIELDS; ++i) {
        if (!csv_field(&cursor, field, DD_URL_LEN, &delimiter) || wcscmp(field, headers[i]) ||
            (i < 3 ? delimiter != 1 : delimiter == 1)) return -1;
    }
    int length = 0;
    while (*cursor) {
        if (length == DD_MAX_JOBS) return -1;
        ListEntry *entry = &entries[length];
        for (int i = 0; i < DD_LIST_FIELDS; ++i) {
            if (!csv_field(&cursor, field, DD_URL_LEN, &delimiter) ||
                (i < 3 ? delimiter != 1 : delimiter == 1)) return -1;
            if (i == 0) wcscpy(entry->url, field);
            if (i == 1) {
                if (wcslen(field) >= DD_PATH_LEN) return -1;
                wcscpy(entry->destination, field);
            }
            if (i == 2) {
                if (field[0] < L'0' || field[0] > L'8' || field[1]) return -1;
                entry->options.connections = field[0] - L'0';
            }
            if (i == 3) {
                if (wcslen(field) > 64) return -1;
                wcscpy(entry->options.expected_hash, field);
            }
        }
        if (!entry_valid(entry)) return -1;
        ++length;
    }
    return length;
}

static int write_text(FILE *file, const wchar_t *value) {
    int length = WideCharToMultiByte(CP_UTF8, WC_ERR_INVALID_CHARS, value, -1, NULL, 0, NULL, NULL);
    if (!length) return 0;
    char *bytes = malloc((size_t)length);
    if (!bytes) return 0;
    int ok = WideCharToMultiByte(CP_UTF8, WC_ERR_INVALID_CHARS, value, -1, bytes, length, NULL, NULL) &&
        fwrite(bytes, 1, (size_t)length - 1, file) == (size_t)length - 1;
    free(bytes);
    return ok;
}

static int write_field(FILE *file, const wchar_t *value, int csv) {
    if (fputc('"', file) == EOF) return 0;
    const wchar_t *begin = value;
    for (const wchar_t *p = value; ; ++p) {
        int special = *p == L'"' || (!csv && (*p == L'\\' || (*p && *p < 32)));
        if (!*p || special) {
            if (p > begin) {
                size_t length = (size_t)(p - begin);
                wchar_t *chunk = malloc((length + 1) * sizeof(wchar_t));
                if (!chunk) return 0;
                wmemcpy(chunk, begin, length);
                chunk[length] = 0;
                int ok = write_text(file, chunk);
                free(chunk);
                if (!ok) return 0;
            }
            if (!*p) break;
            if (csv) {
                if (fputs("\"\"", file) == EOF) return 0;
            } else if (*p < 32) {
                if (fprintf(file, "\\u%04x", (unsigned)*p) < 0) return 0;
            } else if (fputc('\\', file) == EOF || fputc((int)*p, file) == EOF) return 0;
            begin = p + 1;
        }
    }
    return fputc('"', file) != EOF;
}

int dd_export_list(const wchar_t *path, wchar_t *error, size_t count) {
    message(error, count, L"");
    const wchar_t *extension = path ? wcsrchr(path, L'.') : NULL;
    int csv = extension && !_wcsicmp(extension, L".csv");
    DDJob *jobs = calloc(DD_MAX_JOBS, sizeof(*jobs));
    wchar_t absolute[DD_PATH_LEN], directory[DD_PATH_LEN], temporary[DD_PATH_LEN] = L"";
    DWORD length = path ? GetFullPathNameW(path, DD_PATH_LEN, absolute, NULL) : 0;
    if (!jobs || !length || length >= DD_PATH_LEN - 20) {
        free(jobs);
        message(error, count, L"Cannot allocate an export or resolve its destination.");
        return 0;
    }
    wchar_t *slash = wcsrchr(absolute, L'\\');
    if (!slash) {
        free(jobs);
        message(error, count, L"Choose a local export destination.");
        return 0;
    }
    wcscpy(directory, absolute);
    size_t parent_length = (size_t)(slash - absolute);
    if (parent_length == 2 && directory[1] == L':') ++parent_length;
    directory[parent_length] = 0;
    int ok = GetTempFileNameW(directory, L"ddl", 0, temporary) != 0;
    FILE *file = ok ? _wfopen(temporary, L"wb") : NULL;
    ok = file != NULL;
    int length_jobs = dd_snapshot(jobs, DD_MAX_JOBS);
    if (ok) ok = fputs(csv ? "url,destination,connections,expected_hash\r\n" :
        "{\"format\":\"delta-downloader-list\",\"version\":1,\"downloads\":[\n", file) != EOF;
    for (int i = 0; ok && i < length_jobs; ++i) {
        DDJob *job = &jobs[i];
        if (!csv) ok = fputs(i ? ",\n{\"url\":" : "{\"url\":", file) != EOF;
        if (ok) ok = write_field(file, job->url, csv);
        if (ok) ok = fputs(csv ? "," : ",\"destination\":", file) != EOF;
        if (ok) ok = write_field(file, job->path, csv);
        if (ok) ok = fprintf(file, csv ? ",%d," : ",\"connections\":%d,\"expected_hash\":", job->requested_connections) >= 0;
        if (ok) ok = write_field(file, job->expected_hash, csv);
        if (ok) ok = fputs(csv ? "\r\n" : "}", file) != EOF;
    }
    if (ok && !csv) ok = fputs("\n]}\n", file) != EOF;
    if (file) {
        if (ok) ok = fflush(file) == 0 && _commit(_fileno(file)) == 0;
        if (fclose(file)) ok = 0;
    }
    free(jobs);
    if (ok) ok = MoveFileExW(temporary, absolute, MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH) != 0;
    if (!ok) {
        if (temporary[0]) DeleteFileW(temporary);
        message(error, count, L"The download list could not be saved. Check the destination is writable.");
    }
    return ok;
}

int dd_import_list(const wchar_t *path, wchar_t *error, size_t count) {
    message(error, count, L"");
    FILE *file = path ? _wfopen(path, L"rb") : NULL;
    char *bytes = NULL;
    wchar_t *text = NULL;
    ListEntry *entries = NULL;
    int total = -1;
    if (!file) goto invalid;
    if (fseek(file, 0, SEEK_END)) goto invalid;
    long size = ftell(file);
    if (size <= 0 || (unsigned long)size > DD_LIST_MAX_BYTES || fseek(file, 0, SEEK_SET)) goto invalid;
    bytes = calloc((size_t)size + 1, 1);
    if (!bytes || fread(bytes, 1, (size_t)size, file) != (size_t)size || memchr(bytes, 0, (size_t)size)) goto invalid;
    const char *start = bytes;
    if (size >= 3 && !memcmp(start, "\xef\xbb\xbf", 3)) start += 3;
    int units = MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, start, -1, NULL, 0);
    if (!units) goto invalid;
    text = calloc((size_t)units, sizeof(*text));
    entries = calloc(DD_MAX_JOBS, sizeof(*entries));
    if (!text || !entries || !MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, start, -1, text, units)) goto invalid;
    const wchar_t *first = text;
    while (*first && iswspace(*first)) ++first;
    total = *first == L'{' ? parse_json(first, entries) : parse_csv(text, entries);
    if (total < 0) goto invalid;
    int added = 0;
    wchar_t detail[DD_ERROR_LEN] = L"";
    for (int i = 0; i < total; ++i) {
        ListEntry *entry = &entries[i];
        if (dd_add_ex(entry->url, entry->destination[0] ? entry->destination : NULL, 0,
                &entry->options, detail, DD_ERROR_LEN) > 0) ++added;
    }
    if (added != total && error && count) swprintf(error, count,
        L"Imported %d of %d entries as paused. %d entries were skipped because of conflicts, invalid destinations or list capacity.", added, total, total - added);
    fclose(file);
    free(bytes);
    free(text);
    free(entries);
    return added;
invalid:
    if (file) fclose(file);
    free(bytes);
    free(text);
    free(entries);
    message(error, count, L"Use a valid Delta JSON list version 1 or UTF-8 CSV with url,destination,connections,expected_hash columns (up to 256 entries and 8 MiB).");
    return -1;
}
