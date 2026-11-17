#ifndef DD_TRANSFER_RATE_H
#define DD_TRANSFER_RATE_H

#include <stdint.h>

#define DD_RATE_HISTORY_CAPACITY 32

typedef struct {
    uint64_t time_ms;
    uint64_t bytes;
} DDRatePoint;

typedef struct {
    DDRatePoint history[DD_RATE_HISTORY_CAPACITY];
    uint64_t last_ms;
    uint64_t last_bytes;
    uint64_t last_progress_ms;
    uint32_t id;
    unsigned begin;
    unsigned count;
    int active;
} DDRateWindow;

/* UI-only received-byte average over the preceding two seconds. Until two
   seconds of history exist, use the available interval. Supply monotonic ms.
   Zero initialization is sufficient; inactive samples reset immediately.
   Typical sampling is 250ms. Higher-frequency calls share 100ms history buckets.
   This estimate does not modify engine state or transfer behavior. */
double dd_rate_sample(DDRateWindow *window, uint32_t id, uint64_t bytes,
                      int active, uint64_t now_ms);

#endif
