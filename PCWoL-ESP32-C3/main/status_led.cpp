#include "status_led.h"
#include <sdkconfig.h>
#include <esp_log.h>
#include <driver/gpio.h>
#include <freertos/FreeRTOS.h>
#include <freertos/task.h>
#include <atomic>

// Простий світлодіод на GPIO (ESP32-C3 SuperMini: синій, GPIO8, світиться при рівні 0).

static const char *TAG = "led";

static constexpr int TICK_MS       = 50;
static constexpr int BLINK_HALF_MS = 500;   // 0,5 с увімкнено / 0,5 с вимкнено

static std::atomic<bool> g_button   {false};
static std::atomic<bool> g_awaiting {false};

void status_led_set_button_held(bool held)               { g_button = held; }
void status_led_set_awaiting_commissioning(bool awaiting) { g_awaiting = awaiting; }

#if CONFIG_WOL_LED_GPIO >= 0
static constexpr gpio_num_t LED_GPIO = (gpio_num_t)CONFIG_WOL_LED_GPIO;

static void set_led(bool on) {
#if CONFIG_WOL_LED_ACTIVE_LOW
    gpio_set_level(LED_GPIO, on ? 0 : 1);
#else
    gpio_set_level(LED_GPIO, on ? 1 : 0);
#endif
}

static void led_task(void *) {
    int phase_ms = 0;
    int last     = -1;          // -1 = ще не виставлено
    for (;;) {
        bool on;
        if (g_button) {
            on = true;
            phase_ms = 0;
        } else if (g_awaiting) {
            on = (phase_ms / BLINK_HALF_MS) % 2 == 0;
            phase_ms = (phase_ms + TICK_MS) % (2 * BLINK_HALF_MS);
        } else {
            on = false;
            phase_ms = 0;
        }
        if ((int)on != last) {
            set_led(on);
            last = on;
        }
        vTaskDelay(pdMS_TO_TICKS(TICK_MS));
    }
}
#endif

void status_led_start() {
#if CONFIG_WOL_LED_GPIO >= 0
    gpio_config_t io = {};
    io.pin_bit_mask = 1ULL << LED_GPIO;
    io.mode         = GPIO_MODE_OUTPUT;
    if (gpio_config(&io) != ESP_OK) {
        ESP_LOGE(TAG, "Не вдалося налаштувати світлодіод на GPIO%d", CONFIG_WOL_LED_GPIO);
        return;
    }
    set_led(false);
    xTaskCreate(led_task, "status_led", 2048, nullptr, 2, nullptr);
    ESP_LOGI(TAG, "Індикація на GPIO%d", CONFIG_WOL_LED_GPIO);
#else
    ESP_LOGI(TAG, "Індикацію вимкнено (CONFIG_WOL_LED_GPIO = -1)");
#endif
}
