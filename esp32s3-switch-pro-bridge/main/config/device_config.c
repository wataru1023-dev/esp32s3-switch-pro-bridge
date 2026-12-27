#include "device_config.h"

#include <stdatomic.h>
#include <string.h>
#include "app_log.h"
#include "esp_app_desc.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "nvs.h"

static const char *TAG = "config";
static const char *NVS_NAMESPACE = "bridge";
static const char *KEY_REPORT_RATE = "rate_hz";
static const char *KEY_RUMBLE = "rumble_pct";
static const char *KEY_RUMBLE_HIGH = "rumble_high";
static const char *KEY_BLE_AUTO = "ble_auto";
static const char *KEY_BLE_TARGET = "ble_target";

#define BLE_TARGET_MAX_LEN 40

typedef struct {
    uint16_t fallback;
    uint16_t min;
    uint16_t max;
} range_t;

static const range_t s_rate_range = {66, 20, 1000};
static const range_t s_rumble_range = {100, 10, 200};

static atomic_uint s_report_rate_hz;
static atomic_uint s_rumble_percent;
static atomic_uint s_rumble_high_percent;
static atomic_bool s_ble_autoconnect;
static char s_ble_target[BLE_TARGET_MAX_LEN];
static portMUX_TYPE s_target_lock = portMUX_INITIALIZER_UNLOCKED;
static SemaphoreHandle_t s_save_mutex;

static uint16_t clamp(uint16_t value, const range_t *range)
{
    return value < range->min ? range->min : value > range->max ? range->max : value;
}

static uint16_t load_u16(nvs_handle_t handle, const char *key, const range_t *range)
{
    uint16_t value = range->fallback;
    return nvs_get_u16(handle, key, &value) == ESP_OK ? clamp(value, range) : range->fallback;
}

static void set_ble_target(const char target[BLE_TARGET_MAX_LEN])
{
    portENTER_CRITICAL(&s_target_lock);
    memcpy(s_ble_target, target, BLE_TARGET_MAX_LEN);
    portEXIT_CRITICAL(&s_target_lock);
}

void device_config_init(void)
{
    /* Called once during startup, before BLE and console tasks are created. */
    if (!s_save_mutex) {
        s_save_mutex = xSemaphoreCreateMutex();
        ESP_ERROR_CHECK(s_save_mutex ? ESP_OK : ESP_ERR_NO_MEM);
    }

    uint16_t rate = s_rate_range.fallback;
    uint16_t rumble = s_rumble_range.fallback;
    uint16_t rumble_high = s_rumble_range.fallback;
    uint8_t autoconnect = 1;
    char target[BLE_TARGET_MAX_LEN] = {0};
    nvs_handle_t handle;
    if (nvs_open(NVS_NAMESPACE, NVS_READONLY, &handle) == ESP_OK) {
        rate = load_u16(handle, KEY_REPORT_RATE, &s_rate_range);
        rumble = load_u16(handle, KEY_RUMBLE, &s_rumble_range);
        rumble_high = load_u16(handle, KEY_RUMBLE_HIGH, &s_rumble_range);
        if (nvs_get_u8(handle, KEY_BLE_AUTO, &autoconnect) != ESP_OK) {
            autoconnect = 1;
        }
        size_t length = sizeof(target);
        if (nvs_get_str(handle, KEY_BLE_TARGET, target, &length) != ESP_OK) {
            memset(target, 0, sizeof(target));
        }
        nvs_close(handle);
    }
    atomic_store(&s_report_rate_hz, rate);
    atomic_store(&s_rumble_percent, rumble);
    atomic_store(&s_rumble_high_percent, rumble_high);
    atomic_store(&s_ble_autoconnect, autoconnect != 0);
    set_ble_target(target);
    APP_LOGI(TAG, "config loaded: rate_hz=%u rumble=%u%% high=%u%% ble_auto=%s ble_target=%s",
             (unsigned)rate, (unsigned)rumble, (unsigned)rumble_high, autoconnect ? "on" : "off",
             target[0] ? target : "<scan>");
}

/* save_begin() locks out other saves; save_end() must follow when it succeeds. */
static esp_err_t save_begin(nvs_handle_t *handle)
{
    if (!s_save_mutex || xSemaphoreTake(s_save_mutex, portMAX_DELAY) != pdTRUE) {
        return ESP_ERR_INVALID_STATE;
    }
    esp_err_t err = nvs_open(NVS_NAMESPACE, NVS_READWRITE, handle);
    if (err != ESP_OK) {
        xSemaphoreGive(s_save_mutex);
    }
    return err;
}

static esp_err_t commit(nvs_handle_t handle, esp_err_t err)
{
    if (err == ESP_OK) {
        err = nvs_commit(handle);
    }
    nvs_close(handle);
    return err;
}

static esp_err_t save_end(const char *key, esp_err_t err)
{
    xSemaphoreGive(s_save_mutex);
    if (err != ESP_OK) {
        APP_LOGW(TAG, "failed to save %s err=%d", key, (int)err);
    }
    return err;
}

static esp_err_t save_u16(const char *key, atomic_uint *setting, uint16_t value)
{
    nvs_handle_t handle;
    esp_err_t err = save_begin(&handle);
    if (err != ESP_OK) {
        return err;
    }
    err = commit(handle, nvs_set_u16(handle, key, value));
    if (err == ESP_OK) {
        atomic_store(setting, value);
    }
    return save_end(key, err);
}

uint16_t device_config_get_report_rate_hz(void)
{
    return (uint16_t)atomic_load(&s_report_rate_hz);
}

esp_err_t device_config_save_report_rate_hz(uint16_t rate_hz)
{
    return save_u16(KEY_REPORT_RATE, &s_report_rate_hz, clamp(rate_hz, &s_rate_range));
}

uint16_t device_config_get_rumble_percent(void)
{
    return (uint16_t)atomic_load(&s_rumble_percent);
}

esp_err_t device_config_save_rumble_percent(uint16_t percent)
{
    return save_u16(KEY_RUMBLE, &s_rumble_percent, clamp(percent, &s_rumble_range));
}

uint16_t device_config_get_rumble_high_percent(void)
{
    return (uint16_t)atomic_load(&s_rumble_high_percent);
}

esp_err_t device_config_save_rumble_high_percent(uint16_t percent)
{
    return save_u16(KEY_RUMBLE_HIGH, &s_rumble_high_percent, clamp(percent, &s_rumble_range));
}

bool device_config_get_ble_autoconnect(void)
{
    return atomic_load(&s_ble_autoconnect);
}

esp_err_t device_config_save_ble_autoconnect(bool enabled)
{
    nvs_handle_t handle;
    esp_err_t err = save_begin(&handle);
    if (err != ESP_OK) {
        return err;
    }
    err = commit(handle, nvs_set_u8(handle, KEY_BLE_AUTO, enabled));
    if (err == ESP_OK) {
        atomic_store(&s_ble_autoconnect, enabled);
    }
    return save_end(KEY_BLE_AUTO, err);
}

void device_config_copy_ble_target(char *out, size_t capacity)
{
    if (!out || capacity == 0) {
        return;
    }
    portENTER_CRITICAL(&s_target_lock);
    size_t length = strnlen(s_ble_target, capacity - 1);
    memcpy(out, s_ble_target, length);
    out[length] = 0;
    portEXIT_CRITICAL(&s_target_lock);
}

esp_err_t device_config_save_ble_target(const char *target)
{
    char value[BLE_TARGET_MAX_LEN] = {0};
    if (target) {
        size_t length = strnlen(target, sizeof(value));
        if (length >= sizeof(value)) {
            return ESP_ERR_INVALID_ARG;
        }
        memcpy(value, target, length);
    }

    nvs_handle_t handle;
    esp_err_t err = save_begin(&handle);
    if (err != ESP_OK) {
        return err;
    }
    if (value[0]) {
        err = nvs_set_str(handle, KEY_BLE_TARGET, value);
    } else {
        err = nvs_erase_key(handle, KEY_BLE_TARGET);
        err = err == ESP_ERR_NVS_NOT_FOUND ? ESP_OK : err;
    }
    err = commit(handle, err);
    if (err == ESP_OK) {
        set_ble_target(value);
    }
    return save_end(KEY_BLE_TARGET, err);
}

const char *device_config_get_version(void)
{
    return esp_app_get_description()->version;
}
