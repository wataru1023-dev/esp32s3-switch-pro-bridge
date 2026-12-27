#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <unistd.h>
#include "app_log.h"
#include "ble_central.h"
#include "control_protocol.h"
#include "device_config.h"
#include "esp_err.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "hd_rumble.h"
#include "nvs_flash.h"
#include "report_mapper.h"
#include "switch2_gatt.h"
#include "switch2_state.h"
#include "usb_hid_device.h"

static const char *TAG = "app";

#define BLE_LIVE_STALE_US 1000000LL
#define CONTROL_LINE_MAX 192

static TaskHandle_t s_report_task;

static void control_task(void *arg)
{
    (void)arg;
    char line[CONTROL_LINE_MAX];
    uint8_t rx[64];
    size_t line_len = 0;
    bool overflow = false;
    static char reply[2048];

    while (true) {
        int rx_len = read(STDIN_FILENO, rx, sizeof(rx));
        if (rx_len <= 0) {
            vTaskDelay(pdMS_TO_TICKS(20));
            continue;
        }
        for (int i = 0; i < rx_len; i++) {
            uint8_t ch = rx[i];
            if (ch == '\r' || ch == '\n') {
                if (overflow) {
                    APP_LOGW(TAG, "serial control line too long or contains NUL; discarded");
                    printf("{\"ok\":false,\"cmd\":\"serial\",\"error\":\"invalid command line\"}\n");
                    overflow = false;
                    line_len = 0;
                    continue;
                }
                if (line_len > 0) {
                    line[line_len] = 0;
                    control_protocol_handle_line(line, reply, sizeof(reply));
                    if (reply[0]) {
                        printf("%s\n", reply);
                        fflush(stdout);
                    }
                    line_len = 0;
                }
                continue;
            }
            if (overflow) {
                continue;
            }
            if (ch == 0 || line_len + 1 >= sizeof(line)) {
                overflow = true;
                line_len = 0;
                continue;
            }
            line[line_len++] = (char)ch;
        }
    }
}

static void on_ble_input(void)
{
    if (s_report_task) {
        xTaskNotifyGive(s_report_task);
    }
}

static void log_diagnostics(const switch2_state_t *state, int64_t live_age_us)
{
    usb_hid_diagnostics_t usb;
    usb_hid_device_get_diagnostics(&usb);
    APP_LOGI(TAG,
             "USB_DIAG mounted=%u suspended=%u ready=%u enabled=%u age_ms=%lld axes=[%u,%u,%u,%u] "
             "tx=%lu done=%lu fail=%lu blocked=%lu reply=[q:%lu tx:%lu done:%lu fail:%lu pending:%u full:%lu] "
             "last_done=0x%02x usb_axes=[%u,%u,%u,%u]",
             usb.mounted, usb.suspended, usb.endpoint_ready, usb.input_enabled,
             live_age_us == INT64_MAX ? -1LL : (long long)(live_age_us / 1000),
             state->lx, state->ly, state->rx, state->ry,
             (unsigned long)usb.input_submitted, (unsigned long)usb.input_completed,
             (unsigned long)usb.input_failed, (unsigned long)usb.input_blocked,
             (unsigned long)usb.replies_queued, (unsigned long)usb.replies_submitted,
             (unsigned long)usb.replies_completed, (unsigned long)usb.replies_failed,
             usb.reply_pending, (unsigned long)usb.reply_queue_full,
             usb.last_completed_report_id,
             usb.last_completed_axes[0], usb.last_completed_axes[1],
             usb.last_completed_axes[2], usb.last_completed_axes[3]);
}

/* The only task that submits USB reports: host replies first, then input. */
static void hid_report_task(void *arg)
{
    (void)arg;
    int64_t next_log_us = 0;

    while (true) {
        switch2_state_t state;
        int64_t live_age_us;
        if (!switch2_state_get_live(&state, NULL, &live_age_us) || live_age_us > BLE_LIVE_STALE_US) {
            switch2_state_reset(&state); /* Release everything when input stops. */
        }

        bool sent = false;
        if (!usb_hid_device_service_replies() && usb_hid_device_ready()) {
            uint8_t report[SWITCH_LEGACY_REPORT_SIZE];
            report_mapper_build(&state, report);
            (void)usb_hid_device_send_input(report);
            sent = true;
        }

        int64_t now_us = esp_timer_get_time();
        if (now_us >= next_log_us && (app_log_debug_enabled() || switch2_gatt_axis_debug_enabled())) {
            next_log_us = now_us + 1000000;
            log_diagnostics(&state, live_age_us);
        }

        /* Forward each BLE report as it arrives; the configured rate only paces
         * repeats while no new input comes in. If the endpoint was still busy,
         * retry on the next tick instead of holding fresh input back. */
        uint32_t rate_hz = device_config_get_report_rate_hz();
        bool retry = !sent && usb_hid_device_active();
        (void)ulTaskNotifyTake(pdTRUE, retry ? 1 : pdMS_TO_TICKS((1000 + rate_hz - 1) / rate_hz));
    }
}

void app_main(void)
{
    app_log_init();
    APP_LOGI(TAG, "ESP32-S3 Switch Pro bridge firmware starting");
    APP_LOGI(TAG, "firmware=%s built=%s %s",
             device_config_get_version(), __DATE__, __TIME__);

    esp_err_t nvs_err = nvs_flash_init();
    if (nvs_err == ESP_ERR_NVS_NO_FREE_PAGES || nvs_err == ESP_ERR_NVS_NEW_VERSION_FOUND) {
        ESP_ERROR_CHECK(nvs_flash_erase());
        nvs_err = nvs_flash_init();
    }
    ESP_ERROR_CHECK(nvs_err);

    device_config_init();
    ESP_ERROR_CHECK(hd_rumble_init());
    ESP_ERROR_CHECK(usb_hid_device_init());
    ble_central_set_input_callback(on_ble_input);
    ble_central_init();

    if (xTaskCreate(control_task, "control_task", 6144, NULL, 6, NULL) != pdPASS ||
        xTaskCreate(hid_report_task, "hid_report_task", 4096, NULL, 5, &s_report_task) != pdPASS) {
        APP_LOGE(TAG, "failed to create bridge tasks");
        ESP_ERROR_CHECK(ESP_ERR_NO_MEM);
    }
}
