#include "clcode_sync.h"
#include "gw_settings.h"
#include "time_sync.h"
#include "link_health.h"
#include "uart_manager.h"
#include "common.h"

#include "esp_log.h"
#include "cJSON.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

#include <string.h>
#include <stdlib.h>
#include <stdio.h>

static const char *TAG = "CLCODE_SYNC";

typedef enum {
    CS_DISABLED,
    CS_WAIT_TIME,
    CS_WAIT_LINK,
    CS_WORKING,
    CS_STARTED,
    CS_ALREADY_RUNNING,
    CS_FAILED,
} cs_state_t;

static volatile cs_state_t s_state = CS_WAIT_TIME;

#define CMD_GET_STATUS  "{\"cmd\":\"get_status\",\"params\":null}"
#define CMD_SWITCH_MODE "{\"cmd\":\"switch_mode\",\"params\":null}"

#define MAX_ATTEMPTS        3
#define VERIFY_SECONDS      40   // Zigbee network formation alone takes ~8 s

const char *clcode_sync_state(void)
{
    switch (s_state) {
        case CS_DISABLED:        return "disabled";
        case CS_WAIT_TIME:       return "waiting_time";
        case CS_WAIT_LINK:       return "waiting_link";
        case CS_WORKING:         return "working";
        case CS_STARTED:         return "started";
        case CS_ALREADY_RUNNING: return "already_running";
        case CS_FAILED:          return "failed";
    }
    return "unknown";
}

// Fetches CLCode01's get_status and extracts the two fields that matter.
static bool query_status(bool *rtc_initialized, bool *zigbee_active)
{
    char *resp = NULL;
    esp_err_t ret = uart_manager_send_command(CMD_GET_STATUS, strlen(CMD_GET_STATUS), &resp, GW_CMD_TIMEOUT_MS);
    if (ret != ESP_OK || !resp) {
        return false;
    }
    cJSON *root = cJSON_Parse(resp);
    free(resp);
    if (!root) {
        return false;
    }
    cJSON *rtc = cJSON_GetObjectItem(root, "rtc_initialized");
    cJSON *zb = cJSON_GetObjectItem(root, "zigbee_active");
    bool ok = cJSON_IsBool(rtc) && cJSON_IsBool(zb);
    if (ok) {
        *rtc_initialized = cJSON_IsTrue(rtc);
        *zigbee_active = cJSON_IsTrue(zb);
    }
    cJSON_Delete(root);
    return ok;
}

// CLCode01 has no timezone handling: set_rtc takes a wall-clock time and
// treats it as local, so send the local time rather than UTC.
static bool send_set_rtc(void)
{
    struct tm tm;
    if (!time_sync_get_local(&tm)) {
        return false;
    }
    char cmd[200];
    snprintf(cmd, sizeof(cmd),
             "{\"cmd\":\"set_rtc\",\"params\":{\"year\":%d,\"month\":%d,\"day\":%d,"
             "\"hour\":%d,\"minute\":%d,\"second\":%d}}",
             tm.tm_year + 1900, tm.tm_mon + 1, tm.tm_mday, tm.tm_hour, tm.tm_min, tm.tm_sec);

    char *resp = NULL;
    esp_err_t ret = uart_manager_send_command(cmd, strlen(cmd), &resp, GW_CMD_TIMEOUT_MS);
    if (ret != ESP_OK || !resp) {
        return false;
    }
    cJSON *root = cJSON_Parse(resp);
    free(resp);
    if (!root) {
        return false;
    }
    cJSON *status = cJSON_GetObjectItem(root, "status");
    bool ok = cJSON_IsString(status) && strcmp(status->valuestring, "ok") == 0;
    cJSON_Delete(root);
    if (ok) {
        ESP_LOGI(TAG, "CLCode01 clock set to %04d-%02d-%02d %02d:%02d:%02d",
                 tm.tm_year + 1900, tm.tm_mon + 1, tm.tm_mday, tm.tm_hour, tm.tm_min, tm.tm_sec);
    }
    return ok;
}

// switch_mode answers right away and does the work ~300 ms later in its own
// task, so only the round trip is checked here; the result is verified by
// asking get_status again afterwards.
static bool send_switch_mode(void)
{
    char *resp = NULL;
    esp_err_t ret = uart_manager_send_command(CMD_SWITCH_MODE, strlen(CMD_SWITCH_MODE), &resp, GW_CMD_TIMEOUT_MS);
    free(resp);
    return ret == ESP_OK;
}

static void wait_until_enabled(void)
{
    while (!gw_settings_get_autostart()) {
        s_state = CS_DISABLED;
        vTaskDelay(pdMS_TO_TICKS(2000));
    }
}

static void sync_task(void *arg)
{
    wait_until_enabled();

    s_state = CS_WAIT_TIME;
    ESP_LOGI(TAG, "Waiting for network time before touching CLCode01...");
    while (!time_sync_is_synced()) {
        vTaskDelay(pdMS_TO_TICKS(1000));
    }

    s_state = CS_WAIT_LINK;
    while (!link_health_is_ok()) {
        vTaskDelay(pdMS_TO_TICKS(1000));
    }

    // The setting can have been switched off while waiting.
    wait_until_enabled();
    s_state = CS_WORKING;

    bool we_acted = false;
    for (int attempt = 1; attempt <= MAX_ATTEMPTS; attempt++) {
        bool rtc = false, zigbee = false;
        if (!query_status(&rtc, &zigbee)) {
            ESP_LOGW(TAG, "get_status failed (attempt %d/%d)", attempt, MAX_ATTEMPTS);
            vTaskDelay(pdMS_TO_TICKS(2000));
            continue;
        }

        if (rtc && !we_acted) {
            // Clock already set: CLCode01 didn't restart, only the gateway did.
            ESP_LOGI(TAG, "CLCode01 clock is already set (zigbee_active=%d): leaving it alone", zigbee);
            s_state = CS_ALREADY_RUNNING;
            vTaskDelete(NULL);
            return;
        }

        if (!rtc) {
            ESP_LOGI(TAG, "CLCode01 restarted (clock not set): restoring clock and automation");
            if (!send_set_rtc()) {
                ESP_LOGW(TAG, "set_rtc failed (attempt %d/%d)", attempt, MAX_ATTEMPTS);
                vTaskDelay(pdMS_TO_TICKS(2000));
                continue;
            }
            we_acted = true;
        }
        if (!zigbee) {
            ESP_LOGI(TAG, "Switching CLCode01 to Zigbee mode");
            send_switch_mode();
        }

        for (int i = 0; i < VERIFY_SECONDS; i++) {
            vTaskDelay(pdMS_TO_TICKS(1000));
            if (query_status(&rtc, &zigbee) && rtc && zigbee) {
                ESP_LOGI(TAG, "CLCode01 is running in Zigbee mode with its clock set");
                s_state = CS_STARTED;
                vTaskDelete(NULL);
                return;
            }
        }
        ESP_LOGW(TAG, "CLCode01 did not reach Zigbee mode in time (attempt %d/%d)", attempt, MAX_ATTEMPTS);
    }

    ESP_LOGE(TAG, "Could not restore CLCode01 automation - it stays as it is, check it by hand");
    s_state = CS_FAILED;
    vTaskDelete(NULL);
}

esp_err_t clcode_sync_start(void)
{
    BaseType_t res = xTaskCreate(sync_task, "clcode_sync", 4096, NULL, 3, NULL);
    if (res != pdPASS) {
        ESP_LOGE(TAG, "Failed to create clcode_sync task");
        return ESP_FAIL;
    }
    return ESP_OK;
}
