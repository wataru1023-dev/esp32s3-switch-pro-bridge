#include "switch2_state.h"

#include <string.h>
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "rate_meter.h"

static const switch2_state_t s_neutral = {
    .lx = SWITCH2_AXIS_CENTER,
    .ly = SWITCH2_AXIS_CENTER,
    .rx = SWITCH2_AXIS_CENTER,
    .ry = SWITCH2_AXIS_CENTER,
};

static portMUX_TYPE s_lock = portMUX_INITIALIZER_UNLOCKED;
static switch2_state_t s_state;
static bool s_valid;
static uint32_t s_updates;
static int64_t s_updated_us;
static rate_meter_t s_rate;

void switch2_state_reset(switch2_state_t *state)
{
    *state = s_neutral;
}

void switch2_state_store_live(const switch2_state_t *state)
{
    int64_t now_us = esp_timer_get_time();
    portENTER_CRITICAL(&s_lock);
    s_state = *state;
    s_valid = true;
    s_updates++;
    s_updated_us = now_us;
    rate_meter_tick(&s_rate, now_us);
    portEXIT_CRITICAL(&s_lock);
}

bool switch2_state_get_live(switch2_state_t *out_state, uint32_t *out_updates, int64_t *out_age_us)
{
    portENTER_CRITICAL(&s_lock);
    bool valid = s_valid;
    switch2_state_t state = valid ? s_state : s_neutral;
    uint32_t updates = s_updates;
    int64_t updated_us = s_updated_us;
    portEXIT_CRITICAL(&s_lock);

    if (out_state) {
        *out_state = state;
    }
    if (out_updates) {
        *out_updates = updates;
    }
    if (out_age_us) {
        *out_age_us = valid ? esp_timer_get_time() - updated_us : INT64_MAX;
    }
    return valid;
}

uint32_t switch2_state_live_millihz(void)
{
    portENTER_CRITICAL(&s_lock);
    uint32_t millihz = s_rate.millihz;
    portEXIT_CRITICAL(&s_lock);
    return millihz;
}

void switch2_state_clear_live(void)
{
    portENTER_CRITICAL(&s_lock);
    s_valid = false;
    s_updates = 0;
    memset(&s_rate, 0, sizeof(s_rate));
    portEXIT_CRITICAL(&s_lock);
}
