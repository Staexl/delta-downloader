/* Process-wide state: Winsock, loopback test switch, shared TCP listener and the session registry. */
#include "tor_internal.h"

#define MAX_REGISTERED 64
#define MAX_PENDING_HANDSHAKES 48
#define HANDSHAKE_LENGTH 68
#define HANDSHAKE_TIMEOUT_MS 10000

typedef struct {
    TorSession *session;
    uint8_t info_hash[20];
} Registration;

typedef struct {
    SOCKET socket_handle;
    TorAddr address;
    uint8_t buffer[HANDSHAKE_LENGTH];
    int received;
    uint64_t started;
} PendingHandshake;

static struct {
    int initialised;
    int winsock_started;
    int loopback;
    SOCKET listener;
    int listen_port;
    HANDLE thread;
    volatile LONG stop;
    Registration registry[MAX_REGISTERED];
    PendingHandshake pending[MAX_PENDING_HANDSHAKES];
} G;

static INIT_ONCE lock_once = INIT_ONCE_STATIC_INIT;
static CRITICAL_SECTION global_lock;

static BOOL CALLBACK init_lock(PINIT_ONCE once, PVOID parameter, PVOID *context)
{
    InitializeCriticalSection(&global_lock);
    return TRUE;
}

static void ensure_lock(void)
{
    InitOnceExecuteOnce(&lock_once, init_lock, NULL, NULL);
}

int tor_loopback_mode(void)
{
    return G.loopback;
}

int tor_global_init(void)
{
    ensure_lock();
    EnterCriticalSection(&global_lock);
    if (!G.initialised) {
        WSADATA data;
        if (WSAStartup(MAKEWORD(2, 2), &data) != 0) {
            LeaveCriticalSection(&global_lock);
            return 0;
        }
        G.winsock_started = 1;
        char value[16];
        DWORD length = GetEnvironmentVariableA("DELTA_TOR_LOOPBACK", value, sizeof(value));
        G.loopback = length == 1 && value[0] == '1';
        G.listener = INVALID_SOCKET;
        G.listen_port = 0;
        for (int i = 0; i < MAX_PENDING_HANDSHAKES; i++) {
            G.pending[i].socket_handle = INVALID_SOCKET;
        }
        G.initialised = 1;
    }
    LeaveCriticalSection(&global_lock);
    return 1;
}

void global_register_session(TorSession *session, const uint8_t info_hash[20])
{
    ensure_lock();
    EnterCriticalSection(&global_lock);
    for (int i = 0; i < MAX_REGISTERED; i++) {
        if (G.registry[i].session == NULL) {
            G.registry[i].session = session;
            memcpy(G.registry[i].info_hash, info_hash, 20);
            break;
        }
    }
    LeaveCriticalSection(&global_lock);
}

void global_unregister_session(TorSession *session)
{
    ensure_lock();
    EnterCriticalSection(&global_lock);
    for (int i = 0; i < MAX_REGISTERED; i++) {
        if (G.registry[i].session == session) {
            G.registry[i].session = NULL;
        }
    }
    LeaveCriticalSection(&global_lock);
}

static void close_pending(PendingHandshake *pending)
{
    if (pending->socket_handle != INVALID_SOCKET) {
        closesocket(pending->socket_handle);
    }
    pending->socket_handle = INVALID_SOCKET;
    pending->received = 0;
}

/* A full 68-byte handshake arrived: hand the socket to the session that owns the info-hash. */
static void dispatch_handshake(PendingHandshake *pending)
{
    int accepted = 0;
    if (pending->buffer[0] == 19 && memcmp(pending->buffer + 1, "BitTorrent protocol", 19) == 0) {
        EnterCriticalSection(&global_lock);
        for (int i = 0; i < MAX_REGISTERED && !accepted; i++) {
            if (G.registry[i].session != NULL && memcmp(G.registry[i].info_hash, pending->buffer + 28, 20) == 0) {
                accepted = session_accept_incoming(G.registry[i].session, pending->socket_handle, &pending->address,
                                                   pending->buffer);
            }
        }
        LeaveCriticalSection(&global_lock);
    }
    if (accepted) {
        pending->socket_handle = INVALID_SOCKET;     /* ownership moved to the session */
        pending->received = 0;
    } else {
        close_pending(pending);
    }
}

static DWORD WINAPI listener_thread(LPVOID parameter)
{
    while (!InterlockedCompareExchange(&G.stop, 0, 0)) {
        fd_set readable;
        FD_ZERO(&readable);
        FD_SET(G.listener, &readable);
        for (int i = 0; i < MAX_PENDING_HANDSHAKES; i++) {
            if (G.pending[i].socket_handle != INVALID_SOCKET) {
                FD_SET(G.pending[i].socket_handle, &readable);
            }
        }
        struct timeval timeout;
        timeout.tv_sec = 0;
        timeout.tv_usec = 100000;
        int ready = select(0, &readable, NULL, NULL, &timeout);
        uint64_t now = now_ms();
        if (ready > 0 && FD_ISSET(G.listener, &readable)) {
            struct sockaddr_in remote;
            int remote_length = sizeof(remote);
            SOCKET accepted = accept(G.listener, (struct sockaddr *)&remote, &remote_length);
            if (accepted != INVALID_SOCKET) {
                int slot = -1;
                for (int i = 0; i < MAX_PENDING_HANDSHAKES; i++) {
                    if (G.pending[i].socket_handle == INVALID_SOCKET) {
                        slot = i;
                        break;
                    }
                }
                if (slot < 0) {
                    closesocket(accepted);
                } else {
                    u_long nonblocking = 1;
                    ioctlsocket(accepted, FIONBIO, &nonblocking);
                    G.pending[slot].socket_handle = accepted;
                    G.pending[slot].address.ip = remote.sin_addr.s_addr;
                    G.pending[slot].address.port = ntohs(remote.sin_port);
                    G.pending[slot].received = 0;
                    G.pending[slot].started = now;
                }
            }
        }
        for (int i = 0; i < MAX_PENDING_HANDSHAKES; i++) {
            PendingHandshake *pending = &G.pending[i];
            if (pending->socket_handle == INVALID_SOCKET) {
                continue;
            }
            if (ready > 0 && FD_ISSET(pending->socket_handle, &readable)) {
                int got = recv(pending->socket_handle, (char *)pending->buffer + pending->received,
                               HANDSHAKE_LENGTH - pending->received, 0);
                if (got > 0) {
                    pending->received += got;
                    if (pending->received == HANDSHAKE_LENGTH) {
                        dispatch_handshake(pending);
                        continue;
                    }
                } else if (got == 0 || WSAGetLastError() != WSAEWOULDBLOCK) {
                    close_pending(pending);
                    continue;
                }
            }
            if (now - pending->started > HANDSHAKE_TIMEOUT_MS) {
                close_pending(pending);
            }
        }
    }
    for (int i = 0; i < MAX_PENDING_HANDSHAKES; i++) {
        close_pending(&G.pending[i]);
    }
    return 0;
}

int global_ensure_listener(int port)
{
    if (!tor_global_init()) {
        return 0;
    }
    EnterCriticalSection(&global_lock);
    if (G.listener != INVALID_SOCKET) {
        int bound = G.listen_port;
        LeaveCriticalSection(&global_lock);
        return bound;
    }
    if (port <= 0 || port > 65535) {
        LeaveCriticalSection(&global_lock);
        return 0;
    }
    SOCKET handle = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    if (handle == INVALID_SOCKET) {
        LeaveCriticalSection(&global_lock);
        return 0;
    }
    struct sockaddr_in local;
    memset(&local, 0, sizeof(local));
    local.sin_family = AF_INET;
    local.sin_addr.s_addr = htonl(G.loopback ? INADDR_LOOPBACK : INADDR_ANY);
    local.sin_port = htons((u_short)port);
    u_long nonblocking = 1;
    ioctlsocket(handle, FIONBIO, &nonblocking);
    if (bind(handle, (struct sockaddr *)&local, sizeof(local)) != 0 || listen(handle, 32) != 0) {
        closesocket(handle);
        LeaveCriticalSection(&global_lock);
        return 0;
    }
    G.listener = handle;
    G.listen_port = port;
    InterlockedExchange(&G.stop, 0);
    G.thread = CreateThread(NULL, 256 * 1024, listener_thread, NULL, 0, NULL);
    if (G.thread == NULL) {
        closesocket(handle);
        G.listener = INVALID_SOCKET;
        G.listen_port = 0;
        LeaveCriticalSection(&global_lock);
        return 0;
    }
    LeaveCriticalSection(&global_lock);
    return port;
}

void tor_global_shutdown(void)
{
    ensure_lock();
    EnterCriticalSection(&global_lock);
    if (!G.initialised) {
        LeaveCriticalSection(&global_lock);
        return;
    }
    HANDLE thread = G.thread;
    G.thread = NULL;
    InterlockedExchange(&G.stop, 1);
    LeaveCriticalSection(&global_lock);
    if (thread != NULL) {
        WaitForSingleObject(thread, 5000);
        CloseHandle(thread);
    }
    dht_stop();
    EnterCriticalSection(&global_lock);
    if (G.listener != INVALID_SOCKET) {
        closesocket(G.listener);
        G.listener = INVALID_SOCKET;
    }
    G.listen_port = 0;
    memset(G.registry, 0, sizeof(G.registry));
    if (G.winsock_started) {
        WSACleanup();
        G.winsock_started = 0;
    }
    G.initialised = 0;
    LeaveCriticalSection(&global_lock);
}
