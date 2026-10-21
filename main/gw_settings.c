#include "gw_settings.h"
#include "sdkconfig.h"

#include "nvs.h"
#include "esp_log.h"

#include <string.h>
#include <stdio.h>

static const char *TAG = "GW_SETTINGS";

#define NVS_NS "gwset"

static const char *ntp_default(int idx)
{
    switch (idx) {
        case 0:  return CONFIG_GW_NTP_SERVER_1;
        case 1:  return CONFIG_GW_NTP_SERVER_2;
        case 2:  return CONFIG_GW_NTP_SERVER_3;
        default: return "";
    }
}

static void get_str(const char *key, const char *def, char *buf, size_t buf_size)
{
    if (buf_size == 0) {
        return;
    }
    nvs_handle_t h;
    if (nvs_open(NVS_NS, NVS_READONLY, &h) == ESP_OK) {
        size_t len = buf_size;
        esp_err_t err = nvs_get_str(h, key, buf, &len);
        nvs_close(h);
        if (err == ESP_OK) {
            return; // saved, even if empty
        }
    }
    strncpy(buf, def, buf_size - 1);
    buf[buf_size - 1] = '\0';
}

static esp_err_t set_str(const char *key, const char *value)
{
    char trimmed[GW_SETTINGS_STR_MAX];
    // Trim leading/trailing whitespace; names and TZ strings never need it.
    while (*value == ' ' || *value == '\t') {
        value++;
    }
    strncpy(trimmed, value, sizeof(trimmed) - 1);
    trimmed[sizeof(trimmed) - 1] = '\0';
    size_t n = strlen(trimmed);
    while (n > 0 && (trimmed[n - 1] == ' ' || trimmed[n - 1] == '\t' ||
                     trimmed[n - 1] == '\r' || trimmed[n - 1] == '\n')) {
        trimmed[--n] = '\0';
    }

    nvs_handle_t h;
    esp_err_t err = nvs_open(NVS_NS, NVS_READWRITE, &h);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "nvs_open failed: %s", esp_err_to_name(err));
        return err;
    }
    err = nvs_set_str(h, key, trimmed);
    if (err == ESP_OK) {
        err = nvs_commit(h);
    }
    nvs_close(h);
    return err;
}

void gw_settings_get_ntp(int idx, char *buf, size_t buf_size)
{
    if (idx < 0 || idx >= GW_SETTINGS_NTP_COUNT) {
        if (buf_size) {
            buf[0] = '\0';
        }
        return;
    }
    char key[8];
    snprintf(key, sizeof(key), "ntp%d", idx);
    get_str(key, ntp_default(idx), buf, buf_size);
}

esp_err_t gw_settings_set_ntp(int idx, const char *name)
{
    if (idx < 0 || idx >= GW_SETTINGS_NTP_COUNT) {
        return ESP_ERR_INVALID_ARG;
    }
    char key[8];
    snprintf(key, sizeof(key), "ntp%d", idx);
    return set_str(key, name);
}

void gw_settings_get_tz(char *buf, size_t buf_size)
{
    get_str("tz", CONFIG_GW_TIMEZONE, buf, buf_size);
}

esp_err_t gw_settings_set_tz(const char *tz)
{
    return set_str("tz", tz);
}

bool gw_settings_get_autostart(void)
{
    nvs_handle_t h;
    uint8_t v = 1;
    if (nvs_open(NVS_NS, NVS_READONLY, &h) == ESP_OK) {
        nvs_get_u8(h, "autostart", &v);
        nvs_close(h);
    }
    return v != 0;
}

esp_err_t gw_settings_set_autostart(bool on)
{
    nvs_handle_t h;
    esp_err_t err = nvs_open(NVS_NS, NVS_READWRITE, &h);
    if (err != ESP_OK) {
        return err;
    }
    err = nvs_set_u8(h, "autostart", on ? 1 : 0);
    if (err == ESP_OK) {
        err = nvs_commit(h);
    }
    nvs_close(h);
    return err;
}
