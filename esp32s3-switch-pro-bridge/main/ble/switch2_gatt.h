#pragma once

#include <stdbool.h>
#include <stdint.h>
#include "esp_err.h"
#include "switch2_state.h"

#define SWITCH2_INPUT_UUID "ab7de9be-89fe-49ad-828f-118f09df7fd2"
#define SWITCH2_ACK_UUID "c765a961-d9d8-4d36-a20a-5315b111836a"
#define SWITCH2_CMD_UUID "649d4ac9-8eb7-4e6c-af44-1ea54fe5f005"
#define SWITCH2_RUMBLE_UUID "cc483f51-9258-427d-a939-630c31f72b05"

/* Decode one input report into state. Short reports leave the sticks untouched. */
esp_err_t switch2_gatt_parse_input(const uint8_t *data, uint16_t len, switch2_state_t *state);
void switch2_gatt_reset_axis_calibration(void);
void switch2_gatt_set_axis_debug(bool enabled, uint32_t every);
bool switch2_gatt_axis_debug_enabled(void);
