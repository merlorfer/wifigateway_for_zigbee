#pragma once

#include "esp_err.h"
#include <stddef.h>

#ifdef __cplusplus
extern "C" {
#endif

// Max length (not counting the NUL) of a saved identity label.
#define GW_IDENTITY_MAX_LEN 32

// Copies the gateway's user-configurable identity label into buf (always
// NUL-terminated). If never set, returns a default derived from the
// device's own STA MAC address (e.g. "GW-A1B2") so it's never empty —
// callers (e.g. the web UI title) don't need their own fallback.
void gw_identity_get(char *buf, size_t buf_size);

// Saves a new identity label to NVS, truncated to GW_IDENTITY_MAX_LEN
// characters if longer.
esp_err_t gw_identity_set(const char *name);

#ifdef __cplusplus
}
#endif
