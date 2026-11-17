#include "transfer_rate.h"
#include <string.h>

#define DD_RATE_WINDOW_MS 2000u
#define DD_RATE_BUCKET_MS 100u

static DDRatePoint *point(DDRateWindow *window, unsigned offset) {
    return &window->history[(window->begin + offset) % DD_RATE_HISTORY_CAPACITY];
}

static void start_window(DDRateWindow *window, uint32_t id, uint64_t bytes, uint64_t now_ms) {
    memset(window, 0, sizeof(*window));
    window->id = id;
    window->active = 1;
    window->last_ms = window->last_progress_ms = now_ms;
    window->last_bytes = bytes;
    window->history[0] = (DDRatePoint){now_ms, bytes};
    window->count = 1;
}

double dd_rate_sample(DDRateWindow *window, uint32_t id, uint64_t bytes,
                      int active, uint64_t now_ms) {
    if (!window) return 0.0;
    if (!active) {
        memset(window, 0, sizeof(*window));
        return 0.0;
    }
    if (!window->active || window->id != id || bytes < window->last_bytes || now_ms < window->last_ms) {
        start_window(window, id, bytes, now_ms);
        return 0.0;
    }
    if (bytes > window->last_bytes) window->last_progress_ms = now_ms;
    window->last_ms = now_ms;
    window->last_bytes = bytes;

    DDRatePoint *last = point(window, window->count - 1);
    if (last->time_ms == now_ms || (window->count > 1 &&
        last->time_ms / DD_RATE_BUCKET_MS == now_ms / DD_RATE_BUCKET_MS)) {
        *last = (DDRatePoint){now_ms, bytes};
    } else {
        if (window->count == DD_RATE_HISTORY_CAPACITY) {
            window->begin = (window->begin + 1) % DD_RATE_HISTORY_CAPACITY;
            --window->count;
        }
        *point(window, window->count++) = (DDRatePoint){now_ms, bytes};
    }

    uint64_t cutoff = now_ms > DD_RATE_WINDOW_MS ? now_ms - DD_RATE_WINDOW_MS : 0;
    while (window->count > 1 && point(window, 1)->time_ms <= cutoff) {
        window->begin = (window->begin + 1) % DD_RATE_HISTORY_CAPACITY;
        --window->count;
    }
    if (window->count < 2 || now_ms - window->last_progress_ms >= DD_RATE_WINDOW_MS) return 0.0;

    DDRatePoint *first = point(window, 0);
    uint64_t start_ms = first->time_ms;
    double received = (double)(bytes - first->bytes);
    if (first->time_ms < cutoff) {
        DDRatePoint *next = point(window, 1);
        /* Interpolate the edge bucket so only bytes inside the rolling window count. */
        double fraction = (double)(cutoff - first->time_ms) / (double)(next->time_ms - first->time_ms);
        received -= (double)(next->bytes - first->bytes) * fraction;
        start_ms = cutoff;
    }
    return now_ms > start_ms && received > 0.0 ? received * 1000.0 / (double)(now_ms - start_ms) : 0.0;
}
