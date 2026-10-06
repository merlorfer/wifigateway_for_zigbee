#pragma once

#include "esp_err.h"
#include <stddef.h>

#ifdef __cplusplus
extern "C" {
#endif

// Size of the ring buffer uart_manager_get_live_log() reads from. Exposed so
// callers (e.g. the HTTP handler serving it) can size their read buffer
// exactly instead of guessing.
#define UART_MANAGER_LOG_RING_SIZE 8192

// Installs the UART driver on the CLCode01 link and starts the reader task
// that splits incoming lines into command responses (">>>" prefix) and log
// lines (everything else, i.e. CLCode01's own ESP_LOG output).
esp_err_t uart_manager_init(void);

// Sends a raw JSON command line (no trailing newline) to CLCode01 and waits
// up to timeout_ms for the matching ">>>" response line.
//
// On ESP_OK, *out_response is a malloc'd, NUL-terminated JSON string (the
// response body with the ">>>" prefix stripped) that the caller must free().
// Only one command may be in flight at a time; concurrent callers block on
// an internal mutex.
esp_err_t uart_manager_send_command(const char *cmd_json, size_t len,
                                     char **out_response, int timeout_ms);

// Copies the buffered CLCode01 log lines (newline-separated, oldest first)
// into buf. Always NUL-terminates. Returns the number of bytes written,
// excluding the NUL terminator.
size_t uart_manager_get_live_log(char *buf, size_t buf_size);

#ifdef __cplusplus
}
#endif
