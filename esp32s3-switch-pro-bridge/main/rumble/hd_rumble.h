#pragma once

#include <stdbool.h>
#include <stdint.h>
#include "esp_err.h"

esp_err_t hd_rumble_init(void);
/* The 8 rumble bytes of a Switch Pro output report: left motor, right motor. */
void hd_rumble_host_frame(const uint8_t data[8]);
/* Left low, right low, left high, right high, then both rising in strength. */
void hd_rumble_self_test(void);
void hd_rumble_stop(void);
bool hd_rumble_active(void);
