#include <ctype.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "app_log.h"
#include "esp_err.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#include "host/ble_gap.h"
#include "host/ble_gatt.h"
#include "host/ble_hs.h"
#include "host/ble_hs_adv.h"
#include "host/ble_uuid.h"
#include "host/util/util.h"
#include "nimble/ble.h"
#include "nimble/nimble_npl.h"
#include "nimble/nimble_port.h"
#include "nimble/nimble_port_freertos.h"
#include "os/os_mbuf.h"
#include "services/gap/ble_svc_gap.h"
#include "device_config.h"
#include "switch2_gatt.h"
#include "switch2_state.h"
#include "ble_central.h"
#include "ble_link_watch.h"
#include "ble_session_epoch.h"

static const char *TAG = "ble";

#define BLE_SCAN_DURATION_MS 15000
#define BLE_CONNECT_TIMEOUT_MS 30000
#define BLE_SCAN_HEX_PREVIEW_BYTES 16
#define BLE_SCAN_CACHE_MAX 64
#define BLE_MAX_SERVICES 32
#define BLE_MAX_CHARS 96
#define BLE_NOTIFY_BUF_MAX 128
#define SWITCH2_INIT_COMMAND_COUNT 15
#define NINTENDO_COMPANY_ID 0x0553
#define BLE_SCAN_ITVL 16
#define BLE_SCAN_WINDOW 16
#define BLE_CONN_ITVL 12 /* 1.25 ms units: 15 ms */
#define BLE_CONN_SUPERVISION_TIMEOUT 1000 /* 10 ms units */
#define BLE_AUTO_RECONNECT_INITIAL_DELAY_MS 1500
#define BLE_AUTO_RECONNECT_AFTER_DROP_DELAY_MS 800
#define BLE_AUTO_RECONNECT_FAST_WINDOW_MS 60000
#define BLE_AUTO_RECONNECT_FAST_SCAN_MS 8000
#define BLE_AUTO_RECONNECT_FAST_IDLE_MS 250
#define BLE_AUTO_RECONNECT_SLOW_SCAN_MS 30000
#define BLE_AUTO_RECONNECT_SLOW_IDLE_MS 250
#define BLE_LINK_WATCH_PERIOD_MS 1000
/* Newer rumble replaces older rumble, so never let stale packets pile up. */
#define BLE_RUMBLE_MAX_BUSY_BUFS 8
#define BLE_RUMBLE_FAIL_LOG_INTERVAL_US 5000000LL

typedef enum {
    BLE_STATE_IDLE = 0,
    BLE_STATE_SCANNING,
    BLE_STATE_CONNECTING,
    BLE_STATE_CONNECTED
} ble_state_t;

typedef struct {
    bool used;
    uint32_t index;
    ble_addr_t addr;
    char name[32];
    bool candidate;
    int8_t rssi;
} scanned_device_t;

typedef struct {
    uint16_t start_handle;
    uint16_t end_handle;
    char uuid[BLE_UUID_STR_LEN];
} discovered_service_t;

typedef struct {
    uint16_t def_handle;
    uint16_t val_handle;
    uint16_t end_handle;
    uint16_t cccd_handle;
    uint8_t properties;
    int service_index;
    char uuid[BLE_UUID_STR_LEN];
    bool notify_target;
    bool ack_target;
    bool post_init_notify_target;
    bool command_target;
    bool rumble_target;
    bool subscribed;
} discovered_char_t;

typedef enum {
    BLE_SUBSCRIBE_PHASE_ACK = 0,
    BLE_SUBSCRIBE_PHASE_POST_INIT
} ble_subscribe_phase_t;

typedef struct {
    const char *name;
    const uint8_t *data;
    uint16_t len;
} switch2_init_command_t;

static ble_state_t s_state = BLE_STATE_IDLE;
static bool s_host_ready;
static bool s_connected;
static uint8_t s_own_addr_type;
static uint16_t s_conn_handle;
static SemaphoreHandle_t s_ble_state_mutex;
static ble_session_epoch_t s_connection_epoch;
static ble_session_epoch_t s_gatt_epoch;

static void ble_state_lock(void)
{
    if (s_ble_state_mutex) {
        xSemaphoreTakeRecursive(s_ble_state_mutex, portMAX_DELAY);
    }
}

static void ble_state_unlock(void)
{
    if (s_ble_state_mutex) {
        xSemaphoreGiveRecursive(s_ble_state_mutex);
    }
}

static bool gatt_callback_current(uint16_t conn_handle, void *arg)
{
    return ble_session_epoch_matches(&s_gatt_epoch, conn_handle,
                                      (uint32_t)(uintptr_t)arg);
}

static void *gatt_callback_arg(void)
{
    return (void *)(uintptr_t)s_gatt_epoch.generation;
}
static uint32_t s_scan_seen_count;
static scanned_device_t s_scan_cache[BLE_SCAN_CACHE_MAX];

static discovered_service_t s_services[BLE_MAX_SERVICES];
static discovered_char_t s_chars[BLE_MAX_CHARS];
static size_t s_service_count;
static size_t s_char_count;
static size_t s_disc_service_index;
static int s_desc_chr_index;
static int s_subscribe_index;
static ble_subscribe_phase_t s_subscribe_phase;
static uint16_t s_cmd_val_handle;
static bool s_cmd_write_no_rsp;
static bool s_init_started;
static bool s_init_done;
static size_t s_init_index;
static uint16_t s_rumble_val_handle;
static bool s_rumble_write_no_rsp;
static bool s_auto_scan_connect;
static bool s_auto_scan_target_valid;
static ble_addr_t s_auto_scan_target;
static char s_auto_scan_label[96];
static bool s_auto_scan_preferred_valid;
static ble_addr_t s_auto_scan_preferred;
static bool s_pending_connect_valid;
static ble_addr_t s_pending_connect_addr;
static int64_t s_connected_us;
static int64_t s_last_input_us;
static TaskHandle_t s_auto_reconnect_task;
static TaskHandle_t s_auto_connect_selected_task;
static bool s_suppress_next_auto_reconnect;
static void (*s_input_callback)(void);
static struct ble_npl_callout s_link_watch;
static bool s_link_watch_fired;

static const struct ble_gap_conn_params s_connect_params = {
    .scan_itvl = BLE_SCAN_ITVL,
    .scan_window = BLE_SCAN_WINDOW,
    .itvl_min = BLE_CONN_ITVL,
    .itvl_max = BLE_CONN_ITVL,
    .supervision_timeout = BLE_CONN_SUPERVISION_TIMEOUT,
};

static const struct ble_gap_upd_params s_update_params = {
    .itvl_min = BLE_CONN_ITVL,
    .itvl_max = BLE_CONN_ITVL,
    .supervision_timeout = BLE_CONN_SUPERVISION_TIMEOUT,
};

static bool same_addr_value(const ble_addr_t *a, const ble_addr_t *b);
static esp_err_t ble_central_start_wake_scan(uint32_t duration_ms);

static void ble_auto_reconnect_task(void *arg)
{
    uint32_t delay_ms = (uint32_t)(uintptr_t)arg;
    if (delay_ms > 0) {
        vTaskDelay(pdMS_TO_TICKS(delay_ms));
    }

    uint32_t attempt = 0;
    TickType_t start_tick = xTaskGetTickCount();
    while (device_config_get_ble_autoconnect()) {
        ble_state_lock();
        if (s_connected || s_state == BLE_STATE_CONNECTED) {
            ble_state_unlock();
            break;
        }

        uint32_t elapsed_ms = (uint32_t)((xTaskGetTickCount() - start_tick) *
                                         portTICK_PERIOD_MS);
        bool fast_window = elapsed_ms < BLE_AUTO_RECONNECT_FAST_WINDOW_MS;
        if (s_host_ready &&
            s_state == BLE_STATE_IDLE &&
            !ble_gap_disc_active() &&
            !ble_gap_conn_active()) {
            uint32_t scan_ms = fast_window ?
                BLE_AUTO_RECONNECT_FAST_SCAN_MS :
                BLE_AUTO_RECONNECT_SLOW_SCAN_MS;
            attempt++;
            esp_err_t err = ble_central_start_wake_scan(scan_ms);
            APP_LOGI(TAG, "BLE auto reconnect attempt=%lu scan_ms=%lu started=%s err=%s",
                     (unsigned long)attempt,
                     (unsigned long)scan_ms,
                     err == ESP_OK ? "true" : "false",
                     esp_err_to_name(err));
        }

        ble_state_unlock();
        vTaskDelay(pdMS_TO_TICKS(fast_window ?
                                 BLE_AUTO_RECONNECT_FAST_IDLE_MS :
                                 BLE_AUTO_RECONNECT_SLOW_IDLE_MS));
    }

    ble_state_lock();
    APP_LOGI(TAG, "BLE auto reconnect task stopped state=%s auto=%s",
             ble_central_state_string(),
             device_config_get_ble_autoconnect() ? "on" : "off");
    s_auto_reconnect_task = NULL;
    ble_state_unlock();
    vTaskDelete(NULL);
}

static void schedule_auto_reconnect(const char *reason, uint32_t delay_ms)
{
    ble_state_lock();
    if (!device_config_get_ble_autoconnect()) {
        APP_LOGI(TAG, "BLE auto reconnect not scheduled reason=%s auto=off",
                 reason ? reason : "<none>");
        ble_state_unlock();
        return;
    }
    if (s_connected || s_state == BLE_STATE_CONNECTED) {
        ble_state_unlock();
        return;
    }
    if (s_auto_reconnect_task) {
        ble_state_unlock();
        return;
    }

    BaseType_t created = xTaskCreate(ble_auto_reconnect_task,
                                     "ble_reconnect",
                                     4096,
                                     (void *)(uintptr_t)delay_ms,
                                     4,
                                     &s_auto_reconnect_task);
    if (created != pdPASS) {
        s_auto_reconnect_task = NULL;
        APP_LOGE(TAG, "BLE auto reconnect task create failed reason=%s",
                 reason ? reason : "<none>");
        ble_state_unlock();
        return;
    }

    APP_LOGI(TAG, "BLE auto reconnect scheduled reason=%s delay_ms=%lu",
             reason ? reason : "<none>",
             (unsigned long)delay_ms);
    ble_state_unlock();
}

static void handle_auto_reconnect_after_drop(const char *reason)
{
    if (s_suppress_next_auto_reconnect) {
        s_suppress_next_auto_reconnect = false;
        APP_LOGI(TAG, "BLE auto reconnect suppressed reason=%s",
                 reason ? reason : "<none>");
        return;
    }
    schedule_auto_reconnect(reason, BLE_AUTO_RECONNECT_AFTER_DROP_DELAY_MS);
}

static const uint8_t s_init_cmd_0[] = {0x03, 0x91, 0x01, 0x0d, 0x00, 0x08, 0x00, 0x00, 0x01, 0x00, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff};
static const uint8_t s_init_cmd_1[] = {0x07, 0x91, 0x01, 0x01, 0x00, 0x00, 0x00, 0x00};
static const uint8_t s_init_cmd_2[] = {0x16, 0x91, 0x01, 0x01, 0x00, 0x00, 0x00, 0x00};
static const uint8_t s_init_cmd_3[] = {0x15, 0x91, 0x01, 0x03, 0x00, 0x01, 0x00, 0x00, 0x00};
static const uint8_t s_init_cmd_4[] = {0x0c, 0x91, 0x01, 0x02, 0x00, 0x04, 0x00, 0x00, 0xff, 0x00, 0x00, 0x00};
static const uint8_t s_init_cmd_5[] = {0x11, 0x91, 0x01, 0x03, 0x00, 0x00, 0x00, 0x00};
static const uint8_t s_init_cmd_6[] = {0x0a, 0x91, 0x01, 0x08, 0x00, 0x14, 0x00, 0x00, 0x01, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0x35, 0x00, 0x46, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00};
static const uint8_t s_init_cmd_7[] = {0x0c, 0x91, 0x01, 0x04, 0x00, 0x04, 0x00, 0x00, 0xff, 0x00, 0x00, 0x00};
static const uint8_t s_init_cmd_8[] = {0x03, 0x91, 0x01, 0x0a, 0x00, 0x04, 0x00, 0x00, 0x09, 0x00, 0x00, 0x00};
static const uint8_t s_init_cmd_9[] = {0x10, 0x91, 0x01, 0x01, 0x00, 0x00, 0x00, 0x00};
static const uint8_t s_init_cmd_10[] = {0x01, 0x91, 0x01, 0x0c, 0x00, 0x00, 0x00, 0x00};
static const uint8_t s_init_cmd_11[] = {0x01, 0x91, 0x01, 0x01, 0x00, 0x04, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00};
static const uint8_t s_init_cmd_12[] = {0x09, 0x91, 0x01, 0x07, 0x00, 0x08, 0x00, 0x00, 0x01, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00};
static const uint8_t s_init_cmd_13[] = {0x02, 0x91, 0x01, 0x04, 0x00, 0x08, 0x00, 0x00, 0x09, 0x7e, 0x00, 0x00, 0xa8, 0x30, 0x01, 0x00};
static const uint8_t s_init_cmd_14[] = {0x02, 0x91, 0x01, 0x04, 0x00, 0x08, 0x00, 0x00, 0x09, 0x7e, 0x00, 0x00, 0xe8, 0x30, 0x01, 0x00};

static const switch2_init_command_t s_init_commands[SWITCH2_INIT_COMMAND_COUNT] = {
    {"INIT", s_init_cmd_0, sizeof(s_init_cmd_0)},
    {"CMD_07", s_init_cmd_1, sizeof(s_init_cmd_1)},
    {"CMD_16", s_init_cmd_2, sizeof(s_init_cmd_2)},
    {"CMD_15_03", s_init_cmd_3, sizeof(s_init_cmd_3)},
    {"FEATSEL_SET_MASK", s_init_cmd_4, sizeof(s_init_cmd_4)},
    {"CMD_11", s_init_cmd_5, sizeof(s_init_cmd_5)},
    {"VIBRATE_CFG", s_init_cmd_6, sizeof(s_init_cmd_6)},
    {"FEATSEL_ENABLE", s_init_cmd_7, sizeof(s_init_cmd_7)},
    {"SELECT_REPORT", s_init_cmd_8, sizeof(s_init_cmd_8)},
    {"FW_INFO_GET", s_init_cmd_9, sizeof(s_init_cmd_9)},
    {"CMD_01_0C", s_init_cmd_10, sizeof(s_init_cmd_10)},
    {"RUMBLE_ENABLE", s_init_cmd_11, sizeof(s_init_cmd_11)},
    {"SET_PLAYER_LED", s_init_cmd_12, sizeof(s_init_cmd_12)},
    {"CALIB_LEFT", s_init_cmd_13, sizeof(s_init_cmd_13)},
    {"CALIB_RIGHT", s_init_cmd_14, sizeof(s_init_cmd_14)},
};

static int ble_gap_event(struct ble_gap_event *event, void *arg);
static esp_err_t ble_central_connect_addr(const ble_addr_t *target, const char *label);

static void ble_auto_connect_selected(void *arg)
{
    (void)arg;

    for (uint32_t wait_ms = 0;
         wait_ms < 1000 && ble_gap_disc_active();
         wait_ms += 20) {
        vTaskDelay(pdMS_TO_TICKS(20));
    }

    ble_state_lock();
    if (!s_connected && s_auto_scan_target_valid) {
        ble_addr_t target = s_auto_scan_target;
        char label[sizeof(s_auto_scan_label)];
        snprintf(label, sizeof(label), "%s", s_auto_scan_label);
        s_auto_scan_target_valid = false;
        s_auto_scan_connect = false;
        s_auto_scan_preferred_valid = false;
        s_state = BLE_STATE_IDLE;
        APP_LOGI(TAG, "BLE autoconnect scan cancel settled; connecting target=%s",
                 label);
        (void)ble_central_connect_addr(&target, label);
    }

    s_auto_connect_selected_task = NULL;
    ble_state_unlock();
    vTaskDelete(NULL);
}

static void format_addr(const ble_addr_t *addr, char *out, size_t out_len)
{
    snprintf(out, out_len, "%02x:%02x:%02x:%02x:%02x:%02x/%u",
             addr->val[5], addr->val[4], addr->val[3],
             addr->val[2], addr->val[1], addr->val[0],
             addr->type);
}

static bool contains_ci(const char *haystack, const char *needle)
{
    if (!haystack || !needle || !needle[0]) {
        return false;
    }

    size_t needle_len = strlen(needle);
    for (const char *p = haystack; *p; p++) {
        size_t i = 0;
        while (i < needle_len && p[i] &&
               tolower((unsigned char)p[i]) == tolower((unsigned char)needle[i])) {
            i++;
        }
        if (i == needle_len) {
            return true;
        }
    }
    return false;
}

static void uuid_to_lower_string(const ble_uuid_t *uuid, char *out, size_t out_len)
{
    if (!uuid || !out || out_len == 0) {
        return;
    }

    ble_uuid_to_str(uuid, out);
    out[out_len - 1] = 0;
    for (char *p = out; *p; p++) {
        *p = (char)tolower((unsigned char)*p);
    }
}

static void copy_adv_name(const struct ble_hs_adv_fields *fields, char *out, size_t out_len)
{
    if (!fields->name || fields->name_len == 0 || out_len == 0) {
        if (out_len > 0) {
            out[0] = 0;
        }
        return;
    }

    size_t n = fields->name_len;
    if (n >= out_len) {
        n = out_len - 1;
    }
    memcpy(out, fields->name, n);
    out[n] = 0;
}

static void format_hex_preview(const uint8_t *data, uint8_t len, char *out, size_t out_len)
{
    if (!data || len == 0 || out_len == 0) {
        if (out_len > 0) {
            out[0] = 0;
        }
        return;
    }

    size_t used = 0;
    uint8_t n = len > BLE_SCAN_HEX_PREVIEW_BYTES ? BLE_SCAN_HEX_PREVIEW_BYTES : len;
    for (uint8_t i = 0; i < n && used + 3 < out_len; i++) {
        int written = snprintf(out + used, out_len - used, "%02x%s", data[i], i + 1 < n ? " " : "");
        if (written <= 0) {
            break;
        }
        used += (size_t)written;
    }
    if (len > n && used + 5 < out_len) {
        snprintf(out + used, out_len - used, " ...");
    }
}

static bool name_looks_like_switch_controller(const char *name)
{
    return contains_ci(name, "switch") ||
           contains_ci(name, "nintendo") ||
           contains_ci(name, "pro controller") ||
           contains_ci(name, "pro2");
}

static bool adv_event_connectable(uint8_t event_type)
{
    return event_type == BLE_HCI_ADV_RPT_EVTYPE_ADV_IND ||
           event_type == BLE_HCI_ADV_RPT_EVTYPE_DIR_IND;
}

static bool adv_has_company_id(const struct ble_hs_adv_fields *fields, uint16_t company_id)
{
    return fields->mfg_data &&
           fields->mfg_data_len >= 2 &&
           ((uint16_t)fields->mfg_data[0] | ((uint16_t)fields->mfg_data[1] << 8)) == company_id;
}

static void clear_gatt_cache(void)
{
    ble_session_epoch_invalidate(&s_gatt_epoch);
    memset(s_services, 0, sizeof(s_services));
    memset(s_chars, 0, sizeof(s_chars));
    s_service_count = 0;
    s_char_count = 0;
    s_disc_service_index = 0;
    s_desc_chr_index = -1;
    s_subscribe_index = -1;
    s_subscribe_phase = BLE_SUBSCRIBE_PHASE_ACK;
    s_cmd_val_handle = 0;
    s_cmd_write_no_rsp = false;
    s_init_started = false;
    s_init_done = false;
    s_init_index = 0;
    s_rumble_val_handle = 0;
    s_rumble_write_no_rsp = false;
}

static void remember_scanned_device(uint32_t index,
                                    const ble_addr_t *addr,
                                    const char *name,
                                    bool candidate,
                                    int8_t rssi)
{
    scanned_device_t *slot = &s_scan_cache[(index - 1) % BLE_SCAN_CACHE_MAX];
    memset(slot, 0, sizeof(*slot));
    slot->used = true;
    slot->index = index;
    slot->addr = *addr;
    slot->candidate = candidate;
    slot->rssi = rssi;
    snprintf(slot->name, sizeof(slot->name), "%s", name ? name : "");
}

static void select_auto_scan_target(const struct ble_gap_disc_desc *disc,
                                    const char *kind,
                                    uint32_t index,
                                    const char *addr,
                                    const char *name,
                                    bool cancel_scan)
{
    s_auto_scan_target = disc->addr;
    snprintf(s_auto_scan_label,
             sizeof(s_auto_scan_label),
             "%s #%lu %s %s",
             kind,
             (unsigned long)index,
             addr,
             name && name[0] ? name : "<unnamed>");
    s_auto_scan_target_valid = true;
    APP_LOGI(TAG, "BLE autoconnect wake target selected target=%s", s_auto_scan_label);

    if (!cancel_scan) {
        return;
    }

    s_auto_scan_connect = false;
    s_auto_scan_preferred_valid = false;
    int cancel_rc = ble_gap_disc_cancel();
    if (cancel_rc != 0) {
        APP_LOGW(TAG, "BLE autoconnect scan cancel rc=%d", cancel_rc);
        return;
    }

    if (!s_auto_connect_selected_task) {
        BaseType_t created = xTaskCreate(ble_auto_connect_selected,
                                         "ble_selected",
                                         3072,
                                         NULL,
                                         4,
                                         &s_auto_connect_selected_task);
        if (created != pdPASS) {
            s_auto_connect_selected_task = NULL;
            APP_LOGE(TAG, "BLE selected-target task create failed");
        }
    }
}

static void log_adv_report(const struct ble_gap_disc_desc *disc)
{
    char addr[32];
    format_addr(&disc->addr, addr, sizeof(addr));
    uint32_t index = ++s_scan_seen_count;

    struct ble_hs_adv_fields fields;
    int rc = ble_hs_adv_parse_fields(&fields, disc->data, disc->length_data);
    if (rc != 0) {
        APP_LOGW(TAG, "BLE scan parse failed #%lu addr=%s rssi=%d event=%u len=%u rc=%d",
                 (unsigned long)index,
                 addr,
                 disc->rssi,
                 disc->event_type,
                 disc->length_data,
                 rc);
        return;
    }

    char name[32];
    char mfg[64];
    copy_adv_name(&fields, name, sizeof(name));
    format_hex_preview(fields.mfg_data, fields.mfg_data_len, mfg, sizeof(mfg));

    bool nintendo_mfg = adv_has_company_id(&fields, NINTENDO_COMPANY_ID);
    bool candidate = adv_event_connectable(disc->event_type) &&
                     (name_looks_like_switch_controller(name) || nintendo_mfg);

    remember_scanned_device(index, &disc->addr, name, candidate, disc->rssi);
    bool preferred_match = s_auto_scan_connect &&
        s_auto_scan_preferred_valid &&
        same_addr_value(&disc->addr, &s_auto_scan_preferred);
    bool candidate_match = s_auto_scan_connect && candidate;
    if (preferred_match) {
        select_auto_scan_target(disc,
                                "saved",
                                index,
                                addr,
                                name,
                                true);
    } else if (candidate_match && !s_auto_scan_target_valid) {
        select_auto_scan_target(disc,
                                s_auto_scan_preferred_valid ? "candidate-fallback" : "candidate",
                                index,
                                addr,
                                name,
                                true);
    }

    if (candidate || preferred_match) {
        APP_LOGI(TAG,
                 "BLE scan device #%lu addr=%s rssi=%d event=%u name=\"%s\" candidate=%s preferred=%s nintendo_mfg=%s appearance=%s%u mfg_len=%u mfg=\"%s\"",
                 (unsigned long)index,
                 addr,
                 disc->rssi,
                 disc->event_type,
                 name[0] ? name : "<none>",
                 candidate ? "yes" : "no",
                 preferred_match ? "yes" : "no",
                 nintendo_mfg ? "yes" : "no",
                 fields.appearance_is_present ? "" : "<none>/",
                 fields.appearance_is_present ? fields.appearance : 0,
                 fields.mfg_data_len,
                 mfg[0] ? mfg : "<none>");
    } else {
        APP_LOGD(TAG,
                 "BLE scan device #%lu addr=%s rssi=%d event=%u name=\"%s\" candidate=no",
                 (unsigned long)index,
                 addr,
                 disc->rssi,
                 disc->event_type,
                 name[0] ? name : "<none>");
    }

}

static bool parse_addr_text(const char *text, ble_addr_t *out, bool *out_type_set)
{
    unsigned int b[6] = {0};
    unsigned int type = 0;
    int read = sscanf(text, "%2x:%2x:%2x:%2x:%2x:%2x/%u",
                      &b[0], &b[1], &b[2], &b[3], &b[4], &b[5], &type);
    if (read < 6) {
        return false;
    }
    for (int i = 0; i < 6; i++) {
        if (b[i] > 0xff) {
            return false;
        }
    }
    if (read == 7 && type > 1) {
        return false;
    }

    out->val[0] = (uint8_t)b[5];
    out->val[1] = (uint8_t)b[4];
    out->val[2] = (uint8_t)b[3];
    out->val[3] = (uint8_t)b[2];
    out->val[4] = (uint8_t)b[1];
    out->val[5] = (uint8_t)b[0];
    out->type = read == 7 ? (uint8_t)type : BLE_ADDR_PUBLIC;
    if (out_type_set) {
        *out_type_set = read == 7;
    }
    return true;
}

static bool same_addr_value(const ble_addr_t *a, const ble_addr_t *b)
{
    return memcmp(a->val, b->val, sizeof(a->val)) == 0;
}

static bool newest_cached_device(bool candidate_only, ble_addr_t *out, char *label, size_t label_len)
{
    const scanned_device_t *best = NULL;
    for (size_t i = 0; i < BLE_SCAN_CACHE_MAX; i++) {
        const scanned_device_t *dev = &s_scan_cache[i];
        if (!dev->used || (candidate_only && !dev->candidate)) {
            continue;
        }
        if (!best || dev->index > best->index) {
            best = dev;
        }
    }

    if (!best) {
        return false;
    }

    *out = best->addr;
    char addr[32];
    format_addr(&best->addr, addr, sizeof(addr));
    snprintf(label, label_len, "#%lu %s %s",
             (unsigned long)best->index,
             addr,
             best->name[0] ? best->name : "<unnamed>");
    return true;
}

static bool find_cached_by_index(uint32_t index, ble_addr_t *out, char *label, size_t label_len)
{
    for (size_t i = 0; i < BLE_SCAN_CACHE_MAX; i++) {
        const scanned_device_t *dev = &s_scan_cache[i];
        if (dev->used && dev->index == index) {
            *out = dev->addr;
            char addr[32];
            format_addr(&dev->addr, addr, sizeof(addr));
            snprintf(label, label_len, "#%lu %s %s",
                     (unsigned long)dev->index,
                     addr,
                     dev->name[0] ? dev->name : "<unnamed>");
            return true;
        }
    }
    return false;
}

static bool find_cached_by_name(const char *name, ble_addr_t *out, char *label, size_t label_len)
{
    const scanned_device_t *best = NULL;
    for (size_t i = 0; i < BLE_SCAN_CACHE_MAX; i++) {
        const scanned_device_t *dev = &s_scan_cache[i];
        if (!dev->used || !contains_ci(dev->name, name)) {
            continue;
        }
        if (!best || dev->index > best->index) {
            best = dev;
        }
    }

    if (!best) {
        return false;
    }

    *out = best->addr;
    char addr[32];
    format_addr(&best->addr, addr, sizeof(addr));
    snprintf(label, label_len, "#%lu %s %s",
             (unsigned long)best->index,
             addr,
             best->name[0] ? best->name : "<unnamed>");
    return true;
}

static bool fix_addr_type_from_cache(ble_addr_t *addr)
{
    for (size_t i = 0; i < BLE_SCAN_CACHE_MAX; i++) {
        const scanned_device_t *dev = &s_scan_cache[i];
        if (dev->used && same_addr_value(&dev->addr, addr)) {
            addr->type = dev->addr.type;
            return true;
        }
    }
    return false;
}

static bool select_connect_target(const char *target, ble_addr_t *out, char *label, size_t label_len)
{
    if (!target || !target[0] || strcmp(target, "last") == 0) {
        if (newest_cached_device(true, out, label, label_len) ||
            newest_cached_device(false, out, label, label_len)) {
            return true;
        }
        return false;
    }

    if (target[0] == '#') {
        char *end = NULL;
        unsigned long index = strtoul(target + 1, &end, 10);
        if (end && *end == 0 && index > 0 && find_cached_by_index((uint32_t)index, out, label, label_len)) {
            return true;
        }
    }

    if (isdigit((unsigned char)target[0])) {
        char *end = NULL;
        unsigned long index = strtoul(target, &end, 10);
        if (end && *end == 0 && index > 0 && find_cached_by_index((uint32_t)index, out, label, label_len)) {
            return true;
        }
    }

    if (strchr(target, ':')) {
        bool type_set = false;
        if (parse_addr_text(target, out, &type_set)) {
            if (!type_set) {
                (void)fix_addr_type_from_cache(out);
            }
            format_addr(out, label, label_len);
            return true;
        }
    }

    return find_cached_by_name(target, out, label, label_len);
}

static discovered_char_t *find_chr_by_value_handle(uint16_t value_handle)
{
    for (size_t i = 0; i < s_char_count; i++) {
        if (s_chars[i].val_handle == value_handle) {
            return &s_chars[i];
        }
    }
    return NULL;
}

static void finalize_character_end_handles(void)
{
    for (size_t i = 0; i < s_char_count; i++) {
        uint16_t end_handle = s_services[s_chars[i].service_index].end_handle;
        for (size_t j = 0; j < s_char_count; j++) {
            if (i == j || s_chars[j].service_index != s_chars[i].service_index) {
                continue;
            }
            if (s_chars[j].def_handle > s_chars[i].def_handle &&
                s_chars[j].def_handle - 1 < end_handle) {
                end_handle = s_chars[j].def_handle - 1;
            }
        }
        s_chars[i].end_handle = end_handle;
    }
}

static int gatt_subscribe_write_cb(uint16_t conn_handle,
                                   const struct ble_gatt_error *error,
                                   struct ble_gatt_attr *attr,
                                   void *arg);

static void start_post_init_subscriptions(void);
static void send_current_init_command(void);
static void subscribe_next_target(void);

static struct ble_npl_event s_subscribe_event;
static bool s_subscribe_event_pending;
static uint32_t s_subscribe_event_generation;

static void subscribe_next_event(struct ble_npl_event *event)
{
    (void)event;
    ble_state_lock();
    uint32_t generation = s_subscribe_event_generation;
    s_subscribe_event_pending = false;
    if (ble_session_epoch_matches(&s_gatt_epoch, s_conn_handle, generation)) {
        subscribe_next_target();
    }
    ble_state_unlock();
}

static void schedule_subscribe_next(void)
{
    if (!s_gatt_epoch.active) {
        return;
    }
    /* A queued stale event can carry the current session's pending request. */
    s_subscribe_event_generation = s_gatt_epoch.generation;
    if (s_subscribe_event_pending) {
        return;
    }
    s_subscribe_event_pending = true;
    ble_npl_eventq_put(nimble_port_get_dflt_eventq(), &s_subscribe_event);
}

static bool subscribe_target_for_phase(const discovered_char_t *chr)
{
    if (s_subscribe_phase == BLE_SUBSCRIBE_PHASE_ACK) {
        return chr->ack_target;
    }
    return chr->post_init_notify_target;
}

static void subscribe_next_target(void)
{
    if (!s_gatt_epoch.active || !s_connected) {
        return;
    }

    uint8_t enable_notify[2] = {0x01, 0x00};

    for (int i = s_subscribe_index + 1; i < (int)s_char_count; i++) {
        discovered_char_t *chr = &s_chars[i];
        if (!subscribe_target_for_phase(chr)) {
            continue;
        }

        uint16_t cccd_handle = chr->cccd_handle ? chr->cccd_handle : chr->val_handle + 1;
        s_subscribe_index = i;
        int rc = ble_gattc_write_flat(s_conn_handle,
                                      cccd_handle,
                                      enable_notify,
                                      sizeof(enable_notify),
                                      gatt_subscribe_write_cb,
                                      gatt_callback_arg());
        if (rc != 0) {
            APP_LOGW(TAG, "BLE subscribe start failed uuid=%s cccd=0x%04x rc=%d",
                     chr->uuid,
                     cccd_handle,
                     rc);
            continue;
        }

        APP_LOGI(TAG, "BLE subscribe start uuid=%s value=0x%04x cccd=0x%04x",
                 chr->uuid,
                 chr->val_handle,
                 cccd_handle);
        return;
    }

    if (s_subscribe_phase == BLE_SUBSCRIBE_PHASE_ACK) {
        APP_LOGI(TAG, "BLE ACK notification setup complete cmd_handle=0x%04x", s_cmd_val_handle);
        if (s_cmd_val_handle == 0) {
            APP_LOGW(TAG, "BLE init skipped; command characteristic missing");
            start_post_init_subscriptions();
            return;
        }
        s_init_started = true;
        s_init_done = false;
        s_init_index = 0;
        APP_LOGI(TAG, "BLE init starting commands=%u", (unsigned)SWITCH2_INIT_COMMAND_COUNT);
        send_current_init_command();
        return;
    }

    unsigned subscribed = 0;
    for (size_t i = 0; i < s_char_count; i++) {
        if (s_chars[i].subscribed) {
            subscribed++;
        }
    }
    APP_LOGI(TAG, "BLE GATT ready subscribed=%u rumble_value_handle=0x%04x",
             subscribed,
             s_rumble_val_handle);
}

static void start_post_init_subscriptions(void)
{
    s_subscribe_phase = BLE_SUBSCRIBE_PHASE_POST_INIT;
    s_subscribe_index = -1;
    APP_LOGI(TAG, "BLE post-init notification setup start");
    schedule_subscribe_next();
}

static void send_current_init_command(void)
{
    if (!s_connected || s_cmd_val_handle == 0) {
        APP_LOGW(TAG, "BLE init stopped; connected=%s cmd_handle=0x%04x",
                 s_connected ? "yes" : "no",
                 s_cmd_val_handle);
        return;
    }

    if (s_init_index >= SWITCH2_INIT_COMMAND_COUNT) {
        s_init_done = true;
        APP_LOGI(TAG, "BLE init complete; enabling input notifications");
        start_post_init_subscriptions();
        return;
    }

    const switch2_init_command_t *cmd = &s_init_commands[s_init_index];
    int rc;
    if (s_cmd_write_no_rsp) {
        rc = ble_gattc_write_no_rsp_flat(s_conn_handle, s_cmd_val_handle, cmd->data, cmd->len);
    } else {
        rc = ble_gattc_write_flat(s_conn_handle, s_cmd_val_handle, cmd->data, cmd->len, NULL, NULL);
    }

    if (rc != 0) {
        APP_LOGW(TAG, "BLE init send failed index=%u name=%s handle=0x%04x len=%u no_rsp=%s rc=%d",
                 (unsigned)s_init_index,
                 cmd->name,
                 s_cmd_val_handle,
                 (unsigned)cmd->len,
                 s_cmd_write_no_rsp ? "yes" : "no",
                 rc);
        return;
    }

    APP_LOGI(TAG, "BLE init send index=%u/%u name=%s len=%u no_rsp=%s",
             (unsigned)s_init_index,
             (unsigned)SWITCH2_INIT_COMMAND_COUNT,
             cmd->name,
             (unsigned)cmd->len,
             s_cmd_write_no_rsp ? "yes" : "no");
}

static void advance_ble_init_from_ack(const uint8_t *data, uint16_t len)
{
    if (!s_init_started || s_init_done) {
        return;
    }

    APP_LOGI(TAG, "BLE init ACK index=%u len=%u first=0x%02x",
             (unsigned)s_init_index,
             (unsigned)len,
             len > 0 ? data[0] : 0);
    s_init_index++;
    send_current_init_command();
}

static int gatt_subscribe_write_cb(uint16_t conn_handle,
                                   const struct ble_gatt_error *error,
                                   struct ble_gatt_attr *attr,
                                   void *arg)
{
    ble_state_lock();
    if (!gatt_callback_current(conn_handle, arg)) {
        ble_state_unlock();
        return 0;
    }

    (void)attr;

    if (s_subscribe_index >= 0 && s_subscribe_index < (int)s_char_count) {
        discovered_char_t *chr = &s_chars[s_subscribe_index];
        if (error->status == 0) {
            chr->subscribed = true;
            APP_LOGI(TAG, "BLE subscribe ok uuid=%s", chr->uuid);
        } else {
            APP_LOGW(TAG, "BLE subscribe failed uuid=%s status=%d", chr->uuid, error->status);
        }
    }

    schedule_subscribe_next();
    ble_state_unlock();
    return 0;
}

static void start_next_descriptor_discovery(void);

static int gatt_dsc_cb(uint16_t conn_handle,
                       const struct ble_gatt_error *error,
                       uint16_t chr_val_handle,
                       const struct ble_gatt_dsc *dsc,
                       void *arg)
{
    ble_state_lock();
    if (!gatt_callback_current(conn_handle, arg)) {
        ble_state_unlock();
        return 0;
    }

    (void)chr_val_handle;

    if (s_desc_chr_index < 0 || s_desc_chr_index >= (int)s_char_count) {
        ble_state_unlock();
        return 0;
    }

    discovered_char_t *chr = &s_chars[s_desc_chr_index];
    if (error->status == 0) {
        char uuid[BLE_UUID_STR_LEN];
        uuid_to_lower_string(&dsc->uuid.u, uuid, sizeof(uuid));
        APP_LOGI(TAG, "BLE descriptor chr=%s handle=0x%04x uuid=%s",
                 chr->uuid,
                 dsc->handle,
                 uuid);
        if (dsc->uuid.u.type == BLE_UUID_TYPE_16 &&
            ble_uuid_u16(&dsc->uuid.u) == BLE_GATT_DSC_CLT_CFG_UUID16) {
            chr->cccd_handle = dsc->handle;
        }
        ble_state_unlock();
        return 0;
    }

    if (error->status == BLE_HS_EDONE) {
        start_next_descriptor_discovery();
        ble_state_unlock();
        return 0;
    }

    APP_LOGW(TAG, "BLE descriptor discovery failed chr=%s status=%d", chr->uuid, error->status);
    start_next_descriptor_discovery();
    ble_state_unlock();
    return 0;
}

static void start_next_descriptor_discovery(void)
{
    if (!s_gatt_epoch.active || !s_connected) {
        return;
    }

    for (int i = s_desc_chr_index + 1; i < (int)s_char_count; i++) {
        discovered_char_t *chr = &s_chars[i];
        if (!chr->notify_target || chr->end_handle <= chr->val_handle) {
            continue;
        }

        s_desc_chr_index = i;
        int rc = ble_gattc_disc_all_dscs(s_conn_handle,
                                         chr->val_handle,
                                         chr->end_handle,
                                         gatt_dsc_cb,
                                         gatt_callback_arg());
        if (rc != 0) {
            APP_LOGW(TAG, "BLE descriptor discovery start failed chr=%s rc=%d", chr->uuid, rc);
            continue;
        }

        APP_LOGI(TAG, "BLE descriptor discovery start chr=%s range=0x%04x..0x%04x",
                 chr->uuid,
                 chr->val_handle,
                 chr->end_handle);
        return;
    }

    s_subscribe_index = -1;
    schedule_subscribe_next();
}

static void start_next_characteristic_discovery(void);

static int gatt_chr_cb(uint16_t conn_handle,
                       const struct ble_gatt_error *error,
                       const struct ble_gatt_chr *chr,
                       void *arg)
{
    ble_state_lock();
    if (!gatt_callback_current(conn_handle, arg)) {
        ble_state_unlock();
        return 0;
    }


    if (error->status == 0) {
        if (s_char_count >= BLE_MAX_CHARS) {
            APP_LOGW(TAG, "BLE characteristic cache full; skipping value=0x%04x", chr->val_handle);
            ble_state_unlock();
            return 0;
        }

        discovered_char_t *out = &s_chars[s_char_count++];
        memset(out, 0, sizeof(*out));
        out->def_handle = chr->def_handle;
        out->val_handle = chr->val_handle;
        out->properties = chr->properties;
        out->service_index = (int)s_disc_service_index;
        uuid_to_lower_string(&chr->uuid.u, out->uuid, sizeof(out->uuid));
        out->ack_target = strcmp(out->uuid, SWITCH2_ACK_UUID) == 0;
        out->post_init_notify_target = strcmp(out->uuid, SWITCH2_INPUT_UUID) == 0;
        out->notify_target = out->ack_target || out->post_init_notify_target;
        out->command_target = strcmp(out->uuid, SWITCH2_CMD_UUID) == 0;
        if (out->command_target) {
            s_cmd_val_handle = out->val_handle;
            s_cmd_write_no_rsp = (out->properties & BLE_GATT_CHR_F_WRITE_NO_RSP) != 0;
        }
        out->rumble_target = strcmp(out->uuid, SWITCH2_RUMBLE_UUID) == 0;
        if (out->rumble_target) {
            s_rumble_val_handle = out->val_handle;
            s_rumble_write_no_rsp = (out->properties & BLE_GATT_CHR_F_WRITE_NO_RSP) != 0;
        }

        APP_LOGI(TAG, "BLE char svc=%u def=0x%04x value=0x%04x props=0x%02x uuid=%s target=%s readable=%s",
                 (unsigned)s_disc_service_index,
                 out->def_handle,
                 out->val_handle,
                 out->properties,
                 out->uuid,
                 out->ack_target ? "ack" :
                 (out->post_init_notify_target ? "notify" :
                 (out->command_target ? "cmd" :
                 (out->rumble_target ? "rumble" : "no"))),
                 (out->properties & BLE_GATT_CHR_F_READ) ? "yes" : "no");
        ble_state_unlock();
        return 0;
    }

    if (error->status == BLE_HS_EDONE) {
        s_disc_service_index++;
        start_next_characteristic_discovery();
        ble_state_unlock();
        return 0;
    }

    APP_LOGW(TAG, "BLE characteristic discovery failed status=%d", error->status);
    s_disc_service_index++;
    start_next_characteristic_discovery();
    ble_state_unlock();
    return 0;
}

static void start_next_characteristic_discovery(void)
{
    if (!s_gatt_epoch.active || !s_connected) {
        return;
    }

    while (s_disc_service_index < s_service_count) {
        discovered_service_t *svc = &s_services[s_disc_service_index];
        if (svc->end_handle <= svc->start_handle) {
            s_disc_service_index++;
            continue;
        }

        int rc = ble_gattc_disc_all_chrs(s_conn_handle,
                                         svc->start_handle,
                                         svc->end_handle,
                                         gatt_chr_cb,
                                         gatt_callback_arg());
        if (rc != 0) {
            APP_LOGW(TAG, "BLE characteristic discovery start failed svc=%s rc=%d", svc->uuid, rc);
            s_disc_service_index++;
            continue;
        }

        APP_LOGI(TAG, "BLE characteristic discovery start svc=%s range=0x%04x..0x%04x",
                 svc->uuid,
                 svc->start_handle,
                 svc->end_handle);
        return;
    }

    finalize_character_end_handles();
    APP_LOGI(TAG, "BLE characteristic discovery complete chars=%u", (unsigned)s_char_count);
    s_desc_chr_index = -1;
    start_next_descriptor_discovery();
}

static int gatt_svc_cb(uint16_t conn_handle,
                       const struct ble_gatt_error *error,
                       const struct ble_gatt_svc *service,
                       void *arg)
{
    ble_state_lock();
    if (!gatt_callback_current(conn_handle, arg)) {
        ble_state_unlock();
        return 0;
    }


    if (error->status == 0) {
        if (s_service_count >= BLE_MAX_SERVICES) {
            APP_LOGW(TAG, "BLE service cache full; skipping start=0x%04x", service->start_handle);
            ble_state_unlock();
            return 0;
        }

        discovered_service_t *out = &s_services[s_service_count++];
        out->start_handle = service->start_handle;
        out->end_handle = service->end_handle;
        uuid_to_lower_string(&service->uuid.u, out->uuid, sizeof(out->uuid));
        APP_LOGI(TAG, "BLE service start=0x%04x end=0x%04x uuid=%s",
                 out->start_handle,
                 out->end_handle,
                 out->uuid);
        ble_state_unlock();
        return 0;
    }

    if (error->status == BLE_HS_EDONE) {
        APP_LOGI(TAG, "BLE service discovery complete services=%u", (unsigned)s_service_count);
        s_disc_service_index = 0;
        start_next_characteristic_discovery();
        ble_state_unlock();
        return 0;
    }

    APP_LOGW(TAG, "BLE service discovery failed status=%d", error->status);
    ble_state_unlock();
    return 0;
}

static void start_service_discovery(uint16_t conn_handle)
{
    int rc = ble_gattc_disc_all_svcs(conn_handle, gatt_svc_cb, gatt_callback_arg());
    if (rc != 0) {
        APP_LOGE(TAG, "BLE service discovery start failed rc=%d", rc);
    } else {
        APP_LOGI(TAG, "BLE service discovery start");
    }
}

static int gatt_mtu_cb(uint16_t conn_handle,
                       const struct ble_gatt_error *error,
                       uint16_t mtu,
                       void *arg)
{
    ble_state_lock();
    if (!gatt_callback_current(conn_handle, arg)) {
        ble_state_unlock();
        return 0;
    }

    if (error->status == 0) {
        APP_LOGI(TAG, "BLE MTU exchange ok mtu=%u", mtu);
    } else {
        APP_LOGW(TAG, "BLE MTU exchange failed status=%d", error->status);
    }
    start_service_discovery(conn_handle);
    ble_state_unlock();
    return 0;
}

static void start_gatt_discovery(uint16_t conn_handle)
{
    clear_gatt_cache();
    ble_session_epoch_activate(&s_gatt_epoch, conn_handle);

    int rc = ble_gattc_exchange_mtu(conn_handle, gatt_mtu_cb, gatt_callback_arg());
    if (rc != 0) {
        APP_LOGW(TAG, "BLE MTU exchange start failed rc=%d", rc);
        start_service_discovery(conn_handle);
    } else {
        APP_LOGI(TAG, "BLE MTU exchange start");
    }
}

static void handle_notify_rx(const struct ble_gap_event *event)
{
    if (!s_gatt_epoch.active ||
        event->notify_rx.conn_handle != s_gatt_epoch.conn_handle) {
        return;
    }
    const discovered_char_t *chr = find_chr_by_value_handle(event->notify_rx.attr_handle);
    if (!chr || !chr->notify_target) {
        return;
    }

    uint8_t data[BLE_NOTIFY_BUF_MAX];
    uint16_t len = OS_MBUF_PKTLEN(event->notify_rx.om);
    if (len > sizeof(data)) {
        len = sizeof(data);
    }
    int rc = os_mbuf_copydata(event->notify_rx.om, 0, len, data);
    if (rc != 0) {
        APP_LOGW(TAG, "BLE notify copy failed attr=0x%04x len=%u rc=%d",
                 event->notify_rx.attr_handle, len, rc);
        return;
    }

    if (chr->ack_target) {
        advance_ble_init_from_ack(data, len);
        return;
    }

    /* Start from the previous state: a short report carries buttons only. */
    switch2_state_t state;
    (void)switch2_state_get_live(&state, NULL, NULL);
    if (switch2_gatt_parse_input(data, len, &state) != ESP_OK) {
        return;
    }
    switch2_state_store_live(&state);
    s_last_input_us = esp_timer_get_time();
    if (s_input_callback) {
        s_input_callback();
    }
}

static int ble_gap_event(struct ble_gap_event *event, void *arg)
{
    ble_state_lock();
    uint32_t generation = (uint32_t)(uintptr_t)arg;
    if (event->type == BLE_GAP_EVENT_CONNECT) {
        if (!s_connection_epoch.active ||
            generation != s_connection_epoch.generation) {
            if (event->connect.status == 0 &&
                (!s_connected || event->connect.conn_handle != s_conn_handle)) {
                /* A cancelled attempt may have finished before cancellation. */
                int rc = ble_gap_terminate(event->connect.conn_handle,
                                           BLE_ERR_REM_USER_CONN_TERM);
                APP_LOGW(TAG, "BLE stale connect cleaned up handle=%u rc=%d",
                         event->connect.conn_handle, rc);
            }
            ble_state_unlock();
            return 0;
        }
    } else if (event->type == BLE_GAP_EVENT_DISCONNECT ||
               event->type == BLE_GAP_EVENT_NOTIFY_RX ||
               event->type == BLE_GAP_EVENT_CONN_UPDATE ||
               event->type == BLE_GAP_EVENT_CONN_UPDATE_REQ ||
               event->type == BLE_GAP_EVENT_MTU) {
        uint16_t conn_handle = event->type == BLE_GAP_EVENT_DISCONNECT ?
            event->disconnect.conn.conn_handle :
            event->type == BLE_GAP_EVENT_NOTIFY_RX ? event->notify_rx.conn_handle :
            event->type == BLE_GAP_EVENT_CONN_UPDATE ? event->conn_update.conn_handle :
            event->type == BLE_GAP_EVENT_CONN_UPDATE_REQ ? event->conn_update_req.conn_handle :
            event->mtu.conn_handle;
        if (!ble_session_epoch_matches(&s_connection_epoch, conn_handle, generation)) {
            ble_state_unlock();
            return 0;
        }
    }

    switch (event->type) {
    case BLE_GAP_EVENT_DISC:
        log_adv_report(&event->disc);
        ble_state_unlock();
        return 0;

    case BLE_GAP_EVENT_DISC_COMPLETE:
        {
        bool auto_scan = s_auto_scan_connect;
        APP_LOGI(TAG, "BLE scan complete reason=%d seen=%lu",
                 event->disc_complete.reason,
                 (unsigned long)s_scan_seen_count);
        if (!s_connected && s_state == BLE_STATE_SCANNING) {
            s_state = BLE_STATE_IDLE;
        }
        if (s_auto_scan_target_valid) {
            ble_addr_t target = s_auto_scan_target;
            char label[sizeof(s_auto_scan_label)];
            snprintf(label, sizeof(label), "%s", s_auto_scan_label);
            s_auto_scan_target_valid = false;
            s_auto_scan_connect = false;
            s_auto_scan_preferred_valid = false;
            APP_LOGI(TAG, "BLE autoconnect scan complete; connecting target=%s", label);
            (void)ble_central_connect_addr(&target, label);
        } else {
            s_auto_scan_connect = false;
            s_auto_scan_preferred_valid = false;
            if (auto_scan) {
                schedule_auto_reconnect("scan_complete_no_target",
                                        BLE_AUTO_RECONNECT_SLOW_IDLE_MS);
            }
        }
        ble_state_unlock();
        return 0;
        }

    case BLE_GAP_EVENT_CONNECT:
        if (event->connect.status == 0) {
            s_connected = true;
            s_link_watch_fired = false;
            s_conn_handle = event->connect.conn_handle;
            ble_session_epoch_activate(&s_connection_epoch, s_conn_handle);
            s_state = BLE_STATE_CONNECTED;
            s_connected_us = esp_timer_get_time();
            APP_LOGI(TAG, "BLE connected handle=%u", event->connect.conn_handle);
            APP_LOGI(TAG,
                     "BLE connected with stable-first policy; fast 7.5ms request is delayed until GATT ready");
            if (s_pending_connect_valid) {
                char addr[32];
                format_addr(&s_pending_connect_addr, addr, sizeof(addr));
                (void)device_config_save_ble_target(addr);
                s_pending_connect_valid = false;
            }
            start_gatt_discovery(event->connect.conn_handle);
        } else {
            s_connected = false;
            s_conn_handle = 0;
            s_state = BLE_STATE_IDLE;
            s_pending_connect_valid = false;
            ble_session_epoch_invalidate(&s_connection_epoch);
            APP_LOGW(TAG, "BLE connect failed status=%d", event->connect.status);
            handle_auto_reconnect_after_drop("connect_failed");
        }
        ble_state_unlock();
        return 0;

    case BLE_GAP_EVENT_CONN_UPDATE:
        APP_LOGI(TAG, "BLE conn update event handle=%u status=%d",
                 event->conn_update.conn_handle,
                 event->conn_update.status);
        ble_state_unlock();
        return 0;

    case BLE_GAP_EVENT_CONN_UPDATE_REQ:
        if (event->conn_update_req.self_params) {
            *event->conn_update_req.self_params = s_update_params;
        }
        ble_state_unlock();
        return 0;

    case BLE_GAP_EVENT_DISCONNECT:
        ble_session_epoch_invalidate(&s_connection_epoch);
        s_connected = false;
        s_conn_handle = 0;
        s_state = BLE_STATE_IDLE;
        clear_gatt_cache();
        switch2_gatt_reset_axis_calibration();
        switch2_state_clear_live();
        APP_LOGI(TAG, "BLE disconnected reason=%d", event->disconnect.reason);
        handle_auto_reconnect_after_drop("disconnect");
        ble_state_unlock();
        return 0;

    case BLE_GAP_EVENT_NOTIFY_RX:
        handle_notify_rx(event);
        ble_state_unlock();
        return 0;

    case BLE_GAP_EVENT_MTU:
        APP_LOGI(TAG, "BLE MTU event conn=%u mtu=%u",
                 event->mtu.conn_handle,
                 event->mtu.value);
        ble_state_unlock();
        return 0;

    default:
        ble_state_unlock();
        return 0;
    }
}

/* Drop a link that stopped working; the disconnect event restarts the search. */
static void recover_stale_link(void)
{
    s_suppress_next_auto_reconnect = false;
    clear_gatt_cache();
    switch2_gatt_reset_axis_calibration();
    switch2_state_clear_live();
    int rc = ble_gap_terminate(s_conn_handle, BLE_ERR_REM_USER_CONN_TERM);
    APP_LOGW(TAG, "BLE link stalled; reconnecting handle=%u rc=%d", s_conn_handle, rc);
    if (rc != 0) {
        ble_session_epoch_invalidate(&s_connection_epoch);
        s_connected = false;
        s_conn_handle = 0;
        s_state = BLE_STATE_IDLE;
        handle_auto_reconnect_after_drop("stalled");
    }
}

/* Runs in the NimBLE host task. Nothing else notices a link that stays up while
 * its init exchange or its input stream has stalled. */
static void link_watch_event(struct ble_npl_event *event)
{
    (void)event;
    ble_state_lock();
    if (s_connected && !s_link_watch_fired &&
        ble_link_watch_expired(esp_timer_get_time(), s_connected_us,
                               s_last_input_us)) {
        s_link_watch_fired = true;
        recover_stale_link();
    }
    ble_state_unlock();
    ble_npl_callout_reset(&s_link_watch, ble_npl_time_ms_to_ticks32(BLE_LINK_WATCH_PERIOD_MS));
}

static void ble_on_reset(int reason)
{
    ble_state_lock();
    ble_session_epoch_invalidate(&s_connection_epoch);
    s_host_ready = false;
    s_connected = false;
    s_state = BLE_STATE_IDLE;
    s_auto_scan_connect = false;
    s_auto_scan_target_valid = false;
    s_auto_scan_preferred_valid = false;
    s_pending_connect_valid = false;
    clear_gatt_cache();
    switch2_gatt_reset_axis_calibration();
    switch2_state_clear_live();
    APP_LOGW(TAG, "NimBLE reset reason=%d", reason);
    ble_state_unlock();
}

static void ble_on_sync(void)
{
    ble_state_lock();
    int rc = ble_hs_util_ensure_addr(0);
    if (rc != 0) {
        APP_LOGE(TAG, "NimBLE cannot ensure identity addr rc=%d", rc);
        ble_state_unlock();
        return;
    }

    rc = ble_hs_id_infer_auto(0, &s_own_addr_type);
    if (rc != 0) {
        APP_LOGE(TAG, "NimBLE cannot infer own addr type rc=%d", rc);
        ble_state_unlock();
        return;
    }

    s_host_ready = true;
    ble_npl_callout_reset(&s_link_watch, ble_npl_time_ms_to_ticks32(BLE_LINK_WATCH_PERIOD_MS));
    APP_LOGI(TAG, "NimBLE host ready own_addr_type=%u", s_own_addr_type);
    schedule_auto_reconnect("host_sync", BLE_AUTO_RECONNECT_INITIAL_DELAY_MS);
    ble_state_unlock();
}

static void ble_host_task(void *param)
{
    (void)param;
    APP_LOGI(TAG, "NimBLE host task started");
    nimble_port_run();
    nimble_port_freertos_deinit();
}

void ble_central_set_input_callback(void (*callback)(void))
{
    s_input_callback = callback;
}

void ble_central_init(void)
{
    s_ble_state_mutex = xSemaphoreCreateRecursiveMutex();
    if (!s_ble_state_mutex) {
        APP_LOGE(TAG, "BLE state mutex allocation failed");
        return;
    }
    ble_session_epoch_invalidate(&s_connection_epoch);
    s_state = BLE_STATE_IDLE;
    s_host_ready = false;
    s_connected = false;
    s_conn_handle = 0;
    s_scan_seen_count = 0;
    s_auto_scan_connect = false;
    s_auto_scan_target_valid = false;
    s_auto_scan_preferred_valid = false;
    s_pending_connect_valid = false;
    s_auto_reconnect_task = NULL;
    s_auto_connect_selected_task = NULL;
    s_suppress_next_auto_reconnect = false;
    memset(s_scan_cache, 0, sizeof(s_scan_cache));
    clear_gatt_cache();

    esp_err_t err = nimble_port_init();
    if (err != ESP_OK) {
        APP_LOGE(TAG, "NimBLE init failed err=%d", (int)err);
        return;
    }

    ble_npl_event_init(&s_subscribe_event, subscribe_next_event, NULL);
    ble_npl_callout_init(&s_link_watch, nimble_port_get_dflt_eventq(), link_watch_event, NULL);
    ble_hs_cfg.reset_cb = ble_on_reset;
    ble_hs_cfg.sync_cb = ble_on_sync;

    int rc = ble_svc_gap_device_name_set("esp32s3-switch2-bridge");
    if (rc != 0) {
        APP_LOGW(TAG, "NimBLE device-name set failed rc=%d", rc);
    }

    nimble_port_freertos_init(ble_host_task);
    APP_LOGI(TAG, "BLE Central initialized; use 'ble scan' then 'ble connect last|#n|addr|name'");
}

static esp_err_t ble_central_connect_addr(const ble_addr_t *target, const char *label)
{
    ble_state_lock();
    if (!target) {
        ble_state_unlock();
        return ESP_ERR_INVALID_ARG;
    }

    if (ble_gap_disc_active()) {
        int cancel_rc = ble_gap_disc_cancel();
        if (cancel_rc != 0) {
            APP_LOGW(TAG, "BLE scan cancel before connect rc=%d", cancel_rc);
        }
    }

    if (ble_gap_conn_active()) {
        int cancel_rc = ble_gap_conn_cancel();
        if (cancel_rc != 0) {
            APP_LOGW(TAG, "BLE pending connect cancel rc=%d", cancel_rc);
        }
    }

    if (s_connected) {
        APP_LOGW(TAG, "BLE connect ignored while connected; disconnect first");
        ble_state_unlock();
        return ESP_ERR_INVALID_STATE;
    }

    clear_gatt_cache();
    ble_session_epoch_invalidate(&s_connection_epoch);
    ble_session_epoch_activate(&s_connection_epoch, UINT16_MAX);
    switch2_gatt_reset_axis_calibration();
    switch2_state_clear_live();
    s_pending_connect_addr = *target;
    s_pending_connect_valid = true;
    s_state = BLE_STATE_CONNECTING;
    APP_LOGI(TAG, "BLE connect start target=%s timeout_ms=%d",
             label ? label : "<addr>",
             BLE_CONNECT_TIMEOUT_MS);

    int rc = ble_gap_connect(s_own_addr_type, target, BLE_CONNECT_TIMEOUT_MS, &s_connect_params, ble_gap_event, (void *)(uintptr_t)s_connection_epoch.generation);
    if (rc != 0) {
        s_state = BLE_STATE_IDLE;
        s_pending_connect_valid = false;
        ble_session_epoch_invalidate(&s_connection_epoch);
        APP_LOGE(TAG, "BLE connect start failed rc=%d", rc);
        ble_state_unlock();
        return ESP_FAIL;
    }

    ble_state_unlock();

    return ESP_OK;
}

static esp_err_t ble_central_start_scan_internal(bool auto_connect,
                                                const ble_addr_t *preferred,
                                                uint32_t duration_ms)
{
    ble_state_lock();
    if (!s_host_ready) {
        APP_LOGW(TAG, "BLE scan requested before NimBLE sync");
        ble_state_unlock();
        return ESP_ERR_INVALID_STATE;
    }

    if (s_connected || s_state == BLE_STATE_CONNECTED) {
        APP_LOGW(TAG, "BLE scan ignored while connected; disconnect first");
        ble_state_unlock();
        return ESP_ERR_INVALID_STATE;
    }

    if (s_state == BLE_STATE_CONNECTING || ble_gap_conn_active()) {
        APP_LOGW(TAG, "BLE scan ignored while a connection attempt is in progress");
        ble_state_unlock();
        return ESP_ERR_INVALID_STATE;
    }

    if (ble_gap_disc_active()) {
        int cancel_rc = ble_gap_disc_cancel();
        if (cancel_rc != 0) {
            APP_LOGW(TAG, "BLE previous scan cancel rc=%d", cancel_rc);
        }
    }

    struct ble_gap_disc_params disc_params = {0};
    disc_params.filter_duplicates = 1;
    disc_params.passive = 0;
    disc_params.itvl = 0;
    disc_params.window = 0;
    disc_params.filter_policy = 0;
    disc_params.limited = 0;

    s_scan_seen_count = 0;
    memset(s_scan_cache, 0, sizeof(s_scan_cache));
    s_auto_scan_connect = auto_connect;
    s_auto_scan_target_valid = false;
    s_auto_scan_preferred_valid = auto_connect && preferred != NULL;
    if (s_auto_scan_preferred_valid) {
        s_auto_scan_preferred = *preferred;
    }
    s_state = BLE_STATE_SCANNING;
    APP_LOGI(TAG, "BLE active scan started duration_ms=%lu auto_connect=%s preferred=%s",
             (unsigned long)duration_ms,
             auto_connect ? "yes" : "no",
             s_auto_scan_preferred_valid ? "yes" : "no");

    int rc = ble_gap_disc(s_own_addr_type, duration_ms, &disc_params, ble_gap_event, NULL);
    if (rc != 0) {
        s_state = BLE_STATE_IDLE;
        s_auto_scan_connect = false;
        s_auto_scan_target_valid = false;
        s_auto_scan_preferred_valid = false;
        APP_LOGE(TAG, "BLE scan start failed rc=%d", rc);
        ble_state_unlock();
        return ESP_FAIL;
    }

    ble_state_unlock();
    return ESP_OK;
}

esp_err_t ble_central_start_scan(void)
{
    return ble_central_start_scan_internal(false, NULL, BLE_SCAN_DURATION_MS);
}

static esp_err_t ble_central_start_wake_scan(uint32_t duration_ms)
{
    ble_state_lock();
    char saved_target[40];
    device_config_copy_ble_target(saved_target, sizeof(saved_target));
    ble_addr_t preferred;
    bool preferred_valid = false;

    if (saved_target[0] && strchr(saved_target, ':')) {
        bool type_set = false;
        if (parse_addr_text(saved_target, &preferred, &type_set)) {
            if (!type_set) {
                (void)fix_addr_type_from_cache(&preferred);
            }
            preferred_valid = true;
        }
    }

    if (preferred_valid) {
        char addr[32];
        format_addr(&preferred, addr, sizeof(addr));
        APP_LOGI(TAG, "BLE wake scan prefers saved target=%s", addr);
        esp_err_t result = ble_central_start_scan_internal(true, &preferred, duration_ms);
        ble_state_unlock();
        return result;
    }

    APP_LOGI(TAG, "BLE wake scan has no saved address; using first candidate");
    esp_err_t result = ble_central_start_scan_internal(true, NULL, duration_ms);
    ble_state_unlock();
    return result;
}

esp_err_t ble_central_connect(const char *address_or_name)
{
    ble_state_lock();
    if (!s_host_ready) {
        APP_LOGW(TAG, "BLE connect requested before NimBLE sync");
        ble_state_unlock();
        return ESP_ERR_INVALID_STATE;
    }

    ble_addr_t target;
    char label[96];
    if (!select_connect_target(address_or_name, &target, label, sizeof(label))) {
        APP_LOGW(TAG, "BLE connect target not found target=%s", address_or_name ? address_or_name : "<last>");
        ble_state_unlock();
        return ESP_ERR_NOT_FOUND;
    }

    esp_err_t result = ble_central_connect_addr(&target, label);
    ble_state_unlock();
    return result;
}

esp_err_t ble_central_reconnect_saved_or_scan(void)
{
    ble_state_lock();
    if (s_connected || s_state == BLE_STATE_CONNECTED) {
        APP_LOGI(TAG, "BLE reconnect skipped; already connected");
        ble_state_unlock();
        return ESP_OK;
    }

    char saved_target[40];
    device_config_copy_ble_target(saved_target, sizeof(saved_target));
    if (saved_target[0]) {
        APP_LOGI(TAG, "BLE reconnect scanning for saved target=%s", saved_target);
        esp_err_t result = ble_central_start_wake_scan(BLE_AUTO_RECONNECT_FAST_SCAN_MS);
        ble_state_unlock();
        return result;
    }

    APP_LOGI(TAG, "BLE reconnect has no saved target; scanning for first candidate");
    esp_err_t result = ble_central_start_scan_internal(true, NULL, BLE_SCAN_DURATION_MS);
    ble_state_unlock();
    return result;
}

void ble_central_start_auto_reconnect(void)
{
    schedule_auto_reconnect("control", 0);
}

void ble_central_disconnect(void)
{
    ble_state_lock();
    s_auto_scan_connect = false;
    s_auto_scan_target_valid = false;
    s_auto_scan_preferred_valid = false;
    s_pending_connect_valid = false;
    /* Only a live link produces the disconnect event that consumes this flag. */
    s_suppress_next_auto_reconnect = s_connected;
    if (s_auto_reconnect_task && s_auto_reconnect_task != xTaskGetCurrentTaskHandle()) {
        vTaskDelete(s_auto_reconnect_task);
        s_auto_reconnect_task = NULL;
    }
    if (ble_gap_disc_active()) {
        (void)ble_gap_disc_cancel();
    }
    if (ble_gap_conn_active()) {
        (void)ble_gap_conn_cancel();
    }
    if (s_connected) {
        (void)ble_gap_terminate(s_conn_handle, BLE_ERR_REM_USER_CONN_TERM);
    }
    clear_gatt_cache();
    switch2_gatt_reset_axis_calibration();
    switch2_state_clear_live();
    if (!s_connected) {
        ble_session_epoch_invalidate(&s_connection_epoch);
    }
    s_state = BLE_STATE_IDLE;
    APP_LOGI(TAG, "BLE disconnect requested");
    ble_state_unlock();
}

esp_err_t ble_central_send_rumble(const uint8_t *data, uint16_t len)
{
    static int64_t next_fail_log_us;

    if (!data || len == 0) {
        return ESP_ERR_INVALID_ARG;
    }

    ble_state_lock();
    bool ready = s_connected && s_rumble_val_handle != 0;
    uint16_t conn_handle = s_conn_handle;
    uint16_t val_handle = s_rumble_val_handle;
    bool no_rsp = s_rumble_write_no_rsp;
    ble_state_unlock();
    if (!ready) {
        return ESP_ERR_INVALID_STATE;
    }
    if (os_msys_count() - os_msys_num_free() > BLE_RUMBLE_MAX_BUSY_BUFS) {
        return ESP_ERR_NO_MEM;
    }

    /* Input parsing needs the state lock, so it must not be held here: the write
     * can wait for the controller and the log below waits for the UART. */
    int rc = no_rsp ?
        ble_gattc_write_no_rsp_flat(conn_handle, val_handle, data, len) :
        ble_gattc_write_flat(conn_handle, val_handle, data, len, NULL, NULL);
    if (rc != 0) {
        int64_t now_us = esp_timer_get_time();
        if (now_us >= next_fail_log_us) {
            next_fail_log_us = now_us + BLE_RUMBLE_FAIL_LOG_INTERVAL_US;
            APP_LOGW(TAG, "BLE rumble write failed handle=0x%04x rc=%d", val_handle, rc);
        }
        return ESP_FAIL;
    }
    return ESP_OK;
}

const char *ble_central_state_string(void)
{
    ble_state_lock();
    switch (s_state) {
    case BLE_STATE_IDLE:
        ble_state_unlock();
        return "idle";
    case BLE_STATE_SCANNING:
        ble_state_unlock();
        return "scanning";
    case BLE_STATE_CONNECTING:
        ble_state_unlock();
        return "connecting";
    case BLE_STATE_CONNECTED:
        ble_state_unlock();
        return "connected";
    default:
        ble_state_unlock();
        return "unknown";
    }
}
