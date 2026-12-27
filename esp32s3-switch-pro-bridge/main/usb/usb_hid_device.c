#include "usb_hid_device.h"

#include <string.h>
#include "app_log.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/queue.h"
#include "freertos/semphr.h"
#include "hd_rumble.h"
#include "rate_meter.h"
#include "switch_legacy_protocol.h"
#include "tinyusb.h"
#include "tusb.h"
#include "usb_descriptors.h"

static const char *TAG = "usb";

#define HID_INSTANCE 0
#define DEVICE_TYPE_PRO 0x03
#define SUBCMD_REQUEST_DEVICE_INFO 0x02
#define SUBCMD_SET_INPUT_REPORT_MODE 0x03
#define SUBCMD_SPI_FLASH_READ 0x10
#define PROP_STATUS 0x01
#define PROP_FORCE_USB 0x04
#define PROP_CLEAR_USB 0x05
#define REPLY_QUEUE_DEPTH 16
#define REPLY_DATA_OFFSET 15
#define SPI_DATA_OFFSET 20
#define SPI_MAX_READ (SWITCH_LEGACY_REPORT_SIZE - SPI_DATA_OFFSET)

static const uint8_t s_mac[6] = {0x98, 0xb6, 0xe9, 0x00, 0x00, 0xa1};

typedef struct {
    uint32_t session;
    uint8_t report[SWITCH_LEGACY_REPORT_SIZE];
} queued_reply_t;

static QueueHandle_t s_reply_queue;
/* Guards everything below except the diagnostics counters. */
static SemaphoreHandle_t s_state_mutex;
static bool s_mounted;
static bool s_suspended;
static uint32_t s_session;
static uint8_t s_reply_seq;
static uint8_t s_force_usb_count;
static bool s_input_enabled;
static queued_reply_t s_pending_reply;
static bool s_pending_reply_valid;
/* All IN submissions share one owner; callbacks finish its in-flight copy. */
static bool s_inflight;
static bool s_inflight_reply;
static uint8_t s_inflight_report[SWITCH_LEGACY_REPORT_SIZE];

static portMUX_TYPE s_diagnostics_lock = portMUX_INITIALIZER_UNLOCKED;
static usb_hid_diagnostics_t s_diagnostics;
static rate_meter_t s_input_rate;

static void count(uint32_t *counter)
{
    portENTER_CRITICAL(&s_diagnostics_lock);
    (*counter)++;
    portEXIT_CRITICAL(&s_diagnostics_lock);
}

static void lock(void)
{
    xSemaphoreTake(s_state_mutex, portMAX_DELAY);
}

static void unlock(void)
{
    xSemaphoreGive(s_state_mutex);
}

/* The in-flight flag protects TinyUSB's shared endpoint buffer until the
 * completion callback has consumed our copy. */
static bool ready_locked(void)
{
    return s_mounted && !s_suspended && !s_inflight && tud_hid_n_ready(HID_INSTANCE);
}

static void reset_session_locked(void)
{
    s_session++;
    s_pending_reply_valid = false;
    s_inflight = false;
    xQueueReset(s_reply_queue);
    s_reply_seq = 0;
    s_force_usb_count = 0;
    s_input_enabled = true;
}

static bool submit_locked(const uint8_t report[SWITCH_LEGACY_REPORT_SIZE], bool reply)
{
    if (!ready_locked()) {
        return false;
    }
    memcpy(s_inflight_report, report, sizeof(s_inflight_report));
    s_inflight_reply = reply;
    s_inflight = true;
    if (!tud_hid_n_report(HID_INSTANCE, report[0], report + 1, SWITCH_LEGACY_REPORT_SIZE - 1)) {
        s_inflight = false;
    }
    return s_inflight;
}

static void queue_reply(const uint8_t report[SWITCH_LEGACY_REPORT_SIZE])
{
    lock();
    queued_reply_t reply = {.session = s_session};
    memcpy(reply.report, report, sizeof(reply.report));
    bool queued = xQueueSend(s_reply_queue, &reply, 0) == pdTRUE;
    unlock();
    count(queued ? &s_diagnostics.replies_queued : &s_diagnostics.reply_queue_full);
    if (!queued) {
        APP_LOGE(TAG, "reply queue full; report=0x%02x", report[0]);
    }
}

static void reply_to_subcommand(uint8_t subcommand, const uint8_t *data, uint16_t len)
{
    uint8_t report[SWITCH_LEGACY_REPORT_SIZE];
    hid_report_make_switch_legacy_neutral(report);
    report[0] = SWITCH_LEGACY_REPORT_ID_SUBCOMMAND_REPLY;
    lock();
    report[1] = s_reply_seq++;
    if (subcommand == SUBCMD_SET_INPUT_REPORT_MODE) {
        s_input_enabled = true;
    }
    unlock();
    report[13] = switch_legacy_subcommand_ack(subcommand);
    report[14] = subcommand;
    uint8_t *payload = report + REPLY_DATA_OFFSET;

    if (subcommand == SUBCMD_REQUEST_DEVICE_INFO) {
        payload[0] = 0x04;
        payload[1] = 0x33;
        payload[2] = DEVICE_TYPE_PRO;
        payload[3] = 0x02;
        memcpy(payload + 4, s_mac, sizeof(s_mac));
        payload[11] = 0x01;
    } else if (subcommand == SUBCMD_SPI_FLASH_READ) {
        if (len < 5 || data[4] > SPI_MAX_READ) {
            /* Never acknowledge a read that lacks its address or cannot fit. */
            report[13] = 0x00;
        } else {
            uint32_t address = data[0] | ((uint32_t)data[1] << 8) |
                               ((uint32_t)data[2] << 16) | ((uint32_t)data[3] << 24);
            memcpy(payload, data, 5);
            switch_legacy_spi_read(address, report + SPI_DATA_OFFSET, data[4], SPI_MAX_READ);
            APP_LOGI(TAG, "SPI read addr=0x%04lx len=%u", (unsigned long)address, data[4]);
        }
    } else {
        uint16_t room = SWITCH_LEGACY_REPORT_SIZE - REPLY_DATA_OFFSET;
        memcpy(payload, data, len < room ? len : room);
    }
    queue_reply(report);
}

static void handle_proprietary(uint8_t command)
{
    lock();
    if (command == PROP_STATUS) {
        s_force_usb_count = 0;
        s_input_enabled = false;
    } else if (command == PROP_FORCE_USB && s_force_usb_count < 2 && ++s_force_usb_count == 2) {
        s_input_enabled = true;
    }
    unlock();
    if (command == PROP_FORCE_USB || command == PROP_CLEAR_USB) {
        return; /* The real controller does not answer these two. */
    }

    uint8_t report[SWITCH_LEGACY_REPORT_SIZE] = {SWITCH_LEGACY_REPORT_ID_COMMAND_ACK, command};
    if (command == PROP_STATUS) {
        report[3] = DEVICE_TYPE_PRO;
        for (int i = 0; i < 6; i++) {
            report[4 + i] = s_mac[5 - i];
        }
    }
    queue_reply(report);
}

/* report includes its ID and is zero padded to the full size. */
static void handle_output(const uint8_t report[SWITCH_LEGACY_REPORT_SIZE], uint16_t len)
{
    switch (report[0]) {
    case SWITCH_LEGACY_REPORT_ID_PROPRIETARY:
        if (len >= 2) {
            handle_proprietary(report[1]);
        }
        break;
    case SWITCH_LEGACY_REPORT_ID_RUMBLE_SUBCOMMAND:
        if (len >= 11) {
            hd_rumble_host_frame(report + 2);
            reply_to_subcommand(report[10], report + 11, (uint16_t)(len - 11));
        }
        break;
    case SWITCH_LEGACY_REPORT_ID_RUMBLE:
        if (len >= 10) {
            hd_rumble_host_frame(report + 2);
        }
        break;
    default:
        break;
    }
}

esp_err_t usb_hid_device_init(void)
{
    s_state_mutex = xSemaphoreCreateMutex();
    s_reply_queue = xQueueCreate(REPLY_QUEUE_DEPTH, sizeof(queued_reply_t));
    if (!s_state_mutex || !s_reply_queue) {
        return ESP_ERR_NO_MEM;
    }
    lock();
    reset_session_locked();
    unlock();

    const tinyusb_config_t config = {
        .device_descriptor = &usb_descriptors_device,
        .string_descriptor = usb_descriptors_strings,
        .string_descriptor_count = usb_descriptors_string_count,
        .external_phy = false,
        .configuration_descriptor = usb_descriptors_configuration,
    };
    return tinyusb_driver_install(&config);
}

bool usb_hid_device_ready(void)
{
    lock();
    bool ready = ready_locked();
    unlock();
    return ready;
}

bool usb_hid_device_active(void)
{
    lock();
    bool active = s_mounted && !s_suspended;
    unlock();
    return active;
}

bool usb_hid_device_service_replies(void)
{
    lock();
    if (s_pending_reply_valid && s_pending_reply.session != s_session) {
        s_pending_reply_valid = false;
    }
    while (!s_pending_reply_valid && xQueueReceive(s_reply_queue, &s_pending_reply, 0) == pdTRUE) {
        s_pending_reply_valid = s_pending_reply.session == s_session;
    }
    bool busy = s_pending_reply_valid || s_inflight;
    /* Keep the reply pending until completion, so async failures retry. */
    if (s_pending_reply_valid && submit_locked(s_pending_reply.report, true)) {
        count(&s_diagnostics.replies_submitted);
    }
    unlock();
    return busy;
}

esp_err_t usb_hid_device_send_input(const uint8_t report[SWITCH_LEGACY_REPORT_SIZE])
{
    if (!report || report[0] != SWITCH_LEGACY_REPORT_ID_FULL_STATE) {
        return ESP_ERR_INVALID_ARG;
    }
    esp_err_t err = ESP_OK;
    lock();
    if (!s_input_enabled) {
        count(&s_diagnostics.input_blocked);
        err = ESP_ERR_NOT_SUPPORTED;
    } else if (s_pending_reply_valid || uxQueueMessagesWaiting(s_reply_queue) > 0 || !ready_locked()) {
        err = ESP_ERR_INVALID_STATE;
    } else if (submit_locked(report, false)) {
        count(&s_diagnostics.input_submitted);
    } else {
        count(&s_diagnostics.input_failed);
        err = ESP_FAIL;
    }
    unlock();
    return err;
}

void usb_hid_device_get_diagnostics(usb_hid_diagnostics_t *out)
{
    portENTER_CRITICAL(&s_diagnostics_lock);
    *out = s_diagnostics;
    out->input_millihz = s_input_rate.millihz;
    portEXIT_CRITICAL(&s_diagnostics_lock);
    lock();
    out->mounted = s_mounted;
    out->suspended = s_suspended;
    out->endpoint_ready = ready_locked();
    out->input_enabled = s_input_enabled;
    out->reply_pending = (uint16_t)(uxQueueMessagesWaiting(s_reply_queue) +
                                    (s_pending_reply_valid && s_pending_reply.session == s_session));
    unlock();
}

const char *usb_hid_device_state_string(void)
{
    lock();
    const char *state = !s_mounted ? "not_mounted" : s_suspended ? "suspended" : "mounted";
    unlock();
    return state;
}

void tud_hid_report_complete_cb(uint8_t instance, const uint8_t *report, uint16_t len)
{
    (void)instance;
    (void)report;
    (void)len;
    int64_t now_us = esp_timer_get_time();
    lock();
    if (s_inflight) {
        portENTER_CRITICAL(&s_diagnostics_lock);
        s_diagnostics.last_completed_report_id = s_inflight_report[0];
        if (s_inflight_reply) {
            s_diagnostics.replies_completed++;
        } else {
            s_diagnostics.input_completed++;
            rate_meter_tick(&s_input_rate, now_us);
            for (int stick = 0; stick < 2; stick++) {
                const uint8_t *axes = s_inflight_report + 6 + stick * 3;
                s_diagnostics.last_completed_axes[stick * 2] = axes[0] | ((axes[1] & 0x0f) << 8);
                s_diagnostics.last_completed_axes[stick * 2 + 1] = (axes[1] >> 4) | (axes[2] << 4);
            }
        }
        portEXIT_CRITICAL(&s_diagnostics_lock);
        if (s_inflight_reply) {
            s_pending_reply_valid = false;
        }
        s_inflight = false;
    }
    unlock();
}

void tud_hid_report_failed_cb(uint8_t instance, hid_report_type_t report_type,
                              const uint8_t *report, uint16_t xferred_bytes)
{
    (void)instance;
    (void)report;
    (void)xferred_bytes;
    if (report_type != HID_REPORT_TYPE_INPUT) {
        return;
    }
    lock();
    if (s_inflight) {
        /* A reply stays pending and is retried; newer input replaces lost input. */
        count(s_inflight_reply ? &s_diagnostics.replies_failed : &s_diagnostics.input_failed);
        s_inflight = false;
    }
    unlock();
}

static void set_mounted(bool mounted)
{
    lock();
    s_mounted = mounted;
    s_suspended = false;
    reset_session_locked();
    unlock();
    APP_LOGI(TAG, "USB %s", mounted ? "mounted" : "unmounted");
}

void tud_mount_cb(void)
{
    set_mounted(true);
}

void tud_umount_cb(void)
{
    set_mounted(false);
}

static void set_suspended(bool suspended)
{
    lock();
    s_suspended = suspended;
    unlock();
    APP_LOGI(TAG, "USB %s", suspended ? "suspended" : "resumed");
}

void tud_suspend_cb(bool remote_wakeup_en)
{
    (void)remote_wakeup_en;
    set_suspended(true);
}

void tud_resume_cb(void)
{
    set_suspended(false);
}

uint16_t tud_hid_get_report_cb(uint8_t instance, uint8_t report_id, hid_report_type_t report_type,
                               uint8_t *buffer, uint16_t reqlen)
{
    (void)instance;
    if (!buffer || reqlen == 0) {
        return 0;
    }
    uint8_t report[SWITCH_LEGACY_REPORT_SIZE] = {0};
    if (report_type == HID_REPORT_TYPE_INPUT) {
        hid_report_make_switch_legacy_neutral(report);
    }
    /* With a nonzero ID, TinyUSB sends the ID itself. */
    const uint8_t *data = report_id ? report + 1 : report;
    uint16_t len = report_id ? SWITCH_LEGACY_REPORT_SIZE - 1 : SWITCH_LEGACY_REPORT_SIZE;
    if (len > reqlen) {
        len = reqlen;
    }
    memcpy(buffer, data, len);
    return len;
}

void tud_hid_set_report_cb(uint8_t instance, uint8_t report_id, hid_report_type_t report_type,
                           uint8_t const *buffer, uint16_t bufsize)
{
    if (instance != HID_INSTANCE || report_type != HID_REPORT_TYPE_OUTPUT || !buffer || bufsize == 0) {
        return;
    }
    /* Interrupt OUT carries the report ID in the buffer, SET_REPORT separately. */
    uint8_t report[SWITCH_LEGACY_REPORT_SIZE] = {report_id};
    size_t offset = report_id ? 1 : 0;
    size_t len = bufsize < sizeof(report) - offset ? bufsize : sizeof(report) - offset;
    memcpy(report + offset, buffer, len);
    /* UART output blocks this USB task, so per-report logs stay at debug level. */
    APP_LOGD(TAG, "HID OUT id=0x%02x size=%u", report[0], (unsigned)bufsize);
    handle_output(report, (uint16_t)(len + offset));
}
