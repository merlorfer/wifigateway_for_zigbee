#include "uart_manager.h"
#include "wifi_prov.h"
#include "http_server.h"
#include "oled_display.h"
#include "oled_button.h"
#include "link_health.h"
#include "time_sync.h"
#include "clcode_sync.h"

#include "nvs_flash.h"
#include "esp_netif.h"
#include "esp_event.h"
#include "esp_log.h"

static const char *TAG = "MAIN";

void app_main(void)
{
    esp_err_t ret = nvs_flash_init();
    if (ret == ESP_ERR_NVS_NO_FREE_PAGES || ret == ESP_ERR_NVS_NEW_VERSION_FOUND) {
        ESP_ERROR_CHECK(nvs_flash_erase());
        ret = nvs_flash_init();
    }
    ESP_ERROR_CHECK(ret);

    ESP_ERROR_CHECK(esp_netif_init());
    ESP_ERROR_CHECK(esp_event_loop_create_default());

    // Start listening on the CLCode01 link first, so log lines aren't lost
    // while WiFi comes up (or while sitting in the setup AP).
    ESP_ERROR_CHECK(uart_manager_init());

    // Optional (CONFIG_GW_OLED_ENABLED) status display. A wiring/hardware
    // problem here must never take down the actual gateway, so only log it.
    if (oled_display_init() != ESP_OK) {
        ESP_LOGW(TAG, "OLED display init failed, continuing without it");
    }
    oled_display_show("WiFi Gateway", "Starting...");
    oled_button_start();

    // Wiring/bring-up check: retries until CLCode01 answers once, then
    // stops (not a runtime monitor — see main/link_health.c).
    link_health_start();

    // Blocks forever in AP setup mode (device reboots once credentials are
    // submitted); only returns once STA is actually connected.
    ESP_ERROR_CHECK(wifi_prov_run());

    // Network time (SNTP + timezone), then the one-shot boot-time check of
    // CLCode01: if it restarted too, give it the time and switch it to
    // Zigbee mode (waits for network time without giving up).
    time_sync_start();
    ESP_ERROR_CHECK(http_server_start());
    clcode_sync_start();

    ESP_LOGI(TAG, "WiFi Gateway ready");
}
