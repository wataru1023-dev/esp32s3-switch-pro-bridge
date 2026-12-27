#pragma once

#include <stdbool.h>
#include <stdint.h>

/* Service discovery plus the 15 init commands must finish within this time. */
#define BLE_LINK_SETUP_TIMEOUT_US 15000000LL
/* The Pro2 streams reports continuously, so silence means the link is stuck. */
#define BLE_LINK_SILENCE_TIMEOUT_US 5000000LL

/* True when a connected link never delivered input, or stopped delivering it. */
static inline bool ble_link_watch_expired(int64_t now_us, int64_t connected_us,
                                          int64_t last_input_us)
{
    if (last_input_us > connected_us) {
        return now_us - last_input_us > BLE_LINK_SILENCE_TIMEOUT_US;
    }
    return now_us - connected_us > BLE_LINK_SETUP_TIMEOUT_US;
}
