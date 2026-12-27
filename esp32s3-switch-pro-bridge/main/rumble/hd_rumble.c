#include "hd_rumble.h"

#include "app_log.h"
#include "ble_central.h"
#include "device_config.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "hd_rumble_core.h"

static const char *TAG = "rumble";

/* Hosts refresh a lasting effect well within this time. */
#define HOLD_US 180000
#define SELF_TEST_STEPS 6
#define SELF_TEST_STEP_MS 300

static portMUX_TYPE s_lock = portMUX_INITIALIZER_UNLOCKED;
static hd_player_t s_player;
static TaskHandle_t s_task;
static volatile bool s_self_test;

static void play(hd_frame_t frame)
{
    unsigned percent = device_config_get_rumble_percent();
    frame.left = hd_rumble_scale(frame.left, percent);
    frame.right = hd_rumble_scale(frame.right, percent);
    int64_t hold_until_us = esp_timer_get_time() + HOLD_US;
    portENTER_CRITICAL(&s_lock);
    hd_player_push(&s_player, &frame, hold_until_us);
    bool idle = hd_player_idle(&s_player);
    portEXIT_CRITICAL(&s_lock);
    if (!idle && s_task) {
        xTaskNotifyGive(s_task);
    }
}

void hd_rumble_host_frame(const uint8_t data[8])
{
    APP_LOGD(TAG, "host %02x %02x %02x %02x | %02x %02x %02x %02x",
             data[0], data[1], data[2], data[3], data[4], data[5], data[6], data[7]);
    if (!s_self_test) {
        unsigned high = device_config_get_rumble_high_percent();
        play((hd_frame_t) {hd_rumble_decode(data, high), hd_rumble_decode(data + 4, high)});
    }
}

void hd_rumble_stop(void)
{
    s_self_test = false;
    portENTER_CRITICAL(&s_lock);
    s_player.hold_until_us = 0;
    portEXIT_CRITICAL(&s_lock);
}

bool hd_rumble_active(void)
{
    portENTER_CRITICAL(&s_lock);
    bool active = !hd_player_idle(&s_player);
    portEXIT_CRITICAL(&s_lock);
    return active;
}

static void self_test_step(int64_t elapsed_ms)
{
    /* 160 Hz and 320 Hz, the default bands of the Switch Pro. */
    hd_sample_t off = {385, 0, 481, 0};
    hd_sample_t low = {385, 400, 481, 0};
    hd_sample_t high = {385, 0, 481, 400};
    int step = (int)(elapsed_ms / SELF_TEST_STEP_MS);
    if (step >= SELF_TEST_STEPS) {
        s_self_test = false;
        play((hd_frame_t) {off, off});
        return;
    }
    hd_frame_t steps[] = {{low, off}, {off, low}, {high, off}, {off, high}};
    if (step < 4) {
        play(steps[step]);
        return;
    }
    uint16_t level = (uint16_t)((elapsed_ms - 4 * SELF_TEST_STEP_MS) * 400 / (2 * SELF_TEST_STEP_MS));
    hd_sample_t both = {385, level, 481, level};
    play((hd_frame_t) {both, both});
}

void hd_rumble_self_test(void)
{
    s_self_test = true;
    xTaskNotifyGive(s_task);
}

static void rumble_task(void *arg)
{
    (void)arg;
    int64_t test_started_us = 0;
    while (true) {
        ulTaskNotifyTake(pdTRUE, portMAX_DELAY);
        test_started_us = 0;
        TickType_t wake = xTaskGetTickCount();
        while (true) {
            int64_t now_us = esp_timer_get_time();
            if (s_self_test) {
                if (test_started_us == 0) {
                    test_started_us = now_us;
                }
                self_test_step((now_us - test_started_us) / 1000);
            } else {
                test_started_us = 0;
            }
            uint8_t packet[HD_RUMBLE_PACKET_SIZE];
            portENTER_CRITICAL(&s_lock);
            bool send = hd_player_next_packet(&s_player, now_us, packet);
            portEXIT_CRITICAL(&s_lock);
            if (!send) {
                break;
            }
            esp_err_t err = ble_central_send_rumble(packet, sizeof(packet));
            portENTER_CRITICAL(&s_lock);
            if (err == ESP_OK) {
                hd_player_packet_sent(&s_player);
            } else if (err == ESP_ERR_INVALID_STATE) {
                hd_player_init(&s_player); /* No controller to play it. */
            }
            portEXIT_CRITICAL(&s_lock);
            vTaskDelayUntil(&wake, pdMS_TO_TICKS(HD_RUMBLE_PACKET_MS));
        }
    }
}

esp_err_t hd_rumble_init(void)
{
    hd_player_init(&s_player);
    return xTaskCreate(rumble_task, "hd_rumble", 4096, NULL, 4, &s_task) == pdPASS ?
        ESP_OK : ESP_ERR_NO_MEM;
}
