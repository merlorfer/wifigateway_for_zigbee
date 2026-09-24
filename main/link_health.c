#include "link_health.h"
#include "uart_manager.h"
#include "oled_display.h"

#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

#include <string.h>
#include <stdlib.h>

static const char *TAG = "LINK_HEALTH";

#define CHECK_TIMEOUT_MS  1000
#define RETRY_INTERVAL_MS 1000

static volatile bool s_ok = false;

bool link_health_is_ok(void)
{
    return s_ok;
}

static void link_health_task(void *arg)
{
    static const char cmd[] = "{\"cmd\":\"get_status\",\"params\":null}";

    ESP_LOGI(TAG, "Waiting for CLCode01 to answer over UART (wiring check)...");

    for (;;) {
        char *response = NULL;
        esp_err_t ret = uart_manager_send_command(cmd, strlen(cmd), &response, CHECK_TIMEOUT_MS);
        if (ret == ESP_OK && response) {
            free(response);
            s_ok = true;
            ESP_LOGI(TAG, "CLCode01 link OK");
            oled_display_set_link_status(true);
            vTaskDelete(NULL);
            return;
        }
        vTaskDelay(pdMS_TO_TICKS(RETRY_INTERVAL_MS));
    }
}

esp_err_t link_health_start(void)
{
    oled_display_set_link_status(false);

    BaseType_t res = xTaskCreate(link_health_task, "link_health", 3072, NULL, 3, NULL);
    if (res != pdPASS) {
        ESP_LOGE(TAG, "Failed to create link_health task");
        return ESP_FAIL;
    }
    return ESP_OK;
}
