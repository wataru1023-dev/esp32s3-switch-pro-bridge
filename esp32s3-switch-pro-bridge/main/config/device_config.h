#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include "esp_err.h"

/* Settings live in NVS. A save changes the running value only after the commit
 * succeeded, so memory and flash never disagree. */
void device_config_init(void);
const char *device_config_get_version(void);

uint16_t device_config_get_report_rate_hz(void);
esp_err_t device_config_save_report_rate_hz(uint16_t rate_hz);
uint16_t device_config_get_rumble_percent(void);
esp_err_t device_config_save_rumble_percent(uint16_t percent);
uint16_t device_config_get_rumble_high_percent(void);
esp_err_t device_config_save_rumble_high_percent(uint16_t percent);
bool device_config_get_ble_autoconnect(void);
esp_err_t device_config_save_ble_autoconnect(bool enabled);
/* Copies a synchronized snapshot, always terminating a nonempty output buffer. */
void device_config_copy_ble_target(char *out, size_t capacity);
esp_err_t device_config_save_ble_target(const char *target);
