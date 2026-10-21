#include "wifi_prov.h"
#include "oled_display.h"
#include "gw_identity.h"
#include "sdkconfig.h"

#include "esp_wifi.h"
#include "esp_wifi_default.h"
#include "esp_event.h"
#include "esp_log.h"
#include "esp_http_server.h"
#include "esp_netif.h"
#include "esp_timer.h"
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

// ============================================================================
// Setup mode (the GW_Setup soft-AP)
//
// State shared by the HTTP handlers, the Wi-Fi event handlers and the
// saved-network retry task.
// ============================================================================

typedef enum { PROV_IDLE, PROV_CONNECTING, PROV_CONNECTED, PROV_FAILED } prov_state_t;
typedef enum { OWNER_NONE, OWNER_SAVE, OWNER_RETRY } attempt_owner_t;

static volatile prov_state_t s_prov_state = PROV_IDLE;
static volatile attempt_owner_t s_attempt_owner = OWNER_NONE;
static char s_prov_ip[16];
static int s_prov_retry;

// Credentials already saved in NVS (loaded by wifi_prov_run). The retry task
// keeps trying these while the setup AP is up.
static char s_saved_ssid[33];
static char s_saved_pass[65];
static bool s_have_saved;

// Credentials submitted through /save. They are only written to NVS once
// they have been shown to work, so a typo can't overwrite a working
// configuration (the saved network keeps being retried in the meantime).
static char s_pending_ssid[33];
static char s_pending_pass[65];
static volatile bool s_pending_valid;

// Last sign of a person at the setup AP: a station joining or leaving, or a
// request to the setup page. Pauses the saved-network retries.
static volatile int64_t s_last_activity_us;
static volatile bool s_client_joined;

#define POST_CONNECT_RESTART_MS 30000 // after /save: leave time for the page to show the IP
#define RETRY_RESTART_MS        2000  // after a successful saved-network retry: nobody is watching

static void touch_activity(void)
{
    s_last_activity_us = esp_timer_get_time();
}

static void save_credentials(const char *ssid, const char *pass)
{
    nvs_handle_t h;
    if (nvs_open(NVS_NS, NVS_READWRITE, &h) == ESP_OK) {
        nvs_set_str(h, NVS_KEY_SSID, ssid);
        nvs_set_str(h, NVS_KEY_PASS, pass);
        nvs_commit(h);
        nvs_close(h);
    }
}

// Runs once a setup-mode connection attempt has succeeded: commits freshly
// submitted credentials (not before, see s_pending_*), waits so the setup
// page has time to show the address, then reboots into normal STA-only mode
// so the regular boot path (time sync, CLCode01 sync, ...) runs in one place.
static void finish_task(void *arg)
{
    uint32_t delay_ms = (uint32_t)(uintptr_t)arg;
    if (s_pending_valid) {
        save_credentials(s_pending_ssid, s_pending_pass);
        s_pending_valid = false;
        ESP_LOGI(TAG, "Setup: new network credentials saved");
    }
    vTaskDelay(pdMS_TO_TICKS(delay_ms));
    esp_restart();
}

static void prov_event_handler(void *arg, esp_event_base_t base, int32_t id, void *data)
{
    if (s_prov_state != PROV_CONNECTING) {
        return;
    }
    if (base == WIFI_EVENT && id == WIFI_EVENT_STA_DISCONNECTED) {
        if (s_prov_retry < STA_MAX_RETRY) {
            s_prov_retry++;
            esp_wifi_connect();
        } else {
            s_prov_state = PROV_FAILED;
            if (s_attempt_owner == OWNER_SAVE) {
                s_pending_valid = false; // keep whatever was saved before
            }
            ESP_LOGW(TAG, "Setup: could not connect to the network");
        }
    } else if (base == IP_EVENT && id == IP_EVENT_STA_GOT_IP) {
        ip_event_got_ip_t *event = (ip_event_got_ip_t *)data;
        esp_ip4addr_ntoa(&event->ip_info.ip, s_prov_ip, sizeof(s_prov_ip));
        s_prov_state = PROV_CONNECTED;
        uint32_t delay_ms = (s_attempt_owner == OWNER_SAVE) ? POST_CONNECT_RESTART_MS : RETRY_RESTART_MS;
        ESP_LOGI(TAG, "Setup: connected, IP %s - rebooting into STA mode in %u s",
                 s_prov_ip, (unsigned)(delay_ms / 1000));
        oled_display_show("WiFi Gateway", s_prov_ip);
        xTaskCreate(finish_task, "prov_finish", 3072, (void *)(uintptr_t)delay_ms, 5, NULL);
    }
}

// Starts a background STA attempt while the setup AP stays up. start_setup_ap()
// already brought the radio up in APSTA mode with both netifs in place, so
// this only has to configure and start the STA side.
static void start_sta_attempt(const char *ssid, const char *pass, attempt_owner_t owner)
{
    s_prov_retry = 0;
    s_prov_ip[0] = '\0';
    s_attempt_owner = owner;
    s_prov_state = PROV_CONNECTING;

    wifi_config_t sta_cfg = { 0 };
    strncpy((char *)sta_cfg.sta.ssid, ssid, sizeof(sta_cfg.sta.ssid) - 1);
    strncpy((char *)sta_cfg.sta.password, pass, sizeof(sta_cfg.sta.password) - 1);
    sta_cfg.sta.threshold.authmode = pass[0] ? WIFI_AUTH_WPA2_PSK : WIFI_AUTH_OPEN;
    esp_err_t e1 = esp_wifi_set_config(WIFI_IF_STA, &sta_cfg);
    esp_wifi_disconnect(); // harmless if idle; stops a previous attempt
    esp_err_t e2 = esp_wifi_connect();
    ESP_LOGI(TAG, "Setup: trying SSID '%s' while the setup AP stays up (set_config=%s, connect=%s)",
             ssid, esp_err_to_name(e1), esp_err_to_name(e2));
    if (e1 != ESP_OK || e2 != ESP_OK) {
        s_prov_state = PROV_FAILED;
        if (owner == OWNER_SAVE) {
            s_pending_valid = false;
        }
    }
}

static esp_err_t setup_get_handler(httpd_req_t *req)
{
    touch_activity();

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

static esp_err_t setup_status_handler(httpd_req_t *req)
{
    touch_activity();

    const char *state = "idle";
    switch (s_prov_state) {
        case PROV_CONNECTING: state = "connecting"; break;
        case PROV_CONNECTED:  state = "connected";  break;
        case PROV_FAILED:     state = "failed";     break;
        default: break;
    }
    char json[96];
    snprintf(json, sizeof(json), "{\"state\":\"%s\",\"ip\":\"%s\"}", state, s_prov_ip);
    httpd_resp_set_type(req, "application/json");
    httpd_resp_sendstr(req, json);
    return ESP_OK;
}

// /save responds immediately and the page polls /status. Not a blocking
// request/response: the soft-AP has to follow the STA onto the router's
// channel once it associates, which drops the phone's link to GW_Setup for a
// few seconds, so a single response held open across that would be lost.
static const char *SETUP_RESULT_PAGE =
    "<!DOCTYPE html><html><head><meta charset='utf-8'>"
    "<meta name='viewport' content='width=device-width,initial-scale=1'>"
    "<title>WiFi Gateway setup</title>"
    "<style>body{font-family:sans-serif;max-width:400px;margin:40px auto;padding:0 16px}</style>"
    "</head><body><h2>WiFi Gateway setup</h2>"
    "<p id='s'>Connecting to the network&hellip;</p>"
    "<script>"
    "var fails=0,el=document.getElementById('s');"
    "function poll(){fetch('/status').then(function(r){return r.json();}).then(function(d){"
    "fails=0;"
    "if(d.state==='connected'){el.innerHTML='Connected, settings saved. New address: <a href=\"http://'+d.ip+'\">http://'+d.ip+'</a>"
    "<br><br>The device reboots into that mode in about 30 seconds. This address should stay the same "
    "afterwards, but check the OLED display to confirm.';return;}"
    "if(d.state==='failed'){el.innerHTML='Could not connect (wrong password?). Nothing was changed - any "
    "previously saved network is kept. <a href=\"/\">Try again</a>';return;}"
    "setTimeout(poll,1500);"
    "}).catch(function(){"
    "if(++fails>20){el.textContent='Lost contact with the device. It most likely joined the network and is "
    "rebooting - check the OLED display for its address.';return;}"
    "setTimeout(poll,1500);});}"
    "poll();"
    "</script></body></html>";

static esp_err_t setup_save_handler(httpd_req_t *req)
{
    touch_activity();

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

    if (name[0] != '\0') {
        gw_identity_set(name); // truncates to GW_IDENTITY_MAX_LEN itself
    }

    ESP_LOGI(TAG, "Setup: /save received (ssid='%s', name='%s')", ssid, name);

    // The credentials are only committed to NVS once the connection works
    // (finish_task), so keep them in RAM until then.
    strncpy(s_pending_ssid, ssid, sizeof(s_pending_ssid) - 1);
    s_pending_ssid[sizeof(s_pending_ssid) - 1] = '\0';
    strncpy(s_pending_pass, pass, sizeof(s_pending_pass) - 1);
    s_pending_pass[sizeof(s_pending_pass) - 1] = '\0';
    s_pending_valid = true;

    // Respond first, then connect: the AP is about to move channels, which
    // would otherwise cut this very response off mid-flight.
    httpd_resp_set_type(req, "text/html");
    httpd_resp_sendstr(req, SETUP_RESULT_PAGE);

    start_sta_attempt(ssid, pass, OWNER_SAVE);
    return ESP_OK;
}

static int ap_client_count(void)
{
    wifi_sta_list_t list;
    if (esp_wifi_ap_get_sta_list(&list) != ESP_OK) {
        return 0;
    }
    return list.num;
}

static void ap_event_handler(void *arg, esp_event_base_t base, int32_t id, void *data)
{
    touch_activity();
    if (id == WIFI_EVENT_AP_STACONNECTED) {
        s_client_joined = true;
    }
}

// Retries are paused while somebody is on the AP, but only for as long as
// there was a recent sign of life from them (see s_last_activity_us), so a
// phone that auto-joined the open network and sits there can't block the
// recovery forever.
static bool retries_paused(void)
{
    if (ap_client_count() == 0) {
        return false;
    }
    int64_t idle_us = esp_timer_get_time() - s_last_activity_us;
    return idle_us < (int64_t)CONFIG_GW_SETUP_CLIENT_PAUSE_MIN * 60 * 1000000;
}

// With saved credentials, a failed boot-time connect (typically a router that
// is still starting after a power cut) must not leave the device stuck in
// setup mode. While the setup AP is up this keeps retrying the saved
// network, but steps aside whenever someone is using the AP — they may be
// moving the gateway to a different network.
static void retry_task(void *arg)
{
    const int64_t interval_us = (int64_t)CONFIG_GW_SETUP_RETRY_INTERVAL_SEC * 1000000;
    const int64_t attempt_us = (int64_t)CONFIG_GW_SETUP_RETRY_ATTEMPT_SEC * 1000000;
    int64_t next_us = esp_timer_get_time() + interval_us;

    for (;;) {
        vTaskDelay(pdMS_TO_TICKS(500));

        if (s_prov_state == PROV_CONNECTING || s_prov_state == PROV_CONNECTED) {
            continue; // a /save attempt is running, or we are about to reboot
        }
        if (retries_paused()) {
            next_us = esp_timer_get_time() + interval_us; // a full interval after they leave
            continue;
        }
        if (esp_timer_get_time() < next_us) {
            continue;
        }

        ESP_LOGI(TAG, "Setup: retrying saved network '%s'", s_saved_ssid);
        oled_display_show("Router keresese", s_saved_ssid);
        s_client_joined = false;
        start_sta_attempt(s_saved_ssid, s_saved_pass, OWNER_RETRY);

        int64_t deadline = esp_timer_get_time() + attempt_us;
        while (esp_timer_get_time() < deadline && s_prov_state == PROV_CONNECTING && !s_client_joined) {
            vTaskDelay(pdMS_TO_TICKS(250));
        }

        if (s_prov_state == PROV_CONNECTED) {
            continue; // finish_task reboots shortly
        }
        // Failed, timed out, or someone joined mid-attempt (the attempt makes
        // the AP hop channels, which would disturb them). Stop scanning.
        if (s_attempt_owner == OWNER_RETRY) {
            s_prov_state = PROV_IDLE;
            s_attempt_owner = OWNER_NONE;
            esp_wifi_disconnect();
            ESP_LOGI(TAG, "Setup: saved network not reachable%s",
                     s_client_joined ? " (client joined, pausing)" : ", will retry");
        }
        oled_display_show("Setup mode", CONFIG_GW_AP_SSID);
        next_us = esp_timer_get_time() + interval_us;
    }
}

static void start_setup_ap(void)
{
    esp_netif_create_default_wifi_ap();
    // The STA netif is created up front as well, and the radio runs in APSTA
    // mode from the start, so /save only has to configure and start the STA
    // side — no netif creation or mode switch under connected clients. (If
    // try_connect_sta() ran earlier in this boot it destroyed its own STA
    // netif on failure, so this is a fresh one either way.)
    if (esp_netif_get_handle_from_ifkey("WIFI_STA_DEF") == NULL) {
        esp_netif_create_default_wifi_sta();
    }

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

    ESP_ERROR_CHECK(esp_wifi_set_mode(WIFI_MODE_APSTA));
    ESP_ERROR_CHECK(esp_wifi_set_config(WIFI_IF_AP, &ap_cfg));
    // 20 MHz instead of the default 40: the laptop joining GW_Setup was
    // dropping and rejoining every few seconds ("bgn, 40U" joins), which
    // is a common symptom of ESP32 soft-APs with 40 MHz enabled.
    ESP_ERROR_CHECK(esp_wifi_set_bandwidth(WIFI_IF_AP, WIFI_BW_HT20));
    ESP_ERROR_CHECK(esp_wifi_start());

    ESP_LOGI(TAG, "Setup AP started: SSID='%s' (open), IP 192.168.4.1", CONFIG_GW_AP_SSID);
    oled_display_show("Setup mode", CONFIG_GW_AP_SSID);

    ESP_ERROR_CHECK(esp_event_handler_register(WIFI_EVENT, WIFI_EVENT_STA_DISCONNECTED, &prov_event_handler, NULL));
    ESP_ERROR_CHECK(esp_event_handler_register(IP_EVENT, IP_EVENT_STA_GOT_IP, &prov_event_handler, NULL));
    ESP_ERROR_CHECK(esp_event_handler_register(WIFI_EVENT, WIFI_EVENT_AP_STACONNECTED, &ap_event_handler, NULL));
    ESP_ERROR_CHECK(esp_event_handler_register(WIFI_EVENT, WIFI_EVENT_AP_STADISCONNECTED, &ap_event_handler, NULL));
    touch_activity();

    httpd_config_t http_cfg = HTTPD_DEFAULT_CONFIG();
    http_cfg.stack_size = 6144; // the default 4096 is tight for the /save handler's form buffers
    httpd_handle_t server = NULL;
    ESP_ERROR_CHECK(httpd_start(&server, &http_cfg));

    httpd_uri_t root_uri = { .uri = "/", .method = HTTP_GET, .handler = setup_get_handler };
    httpd_register_uri_handler(server, &root_uri);
    httpd_uri_t save_uri = { .uri = "/save", .method = HTTP_POST, .handler = setup_save_handler };
    httpd_register_uri_handler(server, &save_uri);
    httpd_uri_t status_uri = { .uri = "/status", .method = HTTP_GET, .handler = setup_status_handler };
    httpd_register_uri_handler(server, &status_uri);

    if (s_have_saved) {
        xTaskCreate(retry_task, "setup_retry", 4096, NULL, 4, NULL);
        ESP_LOGI(TAG, "Setup: saved network '%s' will be retried every %d s while nobody is using the AP",
                 s_saved_ssid, CONFIG_GW_SETUP_RETRY_INTERVAL_SEC);
    }

    // Nothing else for the main task to do: the HTTP handlers and the retry
    // task drive everything from here, and a success reboots the device.
    for (;;) {
        vTaskDelay(pdMS_TO_TICKS(1000));
    }
}

// ============================================================================
// Normal operation: STA-only with the saved credentials
// ============================================================================

// Set once the first connection succeeds. Before that, try_connect_sta()'s
// own timeout decides when to give up and fall back to the setup AP; after
// it, this handler stays registered for the life of the device and is the
// only thing that brings the link back up when it drops.
static volatile bool s_ever_connected = false;

static void wifi_event_handler(void *arg, esp_event_base_t base, int32_t id, void *data)
{
    if (base == WIFI_EVENT && id == WIFI_EVENT_STA_START) {
        esp_wifi_connect();
    } else if (base == WIFI_EVENT && id == WIFI_EVENT_STA_DISCONNECTED) {
        if (s_ever_connected) {
            wifi_event_sta_disconnected_t *ev = (wifi_event_sta_disconnected_t *)data;
            ESP_LOGW(TAG, "STA disconnected (reason %d), reconnecting...", ev ? ev->reason : -1);
            oled_display_show("WiFi Gateway", "Reconnecting...");
        }
        // A flaky router can fail several attempts in a row, so don't count
        // retries here; the connect timeout in try_connect_sta() is the limit.
        esp_wifi_connect();
    } else if (base == IP_EVENT && id == IP_EVENT_STA_GOT_IP) {
        s_retry_count = 0;
        s_ever_connected = true;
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

    if (bits & STA_CONNECTED_BIT) {
        // Handlers deliberately stay registered: they handle reconnects.
        ESP_LOGI(TAG, "STA connected");
        return true;
    }

    esp_event_handler_instance_unregister(WIFI_EVENT, ESP_EVENT_ANY_ID, wifi_handler);
    esp_event_handler_instance_unregister(IP_EVENT, IP_EVENT_STA_GOT_IP, ip_handler);

    ESP_LOGW(TAG, "STA connect failed/timed out, falling back to setup AP");
    esp_wifi_stop();
    esp_wifi_deinit();
    // Tear the STA netif down with the driver, so the setup flow can create a
    // fresh one for its own connection attempt instead of colliding with this one.
    esp_netif_t *sta_netif = esp_netif_get_handle_from_ifkey("WIFI_STA_DEF");
    if (sta_netif) {
        esp_netif_destroy_default_wifi(sta_netif);
    }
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

    if (have_creds) {
        strncpy(s_saved_ssid, ssid, sizeof(s_saved_ssid) - 1);
        strncpy(s_saved_pass, pass, sizeof(s_saved_pass) - 1);
        s_have_saved = true;
    }

    if (have_creds && try_connect_sta(ssid, pass)) {
        return ESP_OK;
    }

    start_setup_ap(); // never returns
    return ESP_FAIL;
}
