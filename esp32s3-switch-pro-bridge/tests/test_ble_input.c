#include <assert.h>
#include <stdio.h>
#include <string.h>
#include "ble_session_epoch.h"
#include "gamepad_axis_math.h"
#include "rate_meter.h"
#include "report_mapper.h"
#include "switch2_gatt.h"

int64_t esp_timer_get_time(void)
{
    return 1000000;
}

static uint16_t expected_axis(uint16_t raw, uint16_t center)
{
    return gamepad_axis_normalize(raw, center);
}

static void make_fd2(uint8_t data[60], uint32_t buttons,
                     uint16_t lx, uint16_t ly, uint16_t rx, uint16_t ry)
{
    memset(data, 0, 60);
    for (unsigned i = 0; i < 4; i++) {
        data[4 + i] = (uint8_t)(buttons >> (8u * i));
    }
    gamepad_axis_pack_pair(data + 10, lx, ly);
    gamepad_axis_pack_pair(data + 13, rx, ry);
}

static void notify_center(uint16_t raw, unsigned count, uint32_t buttons,
                           switch2_state_t *state)
{
    uint8_t data[60];
    make_fd2(data, buttons, raw, raw, raw, raw);
    for (unsigned i = 0; i < count; i++) {
        assert(switch2_gatt_parse_input(data, 16, state) == ESP_OK);
    }
}

static void test_axes_never_wait_for_center_learning(void)
{
    assert(!switch2_gatt_axis_debug_enabled());
    switch2_gatt_reset_axis_calibration();
    switch2_state_t state;
    switch2_state_reset(&state);
    uint8_t data[60];
    make_fd2(data, 0x8, 3648, 448, 3500, 600);
    for (unsigned i = 0; i < 100; i++) {
        assert(switch2_gatt_parse_input(data, 16, &state) == ESP_OK);
        assert(state.lx == 4095 && state.ly == 0);
        assert(state.rx == expected_axis(3500, 2048));
        assert(state.ry == expected_axis(600, 2048));
        assert(state.buttons == 0x8);
    }
}

static void test_calibration_interruption_freeze_and_reset(void)
{
    switch2_gatt_reset_axis_calibration();
    switch2_state_t state;
    switch2_state_reset(&state);
    notify_center(2180, 19, 0, &state);
    assert(state.lx == expected_axis(2180, 2048));
    notify_center(2180, 1, 0x8, &state); /* A interrupts training. */
    notify_center(2180, 19, 0, &state);
    assert(state.lx == expected_axis(2180, 2048));
    notify_center(2180, 1, 0, &state);
    assert(state.lx == 2048);

    notify_center(2048, 100, 0, &state);
    assert(state.lx == expected_axis(2048, 2180)); /* Learned center stays fixed. */
    switch2_gatt_reset_axis_calibration();
    notify_center(2180, 1, 0, &state);
    assert(state.lx == expected_axis(2180, 2048));
}

static void test_short_and_invalid_reports(void)
{
    switch2_gatt_reset_axis_calibration();
    switch2_state_t state = {.lx = 3010, .ly = 1010, .rx = 3210, .ry = 1210};
    const switch2_state_t before = state;
    uint8_t data[60];
    make_fd2(data, 0x8, 3648, 448, 3648, 448);
    assert(switch2_gatt_parse_input(data, 7, &state) == ESP_ERR_INVALID_SIZE);
    assert(switch2_gatt_parse_input(NULL, 16, &state) == ESP_ERR_INVALID_ARG);
    assert(switch2_gatt_parse_input(data, 16, NULL) == ESP_ERR_INVALID_ARG);
    assert(memcmp(&before, &state, sizeof(state)) == 0);
    for (uint16_t len = 8; len < 16; len++) {
        assert(switch2_gatt_parse_input(data, len, &state) == ESP_OK);
        assert(state.lx == 3010 && state.ly == 1010);
        assert(state.rx == 3210 && state.ry == 1210);
        assert(state.buttons == 0x8);
    }
    assert(switch2_gatt_parse_input(data, 60, &state) == ESP_OK);
    assert(state.lx == 4095 && state.ly == 0);
}

static void test_report_layout(void)
{
    /* Report 0x30 as the host reads it: one button at a time, then the sticks. */
    static const struct { uint32_t pro2; uint8_t byte, mask; } map[] = {
        {1u << 0, 3, 0x01}, {1u << 1, 3, 0x02}, {1u << 2, 3, 0x04}, {1u << 3, 3, 0x08},
        {1u << 6, 3, 0x40}, {1u << 7, 3, 0x80}, {1u << 8, 4, 0x01}, {1u << 9, 4, 0x02},
        {1u << 10, 4, 0x04}, {1u << 11, 4, 0x08}, {1u << 12, 4, 0x10}, {1u << 13, 4, 0x20},
        {1u << 16, 5, 0x01}, {1u << 17, 5, 0x02}, {1u << 18, 5, 0x04}, {1u << 19, 5, 0x08},
        {1u << 22, 5, 0x40}, {1u << 23, 5, 0x80},
        {1u << 14, 0, 0}, {1u << 24, 0, 0}, {1u << 25, 0, 0}, /* C, GR, GL */
    };
    uint8_t report[SWITCH_LEGACY_REPORT_SIZE];
    for (size_t i = 0; i < sizeof(map) / sizeof(map[0]); i++) {
        switch2_state_t state;
        switch2_state_reset(&state);
        state.buttons = map[i].pro2;
        report_mapper_build(&state, report);
        assert(report[0] == 0x30);
        for (unsigned byte = 3; byte < 6; byte++) {
            assert(report[byte] == (byte == map[i].byte ? map[i].mask : 0));
        }
    }
    switch2_state_t state = {.lx = 0, .ly = 4095, .rx = 2112, .ry = 2113};
    report_mapper_build(&state, report);
    const uint8_t sticks[6] = {0x00, 0xf0, 0xff, 0x00, 0x18, 0x84};
    assert(memcmp(report + 6, sticks, sizeof(sticks)) == 0);
}

static void test_live_state_and_rate(void)
{
    switch2_state_t state = {.buttons = 1, .lx = 1, .ly = 2, .rx = 3, .ry = 4};
    uint32_t updates;
    int64_t age_us;
    assert(!switch2_state_get_live(&state, &updates, &age_us));
    assert(state.buttons == 0 && state.lx == 2048 && updates == 0 && age_us == INT64_MAX);
    state.buttons = 5;
    switch2_state_store_live(&state);
    assert(switch2_state_get_live(&state, &updates, &age_us));
    assert(state.buttons == 5 && updates == 1 && age_us == 0);
    switch2_state_clear_live();
    assert(!switch2_state_get_live(&state, NULL, NULL) && state.buttons == 0);

    rate_meter_t meter = {0};
    for (int64_t t = 1; t <= 2000000; t += 15000) rate_meter_tick(&meter, t);
    assert(meter.millihz > 66000 && meter.millihz < 68000);
}

static void test_reconnect_epoch_isolation(void)
{
    ble_session_epoch_t epoch = {0};
    ble_session_epoch_invalidate(&epoch);
    ble_session_epoch_activate(&epoch, 7);
    uint32_t old_generation = epoch.generation;
    assert(ble_session_epoch_matches(&epoch, 7, old_generation));
    assert(!ble_session_epoch_matches(&epoch, 8, old_generation));
    ble_session_epoch_invalidate(&epoch);
    assert(!ble_session_epoch_matches(&epoch, 7, old_generation));
    ble_session_epoch_activate(&epoch, 7); /* Controller reused connection handle. */
    assert(!ble_session_epoch_matches(&epoch, 7, old_generation));
    assert(ble_session_epoch_matches(&epoch, 7, epoch.generation));
    epoch.generation = UINT32_MAX;
    ble_session_epoch_invalidate(&epoch);
    assert(epoch.generation == 1 && !epoch.active);
}

int main(void)
{
    test_axes_never_wait_for_center_learning();
    test_calibration_interruption_freeze_and_reset();
    test_short_and_invalid_reports();
    test_report_layout();
    test_live_state_and_rate();
    test_reconnect_epoch_isolation();
    puts("BLE input regression tests passed");
    return 0;
}
