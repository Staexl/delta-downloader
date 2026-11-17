/* torrent-cli: command line driver for the Delta Downloader BitTorrent module.
 *
 *   torrent-cli STATE_DIR SAVE_DIR <file.torrent | magnet-uri | --resume>
 *               [--job N] [--stop-after-ms N] [--stop-after-bytes N] [--seed-ratio P] [--listen PORT]
 *               [--skip i,j,...] [--want i,j,...] [--purge] [--peer host:port] [--limit-kbps N] [--inspect]
 *
 * Polls every 20 ms; prints "STATE <NAME> t=<ms>" whenever the state changes, one STATUS line per 500 ms and a final "RESULT <STATE>" line. Exit code 0 when the torrent finished
 * (or the requested stop point was reached), 1 on TOR_FAILED or usage errors. ASCII output only.
 */
#include "../src/torrent/tor_internal.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <wchar.h>

typedef struct {
    double bytes_per_second;
    double tokens_down;
    double tokens_up;
    uint64_t last_ms;
} Limiter;

static void limiter_refill(Limiter *limiter)
{
    uint64_t now = GetTickCount64();
    double elapsed = (double)(now - limiter->last_ms) / 1000.0;
    limiter->last_ms = now;
    double burst = limiter->bytes_per_second * 0.25 + 65536.0;
    limiter->tokens_down += elapsed * limiter->bytes_per_second;
    limiter->tokens_up += elapsed * limiter->bytes_per_second;
    if (limiter->tokens_down > burst) {
        limiter->tokens_down = burst;
    }
    if (limiter->tokens_up > burst) {
        limiter->tokens_up = burst;
    }
}

static int limiter_take_down(void *context, int wanted)
{
    Limiter *limiter = (Limiter *)context;
    limiter_refill(limiter);
    int grant = limiter->tokens_down >= wanted ? wanted : (int)limiter->tokens_down;
    limiter->tokens_down -= grant;
    return grant;
}

static int limiter_take_up(void *context, int wanted)
{
    Limiter *limiter = (Limiter *)context;
    limiter_refill(limiter);
    int grant = limiter->tokens_up >= wanted ? wanted : (int)limiter->tokens_up;
    limiter->tokens_up -= grant;
    return grant;
}

static const char *state_name(TorState state)
{
    switch (state) {
    case TOR_STOPPED: return "STOPPED";
    case TOR_CHECKING: return "CHECKING";
    case TOR_METADATA: return "METADATA";
    case TOR_DOWNLOADING: return "DOWNLOADING";
    case TOR_SEEDING: return "SEEDING";
    case TOR_FINISHED: return "FINISHED";
    case TOR_FAILED: return "FAILED";
    }
    return "UNKNOWN";
}

/* Prints a wide string as ASCII, escaping everything else as \uXXXX. */
static void print_ascii(const wchar_t *text)
{
    for (; *text != 0; text++) {
        if (*text >= 0x20 && *text < 0x7F) {
            putchar((int)*text);
        } else {
            printf("\\u%04X", (unsigned)*text);
        }
    }
}

static int inspect_only(const unsigned char *torrent, size_t size, const wchar_t *magnet)
{
    TorStats summary;
    TorFileInfo *files = NULL;
    int count = 0;
    wchar_t error[TOR_ERROR_LEN];
    if (!tor_inspect(torrent, size, magnet, &summary, &files, &count, error, TOR_ERROR_LEN)) {
        printf("INSPECT FAILED ");
        print_ascii(error);
        printf("\n");
        return 1;
    }
    char hash[41];
    tor_hex(summary.info_hash, 20, hash);
    printf("INSPECT OK hash=%s metadata=%d size=%llu files=%d\nNAME ", hash, summary.have_metadata,
           (unsigned long long)summary.total_size, count);
    print_ascii(summary.name);
    printf("\n");
    for (int i = 0; i < count; i++) {
        printf("FILE %llu ", (unsigned long long)files[i].size);
        print_ascii(files[i].path);
        printf("\n");
    }
    tor_free(files);
    return 0;
}

int wmain(int argc, wchar_t **argv)
{
    if (argc < 4) {
        fprintf(stderr, "usage: torrent-cli STATE_DIR SAVE_DIR <file.torrent|magnet|--resume> [options]\n");
        return 1;
    }
    const wchar_t *state_dir = argv[1];
    const wchar_t *save_dir = argv[2];
    const wchar_t *source = argv[3];
    uint32_t job_id = 1;
    uint64_t stop_after_ms = 0;
    uint64_t stop_after_bytes = 0;
    int seed_ratio = 0;
    int listen_port = 0;
    int inspect = 0;
    int purge_partial = 0;
    int limit_kbps = 0;
    const wchar_t *skip_list = NULL;
    const wchar_t *want_list = NULL;
    const wchar_t *peers[16];
    int peer_count = 0;
    for (int i = 4; i < argc; i++) {
        const wchar_t *option = argv[i];
        int has_value = i + 1 < argc;
        if (!wcscmp(option, L"--job") && has_value) {
            job_id = (uint32_t)wcstoul(argv[++i], NULL, 10);
        } else if (!wcscmp(option, L"--stop-after-ms") && has_value) {
            stop_after_ms = (uint64_t)_wcstoui64(argv[++i], NULL, 10);
        } else if (!wcscmp(option, L"--stop-after-bytes") && has_value) {
            stop_after_bytes = (uint64_t)_wcstoui64(argv[++i], NULL, 10);
        } else if (!wcscmp(option, L"--seed-ratio") && has_value) {
            seed_ratio = (int)wcstol(argv[++i], NULL, 10);
        } else if (!wcscmp(option, L"--listen") && has_value) {
            listen_port = (int)wcstol(argv[++i], NULL, 10);
        } else if (!wcscmp(option, L"--skip") && has_value) {
            skip_list = argv[++i];
        } else if (!wcscmp(option, L"--want") && has_value) {
            want_list = argv[++i];
        } else if (!wcscmp(option, L"--peer") && has_value && peer_count < 16) {
            peers[peer_count++] = argv[++i];
        } else if (!wcscmp(option, L"--limit-kbps") && has_value) {
            limit_kbps = (int)wcstol(argv[++i], NULL, 10);
        } else if (!wcscmp(option, L"--purge")) {
            purge_partial = 1;
        } else if (!wcscmp(option, L"--inspect")) {
            inspect = 1;
        } else {
            fprintf(stderr, "unknown option\n");
            return 1;
        }
    }
    if (!tor_global_init()) {
        fprintf(stderr, "global init failed\n");
        return 1;
    }
    unsigned char *torrent = NULL;
    size_t torrent_size = 0;
    const wchar_t *magnet = NULL;
    if (_wcsnicmp(source, L"magnet:", 7) == 0) {
        magnet = source;
    } else if (wcscmp(source, L"--resume") != 0) {
        torrent = tor_read_file(source, TOR_MAX_METADATA + 1, &torrent_size);
        if (torrent == NULL) {
            printf("RESULT FAILED could not read the torrent file\n");
            tor_global_shutdown();
            return 1;
        }
    }
    if (inspect) {
        int code = inspect_only(torrent, torrent_size, magnet);
        free(torrent);
        tor_global_shutdown();
        return code;
    }

    Limiter limiter;
    memset(&limiter, 0, sizeof(limiter));
    limiter.bytes_per_second = (double)limit_kbps * 1024.0;
    limiter.last_ms = GetTickCount64();
    TorConfig config;
    memset(&config, 0, sizeof(config));
    config.state_dir = state_dir;
    config.job_id = job_id;
    config.save_dir = save_dir;
    config.magnet = magnet;
    config.torrent = torrent;
    config.torrent_size = torrent_size;
    config.listen_port = listen_port;
    config.seed_ratio_percent = seed_ratio;
    if (limit_kbps > 0) {
        config.host.take_download = limiter_take_down;
        config.host.take_upload = limiter_take_up;
        config.host.context = &limiter;
    }
    wchar_t error[TOR_ERROR_LEN];
    TorSession *session = tor_open(&config, error, TOR_ERROR_LEN);
    free(torrent);
    if (session == NULL) {
        printf("RESULT FAILED ");
        print_ascii(error);
        printf("\n");
        tor_global_shutdown();
        return 1;
    }
    const wchar_t *lists[2] = { skip_list, want_list };
    for (int which = 0; which < 2; which++) {
        if (lists[which] == NULL) {
            continue;
        }
        wchar_t *copy = _wcsdup(lists[which]);
        wchar_t *cursor = copy;
        while (cursor != NULL && *cursor != 0) {
            wchar_t *end = NULL;
            long index = wcstol(cursor, &end, 10);
            if (end == cursor) {
                break;
            }
            tor_set_file_wanted(session, (int)index, which == 1);
            cursor = *end == L',' ? end + 1 : end;
        }
        free(copy);
    }
    for (int i = 0; i < peer_count; i++) {
        char narrow[128];
        WideCharToMultiByte(CP_ACP, 0, peers[i], -1, narrow, sizeof(narrow), NULL, NULL);
        TorAddr address;
        if (tor_parse_host_port(narrow, &address)) {
            tor_test_add_peer(session, address);
        }
    }
    tor_start(session);

    uint64_t started = GetTickCount64();
    int stop_requested = 0;
    TorStats stats;
    int previous_state = -1;
    uint64_t last_status = started;
    for (;;) {
        Sleep(20);
        tor_get_stats(session, &stats);
        uint64_t elapsed = GetTickCount64() - started;
        if ((int)stats.state != previous_state) {
            previous_state = (int)stats.state;
            printf("STATE %s t=%llu\n", state_name(stats.state), (unsigned long long)elapsed);
            fflush(stdout);
        }
        int terminal = stats.state == TOR_FINISHED || stats.state == TOR_FAILED;
        if (!terminal && GetTickCount64() - last_status < 500) {
            if (stop_after_ms > 0 && elapsed >= stop_after_ms) {
                stop_requested = 1;
            }
            if (stop_after_bytes > 0 && stats.done_wanted >= stop_after_bytes) {
                stop_requested = 1;
            }
            if (stop_requested) {
                tor_stop(session);
                tor_wait_stopped(session, 30000);
                break;
            }
            continue;
        }
        last_status = GetTickCount64();
        printf("STATUS state=%s done=%llu/%llu down=%llu up=%llu rate=%.0f/%.0f peers=%d seeds=%d known=%d "
               "trackers=%d/%d dht=%d pieces=%d/%d check=%d\n",
               state_name(stats.state), (unsigned long long)stats.done_wanted, (unsigned long long)stats.total_wanted,
               (unsigned long long)stats.downloaded, (unsigned long long)stats.uploaded, stats.down_rate, stats.up_rate,
               stats.peers_connected, stats.seeds_connected, stats.peers_known, stats.trackers_working,
               stats.trackers_total, stats.dht_nodes, stats.pieces_done, stats.pieces_total, stats.checking_percent);
        fflush(stdout);
        if (terminal) {
            break;
        }
        if (stop_after_ms > 0 && elapsed >= stop_after_ms) {
            stop_requested = 1;
        }
        if (stop_after_bytes > 0 && stats.done_wanted >= stop_after_bytes) {
            stop_requested = 1;
        }
        if (stop_requested) {
            tor_stop(session);
            tor_wait_stopped(session, 30000);
            break;
        }
    }
    tor_wait_stopped(session, 30000);
    tor_get_stats(session, &stats);
    if ((int)stats.state != previous_state) {
        printf("STATE %s t=%llu\n", state_name(stats.state), (unsigned long long)(GetTickCount64() - started));
    }
    printf("FINAL downloaded=%llu uploaded=%llu done=%llu total=%llu warning=", (unsigned long long)stats.downloaded,
           (unsigned long long)stats.uploaded, (unsigned long long)stats.done_wanted,
           (unsigned long long)stats.total_wanted);
    print_ascii(stats.error);
    printf("\n");
    int code = 0;
    if (stats.state == TOR_FAILED) {
        printf("RESULT FAILED ");
        print_ascii(stats.error);
        printf("\n");
        code = 1;
    } else if (stats.state == TOR_FINISHED) {
        printf("RESULT FINISHED\n");
    } else {
        printf("RESULT %s\n", stop_requested ? "STOPPED" : state_name(stats.state));
    }
    fflush(stdout);
    if (purge_partial) {
        tor_close_and_purge(session, 1);
        puts("PURGED");
    } else {
        tor_close(session);
    }
    tor_global_shutdown();
    return code;
}
