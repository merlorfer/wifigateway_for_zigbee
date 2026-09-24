#pragma once

#include "esp_err.h"

#ifdef __cplusplus
extern "C" {
#endif

// Starts a task that polls the configured button GPIO (default: the
// ESP32-C3 SuperMini's BOOT button, active-low) and toggles the OLED
// display power on each press. No-op that returns ESP_OK immediately when
// CONFIG_GW_OLED_ENABLED is off.
esp_err_t oled_button_start(void);

#ifdef __cplusplus
}
#endif
