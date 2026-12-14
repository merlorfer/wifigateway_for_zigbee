#include "uart_manager.h"
#include "common.h"
#include "gw_settings.h"
#include "sdkconfig.h"

#include "driver/uart.h"
#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "freertos/queue.h"
#include "freertos/semphr.h"

#include <string.h>
#include <stdlib.h>

static const char *TAG = "UART_MGR";

#define UART_PORT       ((uart_port_t)CONFIG_GW_UART_PORT_NUM)
#define UART_BAUD       CONFIG_GW_UART_BAUD

// Large enough for the biggest realistic CLCode01 response (e.g. get_devices
// with many entries, or a get_rules dump).
#define LINE_BUF_SIZE   16384
#define RX_CHUNK_SIZE   256

// Ring buffer of raw log lines received from CLCode01 (its ESP_LOG output,
// relayed over the same link). Oldest lines are dropped to make room.
// Size is public (uart_manager.h) so HTTP handlers can size their read
// buffer to match exactly.
#define LOG_RING_SIZE   UART_MANAGER_LOG_RING_SIZE

static SemaphoreHandle_t s_cmd_mutex;    // serializes send_command callers
static QueueHandle_t s_response_queue;   // holds a single malloc'd char* reply

static SemaphoreHandle_t s_log_mutex;
static char s_log_ring[LOG_RING_SIZE];
static size_t s_log_len = 0;

static void log_ring_append(const char *line, size_t len)
{
    if (len == 0) {
        return;
    }
    // A single line longer than the whole ring: keep only its tail.
    if (len >= LOG_RING_SIZE) {
        line += (len - (LOG_RING_SIZE - 1));
        len = LOG_RING_SIZE - 1;
    }

    xSemaphoreTake(s_log_mutex, portMAX_DELAY);

    size_t needed = len + 1; // + '\n'
    if (s_log_len + needed > LOG_RING_SIZE) {
        size_t must_free = s_log_len + needed - LOG_RING_SIZE;
        // Drop oldest lines (up to the next '\n') until there's room.
        size_t dropped = 0;
        while (dropped < must_free && dropped < s_log_len) {
            char *nl = memchr(s_log_ring + dropped, '\n', s_log_len - dropped);
            if (!nl) {
                dropped = s_log_len;
                break;
            }
            dropped = (size_t)(nl - s_log_ring) + 1;
        }
        memmove(s_log_ring, s_log_ring + dropped, s_log_len - dropped);
        s_log_len -= dropped;
    }

    memcpy(s_log_ring + s_log_len, line, len);
    s_log_len += len;
    s_log_ring[s_log_len++] = '\n';

    xSemaphoreGive(s_log_mutex);
}

size_t uart_manager_get_live_log(char *buf, size_t buf_size)
{
    if (buf_size == 0) {
        return 0;
    }
    xSemaphoreTake(s_log_mutex, portMAX_DELAY);
    size_t n = s_log_len < buf_size - 1 ? s_log_len : buf_size - 1;
    memcpy(buf, s_log_ring, n);
    xSemaphoreGive(s_log_mutex);
    buf[n] = '\0';
    return n;
}

static void handle_line(char *line, size_t len)
{
    if (len >= GW_RESPONSE_PREFIX_LEN &&
        memcmp(line, GW_RESPONSE_PREFIX, GW_RESPONSE_PREFIX_LEN) == 0) {
        size_t body_len = len - GW_RESPONSE_PREFIX_LEN;
        char *body = malloc(body_len + 1);
        if (!body) {
            ESP_LOGE(TAG, "OOM copying response (%u bytes)", (unsigned)body_len);
            return;
        }
        memcpy(body, line + GW_RESPONSE_PREFIX_LEN, body_len);
        body[body_len] = '\0';

        // Drop any stale unclaimed response (e.g. after a timed-out command)
        // before delivering the new one.
        char *stale;
        if (xQueueReceive(s_response_queue, &stale, 0) == pdTRUE) {
            free(stale);
        }
        if (xQueueSend(s_response_queue, &body, pdMS_TO_TICKS(100)) != pdTRUE) {
            free(body);
        }
    } else {
        log_ring_append(line, len);
    }
}

static void uart_reader_task(void *arg)
{
    char *line_buf = malloc(LINE_BUF_SIZE);
    if (!line_buf) {
        ESP_LOGE(TAG, "Failed to allocate line buffer");
        vTaskDelete(NULL);
        return;
    }

    uint8_t rx_buf[RX_CHUNK_SIZE];
    size_t line_len = 0;

    for (;;) {
        int n = uart_read_bytes(UART_PORT, rx_buf, sizeof(rx_buf), pdMS_TO_TICKS(100));
        for (int i = 0; i < n; i++) {
            char c = (char)rx_buf[i];
            if (c == '\n' || c == '\r') {
                if (line_len == 0) {
                    continue;
                }
                handle_line(line_buf, line_len);
                line_len = 0;
            } else if (line_len < LINE_BUF_SIZE - 1) {
                line_buf[line_len++] = c;
            }
            // Overlong lines beyond LINE_BUF_SIZE are truncated (matches
            // CLCode01's own serial_cmd_task.c behavior).
        }
    }
}

esp_err_t uart_manager_send_command(const char *cmd_json, size_t len,
                                     char **out_response, int timeout_ms)
{
    if (!cmd_json || !out_response) {
        return ESP_ERR_INVALID_ARG;
    }
    *out_response = NULL;

    xSemaphoreTake(s_cmd_mutex, portMAX_DELAY);

    // Discard any leftover response from a previous timed-out command.
    char *stale;
    while (xQueueReceive(s_response_queue, &stale, 0) == pdTRUE) {
        free(stale);
    }

    int sent = uart_write_bytes(UART_PORT, cmd_json, len);
    if (sent != (int)len) {
        xSemaphoreGive(s_cmd_mutex);
        ESP_LOGE(TAG, "uart_write_bytes short write (%d/%u)", sent, (unsigned)len);
        return ESP_FAIL;
    }
    uart_write_bytes(UART_PORT, "\n", 1);

    char *response = NULL;
    esp_err_t ret;
    if (xQueueReceive(s_response_queue, &response, pdMS_TO_TICKS(timeout_ms)) == pdTRUE) {
        *out_response = response;
        ret = ESP_OK;
    } else {
        ret = ESP_ERR_TIMEOUT;
    }

    xSemaphoreGive(s_cmd_mutex);
    return ret;
}

esp_err_t uart_manager_init(void)
{
    s_cmd_mutex = xSemaphoreCreateMutex();
    s_log_mutex = xSemaphoreCreateMutex();
    s_response_queue = xQueueCreate(1, sizeof(char *));
    if (!s_cmd_mutex || !s_log_mutex || !s_response_queue) {
        ESP_LOGE(TAG, "Failed to allocate sync primitives");
        return ESP_ERR_NO_MEM;
    }

    uart_config_t uart_cfg = {
        .baud_rate  = UART_BAUD,
        .data_bits  = UART_DATA_8_BITS,
        .parity     = UART_PARITY_DISABLE,
        .stop_bits  = UART_STOP_BITS_1,
        .flow_ctrl  = UART_HW_FLOWCTRL_DISABLE,
        .source_clk = UART_SCLK_DEFAULT,
    };

    esp_err_t ret = uart_driver_install(UART_PORT, RX_CHUNK_SIZE * 8, 4096, 0, NULL, 0);
    if (ret != ESP_OK) {
        ESP_LOGE(TAG, "uart_driver_install failed: %s", esp_err_to_name(ret));
        return ret;
    }
    ret = uart_param_config(UART_PORT, &uart_cfg);
    if (ret != ESP_OK) {
        ESP_LOGE(TAG, "uart_param_config failed: %s", esp_err_to_name(ret));
        return ret;
    }
    // Chosen on the settings page (NVS); Kconfig gives the defaults.
    int tx_gpio, rx_gpio;
    gw_settings_get_uart_pins(&tx_gpio, &rx_gpio);
    ret = uart_set_pin(UART_PORT, tx_gpio, rx_gpio,
                        UART_PIN_NO_CHANGE, UART_PIN_NO_CHANGE);
    if (ret != ESP_OK) {
        ESP_LOGE(TAG, "uart_set_pin failed: %s", esp_err_to_name(ret));
        return ret;
    }

    BaseType_t res = xTaskCreate(uart_reader_task, "uart_reader", 6144, NULL, 5, NULL);
    if (res != pdPASS) {
        ESP_LOGE(TAG, "Failed to create uart_reader task");
        return ESP_FAIL;
    }

    ESP_LOGI(TAG, "CLCode01 link ready: UART%d TX=GPIO%d RX=GPIO%d %d baud",
             UART_PORT, tx_gpio, rx_gpio, UART_BAUD);
    return ESP_OK;
}
