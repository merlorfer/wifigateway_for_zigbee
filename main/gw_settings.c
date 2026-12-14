#include "gw_settings.h"
#include "sdkconfig.h"

#include "nvs.h"
#include "esp_log.h"

#include <string.h>
#include <stdio.h>

static const char *TAG = "GW_SETTINGS";

#define NVS_NS "gwset"

// GPIOs that are free to use on each chip: flash, native USB and strapping
// pins are already left out. Console and OLED pins depend on the build and
// are filtered in pin_reserved().
static const int s_uart_pin_candidates[] = {
#if CONFIG_IDF_TARGET_ESP32C3
    0, 1, 3, 4, 5, 6, 7, 10, 20, 21
#elif CONFIG_IDF_TARGET_ESP32C6
    0, 1, 2, 3, 6, 7, 10, 11, 16, 17, 18, 19, 20, 21, 22, 23
#elif CONFIG_IDF_TARGET_ESP32
    4, 13, 14, 16, 17, 18, 19, 21, 22, 23, 25, 26, 27, 32, 33
#else
    CONFIG_GW_UART_TX_GPIO, CONFIG_GW_UART_RX_GPIO
#endif
};

static bool pin_reserved(int pin)
{
#if CONFIG_ESP_CONSOLE_UART_DEFAULT && CONFIG_IDF_TARGET_ESP32C3
    if (pin == 20 || pin == 21) {
        return true;
    }
#elif CONFIG_ESP_CONSOLE_UART_DEFAULT && CONFIG_IDF_TARGET_ESP32C6
    if (pin == 16 || pin == 17) {
        return true;
    }
#elif CONFIG_ESP_CONSOLE_UART_CUSTOM
    if (pin == CONFIG_ESP_CONSOLE_UART_TX_GPIO || pin == CONFIG_ESP_CONSOLE_UART_RX_GPIO) {
        return true;
    }
#endif
#if CONFIG_GW_OLED_ENABLED
    if (pin == CONFIG_GW_OLED_SDA_GPIO || pin == CONFIG_GW_OLED_SCL_GPIO ||
        pin == CONFIG_GW_OLED_BUTTON_GPIO) {
        return true;
    }
#endif
    return false;
}

static bool pin_allowed(int pin)
{
    // Whoever built the firmware chose the defaults deliberately (classic
    // ESP32 defaults to the console pins, for instance).
    if (pin == CONFIG_GW_UART_TX_GPIO || pin == CONFIG_GW_UART_RX_GPIO) {
        return true;
    }
    if (pin_reserved(pin)) {
        return false;
    }
    for (size_t i = 0; i < sizeof(s_uart_pin_candidates) / sizeof(s_uart_pin_candidates[0]); i++) {
        if (s_uart_pin_candidates[i] == pin) {
            return true;
        }
    }
    return false;
}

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

int gw_settings_uart_pin_list(int *pins, int max)
{
    int n = 0;
    for (int pin = 0; pin < 64 && n < max; pin++) {
        if (pin_allowed(pin)) {
            pins[n++] = pin;
        }
    }
    return n;
}

bool gw_settings_uart_pins_valid(int tx, int rx)
{
    return tx != rx && pin_allowed(tx) && pin_allowed(rx);
}

void gw_settings_get_uart_pins(int *tx, int *rx)
{
    *tx = CONFIG_GW_UART_TX_GPIO;
    *rx = CONFIG_GW_UART_RX_GPIO;

    nvs_handle_t h;
    if (nvs_open(NVS_NS, NVS_READONLY, &h) != ESP_OK) {
        return;
    }
    uint8_t saved_tx = 0, saved_rx = 0;
    bool found = nvs_get_u8(h, "uart_tx", &saved_tx) == ESP_OK &&
                 nvs_get_u8(h, "uart_rx", &saved_rx) == ESP_OK;
    nvs_close(h);
    if (!found) {
        return;
    }
    if (!gw_settings_uart_pins_valid(saved_tx, saved_rx)) {
        // E.g. the firmware was rebuilt with the OLED on those pins.
        ESP_LOGW(TAG, "Saved UART pins TX=%d RX=%d not usable, using the defaults",
                 saved_tx, saved_rx);
        return;
    }
    *tx = saved_tx;
    *rx = saved_rx;
}

esp_err_t gw_settings_set_uart_pins(int tx, int rx)
{
    if (!gw_settings_uart_pins_valid(tx, rx)) {
        return ESP_ERR_INVALID_ARG;
    }
    nvs_handle_t h;
    esp_err_t err = nvs_open(NVS_NS, NVS_READWRITE, &h);
    if (err != ESP_OK) {
        return err;
    }
    if (tx == CONFIG_GW_UART_TX_GPIO && rx == CONFIG_GW_UART_RX_GPIO) {
        nvs_erase_key(h, "uart_tx"); // "not found" is fine
        nvs_erase_key(h, "uart_rx");
    } else {
        err = nvs_set_u8(h, "uart_tx", (uint8_t)tx);
        if (err == ESP_OK) {
            err = nvs_set_u8(h, "uart_rx", (uint8_t)rx);
        }
    }
    if (err == ESP_OK) {
        err = nvs_commit(h);
    }
    nvs_close(h);
    return err;
}
