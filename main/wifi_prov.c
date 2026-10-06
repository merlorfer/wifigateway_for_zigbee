#include "wifi_prov.h"
#include "oled_display.h"
#include "gw_identity.h"
#include "sdkconfig.h"

#include "esp_wifi.h"
#include "esp_event.h"
#include "esp_log.h"
#include "esp_http_server.h"
#include "esp_netif.h"
#include "nvs.h"
#include "nvs_flash.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "freertos/event_groups.h"

#include <string.h>
#include <stdlib.h>
#include <stdio.h>
#include <ctype.h>

static const char *TAG = "WIFI_PROV";

#define NVS_NS      "gwwifi"
#define NVS_KEY_SSID "ssid"
#define NVS_KEY_PASS "pass"

#define STA_CONNECTED_BIT BIT0
#define STA_FAILED_BIT     BIT1

static EventGroupHandle_t s_wifi_event_group;
static int s_retry_count;
#define STA_MAX_RETRY 5

static const char *SETUP_PAGE_FMT =
    "<!DOCTYPE html><html><head><meta charset='utf-8'>"
    "<meta name='viewport' content='width=device-width,initial-scale=1'>"
    "<title>WiFi Gateway setup</title>"
    "<style>body{font-family:sans-serif;max-width:400px;margin:40px auto;padding:0 16px}"
    "input{width:100%%;box-sizing:border-box;padding:8px;margin:6px 0 16px;font-size:1rem}"
    "button{width:100%%;padding:10px;font-size:1rem}</style></head><body>"
    "<h2>WiFi Gateway setup</h2>"
    "<p>Enter the home WiFi network this gateway should join.</p>"
    "<form method='POST' action='/save'>"
    "<label>Gateway name</label>"
    "<input name='name' maxlength='%d' value=\"%s\" placeholder='e.g. Workshop Gateway'>"
    "<label>SSID</label><input name='ssid' required maxlength='32'>"
    "<label>Password</label><input name='pass' type='password' maxlength='64'>"
    "<button type='submit'>Save &amp; reboot</button>"
    "</form></body></html>";

// Minimal HTML-attribute escaping for the identity name, which the user
// themselves set (via this same form or the main web UI) — defensive
// rather than a real trust boundary, but cheap enough to just do.
static void html_escape_attr(const char *src, char *dst, size_t dst_size)
{
    size_t di = 0;
    for (; *src && di + 6 < dst_size; src++) {
        switch (*src) {
            case '&':  di += (size_t)snprintf(dst + di, dst_size - di, "&amp;");  break;
            case '"':  di += (size_t)snprintf(dst + di, dst_size - di, "&quot;"); break;
            case '<':  di += (size_t)snprintf(dst + di, dst_size - di, "&lt;");   break;
            case '>':  di += (size_t)snprintf(dst + di, dst_size - di, "&gt;");   break;
            default:   dst[di++] = *src; break;
        }
    }
    dst[di] = '\0';
}

static void urldecode(char *dst, const char *src)
{
    while (*src) {
        if (*src == '%' && isxdigit((unsigned char)src[1]) && isxdigit((unsigned char)src[2])) {
            char hex[3] = { src[1], src[2], 0 };
            *dst++ = (char)strtol(hex, NULL, 16);
            src += 3;
        } else if (*src == '+') {
            *dst++ = ' ';
            src++;
        } else {
            *dst++ = *src++;
        }
    }
    *dst = '\0';
}

static void restart_task(void *arg)
{
    vTaskDelay(pdMS_TO_TICKS(1500));
    esp_restart();
}

static esp_err_t setup_get_handler(httpd_req_t *req)
{
    char name[GW_IDENTITY_MAX_LEN + 1];
    gw_identity_get(name, sizeof(name));
    char name_esc[GW_IDENTITY_MAX_LEN * 6 + 1];
    html_escape_attr(name, name_esc, sizeof(name_esc));

    char page[1024];
    snprintf(page, sizeof(page), SETUP_PAGE_FMT, GW_IDENTITY_MAX_LEN, name_esc);

    httpd_resp_set_type(req, "text/html");
    httpd_resp_sendstr(req, page);
    return ESP_OK;
}

// Context for probe_event_handler, passed through esp_event_handler_instance_register's
// arg parameter rather than module-level statics, since this runs from a
// different call site (the /save handler, while still in AP mode) than
// wifi_event_handler/try_connect_sta's normal boot-time STA connect below.
typedef struct {
    EventGroupHandle_t event_group;
    int retry_count;
    char ip_str[16];
} probe_ctx_t;

static void probe_event_handler(void *arg, esp_event_base_t base, int32_t id, void *data)
{
    probe_ctx_t *ctx = (probe_ctx_t *)arg;
    if (base == WIFI_EVENT && id == WIFI_EVENT_STA_DISCONNECTED) {
        if (ctx->retry_count < STA_MAX_RETRY) {
            ctx->retry_count++;
            esp_wifi_connect();
        } else {
            xEventGroupSetBits(ctx->event_group, STA_FAILED_BIT);
        }
    } else if (base == IP_EVENT && id == IP_EVENT_STA_GOT_IP) {
        ip_event_got_ip_t *event = (ip_event_got_ip_t *)data;
        esp_ip4addr_ntoa(&event->ip_info.ip, ctx->ip_str, sizeof(ctx->ip_str));
        xEventGroupSetBits(ctx->event_group, STA_CONNECTED_BIT);
    }
}

// Tries the given credentials over STA while the setup AP is still running
// (WIFI_MODE_APSTA), so the /save response page can show the real IP address
// before the device reboots into STA-only mode — rather than the user having
// to guess it or go find the OLED. Blocks the HTTP handler for up to
// GW_STA_CONNECT_TIMEOUT_SEC; harmless since nothing else needs the AP's
// single httpd worker during setup.
static bool probe_sta_while_ap(const char *ssid, const char *pass, char *ip_out, size_t ip_out_len)
{
    esp_netif_create_default_wifi_sta();
    if (esp_wifi_set_mode(WIFI_MODE_APSTA) != ESP_OK) {
        return false;
    }

    probe_ctx_t ctx = { .event_group = xEventGroupCreate() };

    esp_event_handler_instance_t wifi_handler, ip_handler;
    esp_event_handler_instance_register(WIFI_EVENT, WIFI_EVENT_STA_DISCONNECTED, &probe_event_handler, &ctx, &wifi_handler);
    esp_event_handler_instance_register(IP_EVENT, IP_EVENT_STA_GOT_IP, &probe_event_handler, &ctx, &ip_handler);

    wifi_config_t sta_cfg = { 0 };
    strncpy((char *)sta_cfg.sta.ssid, ssid, sizeof(sta_cfg.sta.ssid) - 1);
    strncpy((char *)sta_cfg.sta.password, pass, sizeof(sta_cfg.sta.password) - 1);
    sta_cfg.sta.threshold.authmode = pass[0] ? WIFI_AUTH_WPA2_PSK : WIFI_AUTH_OPEN;
    esp_wifi_set_config(WIFI_IF_STA, &sta_cfg);
    esp_wifi_connect();

    ESP_LOGI(TAG, "Probing SSID '%s' while setup AP is up (timeout %ds)...", ssid, CONFIG_GW_STA_CONNECT_TIMEOUT_SEC);
    EventBits_t bits = xEventGroupWaitBits(ctx.event_group,
                                            STA_CONNECTED_BIT | STA_FAILED_BIT,
                                            pdFALSE, pdFALSE,
                                            pdMS_TO_TICKS(CONFIG_GW_STA_CONNECT_TIMEOUT_SEC * 1000));

    esp_event_handler_instance_unregister(WIFI_EVENT, WIFI_EVENT_STA_DISCONNECTED, wifi_handler);
    esp_event_handler_instance_unregister(IP_EVENT, IP_EVENT_STA_GOT_IP, ip_handler);
    vEventGroupDelete(ctx.event_group);

    if (bits & STA_CONNECTED_BIT) {
        strncpy(ip_out, ctx.ip_str, ip_out_len - 1);
        ip_out[ip_out_len - 1] = '\0';
        return true;
    }
    return false;
}

static esp_err_t setup_save_handler(httpd_req_t *req)
{
    // Worst-case percent-encoding is 3x the field's own maxlength; sized
    // for name(32)+ssid(32)+pass(64) plus field names/separators.
    char buf[512];
    int total = req->content_len < (int)sizeof(buf) - 1 ? req->content_len : (int)sizeof(buf) - 1;
    int received = 0;
    while (received < total) {
        int r = httpd_req_recv(req, buf + received, total - received);
        if (r <= 0) {
            httpd_resp_send_500(req);
            return ESP_FAIL;
        }
        received += r;
    }
    buf[received] = '\0';

    char ssid_raw[64] = {0}, pass_raw[128] = {0}, name_raw[96] = {0};
    char ssid[33] = {0}, pass[65] = {0}, name[GW_IDENTITY_MAX_LEN * 3 + 1] = {0};
    httpd_query_key_value(buf, "ssid", ssid_raw, sizeof(ssid_raw));
    httpd_query_key_value(buf, "pass", pass_raw, sizeof(pass_raw));
    httpd_query_key_value(buf, "name", name_raw, sizeof(name_raw));
    urldecode(ssid, ssid_raw);
    urldecode(pass, pass_raw);
    urldecode(name, name_raw);

    if (ssid[0] == '\0') {
        httpd_resp_send_err(req, HTTPD_400_BAD_REQUEST, "Missing SSID");
        return ESP_FAIL;
    }

    nvs_handle_t h;
    esp_err_t err = nvs_open(NVS_NS, NVS_READWRITE, &h);
    if (err == ESP_OK) {
        nvs_set_str(h, NVS_KEY_SSID, ssid);
        nvs_set_str(h, NVS_KEY_PASS, pass);
        nvs_commit(h);
        nvs_close(h);
    }
    if (name[0] != '\0') {
        gw_identity_set(name); // truncates to GW_IDENTITY_MAX_LEN itself
    }

    char ip_str[16] = {0};
    bool got_ip = probe_sta_while_ap(ssid, pass, ip_str, sizeof(ip_str));

    httpd_resp_set_type(req, "text/html");
    if (got_ip) {
        char page[640];
        snprintf(page, sizeof(page),
            "<!DOCTYPE html><html><body><p>Saved and connected successfully.</p>"
            "<p>New address: <a href=\"http://%s\">http://%s</a></p>"
            "<p>The device is rebooting into that mode now &mdash; this address "
            "should stay the same afterwards, but check the OLED display to "
            "confirm.</p></body></html>",
            ip_str, ip_str);
        httpd_resp_sendstr(req, page);
    } else {
        httpd_resp_sendstr(req,
            "<!DOCTYPE html><html><body><p>Saved, but could not connect to that "
            "network (wrong password?). The device will reboot and try again; "
            "if it still can't connect, it will fall back to this setup page.</p>"
            "</body></html>");
    }

    xTaskCreate(restart_task, "wifi_restart", 2048, NULL, 5, NULL);
    return ESP_OK;
}

static void start_setup_ap(void)
{
    esp_netif_create_default_wifi_ap();

    wifi_init_config_t init_cfg = WIFI_INIT_CONFIG_DEFAULT();
    ESP_ERROR_CHECK(esp_wifi_init(&init_cfg));

    wifi_config_t ap_cfg = {
        .ap = {
            .ssid_len = 0,
            .channel = 1,
            .authmode = WIFI_AUTH_OPEN,
            .max_connection = 4,
        },
    };
    strncpy((char *)ap_cfg.ap.ssid, CONFIG_GW_AP_SSID, sizeof(ap_cfg.ap.ssid) - 1);

    ESP_ERROR_CHECK(esp_wifi_set_mode(WIFI_MODE_AP));
    ESP_ERROR_CHECK(esp_wifi_set_config(WIFI_IF_AP, &ap_cfg));
    ESP_ERROR_CHECK(esp_wifi_start());

    ESP_LOGI(TAG, "Setup AP started: SSID='%s' (open), IP 192.168.4.1", CONFIG_GW_AP_SSID);
    oled_display_show("Setup mode", CONFIG_GW_AP_SSID);

    httpd_config_t http_cfg = HTTPD_DEFAULT_CONFIG();
    httpd_handle_t server = NULL;
    ESP_ERROR_CHECK(httpd_start(&server, &http_cfg));

    httpd_uri_t root_uri = { .uri = "/", .method = HTTP_GET, .handler = setup_get_handler };
    httpd_register_uri_handler(server, &root_uri);
    httpd_uri_t save_uri = { .uri = "/save", .method = HTTP_POST, .handler = setup_save_handler };
    httpd_register_uri_handler(server, &save_uri);

    // Nothing else for the gateway to do until the user submits credentials
    // and the device reboots.
    for (;;) {
        vTaskDelay(pdMS_TO_TICKS(1000));
    }
}

static void wifi_event_handler(void *arg, esp_event_base_t base, int32_t id, void *data)
{
    if (base == WIFI_EVENT && id == WIFI_EVENT_STA_START) {
        esp_wifi_connect();
    } else if (base == WIFI_EVENT && id == WIFI_EVENT_STA_DISCONNECTED) {
        if (s_retry_count < STA_MAX_RETRY) {
            esp_wifi_connect();
            s_retry_count++;
        } else {
            xEventGroupSetBits(s_wifi_event_group, STA_FAILED_BIT);
        }
    } else if (base == IP_EVENT && id == IP_EVENT_STA_GOT_IP) {
        s_retry_count = 0;
        ip_event_got_ip_t *event = (ip_event_got_ip_t *)data;
        char ip_str[16];
        esp_ip4addr_ntoa(&event->ip_info.ip, ip_str, sizeof(ip_str));
        oled_display_show("WiFi Gateway", ip_str);
        xEventGroupSetBits(s_wifi_event_group, STA_CONNECTED_BIT);
    }
}

static bool try_connect_sta(const char *ssid, const char *pass)
{
    s_wifi_event_group = xEventGroupCreate();

    esp_netif_create_default_wifi_sta();

    wifi_init_config_t init_cfg = WIFI_INIT_CONFIG_DEFAULT();
    ESP_ERROR_CHECK(esp_wifi_init(&init_cfg));

    esp_event_handler_instance_t wifi_handler, ip_handler;
    esp_event_handler_instance_register(WIFI_EVENT, ESP_EVENT_ANY_ID, &wifi_event_handler, NULL, &wifi_handler);
    esp_event_handler_instance_register(IP_EVENT, IP_EVENT_STA_GOT_IP, &wifi_event_handler, NULL, &ip_handler);

    wifi_config_t sta_cfg = { 0 };
    strncpy((char *)sta_cfg.sta.ssid, ssid, sizeof(sta_cfg.sta.ssid) - 1);
    strncpy((char *)sta_cfg.sta.password, pass, sizeof(sta_cfg.sta.password) - 1);
    sta_cfg.sta.threshold.authmode = pass[0] ? WIFI_AUTH_WPA2_PSK : WIFI_AUTH_OPEN;

    ESP_ERROR_CHECK(esp_wifi_set_mode(WIFI_MODE_STA));
    ESP_ERROR_CHECK(esp_wifi_set_config(WIFI_IF_STA, &sta_cfg));
    ESP_ERROR_CHECK(esp_wifi_start());

    ESP_LOGI(TAG, "Connecting to SSID '%s' (timeout %ds)...", ssid, CONFIG_GW_STA_CONNECT_TIMEOUT_SEC);

    EventBits_t bits = xEventGroupWaitBits(s_wifi_event_group,
                                            STA_CONNECTED_BIT | STA_FAILED_BIT,
                                            pdFALSE, pdFALSE,
                                            pdMS_TO_TICKS(CONFIG_GW_STA_CONNECT_TIMEOUT_SEC * 1000));

    esp_event_handler_instance_unregister(WIFI_EVENT, ESP_EVENT_ANY_ID, wifi_handler);
    esp_event_handler_instance_unregister(IP_EVENT, IP_EVENT_STA_GOT_IP, ip_handler);

    if (bits & STA_CONNECTED_BIT) {
        ESP_LOGI(TAG, "STA connected");
        return true;
    }

    ESP_LOGW(TAG, "STA connect failed/timed out, falling back to setup AP");
    esp_wifi_stop();
    esp_wifi_deinit();
    return false;
}

esp_err_t wifi_prov_run(void)
{
    char ssid[33] = {0}, pass[65] = {0};
    bool have_creds = false;

    nvs_handle_t h;
    if (nvs_open(NVS_NS, NVS_READONLY, &h) == ESP_OK) {
        size_t ssid_len = sizeof(ssid);
        size_t pass_len = sizeof(pass);
        if (nvs_get_str(h, NVS_KEY_SSID, ssid, &ssid_len) == ESP_OK && ssid[0] != '\0') {
            nvs_get_str(h, NVS_KEY_PASS, pass, &pass_len);
            have_creds = true;
        }
        nvs_close(h);
    }

    if (have_creds && try_connect_sta(ssid, pass)) {
        return ESP_OK;
    }

    start_setup_ap(); // never returns
    return ESP_FAIL;
}
