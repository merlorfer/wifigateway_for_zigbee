#include "time_sync.h"
#include "gw_settings.h"
#include "sdkconfig.h"

#include "esp_netif_sntp.h"
#include "esp_log.h"

#include <string.h>
#include <stdlib.h>
#include <stdio.h>

static const char *TAG = "TIME_SYNC";

static volatile bool s_synced = false;
static bool s_started = false;

// lwIP keeps the pointers it is handed rather than copying the names, so
// they have to outlive the esp_netif_sntp_init() call.
static char s_servers[GW_SETTINGS_NTP_COUNT][GW_SETTINGS_STR_MAX];

static void apply_timezone(void)
{
    char tz[GW_SETTINGS_STR_MAX];
    gw_settings_get_tz(tz, sizeof(tz));
    const char *effective = tz[0] ? tz : "UTC0";
    setenv("TZ", effective, 1);
    tzset();
    ESP_LOGI(TAG, "Timezone: %s", effective);
}

static void sync_cb(struct timeval *tv)
{
    (void)tv;
    s_synced = true;
    ESP_LOGI(TAG, "Time synchronised");
}

static esp_err_t sntp_begin(void)
{
    esp_sntp_config_t cfg = { 0 };
    cfg.smooth_sync = false;
    cfg.server_from_dhcp = false;
    cfg.wait_for_sync = false;
    cfg.start = true;
    cfg.sync_cb = sync_cb;
    cfg.renew_servers_after_new_IP = false;
    cfg.ip_event_to_renew = IP_EVENT_STA_GOT_IP;
    cfg.index_of_first_server = 0;

    size_t n = 0;
    for (int i = 0; i < GW_SETTINGS_NTP_COUNT; i++) {
        gw_settings_get_ntp(i, s_servers[i], sizeof(s_servers[i]));
        if (s_servers[i][0] == '\0') {
            continue;
        }
        if (n >= CONFIG_LWIP_SNTP_MAX_SERVERS) {
            ESP_LOGW(TAG, "Only %d NTP server(s) usable; '%s' ignored (raise LWIP_SNTP_MAX_SERVERS)",
                     CONFIG_LWIP_SNTP_MAX_SERVERS, s_servers[i]);
            continue;
        }
        cfg.servers[n++] = s_servers[i];
        ESP_LOGI(TAG, "NTP server %u: %s", (unsigned)n, s_servers[i]);
    }
    if (n == 0) {
        ESP_LOGW(TAG, "No NTP server configured - time will not sync");
        return ESP_ERR_INVALID_STATE;
    }
    cfg.num_of_servers = n;

    esp_err_t ret = esp_netif_sntp_init(&cfg);
    if (ret != ESP_OK) {
        ESP_LOGE(TAG, "esp_netif_sntp_init failed: %s", esp_err_to_name(ret));
    }
    return ret;
}

esp_err_t time_sync_start(void)
{
    apply_timezone();
    esp_err_t ret = sntp_begin();
    s_started = (ret == ESP_OK);
    return ret;
}

void time_sync_apply_settings(void)
{
    apply_timezone();
    if (s_started) {
        esp_netif_sntp_deinit();
        s_started = false;
    }
    // Servers may have been added to a gateway that had none; try either way.
    s_started = (sntp_begin() == ESP_OK);
}

bool time_sync_is_synced(void)
{
    return s_synced;
}

bool time_sync_get_local(struct tm *out)
{
    if (!s_synced) {
        return false;
    }
    time_t now = time(NULL);
    localtime_r(&now, out);
    return true;
}

bool time_sync_local_string(char *buf, size_t buf_size)
{
    struct tm tm;
    if (!time_sync_get_local(&tm)) {
        return false;
    }
    snprintf(buf, buf_size, "%04d-%02d-%02d %02d:%02d:%02d",
             tm.tm_year + 1900, tm.tm_mon + 1, tm.tm_mday,
             tm.tm_hour, tm.tm_min, tm.tm_sec);
    return true;
}
