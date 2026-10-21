#pragma once

#include "esp_err.h"

#ifdef __cplusplus
extern "C" {
#endif

// After a boot, once the gateway has network time and the UART link to
// CLCode01 works: if CLCode01 turns out to have restarted too (its clock is
// not set — that flag lives in RAM, so any reboot clears it), set its clock
// to the local time and switch it from setup mode to Zigbee mode so its
// automation resumes. If CLCode01 kept running (only the gateway restarted)
// it is left completely alone.
//
// Waits for network time without any give-up: with no internet there is no
// clock to give it, and CLCode01 simply stays in setup mode until someone
// sets it up by hand. This is a one-shot boot-time action, not monitoring: a
// CLCode01 that crashes later is deliberately not picked up again.
//
// Can be turned off with gw_settings_set_autostart(false) (e.g. when someone
// is configuring CLCode01 directly); the setting is honoured live.
esp_err_t clcode_sync_start(void);

// One of: "disabled", "waiting_time", "waiting_link", "working", "started",
// "already_running", "failed".
const char *clcode_sync_state(void);

#ifdef __cplusplus
}
#endif
