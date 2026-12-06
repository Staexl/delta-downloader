/* HTTP(S) and UDP tracker clients. One helper thread per tracker; results are handed to the session by callback. */
#include "tor_internal.h"
#include <winhttp.h>

#define HTTP_MAX_RESPONSE (512u * 1024u)       /* 1000 peers in dictionary form are about 50 KB */
#define STOP_ANNOUNCE_MS 2000

/* ---------------------------------------------------------------- parsers */

int tracker_parse_http(const uint8_t *body, size_t length, TrackerResult *result)
{
    memset(result, 0, sizeof(*result));
    BeNode root;
    size_t consumed = 0;
    if (!be_decode(body, length, &root, &consumed) || root.type != BE_DICT) {
        be_release(&root);
        return 0;
    }
    const BeNode *failure = be_get_type(&root, "failure reason", BE_STR);
    if (failure != NULL) {
        size_t copy = failure->text_length < sizeof(result->failure) - 1 ? failure->text_length : sizeof(result->failure) - 1;
        for (size_t i = 0; i < copy; i++) {
            unsigned char c = failure->text[i];
            result->failure[i] = (c >= 0x20 && c < 0x7F) ? (char)c : '?';
        }
        result->failure[copy] = 0;
        if (result->failure[0] == 0) {
            tor_strlcpy(result->failure, sizeof(result->failure), "Tracker reported a failure.");
        }
    }
    const BeNode *warning = be_get_type(&root, "warning message", BE_STR);
    if (warning != NULL) {
        size_t copy = warning->text_length < sizeof(result->warning) - 1 ? warning->text_length : sizeof(result->warning) - 1;
        for (size_t i = 0; i < copy; i++) {
            unsigned char c = warning->text[i];
            result->warning[i] = (c >= 0x20 && c < 0x7F) ? (char)c : '?';
        }
        result->warning[copy] = 0;
    }
    int64_t value = 0;
    if (be_get_int(&root, "interval", &value) && value > 0 && value < 1000000) {
        result->interval = (int)value;
    }
    if (be_get_int(&root, "min interval", &value) && value > 0 && value < 1000000) {
        result->min_interval = (int)value;
    }
    if (be_get_int(&root, "complete", &value) && value >= 0 && value < 100000000) {
        result->seeders = (int)value;
    }
    if (be_get_int(&root, "incomplete", &value) && value >= 0 && value < 100000000) {
        result->leechers = (int)value;
    }
    const BeNode *peers = be_get(&root, "peers");
    if (peers != NULL && peers->type == BE_STR) {
        result->peer_count = tor_parse_compact_peers(peers->text, peers->text_length, result->peers, TRACKER_MAX_PEERS);
    } else if (peers != NULL && peers->type == BE_LIST) {
        for (size_t i = 0; i < peers->item_count && result->peer_count < TRACKER_MAX_PEERS; i++) {
            const BeNode *entry = &peers->items[i];
            const BeNode *host = be_get_type(entry, "ip", BE_STR);
            int64_t port = 0;
            if (host == NULL || !be_get_int(entry, "port", &port) || port <= 0 || port > 65535 || host->text_length > 40) {
                continue;
            }
            char text[48];
            memcpy(text, host->text, host->text_length);
            text[host->text_length] = 0;
            struct in_addr ip;
            if (inet_pton(AF_INET, text, &ip) != 1) {
                continue;
            }
            TorAddr address;
            address.ip = ip.s_addr;
            address.port = (uint16_t)port;
            if (tor_addr_usable(&address)) {
                result->peers[result->peer_count++] = address;
            }
        }
    }
    be_release(&root);
    return 1;
}

static uint32_t read_u32_be(const uint8_t *bytes)
{
    return ((uint32_t)bytes[0] << 24) | ((uint32_t)bytes[1] << 16) | ((uint32_t)bytes[2] << 8) | (uint32_t)bytes[3];
}

int tracker_parse_udp_announce(const uint8_t *packet, size_t length, uint32_t transaction, TrackerResult *result)
{
    memset(result, 0, sizeof(*result));
    if (length < 8 || read_u32_be(packet + 4) != transaction) {
        return 0;
    }
    uint32_t action = read_u32_be(packet);
    if (action == 3) {
        size_t message_length = length - 8;
        size_t copy = message_length < sizeof(result->failure) - 1 ? message_length : sizeof(result->failure) - 1;
        for (size_t i = 0; i < copy; i++) {
            unsigned char c = packet[8 + i];
            result->failure[i] = (c >= 0x20 && c < 0x7F) ? (char)c : '?';
        }
        result->failure[copy] = 0;
        if (result->failure[0] == 0) {
            tor_strlcpy(result->failure, sizeof(result->failure), "Tracker reported an error.");
        }
        return 1;
    }
    if (action != 1 || length < 20) {
        return 0;
    }
    uint32_t interval = read_u32_be(packet + 8);
    result->interval = interval < 1000000u ? (int)interval : 1800;
    uint32_t leechers = read_u32_be(packet + 12);
    uint32_t seeders = read_u32_be(packet + 16);
    result->leechers = leechers < 100000000u ? (int)leechers : 0;
    result->seeders = seeders < 100000000u ? (int)seeders : 0;
    result->peer_count = tor_parse_compact_peers(packet + 20, length - 20, result->peers, TRACKER_MAX_PEERS);
    return 1;
}

/* ----------------------------------------------------------------- client */

enum { SCHEME_HTTP, SCHEME_UDP, SCHEME_UNSUPPORTED };
enum { EVENT_NONE, EVENT_COMPLETED, EVENT_STARTED, EVENT_STOPPED };

struct TrackerClient {
    char url[TOR_TRACKER_URL_LEN];
    uint8_t info_hash[20];
    uint8_t peer_id[20];
    int listen_port;
    uint32_t key;
    int scheme;
    TrackerStatsFn stats_fn;
    TrackerPeersFn peers_fn;
    void *context;
    HANDLE thread;
    HANDLE wake;
    CRITICAL_SECTION lock;
    TrackerStatus status;
    volatile LONG stop;
    volatile LONG completed;
    volatile LONG poke;
    int detached;
    int started_sent;
    int exited;
    uint64_t last_announce;
};

static void set_status(TrackerClient *client, int state, int peers, const char *message)
{
    EnterCriticalSection(&client->lock);
    client->status.state = state;
    if (peers >= 0) {
        client->status.peers = peers;
    }
    tor_strlcpy(client->status.message, sizeof(client->status.message), message != NULL ? message : "");
    LeaveCriticalSection(&client->lock);
}

static void fill_stats(TrackerClient *client, TrackerStats *stats)
{
    memset(stats, 0, sizeof(*stats));
    EnterCriticalSection(&client->lock);
    if (!client->detached && client->stats_fn != NULL) {
        client->stats_fn(client->context, stats);
    }
    LeaveCriticalSection(&client->lock);
}

static void deliver_peers(TrackerClient *client, const TorAddr *peers, int count)
{
    EnterCriticalSection(&client->lock);
    if (!client->detached && client->peers_fn != NULL && count > 0) {
        client->peers_fn(client->context, peers, count);
    }
    LeaveCriticalSection(&client->lock);
}

static const char *event_name(int event)
{
    switch (event) {
    case EVENT_STARTED:
        return "started";
    case EVENT_COMPLETED:
        return "completed";
    case EVENT_STOPPED:
        return "stopped";
    default:
        return "";
    }
}

static void percent_encode_bytes(const uint8_t *bytes, size_t count, char *dest)
{
    static const char digits[] = "0123456789ABCDEF";
    size_t used = 0;
    for (size_t i = 0; i < count; i++) {
        uint8_t c = bytes[i];
        if ((c >= '0' && c <= '9') || (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') || c == '-' || c == '_' ||
            c == '.' || c == '~') {
            dest[used++] = (char)c;
        } else {
            dest[used++] = '%';
            dest[used++] = digits[c >> 4];
            dest[used++] = digits[c & 15];
        }
    }
    dest[used] = 0;
}

/* Performs an HTTP announce. Returns 1 and fills *result on success, 0 and message on failure. */
static int http_announce(TrackerClient *client, int event, TrackerResult *result, char *message, size_t message_size,
                         int timeout_ms)
{
    wchar_t wide_url[TOR_TRACKER_URL_LEN];
    for (int i = 0; i < TOR_TRACKER_URL_LEN; i++) {
        wide_url[i] = (wchar_t)(unsigned char)client->url[i];
        if (client->url[i] == 0) {
            break;
        }
    }
    wide_url[TOR_TRACKER_URL_LEN - 1] = 0;

    URL_COMPONENTS parts;
    memset(&parts, 0, sizeof(parts));
    parts.dwStructSize = sizeof(parts);
    wchar_t host[256];
    wchar_t path[512];
    wchar_t extra[512];
    parts.lpszHostName = host;
    parts.dwHostNameLength = 256;
    parts.lpszUrlPath = path;
    parts.dwUrlPathLength = 512;
    parts.lpszExtraInfo = extra;
    parts.dwExtraInfoLength = 512;
    if (!WinHttpCrackUrl(wide_url, 0, 0, &parts)) {
        tor_strlcpy(message, message_size, "Tracker address is not valid.");
        return 0;
    }
    TrackerStats stats;
    fill_stats(client, &stats);
    char hash_text[64];
    char id_text[64];
    percent_encode_bytes(client->info_hash, 20, hash_text);
    percent_encode_bytes(client->peer_id, 20, id_text);
    char query[600];
    tor_format(query, sizeof(query),
               "info_hash=%s&peer_id=%s&port=%d&uploaded=%llu&downloaded=%llu&left=%llu&compact=1&numwant=200&key=%08x%s%s",
               hash_text, id_text, client->listen_port, (unsigned long long)stats.uploaded,
               (unsigned long long)stats.downloaded, (unsigned long long)stats.left, (unsigned)client->key,
               event != EVENT_NONE ? "&event=" : "", event_name(event));
    wchar_t object[1400];
    wchar_t wide_query[620];
    for (size_t i = 0; i < sizeof(query); i++) {
        wide_query[i] = (wchar_t)(unsigned char)query[i];
        if (query[i] == 0) {
            break;
        }
    }
    wide_query[619] = 0;
    tor_wformat(object, 1400, L"%ls%ls%ls%ls", path, extra, wcschr(extra, L'?') != NULL ? L"&" : L"?", wide_query);

    int ok = 0;
    DWORD access = tor_loopback_mode() ? WINHTTP_ACCESS_TYPE_NO_PROXY : WINHTTP_ACCESS_TYPE_DEFAULT_PROXY;
    HINTERNET session = WinHttpOpen(L"DeltaDownloader/2.1", access, WINHTTP_NO_PROXY_NAME, WINHTTP_NO_PROXY_BYPASS, 0);
    HINTERNET connection = NULL;
    HINTERNET request = NULL;
    uint8_t *body = NULL;
    size_t body_length = 0;
    if (session == NULL) {
        tor_strlcpy(message, message_size, "Could not start the network client.");
        return 0;
    }
    int resolve = timeout_ms < 5000 ? timeout_ms : 5000;
    WinHttpSetTimeouts(session, resolve, resolve, timeout_ms, timeout_ms);
    connection = WinHttpConnect(session, host, parts.nPort, 0);
    if (connection == NULL) {
        tor_strlcpy(message, message_size, "Could not connect to the tracker.");
        goto done;
    }
    DWORD flags = parts.nScheme == INTERNET_SCHEME_HTTPS ? WINHTTP_FLAG_SECURE : 0;
    request = WinHttpOpenRequest(connection, L"GET", object, NULL, WINHTTP_NO_REFERER, WINHTTP_DEFAULT_ACCEPT_TYPES, flags);
    if (request == NULL) {
        tor_strlcpy(message, message_size, "Could not create the tracker request.");
        goto done;
    }
    if (!WinHttpSendRequest(request, WINHTTP_NO_ADDITIONAL_HEADERS, 0, WINHTTP_NO_REQUEST_DATA, 0, 0, 0) ||
        !WinHttpReceiveResponse(request, NULL)) {
        tor_strlcpy(message, message_size, "The tracker did not respond.");
        goto done;
    }
    DWORD status_code = 0;
    DWORD status_size = sizeof(status_code);
    if (!WinHttpQueryHeaders(request, WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER, WINHTTP_HEADER_NAME_BY_INDEX,
                             &status_code, &status_size, WINHTTP_NO_HEADER_INDEX) || status_code != 200) {
        tor_format(message, message_size, "Tracker returned HTTP status %lu.", (unsigned long)status_code);
        goto done;
    }
    size_t capacity = 8192;
    body = (uint8_t *)malloc(capacity);
    if (body == NULL) {
        tor_strlcpy(message, message_size, "Out of memory.");
        goto done;
    }
    for (;;) {
        if (InterlockedCompareExchange(&client->stop, 0, 0) && event != EVENT_STOPPED) {
            goto done;
        }
        DWORD available = 0;
        if (!WinHttpQueryDataAvailable(request, &available)) {
            tor_strlcpy(message, message_size, "The tracker response was interrupted.");
            goto done;
        }
        if (available == 0) {
            break;
        }
        if (body_length + available > HTTP_MAX_RESPONSE) {
            tor_strlcpy(message, message_size, "The tracker response is too large.");
            goto done;
        }
        if (body_length + available > capacity) {
            size_t new_capacity = capacity;
            while (new_capacity < body_length + available) {
                new_capacity *= 2;
            }
            uint8_t *grown = (uint8_t *)realloc(body, new_capacity);
            if (grown == NULL) {
                tor_strlcpy(message, message_size, "Out of memory.");
                goto done;
            }
            body = grown;
            capacity = new_capacity;
        }
        DWORD got = 0;
        if (!WinHttpReadData(request, body + body_length, available, &got) || got == 0) {
            break;
        }
        body_length += got;
    }
    if (!tracker_parse_http(body, body_length, result)) {
        tor_strlcpy(message, message_size, "The tracker sent an unreadable response.");
        goto done;
    }
    if (result->failure[0] != 0) {
        tor_strlcpy(message, message_size, result->failure);
        goto done;
    }
    ok = 1;
done:
    free(body);
    if (request != NULL) {
        WinHttpCloseHandle(request);
    }
    if (connection != NULL) {
        WinHttpCloseHandle(connection);
    }
    WinHttpCloseHandle(session);
    return ok;
}

static void write_u32_be(uint8_t *dest, uint32_t value)
{
    dest[0] = (uint8_t)(value >> 24);
    dest[1] = (uint8_t)(value >> 16);
    dest[2] = (uint8_t)(value >> 8);
    dest[3] = (uint8_t)value;
}

/* Waits for a datagram for up to wait_ms, aborting early when the client is stopped (unless allow_stop). */
static int wait_datagram(TrackerClient *client, SOCKET socket_handle, uint8_t *buffer, int capacity, int wait_ms,
                         int ignore_stop)
{
    uint64_t deadline = now_ms() + (uint64_t)wait_ms;
    for (;;) {
        if (!ignore_stop && InterlockedCompareExchange(&client->stop, 0, 0)) {
            return -1;
        }
        uint64_t now = now_ms();
        if (now >= deadline) {
            return 0;
        }
        uint64_t left = deadline - now;
        struct timeval timeout;
        timeout.tv_sec = 0;
        timeout.tv_usec = (left > 200 ? 200 : (long)left) * 1000;
        fd_set readable;
        FD_ZERO(&readable);
        FD_SET(socket_handle, &readable);
        int ready = select(0, &readable, NULL, NULL, &timeout);
        if (ready > 0) {
            int got = recv(socket_handle, (char *)buffer, capacity, 0);
            if (got >= 0) {
                return got;
            }
            /* ICMP port unreachable on a connected UDP socket shows up as an error; treat as no answer. */
            Sleep(50);
        }
    }
}

static int udp_announce(TrackerClient *client, int event, TrackerResult *result, char *message, size_t message_size,
                        int stopping)
{
    const char *cursor = client->url + 6;                 /* after "udp://" */
    char host[256];
    size_t host_length = 0;
    while (cursor[host_length] != 0 && cursor[host_length] != ':' && cursor[host_length] != '/' && host_length < sizeof(host) - 1) {
        host[host_length] = cursor[host_length];
        host_length++;
    }
    host[host_length] = 0;
    int port = 0;
    if (cursor[host_length] == ':') {
        port = atoi(cursor + host_length + 1);
    }
    if (host_length == 0 || port <= 0 || port > 65535) {
        tor_strlcpy(message, message_size, "Tracker address is not valid.");
        return 0;
    }
    struct addrinfo hints;
    struct addrinfo *found = NULL;
    memset(&hints, 0, sizeof(hints));
    hints.ai_family = AF_INET;
    hints.ai_socktype = SOCK_DGRAM;
    if (getaddrinfo(host, NULL, &hints, &found) != 0 || found == NULL) {
        tor_strlcpy(message, message_size, "Could not resolve the tracker host name.");
        return 0;
    }
    struct sockaddr_in target;
    memset(&target, 0, sizeof(target));
    target.sin_family = AF_INET;
    target.sin_addr = ((struct sockaddr_in *)found->ai_addr)->sin_addr;
    target.sin_port = htons((u_short)port);
    freeaddrinfo(found);

    SOCKET socket_handle = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
    if (socket_handle == INVALID_SOCKET) {
        tor_strlcpy(message, message_size, "Could not open a network socket.");
        return 0;
    }
    if (connect(socket_handle, (struct sockaddr *)&target, sizeof(target)) != 0) {
        closesocket(socket_handle);
        tor_strlcpy(message, message_size, "Could not reach the tracker.");
        return 0;
    }
    uint8_t buffer[4096];
    int ok = 0;
    uint64_t connection_id = 0;
    int have_connection = 0;
    uint64_t connection_time = 0;
    int attempts = stopping ? 1 : 3;
    tor_strlcpy(message, message_size, "The tracker did not respond.");
    for (int attempt = 0; attempt < attempts && !ok; attempt++) {
        int wait_ms = stopping ? STOP_ANNOUNCE_MS : 15000 << attempt;
        if (have_connection && now_ms() - connection_time > 60000) {
            have_connection = 0;
        }
        if (!have_connection) {
            uint32_t transaction = random_u32();
            uint8_t request[16];
            write_u32_be(request, 0x417);
            write_u32_be(request + 4, 0x27101980);
            write_u32_be(request + 8, 0);
            write_u32_be(request + 12, transaction);
            send(socket_handle, (const char *)request, 16, 0);
            uint64_t deadline = now_ms() + (uint64_t)wait_ms;
            while (!have_connection) {
                uint64_t now = now_ms();
                if (now >= deadline) {
                    break;
                }
                int got = wait_datagram(client, socket_handle, buffer, sizeof(buffer), (int)(deadline - now), stopping);
                if (got < 0) {
                    goto finished;
                }
                if (got == 0) {
                    break;
                }
                if (got >= 16 && read_u32_be(buffer) == 0 && read_u32_be(buffer + 4) == transaction) {
                    connection_id = ((uint64_t)read_u32_be(buffer + 8) << 32) | read_u32_be(buffer + 12);
                    have_connection = 1;
                    connection_time = now_ms();
                } else if (got >= 8 && read_u32_be(buffer) == 3 && read_u32_be(buffer + 4) == transaction) {
                    tracker_parse_udp_announce(buffer, (size_t)got, transaction, result);
                    tor_strlcpy(message, message_size, result->failure);
                    goto finished;
                }
            }
            if (!have_connection) {
                continue;
            }
        }
        TrackerStats stats;
        fill_stats(client, &stats);
        uint32_t transaction = random_u32();
        uint8_t announce[98];
        memset(announce, 0, sizeof(announce));
        write_u32_be(announce, (uint32_t)(connection_id >> 32));
        write_u32_be(announce + 4, (uint32_t)connection_id);
        write_u32_be(announce + 8, 1);
        write_u32_be(announce + 12, transaction);
        memcpy(announce + 16, client->info_hash, 20);
        memcpy(announce + 36, client->peer_id, 20);
        write_u32_be(announce + 56, (uint32_t)(stats.downloaded >> 32));
        write_u32_be(announce + 60, (uint32_t)stats.downloaded);
        write_u32_be(announce + 64, (uint32_t)(stats.left >> 32));
        write_u32_be(announce + 68, (uint32_t)stats.left);
        write_u32_be(announce + 72, (uint32_t)(stats.uploaded >> 32));
        write_u32_be(announce + 76, (uint32_t)stats.uploaded);
        write_u32_be(announce + 80, (uint32_t)event);
        write_u32_be(announce + 84, 0);
        write_u32_be(announce + 88, client->key);
        write_u32_be(announce + 92, 200);
        announce[96] = (uint8_t)(client->listen_port >> 8);
        announce[97] = (uint8_t)client->listen_port;
        send(socket_handle, (const char *)announce, sizeof(announce), 0);
        uint64_t deadline = now_ms() + (uint64_t)wait_ms;
        for (;;) {
            uint64_t now = now_ms();
            if (now >= deadline) {
                break;
            }
            int got = wait_datagram(client, socket_handle, buffer, sizeof(buffer), (int)(deadline - now), stopping);
            if (got < 0) {
                goto finished;
            }
            if (got == 0) {
                break;
            }
            if (tracker_parse_udp_announce(buffer, (size_t)got, transaction, result)) {
                if (result->failure[0] != 0) {
                    tor_strlcpy(message, message_size, result->failure);
                    goto finished;
                }
                ok = 1;
                break;
            }
        }
        have_connection = 0;
    }
finished:
    closesocket(socket_handle);
    return ok;
}

static int announce_once(TrackerClient *client, int event, int stopping)
{
    TrackerResult *result = (TrackerResult *)calloc(1, sizeof(TrackerResult));
    char message[96];
    int ok;
    if (result == NULL) {
        return 0;
    }
    message[0] = 0;
    if (client->scheme == SCHEME_HTTP) {
        ok = http_announce(client, event, result, message, sizeof(message), stopping ? STOP_ANNOUNCE_MS : 15000);
    } else {
        ok = udp_announce(client, event, result, message, sizeof(message), stopping);
    }
    if (ok && !stopping) {
        int interval = result->interval > 0 ? result->interval : 1800;
        if (result->min_interval > 0 && interval < result->min_interval) {
            interval = result->min_interval;
        }
        if (interval < 60) {
            interval = 60;
        }
        if (interval > 3600) {
            interval = 3600;
        }
        deliver_peers(client, result->peers, result->peer_count);
        set_status(client, 1, result->peer_count, result->warning);
        InterlockedExchange(&client->poke, 0);
        client->started_sent = 1;
        client->last_announce = now_ms();
        free(result);
        return interval;
    }
    if (!ok && !stopping) {
        set_status(client, 2, 0, message);
    }
    free(result);
    return ok ? 1 : 0;
}

static DWORD WINAPI tracker_thread(LPVOID parameter)
{
    TrackerClient *client = (TrackerClient *)parameter;
    uint64_t next_announce = 0;
    int failures = 0;
    if (client->scheme == SCHEME_UNSUPPORTED) {
        set_status(client, 2, 0, "Unsupported tracker protocol.");
        while (!InterlockedCompareExchange(&client->stop, 0, 0)) {
            WaitForSingleObject(client->wake, 1000);
        }
    } else {
        while (!InterlockedCompareExchange(&client->stop, 0, 0)) {
            uint64_t now = now_ms();
            int announce_now = 0;
            if (InterlockedCompareExchange(&client->completed, 0, 0) && client->started_sent) {
                announce_now = 1;
            } else if (now >= next_announce) {
                announce_now = 1;
            } else if (InterlockedCompareExchange(&client->poke, 0, 0) && now - client->last_announce > 60000) {
                announce_now = 1;
            }
            if (!announce_now) {
                uint64_t wait = next_announce - now;
                WaitForSingleObject(client->wake, wait > 1000 ? 1000 : (DWORD)wait);
                continue;
            }
            int event = EVENT_NONE;
            int sending_completed = 0;
            if (!client->started_sent) {
                event = EVENT_STARTED;
            } else if (InterlockedCompareExchange(&client->completed, 0, 0)) {
                event = EVENT_COMPLETED;
                sending_completed = 1;
            }
            int outcome = announce_once(client, event, 0);
            if (outcome > 1) {
                failures = 0;
                next_announce = now_ms() + (uint64_t)outcome * 1000;
                if (sending_completed) {
                    InterlockedExchange(&client->completed, 0);
                }
            } else {
                failures++;
                int shift = failures < 6 ? failures : 6;
                uint64_t backoff = 15000ull << shift;
                if (backoff > 15ull * 60 * 1000) {
                    backoff = 15ull * 60 * 1000;
                }
                next_announce = now_ms() + backoff;
                if (sending_completed) {
                    InterlockedExchange(&client->completed, 0);
                }
            }
        }
        if (client->started_sent) {
            if (InterlockedCompareExchange(&client->completed, 0, 0)) {
                announce_once(client, EVENT_COMPLETED, 1);
            }
            announce_once(client, EVENT_STOPPED, 1);
        }
    }
    int free_self;
    EnterCriticalSection(&client->lock);
    client->exited = 1;
    free_self = client->detached;
    LeaveCriticalSection(&client->lock);
    if (free_self) {
        CloseHandle(client->wake);
        DeleteCriticalSection(&client->lock);
        free(client);
    }
    return 0;
}

TrackerClient *tracker_start(const char *url, const uint8_t info_hash[20], const uint8_t peer_id[20],
                             int listen_port, TrackerStatsFn stats_fn, TrackerPeersFn peers_fn, void *context)
{
    TrackerClient *client = (TrackerClient *)calloc(1, sizeof(TrackerClient));
    if (client == NULL) {
        return NULL;
    }
    tor_strlcpy(client->url, sizeof(client->url), url);
    memcpy(client->info_hash, info_hash, 20);
    memcpy(client->peer_id, peer_id, 20);
    client->listen_port = listen_port;
    client->key = random_u32();
    client->stats_fn = stats_fn;
    client->peers_fn = peers_fn;
    client->context = context;
    if (_strnicmp(url, "http://", 7) == 0 || _strnicmp(url, "https://", 8) == 0) {
        client->scheme = SCHEME_HTTP;
    } else if (_strnicmp(url, "udp://", 6) == 0) {
        client->scheme = SCHEME_UDP;
    } else {
        client->scheme = SCHEME_UNSUPPORTED;
    }
    InitializeCriticalSection(&client->lock);
    client->wake = CreateEventW(NULL, FALSE, FALSE, NULL);
    client->thread = client->wake != NULL ? CreateThread(NULL, 256 * 1024, tracker_thread, client, 0, NULL) : NULL;
    if (client->thread == NULL) {
        if (client->wake != NULL) {
            CloseHandle(client->wake);
        }
        DeleteCriticalSection(&client->lock);
        free(client);
        return NULL;
    }
    return client;
}

void tracker_get_status(TrackerClient *client, TrackerStatus *status)
{
    EnterCriticalSection(&client->lock);
    *status = client->status;
    LeaveCriticalSection(&client->lock);
}

void tracker_notify_completed(TrackerClient *client)
{
    InterlockedExchange(&client->completed, 1);
    SetEvent(client->wake);
}

void tracker_poke(TrackerClient *client)
{
    InterlockedExchange(&client->poke, 1);
    SetEvent(client->wake);
}

void tracker_request_stop(TrackerClient *client)
{
    InterlockedExchange(&client->stop, 1);
    SetEvent(client->wake);
}

int tracker_wait_stopped(TrackerClient *client, DWORD milliseconds)
{
    return WaitForSingleObject(client->thread, milliseconds) == WAIT_OBJECT_0;
}

void tracker_destroy(TrackerClient *client)
{
    /* The session already asked every tracker to stop and waited for them together: do not wait a full extra
     * 3 seconds for each one that is still stuck in a slow network call (64 of them would block tor_close). */
    DWORD patience = InterlockedCompareExchange(&client->stop, 0, 0) ? 50 : 3000;
    tracker_request_stop(client);
    if (WaitForSingleObject(client->thread, patience) == WAIT_OBJECT_0) {
        CloseHandle(client->thread);
        CloseHandle(client->wake);
        DeleteCriticalSection(&client->lock);
        free(client);
        return;
    }
    /* The thread is stuck in a slow network call: detach it. It frees the client when it finally exits. */
    EnterCriticalSection(&client->lock);
    client->detached = 1;
    int already_exited = client->exited;
    LeaveCriticalSection(&client->lock);
    CloseHandle(client->thread);
    if (already_exited) {
        CloseHandle(client->wake);
        DeleteCriticalSection(&client->lock);
        free(client);
    }
}
