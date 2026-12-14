#include "http_server.h"
#include "uart_manager.h"
#include "link_health.h"
#include "oled_display.h"
#include "gw_identity.h"
#include "gw_settings.h"
#include "time_sync.h"
#include "clcode_sync.h"
#include "common.h"

#include "esp_http_server.h"
#include "esp_spiffs.h"
#include "esp_log.h"
#include "esp_system.h"
#include "esp_timer.h"
#include "cJSON.h"

#include <string.h>
#include <stdlib.h>
#include <stdio.h>

static const char *TAG = "HTTP_SERVER";

// ============================================================================
// Small helpers shared by every proxy handler
// ============================================================================

// Reads the whole request body (up to max_len). *out_buf is NULL (with
// ESP_OK) for an empty body. Caller frees a non-NULL *out_buf.
static esp_err_t read_body(httpd_req_t *req, char **out_buf, size_t max_len)
{
    *out_buf = NULL;
    size_t total = req->content_len;
    if (total == 0) {
        return ESP_OK;
    }
    if (total > max_len) {
        return ESP_ERR_INVALID_SIZE;
    }
    char *buf = malloc(total + 1);
    if (!buf) {
        return ESP_ERR_NO_MEM;
    }
    size_t received = 0;
    while (received < total) {
        int r = httpd_req_recv(req, buf + received, total - received);
        if (r <= 0) {
            free(buf);
            return ESP_FAIL;
        }
        received += (size_t)r;
    }
    buf[total] = '\0';
    *out_buf = buf;
    return ESP_OK;
}

// Builds {"cmd":cmd,"params":params-or-null} and returns the malloc'd,
// unformatted JSON line (no trailing newline). Takes ownership of params.
static char *build_cmd_line(const char *cmd, cJSON *params)
{
    cJSON *root = cJSON_CreateObject();
    cJSON_AddStringToObject(root, "cmd", cmd);
    if (params) {
        cJSON_AddItemToObject(root, "params", params);
    } else {
        cJSON_AddNullToObject(root, "params");
    }
    char *s = cJSON_PrintUnformatted(root);
    cJSON_Delete(root);
    return s;
}

// Sends cmd_line over UART and relays CLCode01's JSON response verbatim as
// the HTTP response. Frees cmd_line. If tolerant_timeout is set (reboot /
// factory-reset, where CLCode01 may reset before it can answer), a timeout
// is reported to the browser as success instead of an error.
static esp_err_t send_uart_response_as_http(httpd_req_t *req, char *cmd_line, bool tolerant_timeout)
{
    char *response = NULL;
    esp_err_t ret = uart_manager_send_command(cmd_line, strlen(cmd_line), &response, GW_CMD_TIMEOUT_MS);
    free(cmd_line);

    if (ret == ESP_ERR_TIMEOUT) {
        httpd_resp_set_type(req, "application/json");
        if (tolerant_timeout) {
            httpd_resp_sendstr(req,
                "{\"success\":true,\"status\":\"ok\",\"message\":\"No response (device likely resetting)\"}");
        } else {
            httpd_resp_set_status(req, "504 Gateway Timeout");
            httpd_resp_sendstr(req,
                "{\"status\":\"error\",\"success\":false,\"message\":\"Timeout waiting for CLCode01 response\"}");
        }
        return ESP_OK;
    }
    if (ret != ESP_OK || !response) {
        httpd_resp_send_err(req, HTTPD_500_INTERNAL_SERVER_ERROR, "UART link error");
        return ESP_FAIL;
    }

    httpd_resp_set_type(req, "application/json");
    httpd_resp_sendstr(req, response);
    free(response);
    return ESP_OK;
}

// ============================================================================
// Generic table-driven routes: HTTP body (if any) forwarded as-is as
// "params", CLCode01's response forwarded as-is as the HTTP body. This is
// correct for every endpoint whose serial (ble_handlers.c) response shape
// was written to mirror the HTTP one field-for-field.
// ============================================================================

typedef struct {
    const char *cmd;
    bool body_as_params;
    bool tolerant_timeout;
} route_ctx_t;

static esp_err_t generic_proxy_handler(httpd_req_t *req)
{
    const route_ctx_t *ctx = (const route_ctx_t *)req->user_ctx;
    cJSON *params = NULL;

    if (ctx->body_as_params) {
        char *body = NULL;
        esp_err_t rr = read_body(req, &body, 8192);
        if (rr == ESP_ERR_INVALID_SIZE) {
            httpd_resp_send_err(req, HTTPD_400_BAD_REQUEST, "Body too large");
            return ESP_FAIL;
        }
        if (rr != ESP_OK) {
            httpd_resp_send_500(req);
            return ESP_FAIL;
        }
        if (body) {
            params = cJSON_Parse(body);
            free(body);
            if (!params) {
                httpd_resp_send_err(req, HTTPD_400_BAD_REQUEST, "Invalid JSON body");
                return ESP_FAIL;
            }
        }
    }

    char *cmd_line = build_cmd_line(ctx->cmd, params);
    return send_uart_response_as_http(req, cmd_line, ctx->tolerant_timeout);
}

typedef struct {
    const char *uri;
    httpd_method_t method;
    route_ctx_t ctx;
} simple_route_t;

// clang-format off
static const simple_route_t k_routes[] = {
    { "/api/status",             HTTP_GET,  { "get_status",          false, false } },
    { "/api/zigbee/permit-join", HTTP_POST, { "permit_join",         true,  false } },
    { "/api/devices",            HTTP_GET,  { "get_devices",         false, false } },
    { "/api/config",             HTTP_GET,  { "get_global_settings", false, false } },
    { "/api/config",             HTTP_POST, { "set_global_settings", true,  false } },
    { "/api/rules",              HTTP_GET,  { "get_rules",           false, false } },
    { "/api/rules/timers",       HTTP_GET,  { "get_rules_timers",    false, false } },
    { "/api/rules/var",          HTTP_POST, { "set_rules_var",       true,  false } },
    { "/api/rules/varconfig",    HTTP_POST, { "set_rules_varconfig", true,  false } },
    { "/api/rules/reset",        HTTP_POST, { "reset_rules",         true,  false } },
    { "/api/rules/exec",         HTTP_POST, { "exec_rules_cmd",      true,  false } },
    { "/api/reboot",             HTTP_POST, { "reboot",              false, true  } },
    { "/api/factory-reset",      HTTP_POST, { "factory_reset",       false, true  } },
    // CLCode01 no longer runs its own WiFi once bridged through this gateway;
    // "shutdown wifi, go to Zigbee mode" now maps to the serial switch_mode
    // command, the closest equivalent.
    { "/api/wifi/shutdown",      HTTP_POST, { "switch_mode",         false, false } },
};
// clang-format on
#define K_ROUTES_COUNT (sizeof(k_routes) / sizeof(k_routes[0]))

// ============================================================================
// POST /api/rtc/set — the web UI sends {"datetime":"YYYY-MM-DD HH:MM:SS"}
// (the shape CLCode01's own local HTTP handler used), but the serial
// set_rtc command expects separate numeric fields instead (see
// CLCode01/main/ble_handlers.c handle_set_rtc), so it needs converting
// rather than a straight passthrough — otherwise CLCode01 rejects it with
// "Invalid time parameters" since it never finds year/month/day/etc.
// ============================================================================

static esp_err_t rtc_set_post_handler(httpd_req_t *req)
{
    char *body = NULL;
    esp_err_t rr = read_body(req, &body, 256);
    if (rr != ESP_OK) {
        httpd_resp_send_err(req, HTTPD_400_BAD_REQUEST, "Body too large or unreadable");
        return ESP_FAIL;
    }
    cJSON *root = body ? cJSON_Parse(body) : NULL;
    free(body);
    cJSON *dt_item = root ? cJSON_GetObjectItem(root, "datetime") : NULL;
    if (!cJSON_IsString(dt_item)) {
        if (root) {
            cJSON_Delete(root);
        }
        httpd_resp_send_err(req, HTTPD_400_BAD_REQUEST, "Missing 'datetime' field");
        return ESP_FAIL;
    }

    int year, month, day, hour, minute, second;
    int n = sscanf(dt_item->valuestring, "%d-%d-%d %d:%d:%d",
                    &year, &month, &day, &hour, &minute, &second);
    cJSON_Delete(root);
    if (n != 6) {
        httpd_resp_send_err(req, HTTPD_400_BAD_REQUEST, "Invalid datetime format");
        return ESP_FAIL;
    }

    cJSON *params = cJSON_CreateObject();
    cJSON_AddNumberToObject(params, "year", year);
    cJSON_AddNumberToObject(params, "month", month);
    cJSON_AddNumberToObject(params, "day", day);
    cJSON_AddNumberToObject(params, "hour", hour);
    cJSON_AddNumberToObject(params, "minute", minute);
    cJSON_AddNumberToObject(params, "second", second);

    char *cmd_line = build_cmd_line("set_rtc", params);
    return send_uart_response_as_http(req, cmd_line, false);
}

// ============================================================================
// /api/devices/* — the ieee address lives in the URL, but CLCode01's serial
// commands expect it inside "params", so it has to be extracted and
// re-injected.
// ============================================================================

static bool extract_device_addr(const char *uri, const char *suffix, char *out, size_t out_size)
{
    static const char *prefix = "/api/devices/";
    size_t prefix_len = strlen(prefix);
    if (strncmp(uri, prefix, prefix_len) != 0) {
        return false;
    }
    const char *start = uri + prefix_len;
    size_t len;
    if (suffix) {
        const char *end = strstr(start, suffix);
        if (!end) {
            return false;
        }
        len = (size_t)(end - start);
    } else {
        len = strlen(start);
    }
    const char *qmark = memchr(start, '?', len);
    if (qmark) {
        len = (size_t)(qmark - start);
    }
    if (len == 0 || len >= out_size) {
        return false;
    }
    memcpy(out, start, len);
    out[len] = '\0';
    return true;
}

static esp_err_t device_config_post_handler(httpd_req_t *req)
{
    if (strcmp(req->uri, "/api/devices/virtual") == 0) {
        char *body = NULL;
        esp_err_t rr = read_body(req, &body, 4096);
        if (rr != ESP_OK && rr != ESP_ERR_INVALID_SIZE) {
            httpd_resp_send_500(req);
            return ESP_FAIL;
        }
        cJSON *params = body ? cJSON_Parse(body) : NULL;
        free(body);
        char *cmd_line = build_cmd_line("add_virtual_device", params);
        return send_uart_response_as_http(req, cmd_line, false);
    }

    char addr[24];
    if (!extract_device_addr(req->uri, "/config", addr, sizeof(addr))) {
        httpd_resp_send_err(req, HTTPD_400_BAD_REQUEST, "Invalid device URI");
        return ESP_FAIL;
    }

    char *body = NULL;
    esp_err_t rr = read_body(req, &body, 4096);
    if (rr != ESP_OK) {
        httpd_resp_send_err(req, HTTPD_400_BAD_REQUEST, "Body too large or unreadable");
        return ESP_FAIL;
    }
    cJSON *params = body ? cJSON_Parse(body) : cJSON_CreateObject();
    free(body);
    if (!params) {
        httpd_resp_send_err(req, HTTPD_400_BAD_REQUEST, "Invalid JSON body");
        return ESP_FAIL;
    }
    cJSON_DeleteItemFromObject(params, "ieee_addr");
    cJSON_AddStringToObject(params, "ieee_addr", addr);

    char *cmd_line = build_cmd_line("set_device_config", params);
    return send_uart_response_as_http(req, cmd_line, false);
}

static esp_err_t device_delete_handler(httpd_req_t *req)
{
    char addr[24];
    if (!extract_device_addr(req->uri, NULL, addr, sizeof(addr))) {
        httpd_resp_send_err(req, HTTPD_400_BAD_REQUEST, "Invalid device URI");
        return ESP_FAIL;
    }
    cJSON *params = cJSON_CreateObject();
    cJSON_AddStringToObject(params, "ieee_addr", addr);
    char *cmd_line = build_cmd_line("delete_device", params);
    return send_uart_response_as_http(req, cmd_line, false);
}

// ============================================================================
// POST /api/rules — CLCode01 allows rule text up to 4KB (rules_engine.h
// MAX_RULES_TEXT_SIZE), well past its own serial line cap (serial_cmd_task.c
// LINE_BUF_SIZE=2048). A short ruleset is sent directly as a single
// set_rules command; a longer one falls back to the same chunked
// upload_begin/upload_chunk/upload_commit protocol the BLE transport uses
// for the same reason.
// ============================================================================

#define RULES_DIRECT_LINE_BUDGET (GW_REMOTE_LINE_BUF_SIZE - 100)
#define RULES_CHUNK_SIZE 512

static esp_err_t send_simple_cmd(const char *cmd, cJSON *params, char **out_response, int timeout_ms)
{
    char *cmd_line = build_cmd_line(cmd, params);
    esp_err_t ret = uart_manager_send_command(cmd_line, strlen(cmd_line), out_response, timeout_ms);
    free(cmd_line);
    return ret;
}

// A large config import re-creates every device in NVS on the CLCode01
// side, so the commit can legitimately take longer than the default
// timeout the bigger the payload is (mirrors tools/usb_proxy/proxy.py's
// timeout_for_commit()).
static int commit_timeout_ms(size_t size_bytes)
{
    int scaled = 5000 + (int)(size_bytes / 2);
    return scaled > GW_CMD_TIMEOUT_MS ? scaled : GW_CMD_TIMEOUT_MS;
}

// Uploads text to CLCode01 via upload_begin/upload_chunk*/upload_commit
// (CLCode01/main/ble_handlers.c) instead of one command line, for payloads
// too big for the remote line buffer. On ESP_OK, *out_response is
// upload_commit's response (caller frees).
static esp_err_t upload_text_chunked(const char *target, const char *text, size_t text_len, char **out_response)
{
    *out_response = NULL;
    char *response = NULL;

    cJSON *begin_params = cJSON_CreateObject();
    cJSON_AddStringToObject(begin_params, "target", target);
    cJSON_AddNumberToObject(begin_params, "size", (double)text_len);
    esp_err_t ret = send_simple_cmd("upload_begin", begin_params, &response, GW_CMD_TIMEOUT_MS);
    if (ret != ESP_OK) {
        return ret;
    }
    free(response);
    response = NULL;

    size_t offset = 0;
    while (offset < text_len) {
        size_t chunk = text_len - offset;
        if (chunk > RULES_CHUNK_SIZE) {
            chunk = RULES_CHUNK_SIZE;
        }
        char *piece = malloc(chunk + 1);
        memcpy(piece, text + offset, chunk);
        piece[chunk] = '\0';
        cJSON *chunk_params = cJSON_CreateObject();
        cJSON_AddStringToObject(chunk_params, "data", piece);
        free(piece);

        ret = send_simple_cmd("upload_chunk", chunk_params, &response, GW_CMD_TIMEOUT_MS);
        if (ret != ESP_OK) {
            return ret;
        }
        free(response);
        response = NULL;
        offset += chunk;
    }

    ret = send_simple_cmd("upload_commit", NULL, &response, commit_timeout_ms(text_len));
    if (ret != ESP_OK) {
        return ret;
    }
    *out_response = response;
    return ESP_OK;
}

// script.js's saveRules() only checks `data.ok || data.success` for the
// success case (unlike every other call site, which also accepts
// `data.status === 'ok'`), so the serial {"status":"ok"/"error",...} shape
// needs an "ok"/"error" mirror added before it reaches the browser.
static void translate_rules_response(cJSON *resp)
{
    cJSON *status = cJSON_GetObjectItem(resp, "status");
    if (!cJSON_IsString(status)) {
        return;
    }
    bool ok = strcmp(status->valuestring, "ok") == 0;
    cJSON_AddBoolToObject(resp, "ok", ok);
    if (!ok) {
        cJSON *msg = cJSON_GetObjectItem(resp, "message");
        if (cJSON_IsString(msg)) {
            cJSON_AddStringToObject(resp, "error", msg->valuestring);
        }
    }
}

// Mirrors tools/usb_proxy/proxy.py's normalize_response(): the config-tools
// panel (gw_web/gw_config_tools.js, ported from that same tool) checks
// data.success rather than data.status.
static void add_success_mirror(cJSON *resp)
{
    cJSON *status = cJSON_GetObjectItem(resp, "status");
    if (cJSON_IsString(status)) {
        cJSON_AddBoolToObject(resp, "success", strcmp(status->valuestring, "ok") == 0);
    }
}

static esp_err_t rules_post_handler(httpd_req_t *req)
{
    char *body = NULL;
    esp_err_t rr = read_body(req, &body, 8192);
    if (rr != ESP_OK) {
        httpd_resp_send_err(req, HTTPD_400_BAD_REQUEST, "Body too large or unreadable");
        return ESP_FAIL;
    }
    cJSON *root = body ? cJSON_Parse(body) : NULL;
    free(body);
    cJSON *text_item = root ? cJSON_GetObjectItem(root, "text") : NULL;
    if (!cJSON_IsString(text_item)) {
        if (root) cJSON_Delete(root);
        httpd_resp_send_err(req, HTTPD_400_BAD_REQUEST, "Missing 'text' field");
        return ESP_FAIL;
    }
    size_t text_len = strlen(text_item->valuestring);
    char *text = malloc(text_len + 1);
    if (!text) {
        cJSON_Delete(root);
        httpd_resp_send_err(req, HTTPD_500_INTERNAL_SERVER_ERROR, "OOM");
        return ESP_FAIL;
    }
    memcpy(text, text_item->valuestring, text_len + 1);
    cJSON_Delete(root);

    cJSON *direct_params = cJSON_CreateObject();
    cJSON_AddStringToObject(direct_params, "text", text);
    char *direct_line = build_cmd_line("set_rules", direct_params);

    char *response = NULL;
    esp_err_t ret;

    if (strlen(direct_line) <= RULES_DIRECT_LINE_BUDGET) {
        ret = uart_manager_send_command(direct_line, strlen(direct_line), &response, GW_CMD_TIMEOUT_MS);
        free(direct_line);
    } else {
        free(direct_line);
        ESP_LOGI(TAG, "Rules text too large for one line (%u bytes), using chunked upload", (unsigned)text_len);
        ret = upload_text_chunked("rules", text, text_len, &response);
    }

    free(text);

    if (ret == ESP_ERR_TIMEOUT) {
        httpd_resp_set_status(req, "504 Gateway Timeout");
        httpd_resp_set_type(req, "application/json");
        httpd_resp_sendstr(req,
            "{\"status\":\"error\",\"ok\":false,\"message\":\"Timeout waiting for CLCode01\",\"error\":\"Timeout waiting for CLCode01\"}");
        return ESP_OK;
    }
    if (ret != ESP_OK || !response) {
        httpd_resp_send_err(req, HTTPD_500_INTERNAL_SERVER_ERROR, "UART link error");
        return ESP_FAIL;
    }

    cJSON *resp_json = cJSON_Parse(response);
    free(response);
    if (!resp_json) {
        httpd_resp_send_err(req, HTTPD_500_INTERNAL_SERVER_ERROR, "Malformed response from CLCode01");
        return ESP_FAIL;
    }
    translate_rules_response(resp_json);
    char *out = cJSON_PrintUnformatted(resp_json);
    cJSON_Delete(resp_json);
    httpd_resp_set_type(req, "application/json");
    httpd_resp_sendstr(req, out);
    free(out);
    return ESP_OK;
}

// ============================================================================
// GET/POST /api/gw/rules.txt, /api/gw/config.json — config backup/restore
// as downloadable/uploadable files, ported from the standalone
// tools/usb_proxy/proxy.py "Config tools" panel (which only worked when
// running that separate Python script on a PC over USB). Same underlying
// CLCode01 commands (get_rules, export_config, upload_begin/chunk/commit —
// see CLCode01/main/ble_handlers.c), just reachable over WiFi now instead
// of requiring a PC tethered by USB.
// ============================================================================

static esp_err_t gw_rules_txt_get_handler(httpd_req_t *req)
{
    char *response = NULL;
    esp_err_t ret = send_simple_cmd("get_rules", NULL, &response, GW_CMD_TIMEOUT_MS);
    if (ret != ESP_OK || !response) {
        httpd_resp_send_err(req, HTTPD_500_INTERNAL_SERVER_ERROR, "UART link error");
        return ESP_FAIL;
    }
    cJSON *resp_json = cJSON_Parse(response);
    free(response);
    cJSON *text_item = resp_json ? cJSON_GetObjectItem(resp_json, "text") : NULL;
    const char *text = cJSON_IsString(text_item) ? text_item->valuestring : "";

    httpd_resp_set_type(req, "text/plain");
    httpd_resp_set_hdr(req, "Content-Disposition", "attachment; filename=\"rules.txt\"");
    httpd_resp_sendstr(req, text);
    if (resp_json) {
        cJSON_Delete(resp_json);
    }
    return ESP_OK;
}

static esp_err_t gw_rules_txt_post_handler(httpd_req_t *req)
{
    char *body = NULL;
    esp_err_t rr = read_body(req, &body, 8192);
    if (rr != ESP_OK) {
        httpd_resp_send_err(req, HTTPD_400_BAD_REQUEST, "Body too large or unreadable");
        return ESP_FAIL;
    }
    size_t len = body ? strlen(body) : 0;
    char *response = NULL;
    esp_err_t ret = upload_text_chunked("rules", body ? body : "", len, &response);
    free(body);

    if (ret == ESP_ERR_TIMEOUT) {
        httpd_resp_set_status(req, "504 Gateway Timeout");
        httpd_resp_set_type(req, "application/json");
        httpd_resp_sendstr(req, "{\"success\":false,\"message\":\"Timeout waiting for CLCode01\"}");
        return ESP_OK;
    }
    if (ret != ESP_OK || !response) {
        httpd_resp_send_err(req, HTTPD_500_INTERNAL_SERVER_ERROR, "UART link error");
        return ESP_FAIL;
    }
    cJSON *resp_json = cJSON_Parse(response);
    free(response);
    if (!resp_json) {
        httpd_resp_send_err(req, HTTPD_500_INTERNAL_SERVER_ERROR, "Malformed response from CLCode01");
        return ESP_FAIL;
    }
    add_success_mirror(resp_json);
    char *out = cJSON_PrintUnformatted(resp_json);
    cJSON_Delete(resp_json);
    httpd_resp_set_type(req, "application/json");
    httpd_resp_sendstr(req, out);
    free(out);
    return ESP_OK;
}

static esp_err_t gw_config_json_get_handler(httpd_req_t *req)
{
    char *response = NULL;
    esp_err_t ret = send_simple_cmd("export_config", NULL, &response, GW_CMD_TIMEOUT_MS);
    if (ret != ESP_OK || !response) {
        httpd_resp_send_err(req, HTTPD_500_INTERNAL_SERVER_ERROR, "UART link error");
        return ESP_FAIL;
    }
    httpd_resp_set_type(req, "application/json");
    httpd_resp_set_hdr(req, "Content-Disposition", "attachment; filename=\"config.json\"");
    httpd_resp_sendstr(req, response);
    free(response);
    return ESP_OK;
}

static esp_err_t gw_config_json_post_handler(httpd_req_t *req)
{
    char *body = NULL;
    esp_err_t rr = read_body(req, &body, 32768);
    if (rr != ESP_OK) {
        httpd_resp_send_err(req, HTTPD_400_BAD_REQUEST, "Body too large or unreadable");
        return ESP_FAIL;
    }
    size_t len = body ? strlen(body) : 0;
    char *response = NULL;
    esp_err_t ret = upload_text_chunked("config", body ? body : "", len, &response);
    free(body);

    if (ret == ESP_ERR_TIMEOUT) {
        httpd_resp_set_status(req, "504 Gateway Timeout");
        httpd_resp_set_type(req, "application/json");
        httpd_resp_sendstr(req, "{\"success\":false,\"message\":\"Timeout waiting for CLCode01\"}");
        return ESP_OK;
    }
    if (ret != ESP_OK || !response) {
        httpd_resp_send_err(req, HTTPD_500_INTERNAL_SERVER_ERROR, "UART link error");
        return ESP_FAIL;
    }
    cJSON *resp_json = cJSON_Parse(response);
    free(response);
    if (!resp_json) {
        httpd_resp_send_err(req, HTTPD_500_INTERNAL_SERVER_ERROR, "Malformed response from CLCode01");
        return ESP_FAIL;
    }
    add_success_mirror(resp_json);
    char *out = cJSON_PrintUnformatted(resp_json);
    cJSON_Delete(resp_json);
    httpd_resp_set_type(req, "application/json");
    httpd_resp_sendstr(req, out);
    free(out);
    return ESP_OK;
}

// ============================================================================
// GET /api/logs/live — same shape as CLCode01's own get_logs_live response,
// with an optional ?lines=N query param.
// ============================================================================

static esp_err_t logs_live_get_handler(httpd_req_t *req)
{
    cJSON *params = NULL;
    size_t qlen = httpd_req_get_url_query_len(req);
    if (qlen > 0 && qlen < 64) {
        char query[64];
        if (httpd_req_get_url_query_str(req, query, sizeof(query)) == ESP_OK) {
            char val[16];
            if (httpd_query_key_value(query, "lines", val, sizeof(val)) == ESP_OK) {
                params = cJSON_CreateObject();
                cJSON_AddNumberToObject(params, "lines", atoi(val));
            }
        }
    }
    char *cmd_line = build_cmd_line("get_logs_live", params);
    return send_uart_response_as_http(req, cmd_line, false);
}

// ============================================================================
// /api/logs/history and DELETE /api/logs read/clear CLCode01's on-flash FAT
// log_store partition directly (log_manager_list_sessions / _get_session /
// _clear in CLCode01) — there is no serial command for this yet, so these
// degrade gracefully instead of erroring out the whole log history panel.
// ============================================================================

static esp_err_t logs_history_get_handler(httpd_req_t *req)
{
    httpd_resp_set_type(req, "application/json");
    httpd_resp_sendstr(req, "{\"sessions\":[]}");
    return ESP_OK;
}

static esp_err_t logs_delete_handler(httpd_req_t *req)
{
    httpd_resp_set_type(req, "application/json");
    httpd_resp_sendstr(req,
        "{\"success\":false,\"status\":\"error\","
        "\"message\":\"Log history is not available through the WiFi Gateway yet\"}");
    return ESP_OK;
}

// ============================================================================
// Static web UI, served from SPIFFS (copied from CLCode01/web at build time).
// ============================================================================

static esp_err_t mount_spiffs(void)
{
    esp_vfs_spiffs_conf_t conf = {
        .base_path = "/spiffs",
        .partition_label = "storage",
        .max_files = 6,
        .format_if_mount_failed = false,
    };
    esp_err_t ret = esp_vfs_spiffs_register(&conf);
    if (ret != ESP_OK) {
        ESP_LOGE(TAG, "SPIFFS mount failed: %s", esp_err_to_name(ret));
    }
    return ret;
}

static const char *content_type_for(const char *path)
{
    const char *ext = strrchr(path, '.');
    if (!ext) return "application/octet-stream";
    if (!strcmp(ext, ".html")) return "text/html";
    if (!strcmp(ext, ".css")) return "text/css";
    if (!strcmp(ext, ".js")) return "application/javascript";
    if (!strcmp(ext, ".json")) return "application/json";
    if (!strcmp(ext, ".png")) return "image/png";
    if (!strcmp(ext, ".ico")) return "image/x-icon";
    return "application/octet-stream";
}

static esp_err_t static_file_get_handler(httpd_req_t *req)
{
    char uri_clean[128];
    const char *q = strchr(req->uri, '?');
    size_t ulen = q ? (size_t)(q - req->uri) : strlen(req->uri);
    if (ulen >= sizeof(uri_clean)) {
        ulen = sizeof(uri_clean) - 1;
    }
    memcpy(uri_clean, req->uri, ulen);
    uri_clean[ulen] = '\0';

    char path[160];
    if (strcmp(uri_clean, "/") == 0) {
        snprintf(path, sizeof(path), "/spiffs/index.html");
    } else {
        snprintf(path, sizeof(path), "/spiffs%s", uri_clean);
    }

    FILE *f = fopen(path, "r");
    if (!f) {
        httpd_resp_send_err(req, HTTPD_404_NOT_FOUND, "File not found");
        return ESP_FAIL;
    }

    httpd_resp_set_type(req, content_type_for(path));

    // The web UI stops HTTP polling when CLCode01 reports wifi_active=false
    // (its cue that it switched into Zigbee-only mode). Once bridged through
    // this gateway CLCode01 never runs its own WiFi at all, so that signal
    // is meaningless here; __usbProxy is the flag the UI already uses for
    // exactly this "reachable over a non-WiFi transport" case.
    if (strcmp(path, "/spiffs/index.html") == 0) {
        static const char *inject =
            "<script>window.__usbProxy = true;</script>\n"
            "<script src=\"/gw_status.js\"></script>\n"
            "<script src=\"/gw_config_tools.js\"></script>\n"
            "<script src=\"/gw_serial_console.js\"></script>\n";
        httpd_resp_send_chunk(req, inject, strlen(inject));
    }

    char buf[1024];
    size_t n;
    while ((n = fread(buf, 1, sizeof(buf), f)) > 0) {
        if (httpd_resp_send_chunk(req, buf, n) != ESP_OK) {
            fclose(f);
            httpd_resp_send_chunk(req, NULL, 0);
            return ESP_FAIL;
        }
    }
    fclose(f);
    httpd_resp_send_chunk(req, NULL, 0);
    return ESP_OK;
}

// ============================================================================
// GET /api/gw/link-status — gateway-local, not proxied to CLCode01. Just
// reads the cached wiring-check result from link_health.c; never touches
// the UART itself.
// ============================================================================

static esp_err_t gw_link_status_get_handler(httpd_req_t *req)
{
    httpd_resp_set_type(req, "application/json");
    httpd_resp_sendstr(req, link_health_is_ok() ? "{\"ok\":true}" : "{\"ok\":false}");
    return ESP_OK;
}

// ============================================================================
// GET/POST /api/gw/oled — gateway-local OLED on/off toggle, mirrors the
// physical button (oled_button.c). GET reports the current state, POST
// flips it. Neither touches the UART/CLCode01.
// ============================================================================

static esp_err_t gw_oled_get_handler(httpd_req_t *req)
{
    httpd_resp_set_type(req, "application/json");
    httpd_resp_sendstr(req, oled_display_is_on() ? "{\"on\":true}" : "{\"on\":false}");
    return ESP_OK;
}

static esp_err_t gw_oled_post_handler(httpd_req_t *req)
{
    bool new_state = !oled_display_is_on();
    oled_display_set_power(new_state);
    httpd_resp_set_type(req, "application/json");
    httpd_resp_sendstr(req, new_state ? "{\"on\":true}" : "{\"on\":false}");
    return ESP_OK;
}

// ============================================================================
// GET /api/gw/serial-log — gateway-local, not proxied to CLCode01. Returns
// the gateway's own passively-captured copy of CLCode01's raw log output
// (uart_manager.c's ring buffer, filled continuously by the UART reader
// task regardless of HTTP activity). Unlike /api/logs/live (which issues a
// fresh get_logs_live command to CLCode01, capped at its own last 50-100
// lines — fine for an occasional BLE glance, lossy for a continuously
// watched console), this never touches the UART and never drops lines
// within the ring's capacity.
// ============================================================================

static esp_err_t gw_serial_log_get_handler(httpd_req_t *req)
{
    char *buf = malloc(UART_MANAGER_LOG_RING_SIZE + 1);
    if (!buf) {
        httpd_resp_send_err(req, HTTPD_500_INTERNAL_SERVER_ERROR, "OOM");
        return ESP_FAIL;
    }
    size_t len = uart_manager_get_live_log(buf, UART_MANAGER_LOG_RING_SIZE + 1);

    cJSON *root = cJSON_CreateObject();
    cJSON *arr = cJSON_CreateArray();
    char *p = buf;
    char *end = buf + len;
    while (p < end) {
        char *nl = memchr(p, '\n', (size_t)(end - p));
        size_t line_len = nl ? (size_t)(nl - p) : (size_t)(end - p);
        if (line_len > 0) {
            char saved = p[line_len];
            p[line_len] = '\0';
            cJSON_AddItemToArray(arr, cJSON_CreateString(p));
            p[line_len] = saved;
        }
        p += line_len + 1;
    }
    free(buf);

    cJSON_AddItemToObject(root, "lines", arr);
    char *out = cJSON_PrintUnformatted(root);
    cJSON_Delete(root);
    httpd_resp_set_type(req, "application/json");
    httpd_resp_sendstr(req, out);
    free(out);
    return ESP_OK;
}

// ============================================================================
// GET/POST /api/gw/identity — gateway-local, not proxied to CLCode01. A
// user-settable label (NVS-backed, gw_identity.c) so the web UI can show
// which physical gateway a given tab/window belongs to when several are
// open at once. Defaults to a MAC-derived name until explicitly set.
// ============================================================================

static esp_err_t gw_identity_get_handler(httpd_req_t *req)
{
    char name[GW_IDENTITY_MAX_LEN + 1];
    gw_identity_get(name, sizeof(name));

    cJSON *root = cJSON_CreateObject();
    cJSON_AddStringToObject(root, "name", name);
    char *out = cJSON_PrintUnformatted(root);
    cJSON_Delete(root);
    httpd_resp_set_type(req, "application/json");
    httpd_resp_sendstr(req, out);
    free(out);
    return ESP_OK;
}

static esp_err_t gw_identity_post_handler(httpd_req_t *req)
{
    char *body = NULL;
    esp_err_t rr = read_body(req, &body, 256);
    if (rr != ESP_OK) {
        httpd_resp_send_err(req, HTTPD_400_BAD_REQUEST, "Body too large or unreadable");
        return ESP_FAIL;
    }
    cJSON *root = body ? cJSON_Parse(body) : NULL;
    free(body);
    cJSON *name_item = root ? cJSON_GetObjectItem(root, "name") : NULL;
    if (!cJSON_IsString(name_item)) {
        if (root) {
            cJSON_Delete(root);
        }
        httpd_resp_send_err(req, HTTPD_400_BAD_REQUEST, "Missing 'name' field");
        return ESP_FAIL;
    }
    gw_identity_set(name_item->valuestring);
    cJSON_Delete(root);

    char name[GW_IDENTITY_MAX_LEN + 1];
    gw_identity_get(name, sizeof(name));
    cJSON *resp = cJSON_CreateObject();
    cJSON_AddStringToObject(resp, "name", name);
    char *out = cJSON_PrintUnformatted(resp);
    cJSON_Delete(resp);
    httpd_resp_set_type(req, "application/json");
    httpd_resp_sendstr(req, out);
    free(out);
    return ESP_OK;
}

// ============================================================================
// GET/POST /api/gw/settings — gateway-local settings (gw_settings.c): the
// NTP server list, the timezone, the CLCode01 auto-start switch and the UART
// pins. POST accepts any subset of the fields and answers with the resulting
// settings; changed UART pins make the gateway reboot ("restarting": true).
// The name and the OLED have their own endpoints (identity / oled above).
// ============================================================================

static void restart_timer_cb(void *arg)
{
    esp_restart();
}

// Reboot a little later, so the HTTP answer still gets out.
static void restart_soon(void)
{
    const esp_timer_create_args_t args = { .callback = restart_timer_cb, .name = "gw_restart" };
    esp_timer_handle_t timer;
    if (esp_timer_create(&args, &timer) != ESP_OK ||
        esp_timer_start_once(timer, 1500 * 1000) != ESP_OK) {
        esp_restart();
    }
}

static esp_err_t send_settings_json_ex(httpd_req_t *req, bool restarting)
{
    cJSON *root = cJSON_CreateObject();
    cJSON *ntp = cJSON_CreateArray();
    for (int i = 0; i < GW_SETTINGS_NTP_COUNT; i++) {
        char s[GW_SETTINGS_STR_MAX];
        gw_settings_get_ntp(i, s, sizeof(s));
        cJSON_AddItemToArray(ntp, cJSON_CreateString(s));
    }
    cJSON_AddItemToObject(root, "ntp", ntp);

    char tz[GW_SETTINGS_STR_MAX];
    gw_settings_get_tz(tz, sizeof(tz));
    cJSON_AddStringToObject(root, "tz", tz);
    cJSON_AddBoolToObject(root, "autostart", gw_settings_get_autostart());

    int tx, rx, pins[GW_SETTINGS_PIN_LIST_MAX];
    gw_settings_get_uart_pins(&tx, &rx);
    int count = gw_settings_uart_pin_list(pins, GW_SETTINGS_PIN_LIST_MAX);
    cJSON *uart = cJSON_AddObjectToObject(root, "uart");
    cJSON_AddNumberToObject(uart, "tx", tx);
    cJSON_AddNumberToObject(uart, "rx", rx);
    cJSON_AddNumberToObject(uart, "default_tx", CONFIG_GW_UART_TX_GPIO);
    cJSON_AddNumberToObject(uart, "default_rx", CONFIG_GW_UART_RX_GPIO);
    cJSON_AddItemToObject(uart, "pins", cJSON_CreateIntArray(pins, count));
    if (restarting) {
        cJSON_AddBoolToObject(root, "restarting", true);
    }

    char *out = cJSON_PrintUnformatted(root);
    cJSON_Delete(root);
    httpd_resp_set_type(req, "application/json");
    httpd_resp_sendstr(req, out);
    free(out);
    return ESP_OK;
}

static esp_err_t gw_settings_get_handler(httpd_req_t *req)
{
    return send_settings_json_ex(req, false);
}

static esp_err_t gw_settings_post_handler(httpd_req_t *req)
{
    char *body = NULL;
    esp_err_t rr = read_body(req, &body, 1024);
    if (rr != ESP_OK) {
        httpd_resp_send_err(req, HTTPD_400_BAD_REQUEST, "Body too large or unreadable");
        return ESP_FAIL;
    }
    cJSON *root = body ? cJSON_Parse(body) : NULL;
    free(body);
    if (!root) {
        httpd_resp_send_err(req, HTTPD_400_BAD_REQUEST, "Invalid JSON body");
        return ESP_FAIL;
    }

    // Check the pins before saving anything, so a refused request changes
    // nothing.
    int tx, rx;
    gw_settings_get_uart_pins(&tx, &rx);
    int new_tx = tx, new_rx = rx;
    cJSON *uart_tx = cJSON_GetObjectItem(root, "uart_tx");
    cJSON *uart_rx = cJSON_GetObjectItem(root, "uart_rx");
    if (cJSON_IsNumber(uart_tx)) {
        new_tx = uart_tx->valueint;
    }
    if (cJSON_IsNumber(uart_rx)) {
        new_rx = uart_rx->valueint;
    }
    bool pins_changed = new_tx != tx || new_rx != rx;
    if (pins_changed && !gw_settings_uart_pins_valid(new_tx, new_rx)) {
        cJSON_Delete(root);
        httpd_resp_send_err(req, HTTPD_400_BAD_REQUEST,
                            "TX and RX must be two different, allowed GPIOs");
        return ESP_FAIL;
    }

    bool time_changed = false;

    cJSON *ntp = cJSON_GetObjectItem(root, "ntp");
    if (cJSON_IsArray(ntp)) {
        for (int i = 0; i < GW_SETTINGS_NTP_COUNT; i++) {
            cJSON *item = cJSON_GetArrayItem(ntp, i);
            if (cJSON_IsString(item)) {
                gw_settings_set_ntp(i, item->valuestring);
                time_changed = true;
            }
        }
    }
    cJSON *tz = cJSON_GetObjectItem(root, "tz");
    if (cJSON_IsString(tz)) {
        gw_settings_set_tz(tz->valuestring);
        time_changed = true;
    }
    cJSON *autostart = cJSON_GetObjectItem(root, "autostart");
    if (cJSON_IsBool(autostart)) {
        gw_settings_set_autostart(cJSON_IsTrue(autostart));
    }
    cJSON_Delete(root);

    if (time_changed) {
        time_sync_apply_settings();
    }
    if (pins_changed && gw_settings_set_uart_pins(new_tx, new_rx) != ESP_OK) {
        httpd_resp_send_err(req, HTTPD_500_INTERNAL_SERVER_ERROR, "Could not save the UART pins");
        return ESP_FAIL;
    }
    esp_err_t sent = send_settings_json_ex(req, pins_changed);
    if (pins_changed) {
        restart_soon();
    }
    return sent;
}

// ============================================================================
// GET /api/gw/time-status — gateway-local. Whether the gateway has network
// time, what time it is (local), and where the boot-time CLCode01 start-up
// check (clcode_sync.c) stands.
// ============================================================================

static esp_err_t gw_time_status_get_handler(httpd_req_t *req)
{
    cJSON *root = cJSON_CreateObject();
    cJSON_AddBoolToObject(root, "synced", time_sync_is_synced());
    char t[24];
    if (time_sync_local_string(t, sizeof(t))) {
        cJSON_AddStringToObject(root, "local_time", t);
    } else {
        cJSON_AddNullToObject(root, "local_time");
    }
    cJSON_AddStringToObject(root, "clcode", clcode_sync_state());
    cJSON_AddBoolToObject(root, "autostart", gw_settings_get_autostart());

    char *out = cJSON_PrintUnformatted(root);
    cJSON_Delete(root);
    httpd_resp_set_type(req, "application/json");
    httpd_resp_sendstr(req, out);
    free(out);
    return ESP_OK;
}

// ============================================================================
// Startup
// ============================================================================

esp_err_t http_server_start(void)
{
    esp_err_t ret = mount_spiffs();
    if (ret != ESP_OK) {
        return ret;
    }

    httpd_config_t config = HTTPD_DEFAULT_CONFIG();
    config.uri_match_fn = httpd_uri_match_wildcard;
    config.max_uri_handlers = 44;
    config.stack_size = 8192;

    httpd_handle_t server = NULL;
    ret = httpd_start(&server, &config);
    if (ret != ESP_OK) {
        ESP_LOGE(TAG, "httpd_start failed: %s", esp_err_to_name(ret));
        return ret;
    }

    for (size_t i = 0; i < K_ROUTES_COUNT; i++) {
        httpd_uri_t uri = {
            .uri = k_routes[i].uri,
            .method = k_routes[i].method,
            .handler = generic_proxy_handler,
            .user_ctx = (void *)&k_routes[i].ctx,
        };
        httpd_register_uri_handler(server, &uri);
    }

    httpd_uri_t rules_post_uri = { .uri = "/api/rules", .method = HTTP_POST, .handler = rules_post_handler };
    httpd_register_uri_handler(server, &rules_post_uri);

    httpd_uri_t rtc_set_uri = { .uri = "/api/rtc/set", .method = HTTP_POST, .handler = rtc_set_post_handler };
    httpd_register_uri_handler(server, &rtc_set_uri);

    httpd_uri_t logs_live_uri = { .uri = "/api/logs/live", .method = HTTP_GET, .handler = logs_live_get_handler };
    httpd_register_uri_handler(server, &logs_live_uri);

    httpd_uri_t logs_history_uri = { .uri = "/api/logs/history", .method = HTTP_GET, .handler = logs_history_get_handler };
    httpd_register_uri_handler(server, &logs_history_uri);

    httpd_uri_t logs_delete_uri = { .uri = "/api/logs", .method = HTTP_DELETE, .handler = logs_delete_handler };
    httpd_register_uri_handler(server, &logs_delete_uri);

    httpd_uri_t dev_config_uri = { .uri = "/api/devices/*", .method = HTTP_POST, .handler = device_config_post_handler };
    httpd_register_uri_handler(server, &dev_config_uri);

    httpd_uri_t dev_delete_uri = { .uri = "/api/devices/*", .method = HTTP_DELETE, .handler = device_delete_handler };
    httpd_register_uri_handler(server, &dev_delete_uri);

    httpd_uri_t gw_link_status_uri = { .uri = "/api/gw/link-status", .method = HTTP_GET, .handler = gw_link_status_get_handler };
    httpd_register_uri_handler(server, &gw_link_status_uri);

    httpd_uri_t gw_oled_get_uri = { .uri = "/api/gw/oled", .method = HTTP_GET, .handler = gw_oled_get_handler };
    httpd_register_uri_handler(server, &gw_oled_get_uri);

    httpd_uri_t gw_oled_post_uri = { .uri = "/api/gw/oled", .method = HTTP_POST, .handler = gw_oled_post_handler };
    httpd_register_uri_handler(server, &gw_oled_post_uri);

    httpd_uri_t gw_serial_log_uri = { .uri = "/api/gw/serial-log", .method = HTTP_GET, .handler = gw_serial_log_get_handler };
    httpd_register_uri_handler(server, &gw_serial_log_uri);

    httpd_uri_t gw_identity_get_uri = { .uri = "/api/gw/identity", .method = HTTP_GET, .handler = gw_identity_get_handler };
    httpd_register_uri_handler(server, &gw_identity_get_uri);

    httpd_uri_t gw_identity_post_uri = { .uri = "/api/gw/identity", .method = HTTP_POST, .handler = gw_identity_post_handler };
    httpd_register_uri_handler(server, &gw_identity_post_uri);

    httpd_uri_t gw_settings_get_uri = { .uri = "/api/gw/settings", .method = HTTP_GET, .handler = gw_settings_get_handler };
    httpd_register_uri_handler(server, &gw_settings_get_uri);

    httpd_uri_t gw_settings_post_uri = { .uri = "/api/gw/settings", .method = HTTP_POST, .handler = gw_settings_post_handler };
    httpd_register_uri_handler(server, &gw_settings_post_uri);

    httpd_uri_t gw_time_status_uri = { .uri = "/api/gw/time-status", .method = HTTP_GET, .handler = gw_time_status_get_handler };
    httpd_register_uri_handler(server, &gw_time_status_uri);

    httpd_uri_t gw_rules_txt_get_uri = { .uri = "/api/gw/rules.txt", .method = HTTP_GET, .handler = gw_rules_txt_get_handler };
    httpd_register_uri_handler(server, &gw_rules_txt_get_uri);

    httpd_uri_t gw_rules_txt_post_uri = { .uri = "/api/gw/rules.txt", .method = HTTP_POST, .handler = gw_rules_txt_post_handler };
    httpd_register_uri_handler(server, &gw_rules_txt_post_uri);

    httpd_uri_t gw_config_json_get_uri = { .uri = "/api/gw/config.json", .method = HTTP_GET, .handler = gw_config_json_get_handler };
    httpd_register_uri_handler(server, &gw_config_json_get_uri);

    httpd_uri_t gw_config_json_post_uri = { .uri = "/api/gw/config.json", .method = HTTP_POST, .handler = gw_config_json_post_handler };
    httpd_register_uri_handler(server, &gw_config_json_post_uri);

    // Catch-all static file server, registered last so every /api/* route
    // above takes priority over it.
    httpd_uri_t static_uri = { .uri = "/*", .method = HTTP_GET, .handler = static_file_get_handler };
    httpd_register_uri_handler(server, &static_uri);

    ESP_LOGI(TAG, "HTTP server + CLCode01 proxy started");
    return ESP_OK;
}
