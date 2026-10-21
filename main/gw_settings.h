#pragma once

#include "esp_err.h"
#include <stdbool.h>
#include <stddef.h>

#ifdef __cplusplus
extern "C" {
#endif

// User-editable gateway settings kept in NVS (the web UI's settings page
// writes them). A setting that was never saved falls back to its Kconfig
// default; one that was saved as an empty string stays empty.

#define GW_SETTINGS_NTP_COUNT 3
#define GW_SETTINGS_STR_MAX   64  // including the NUL

// NTP server name for slot idx (0..GW_SETTINGS_NTP_COUNT-1). Empty = slot unused.
void gw_settings_get_ntp(int idx, char *buf, size_t buf_size);
esp_err_t gw_settings_set_ntp(int idx, const char *name);

// POSIX TZ string (e.g. "CET-1CEST,M3.5.0,M10.5.0/3"). Empty is treated as UTC.
void gw_settings_get_tz(char *buf, size_t buf_size);
esp_err_t gw_settings_set_tz(const char *tz);

// Whether, after a boot, the gateway should set CLCode01's clock and switch it
// to Zigbee mode if it finds CLCode01 freshly restarted. Default: true.
bool gw_settings_get_autostart(void);
esp_err_t gw_settings_set_autostart(bool on);

#ifdef __cplusplus
}
#endif
