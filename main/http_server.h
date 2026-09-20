#pragma once

#include "esp_err.h"

#ifdef __cplusplus
extern "C" {
#endif

// Mounts SPIFFS, starts the HTTP server, and registers the /api/* proxy
// handlers (forwarded to CLCode01 over UART) plus the static web UI file
// server. Call only after WiFi STA is up.
esp_err_t http_server_start(void);

#ifdef __cplusplus
}
#endif
