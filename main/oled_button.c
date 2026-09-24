#include "oled_button.h"
#include "oled_display.h"
#include "sdkconfig.h"

#if CONFIG_GW_OLED_ENABLED

#include "driver/gpio.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "esp_log.h"

static const char *TAG = "OLED_BTN";

#define BUTTON_GPIO ((gpio_num_t)CONFIG_GW_OLED_BUTTON_GPIO)
#define POLL_MS 30
#define DEBOUNCE_STABLE_TICKS 3 // consecutive stable polls before accepting a level change

// Simple poll+debounce loop rather than an ISR — a manual button press is a
// low-frequency event, not worth the extra complexity of interrupt handling.
static void button_task(void *arg)
{
    int stable_level = 1; // released, pulled up
    int candidate_level = 1;
    int candidate_count = 0;
    bool was_pressed = false;

    for (;;) {
        int level = gpio_get_level(BUTTON_GPIO);
        if (level == candidate_level) {
            candidate_count++;
        } else {
            candidate_level = level;
            candidate_count = 1;
        }

        if (candidate_count == DEBOUNCE_STABLE_TICKS && stable_level != candidate_level) {
            stable_level = candidate_level;
            bool pressed = (stable_level == 0); // active low
            if (pressed && !was_pressed) {
                bool new_state = !oled_display_is_on();
                oled_display_set_power(new_state);
                ESP_LOGI(TAG, "Button pressed, OLED %s", new_state ? "ON" : "OFF");
            }
            was_pressed = pressed;
        }

        vTaskDelay(pdMS_TO_TICKS(POLL_MS));
    }
}

esp_err_t oled_button_start(void)
{
    gpio_config_t cfg = {
        .pin_bit_mask = 1ULL << BUTTON_GPIO,
        .mode = GPIO_MODE_INPUT,
        .pull_up_en = GPIO_PULLUP_ENABLE,
        .pull_down_en = GPIO_PULLDOWN_DISABLE,
        .intr_type = GPIO_INTR_DISABLE,
    };
    esp_err_t ret = gpio_config(&cfg);
    if (ret != ESP_OK) {
        ESP_LOGE(TAG, "gpio_config failed: %s", esp_err_to_name(ret));
        return ret;
    }

    BaseType_t res = xTaskCreate(button_task, "oled_button", 2048, NULL, 3, NULL);
    if (res != pdPASS) {
        ESP_LOGE(TAG, "Failed to create oled_button task");
        return ESP_FAIL;
    }

    ESP_LOGI(TAG, "OLED toggle button ready on GPIO%d", CONFIG_GW_OLED_BUTTON_GPIO);
    return ESP_OK;
}

#else // !CONFIG_GW_OLED_ENABLED

esp_err_t oled_button_start(void)
{
    return ESP_OK;
}

#endif
