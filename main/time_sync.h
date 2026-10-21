#pragma once

#include "esp_err.h"
#include <stdbool.h>
#include <stddef.h>
#include <time.h>

#ifdef __cplusplus
extern "C" {
#endif

// Applies the configured timezone and starts SNTP with the configured server
// list (gw_settings). Call once the STA interface has an IP. lwIP then
// re-syncs on its own periodically; if the servers are unreachable (typical
// right after a power cut, when the router is up but the internet isn't yet)
// it simply keeps trying, there is no give-up.
esp_err_t time_sync_start(void);

// Re-reads the server list and timezone from gw_settings and applies them.
// Safe to call after the user edited them; does nothing before time_sync_start().
void time_sync_apply_settings(void);

// True once at least one SNTP sync has succeeded since boot.
bool time_sync_is_synced(void);

// Current local time (timezone applied). Returns false if not synced yet.
bool time_sync_get_local(struct tm *out);

// "YYYY-MM-DD HH:MM:SS" in local time; returns false if not synced yet.
bool time_sync_local_string(char *buf, size_t buf_size);

#ifdef __cplusplus
}
#endif
