#include "gw_identity.h"

#include "nvs.h"
#include "esp_wifi.h"
#include "esp_log.h"

#include <string.h>
#include <stdio.h>

static const char *TAG = "GW_IDENTITY";

#define NVS_NS       "gwid"
#define NVS_KEY_NAME "name"

static void default_name(char *buf, size_t buf_size)
{
    uint8_t mac[6] = { 0 };
    esp_wifi_get_mac(WIFI_IF_STA, mac);
    snprintf(buf, buf_size, "GW-%02X%02X", mac[4], mac[5]);
}

void gw_identity_get(char *buf, size_t buf_size)
{
    if (buf_size == 0) {
        return;
    }

    nvs_handle_t h;
    if (nvs_open(NVS_NS, NVS_READONLY, &h) == ESP_OK) {
        size_t len = buf_size;
        esp_err_t err = nvs_get_str(h, NVS_KEY_NAME, buf, &len);
        nvs_close(h);
        if (err == ESP_OK && buf[0] != '\0') {
            return;
        }
    }

    default_name(buf, buf_size);
}

esp_err_t gw_identity_set(const char *name)
{
    char trimmed[GW_IDENTITY_MAX_LEN + 1];
    strncpy(trimmed, name, GW_IDENTITY_MAX_LEN);
    trimmed[GW_IDENTITY_MAX_LEN] = '\0';

    nvs_handle_t h;
    esp_err_t err = nvs_open(NVS_NS, NVS_READWRITE, &h);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "nvs_open failed: %s", esp_err_to_name(err));
        return err;
    }
    err = nvs_set_str(h, NVS_KEY_NAME, trimmed);
    if (err == ESP_OK) {
        err = nvs_commit(h);
    }
    nvs_close(h);
    return err;
}
