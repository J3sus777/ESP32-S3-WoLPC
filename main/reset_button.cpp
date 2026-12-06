#include "reset_button.h"
#include "settings.h"
#include <esp_matter.h>
#include <esp_log.h>
#include <driver/gpio.h>
#include <freertos/FreeRTOS.h>
#include <freertos/task.h>

static const char *TAG = "reset_btn";

static constexpr gpio_num_t BUTTON_GPIO   = GPIO_NUM_0;   // кнопка BOOT на ESP32-S3 DevKit
static constexpr int        POLL_MS       = 50;
static constexpr int        HOLD_RESET_MS = 5000;

static void button_task(void *) {
    int held_ms = 0;
    bool warned = false;
    for (;;) {
        if (gpio_get_level(BUTTON_GPIO) == 0) {            // натиснута (active low)
            held_ms += POLL_MS;
            if (!warned && held_ms >= 1000) {
                ESP_LOGW(TAG, "Тримайте ще %d с для factory reset", (HOLD_RESET_MS - held_ms) / 1000);
                warned = true;
            }
            if (held_ms >= HOLD_RESET_MS) {
                ESP_LOGW(TAG, "Factory reset!");
                settings_erase();
                esp_matter::factory_reset();               // стирає дані Matter і перезавантажує
                vTaskDelay(portMAX_DELAY);
            }
        } else {
            if (warned) ESP_LOGI(TAG, "Кнопку відпущено, factory reset скасовано");
            held_ms = 0;
            warned  = false;
        }
        vTaskDelay(pdMS_TO_TICKS(POLL_MS));
    }
}

void reset_button_start() {
    gpio_config_t io = {};
    io.pin_bit_mask = 1ULL << BUTTON_GPIO;
    io.mode         = GPIO_MODE_INPUT;
    io.pull_up_en   = GPIO_PULLUP_ENABLE;
    io.pull_down_en = GPIO_PULLDOWN_DISABLE;
    io.intr_type    = GPIO_INTR_DISABLE;
    if (gpio_config(&io) != ESP_OK) { ESP_LOGE(TAG, "gpio_config failed"); return; }
    xTaskCreate(button_task, "reset_btn", 3072, nullptr, 3, nullptr);
}
