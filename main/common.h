#pragma once

// Shared constants for the WiFi Gateway <-> CLCode01 link.

// Matches CLCode01's serial_cmd_task.c LINE_BUF_SIZE (2048). A command line
// sent to CLCode01 must fit under this after JSON-escaping, or CLCode01's
// line accumulator will silently truncate it. http_server.c keeps a safety
// margin below this and falls back to the upload_begin/chunk/commit protocol
// for large payloads (see handle_upload_* in CLCode01/main/ble_handlers.c).
#define GW_REMOTE_LINE_BUF_SIZE 2048

// Response prefix CLCode01 writes before a command's JSON reply.
#define GW_RESPONSE_PREFIX ">>>"
#define GW_RESPONSE_PREFIX_LEN 3

// Default timeout for a single UART command/response round trip.
#define GW_CMD_TIMEOUT_MS 5000
