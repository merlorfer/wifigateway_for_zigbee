#pragma once

#include "esp_err.h"

#ifdef __cplusplus
extern "C" {
#endif

// Tries to join the WiFi credentials saved in NVS.
//
// - No saved credentials, or the STA connection doesn't come up within
//   CONFIG_GW_STA_CONNECT_TIMEOUT_SEC seconds: starts the "GW_Setup" AP +
//   captive setup page and blocks forever. The device reboots once new
//   credentials are submitted, so this call never returns in that case.
// - Connected: returns ESP_OK with the STA interface up.
esp_err_t wifi_prov_run(void);

#ifdef __cplusplus
}
#endif
