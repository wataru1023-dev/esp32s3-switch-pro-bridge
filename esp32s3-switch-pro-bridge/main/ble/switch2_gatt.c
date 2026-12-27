#include "switch2_gatt.h"

#include <stdlib.h>
#include <string.h>
#include "app_log.h"
#include "freertos/FreeRTOS.h"
#include "gamepad_axis_math.h"

static const char *TAG = "switch2_gatt";

#define AXIS_COUNT 4
#define CENTER_LEARN_SAMPLES 20
#define CENTER_LEARN_MAX_DELTA 256

static portMUX_TYPE s_lock = portMUX_INITIALIZER_UNLOCKED;
/* Stick centers, learned from the first run of untouched reports. */
static bool s_center_learned;
static uint16_t s_center[AXIS_COUNT];
static uint32_t s_sum[AXIS_COUNT];
static uint32_t s_samples;
static bool s_debug;
static uint32_t s_debug_every = 32;
static uint32_t s_debug_seen;

void switch2_gatt_reset_axis_calibration(void)
{
    portENTER_CRITICAL(&s_lock);
    s_center_learned = false;
    s_samples = 0;
    memset(s_sum, 0, sizeof(s_sum));
    portEXIT_CRITICAL(&s_lock);
}

void switch2_gatt_set_axis_debug(bool enabled, uint32_t every)
{
    portENTER_CRITICAL(&s_lock);
    s_debug = enabled;
    s_debug_every = every ? every : 32;
    s_debug_seen = 0;
    portEXIT_CRITICAL(&s_lock);
}

bool switch2_gatt_axis_debug_enabled(void)
{
    portENTER_CRITICAL(&s_lock);
    bool enabled = s_debug;
    portEXIT_CRITICAL(&s_lock);
    return enabled;
}

/* Caller holds s_lock. Returns true when the centers have just been fixed. */
static bool learn_center(const uint16_t raw[AXIS_COUNT], bool idle)
{
    if (s_center_learned) {
        return false;
    }
    for (int i = 0; i < AXIS_COUNT; i++) {
        idle = idle && abs((int)raw[i] - SWITCH2_AXIS_CENTER) <= CENTER_LEARN_MAX_DELTA;
    }
    if (!idle) {
        s_samples = 0;
        memset(s_sum, 0, sizeof(s_sum));
        return false;
    }
    s_samples++;
    for (int i = 0; i < AXIS_COUNT; i++) {
        s_sum[i] += raw[i];
        s_center[i] = (uint16_t)(s_sum[i] / s_samples);
    }
    s_center_learned = s_samples >= CENTER_LEARN_SAMPLES;
    return s_center_learned;
}

static void unpack_pair(const uint8_t *data, uint16_t out[2])
{
    out[0] = (uint16_t)(data[0] | ((data[1] & 0x0f) << 8));
    out[1] = (uint16_t)((data[1] >> 4) | (data[2] << 4));
}

esp_err_t switch2_gatt_parse_input(const uint8_t *data, uint16_t len, switch2_state_t *state)
{
    if (!data || !state) {
        return ESP_ERR_INVALID_ARG;
    }
    if (len < 8) {
        return ESP_ERR_INVALID_SIZE;
    }
    uint32_t buttons = data[4] | ((uint32_t)data[5] << 8) |
                       ((uint32_t)data[6] << 16) | ((uint32_t)data[7] << 24);
    state->buttons = buttons & SWITCH2_BUTTON_MASK;
    if (len < 16) {
        return ESP_OK;
    }

    uint16_t raw[AXIS_COUNT];
    uint16_t center[AXIS_COUNT];
    uint16_t out[AXIS_COUNT];
    unpack_pair(data + 10, raw);
    unpack_pair(data + 13, raw + 2);

    portENTER_CRITICAL(&s_lock);
    bool learned_now = learn_center(raw, state->buttons == 0);
    /* Until the centers are known, use the nominal one instead of blocking input. */
    for (int i = 0; i < AXIS_COUNT; i++) {
        center[i] = s_center_learned ? s_center[i] : SWITCH2_AXIS_CENTER;
    }
    bool log = s_debug && ++s_debug_seen % s_debug_every == 0;
    portEXIT_CRITICAL(&s_lock);

    for (int i = 0; i < AXIS_COUNT; i++) {
        out[i] = gamepad_axis_normalize(raw[i], center[i]);
    }
    state->lx = out[0];
    state->ly = out[1];
    state->rx = out[2];
    state->ry = out[3];

    if (learned_now) {
        APP_LOGI(TAG, "stick centers learned: %u %u %u %u",
                 center[0], center[1], center[2], center[3]);
    }
    if (log) {
        APP_LOGI(TAG, "AXIS_DEBUG raw=[%u,%u,%u,%u] center=[%u,%u,%u,%u] out=[%u,%u,%u,%u] buttons=0x%08lx",
                 raw[0], raw[1], raw[2], raw[3], center[0], center[1], center[2], center[3],
                 out[0], out[1], out[2], out[3], (unsigned long)state->buttons);
    }
    return ESP_OK;
}
