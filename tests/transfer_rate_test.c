#include "../src/transfer_rate.h"
#include <math.h>
#include <stdio.h>
#include <stdint.h>

static int failures;
static int checks;

static void expect(const char *name, double actual, double expected) {
    ++checks;
    if (!isfinite(actual) || fabs(actual - expected) > 0.001) {
        printf("FAIL %s: actual=%.9f expected=%.9f\n", name, actual, expected);
        ++failures;
    }
}

int main(void) {
    DDRateWindow window = {0};
    expect("first sample excludes pre-existing bytes", dd_rate_sample(&window, 1, 1000000, 1, 0), 0);
    expect("empty startup interval", dd_rate_sample(&window, 1, 1000000, 1, 500), 0);
    expect("first buffered burst", dd_rate_sample(&window, 1, 1065536, 1, 1000), 65536);
    expect("quiet interval retains recent received-byte rate", dd_rate_sample(&window, 1, 1065536, 1, 1500), 65536.0 / 1.5);
    expect("second burst uses full two-second interval", dd_rate_sample(&window, 1, 1131072, 1, 2000), 65536);
    expect("quiet interval after second burst remains readable", dd_rate_sample(&window, 1, 1131072, 1, 2500), 65536);
    expect("one-second stall uses bytes still in window", dd_rate_sample(&window, 1, 1131072, 1, 3000), 32768);
    expect("two-second stall clears stale speed", dd_rate_sample(&window, 1, 1131072, 1, 4000), 0);
    expect("continued stall remains zero", dd_rate_sample(&window, 1, 1131072, 1, 4500), 0);
    expect("data after a stall restores a measured rate", dd_rate_sample(&window, 1, 1163840, 1, 4750), 16384);
    expect("pause immediately clears rate", dd_rate_sample(&window, 1, 1163840, 0, 4800), 0);
    expect("resume establishes fresh baseline", dd_rate_sample(&window, 1, 1163840, 1, 6000), 0);
    expect("resume counts only newly received bytes", dd_rate_sample(&window, 1, 1164840, 1, 6250), 4000);
    expect("reused job slot does not inherit old rate", dd_rate_sample(&window, 2, 9000000, 1, 6500), 0);
    expect("new job has its own rate", dd_rate_sample(&window, 2, 9002000, 1, 7000), 4000);
    expect("representation counter reset clears rate", dd_rate_sample(&window, 2, 0, 1, 7250), 0);
    expect("counter restart counts new representation only", dd_rate_sample(&window, 2, 500, 1, 7500), 2000);
    expect("clock rollback resets instead of unsigned overflow", dd_rate_sample(&window, 2, 600, 1, 7400), 0);
    expect("clock recovery", dd_rate_sample(&window, 2, 700, 1, 7500), 1000);

    DDRateWindow irregular = {0};
    expect("irregular initial sample", dd_rate_sample(&irregular, 3, 0, 1, 0), 0);
    expect("irregular first interval", dd_rate_sample(&irregular, 3, 1000, 1, 1000), 1000);
    expect("two-second boundary interpolation", dd_rate_sample(&irregular, 3, 2500, 1, 2500), 1000);
    expect("duplicate timestamp retains valid previous interval", dd_rate_sample(&irregular, 3, 3000, 1, 2500), 1250);

    DDRateWindow fast = {0};
    dd_rate_sample(&fast, 4, 0, 1, 10000);
    for (uint64_t ms = 1; ms <= 10000; ++ms) {
        double rate = dd_rate_sample(&fast, 4, ms * 10, 1, 10000 + ms);
        if (fabs(rate - 10000.0) > 0.001 || fast.count > DD_RATE_HISTORY_CAPACITY) {
            printf("FAIL high-frequency coalescing at %llums rate=%.9f count=%u\n", (unsigned long long)ms, rate, fast.count);
            ++failures;
            break;
        }
    }
    ++checks;
    expect("independent window retains its own counter", dd_rate_sample(&irregular, 3, 3500, 1, 3000), 1250);

    DDRateWindow large = {0};
    uint64_t baseline = UINT64_MAX - 10000;
    expect("large counter initial baseline", dd_rate_sample(&large, 5, baseline, 1, 0), 0);
    expect("large counters retain small byte increments", dd_rate_sample(&large, 5, baseline + 1, 1, 1000), 1);
    expect("null state is harmless", dd_rate_sample(NULL, 0, 0, 1, 0), 0);
    printf("%s %d/%d transfer-rate checks\n", failures ? "FAIL" : "PASS", checks - failures, checks);
    return failures != 0;
}
