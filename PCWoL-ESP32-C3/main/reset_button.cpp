#include "reset_button.h"
#include "settings.h"
#include "status_led.h"
#include <esp_matter.h>
#include <esp_log.h>
#include <driver/gpio.h>
#include <sdkconfig.h>
#include <freertos/FreeRTOS.h>
#include <freertos/task.h>

static const char *TAG = "reset_btn";

static constexpr gpio_num_t BUTTON_GPIO   = (gpio_num_t)CONFIG_WOL_BUTTON_GPIO;   // BOOT: GPIO9 на ESP32-C3
static constexpr int        POLL_MS       = 50;
static constexpr int        HOLD_RESET_MS = 5000;

static bool pressed() { return gpio_get_level(BUTTON_GPIO) == 0; }   // active low

static void button_task(void *) {
    // Якщо кнопку все ще тримають після старту (наприклад, одразу після скидання),
    // ігноруємо її до відпускання: без цього індикатор знову світився б постійно,
    // а подальше утримання запустило б повторне скидання.
    if (pressed()) {
        ESP_LOGI(TAG, "Кнопку утримують під час старту — чекаю, поки відпустять");
        while (pressed()) vTaskDelay(pdMS_TO_TICKS(POLL_MS));
    }

    int held_ms = 0;
    bool warned = false;
    for (;;) {
        if (pressed()) {
            if (held_ms == 0) status_led_set_button_held(true);   // синій, поки кнопку тримають
            held_ms += POLL_MS;
            if (!warned && held_ms >= 1000) {
                ESP_LOGW(TAG, "Тримайте ще %d с для factory reset", (HOLD_RESET_MS - held_ms) / 1000);
                warned = true;
            }
            if (held_ms >= HOLD_RESET_MS) {
                ESP_LOGW(TAG, "Factory reset!");
                // Скидання прийнято: одразу перемикаємо індикатор на блимання
                // (очікування додавання в Matter), навіть якщо палець ще на кнопці.
                status_led_set_button_held(false);
                status_led_set_awaiting_commissioning(true);
                settings_erase();
                esp_matter::factory_reset();               // стирає дані Matter і перезавантажує
                vTaskDelay(portMAX_DELAY);
            }
        } else {
            if (warned) ESP_LOGI(TAG, "Кнопку відпущено, factory reset скасовано");
            if (held_ms > 0) status_led_set_button_held(false);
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
