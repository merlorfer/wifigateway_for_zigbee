#pragma once

#include "esp_err.h"
#include <stdbool.h>

#ifdef __cplusplus
extern "C" {
#endif

// Starts a background task that retries a lightweight command against
// CLCode01 every couple of seconds until the first successful response,
// then stops — this is wiring/bring-up verification, not ongoing runtime
// monitoring. Once the link has been seen working, a later break is only
// caught by a reboot (which re-arms verification from scratch).
esp_err_t link_health_start(void);

// True once the first successful CLCode01 response has been seen since
// boot. Stays true afterward.
bool link_health_is_ok(void);

#ifdef __cplusplus
}
#endif
