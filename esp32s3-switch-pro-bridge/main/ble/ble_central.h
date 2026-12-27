#pragma once

#include <stdint.h>
#include "esp_err.h"

/* Finds the Pro2, keeps it connected and publishes its input through
 * switch2_state_store_live(). */
void ble_central_init(void);
/* Called from the NimBLE host task after each parsed input report. */
void ble_central_set_input_callback(void (*callback)(void));
esp_err_t ble_central_start_scan(void);
esp_err_t ble_central_connect(const char *address_or_name);
esp_err_t ble_central_reconnect_saved_or_scan(void);
void ble_central_start_auto_reconnect(void);
void ble_central_disconnect(void);
/* ESP_ERR_INVALID_STATE means no controller; other errors are transient. */
esp_err_t ble_central_send_rumble(const uint8_t *data, uint16_t len);
const char *ble_central_state_string(void);
