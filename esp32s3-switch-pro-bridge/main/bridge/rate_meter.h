#pragma once

#include <stdint.h>

/* Events per second in millihertz, refreshed about once a second. */
typedef struct {
    int64_t window_start_us;
    uint32_t count;
    uint32_t millihz;
} rate_meter_t;

static inline void rate_meter_tick(rate_meter_t *meter, int64_t now_us)
{
    if (meter->window_start_us == 0) {
        meter->window_start_us = now_us;
    }
    meter->count++;
    int64_t elapsed_us = now_us - meter->window_start_us;
    if (elapsed_us >= 1000000) {
        meter->millihz = (uint32_t)(meter->count * 1000000000ULL / (uint64_t)elapsed_us);
        meter->count = 0;
        meter->window_start_us = now_us;
    }
}
