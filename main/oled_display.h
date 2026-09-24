#pragma once

#include "esp_err.h"
#include <stdbool.h>

#ifdef __cplusplus
extern "C" {
#endif

// Initializes the optional onboard SSD1306 OLED status display (0.42",
// 72x40, I2C). No-op that returns ESP_OK immediately when
// CONFIG_GW_OLED_ENABLED is off, so callers never need #ifdef.
esp_err_t oled_display_init(void);

// Clears the screen and draws up to two short text lines, preserving
// whatever oled_display_set_link_status() last set. No-op if the display
// is disabled or failed to initialize. Long lines wrap onto further pages
// rather than clipping.
void oled_display_show(const char *line1, const char *line2);

// Updates the bottom line with the CLCode01 UART link status ("UART OK" /
// "UART..."). Survives subsequent oled_display_show() calls. No-op if the
// display is disabled or failed to initialize.
void oled_display_set_link_status(bool ok);

// Turns the physical panel on/off (SSD1306 display on/off command) without
// touching the framebuffer contents or the I2C connection — whatever was
// last drawn reappears when turned back on. No-op if the display is
// disabled or failed to initialize.
void oled_display_set_power(bool on);

// Current power state, true by default once the display initializes.
bool oled_display_is_on(void);

#ifdef __cplusplus
}
#endif
