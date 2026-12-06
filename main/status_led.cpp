#include "status_led.h"
#include <sdkconfig.h>
#include <esp_log.h>
#include <led_strip.h>
#include <freertos/FreeRTOS.h>
#include <freertos/task.h>
#include <atomic>

static const char *TAG = "led";

static constexpr int     TICK_MS        = 50;
static constexpr int     BLINK_HALF_MS  = 500;   // 0,5 с увімкнено / 0,5 с вимкнено
static constexpr uint8_t BLUE_LEVEL     = 40;    // яскравість 0..255 (WS2812 на повній дуже яскравий)

static std::atomic<bool> g_button   {false};
static std::atomic<bool> g_awaiting {false};
static led_strip_handle_t g_strip = nullptr;

void status_led_set_button_held(bool held)               { g_button = held; }
void status_led_set_awaiting_commissioning(bool awaiting) { g_awaiting = awaiting; }

static void set_blue(bool on) {
    if (on) led_strip_set_pixel(g_strip, 0, 0, 0, BLUE_LEVEL);
    else    led_strip_clear(g_strip);
    led_strip_refresh(g_strip);
}

static void led_task(void *) {
    int  phase_ms = 0;
    int  last     = -1;          // -1 = ще не виставлено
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
            set_blue(on);
            last = on;
        }
        vTaskDelay(pdMS_TO_TICKS(TICK_MS));
    }
}

void status_led_start() {
#if CONFIG_WOL_LED_GPIO >= 0
    led_strip_config_t cfg = {};
    cfg.strip_gpio_num         = CONFIG_WOL_LED_GPIO;
    cfg.max_leds               = 1;
    cfg.led_model              = LED_MODEL_WS2812;
    cfg.color_component_format = LED_STRIP_COLOR_COMPONENT_FMT_GRB;

    led_strip_rmt_config_t rmt = {};
    rmt.clk_src       = RMT_CLK_SRC_DEFAULT;
    rmt.resolution_hz = 10 * 1000 * 1000;

    if (led_strip_new_rmt_device(&cfg, &rmt, &g_strip) != ESP_OK) {
        ESP_LOGE(TAG, "Не вдалося ініціалізувати світлодіод на GPIO%d", CONFIG_WOL_LED_GPIO);
        return;
    }
    led_strip_clear(g_strip);
    xTaskCreate(led_task, "status_led", 2560, nullptr, 2, nullptr);
    ESP_LOGI(TAG, "Індикація на GPIO%d", CONFIG_WOL_LED_GPIO);
#else
    ESP_LOGI(TAG, "Індикацію вимкнено (CONFIG_WOL_LED_GPIO = -1)");
#endif
}
