#include <esp_matter.h>
#include <esp_matter_endpoint.h>
#include <app/server/Server.h>
#include <nvs_flash.h>
#include <esp_event.h>
#include <esp_netif.h>
#include <esp_log.h>
#include <esp_wifi.h>
#include <string>
#include "settings.h"
#include "wol.h"
#include "web_cfg.h"
#include "pc_monitor.h"
#include "reset_button.h"
#include "status_led.h"
#include "diag.h"

using namespace esp_matter;
using namespace chip::app::Clusters;

static const char *TAG = "app";

static constexpr uint32_t REOPEN_WINDOW_SEC  = 180;  // вікно після видалення з Home (180 с — мінімум за Matter)
static constexpr uint32_t PAIRING_TIMEOUT_SEC = 120;  // скільки плата чекає на додавання, потім закриває вікно
static constexpr uint32_t PAIRING_RETRY_SEC   = 10;   // якщо на момент тайм-ауту йде додавання — перевірити пізніше

static bool g_pairing_session = false;   // йде сесія додавання (PASE); змінюється лише в потоці CHIP

// ---- тайм-аут очікування додавання ----
// Matter не дозволяє відкрити вікно коротше ніж на 3 хв, тому закриваємо його самі через 2 хв.
// Викликається в потоці CHIP (таймер SystemLayer).
static void pairing_timeout_cb(chip::System::Layer *, void *);

static void pairing_timer_start(uint32_t sec) {
    chip::DeviceLayer::SystemLayer().StartTimer(chip::System::Clock::Seconds32(sec), pairing_timeout_cb, nullptr);
}

static void pairing_timer_stop() {
    chip::DeviceLayer::SystemLayer().CancelTimer(pairing_timeout_cb, nullptr);
}

static void pairing_timeout_cb(chip::System::Layer *, void *) {
    auto &server = chip::Server::GetInstance();
    auto &cw = server.GetCommissioningWindowManager();
    if (!cw.IsCommissioningWindowOpen()) return;
    if (g_pairing_session || server.GetFailSafeContext().IsFailSafeArmed()) {
        ESP_LOGI(TAG, "Час очікування минув, але додавання ще триває — не перериваю");
        pairing_timer_start(PAIRING_RETRY_SEC);
        return;
    }
    ESP_LOGW(TAG, "За %u с ніхто не підключився — закриваю вікно додавання", (unsigned)PAIRING_TIMEOUT_SEC);
    cw.CloseCommissioningWindow();   // зупиняє BLE/mDNS-рекламу, прийде kCommissioningWindowClosed
}

static esp_err_t attr_cb(attribute::callback_type_t type, uint16_t ep, uint32_t cluster,
                         uint32_t attr, esp_matter_attr_val_t *val, void *priv) {
    if (pc_monitor_is_self_update()) return ESP_OK;   // зміна від ping-монітора, не від користувача

    if (type == attribute::PRE_UPDATE && cluster == OnOff::Id && attr == OnOff::Attributes::OnOff::Id) {
        if (val->val.b) {
            std::string msg;
            wol_send(msg);
        } else if (pc_monitor_online()) {
            ESP_LOGI(TAG, "OFF з Home: вимкнення ПК не підтримується, стан повернеться за ping");
        }
    }
    return ESP_OK;
}

static void app_event_cb(const ChipDeviceEvent *event, intptr_t) {
    using namespace chip::DeviceLayer;
    switch (event->Type) {
    case DeviceEventType::kInterfaceIpAddressChanged:
        ESP_LOGI(TAG, "IP-адресу змінено");
        break;
    case DeviceEventType::kCommissioningComplete:
        ESP_LOGI(TAG, "Додавання в Matter завершено");
        pairing_timer_stop();
        status_led_set_awaiting_commissioning(false);
        break;
    case DeviceEventType::kFailSafeTimerExpired:
        ESP_LOGW(TAG, "Додавання не завершилось (fail-safe timeout)");
        break;
    case DeviceEventType::kCommissioningSessionStarted:
        ESP_LOGI(TAG, "Почалась сесія додавання");
        g_pairing_session = true;
        break;
    case DeviceEventType::kCommissioningSessionStopped:
        ESP_LOGI(TAG, "Сесію додавання завершено");
        g_pairing_session = false;
        break;
    case DeviceEventType::kCommissioningWindowOpened:
        ESP_LOGI(TAG, "Вікно додавання відкрите, чекаю %u с", (unsigned)PAIRING_TIMEOUT_SEC);
        pairing_timer_start(PAIRING_TIMEOUT_SEC);
        status_led_set_awaiting_commissioning(true);
        break;
    case DeviceEventType::kCommissioningWindowClosed:
        ESP_LOGI(TAG, "Вікно додавання закрите");
        pairing_timer_stop();
        status_led_set_awaiting_commissioning(false);
        break;
    case DeviceEventType::kFabricRemoved: {
        ESP_LOGW(TAG, "Пристрій видалено з однієї з екосистем (fabric removed)");
        auto &server = chip::Server::GetInstance();
        if (server.GetFabricTable().FabricCount() == 0) {
            auto &cw = server.GetCommissioningWindowManager();
            if (!cw.IsCommissioningWindowOpen()) {
                CHIP_ERROR err = cw.OpenBasicCommissioningWindow(chip::System::Clock::Seconds32(REOPEN_WINDOW_SEC),
                                                                 chip::CommissioningWindowAdvertisement::kDnssdOnly);
                if (err != CHIP_NO_ERROR)
                    ESP_LOGE(TAG, "Не вдалося відкрити вікно додавання: %" CHIP_ERROR_FORMAT, err.Format());
                else
                    ESP_LOGI(TAG, "Відкрито вікно додавання на %u с (через мережу)", (unsigned)REOPEN_WINDOW_SEC);
            }
        }
        break;
    }
    case DeviceEventType::kFabricCommitted:
        ESP_LOGI(TAG, "Fabric збережено");
        break;
    case DeviceEventType::kBLEDeinitialized:
        ESP_LOGI(TAG, "BLE вимкнено (більше не потрібен після додавання)");
        break;
    default:
        break;
    }
}

// ESP32-C3 SuperMini не підключається до Wi-Fi на повній потужності передавача
// (компактна антена і живлення): роутер не чує автентифікацію. Обмежуємо потужність
// одразу після старту Wi-Fi. Значення в 0,25 dBm (34 = 8,5 dBm), 0 = не обмежувати.
static void on_wifi_start(void *, esp_event_base_t, int32_t, void *) {
#if CONFIG_WOL_WIFI_MAX_TX_POWER > 0
    esp_err_t err = esp_wifi_set_max_tx_power(CONFIG_WOL_WIFI_MAX_TX_POWER);
    if (err == ESP_OK) ESP_LOGI(TAG, "Потужність Wi-Fi обмежено до %d.%02d dBm",
                                CONFIG_WOL_WIFI_MAX_TX_POWER / 4, CONFIG_WOL_WIFI_MAX_TX_POWER % 4 * 25);
    else               ESP_LOGW(TAG, "esp_wifi_set_max_tx_power: %s", esp_err_to_name(err));
#endif
}

static void on_got_ip(void *, esp_event_base_t, int32_t, void *data) {
    esp_wifi_set_ps(WIFI_PS_NONE);
    auto *e = (ip_event_got_ip_t *)data;
    ESP_LOGI(TAG, "Web UI: http://" IPSTR "/", IP2STR(&e->ip_info.ip));
}

static void nvs_init() {
    esp_err_t err = nvs_flash_init();
    if (err == ESP_ERR_NVS_NO_FREE_PAGES || err == ESP_ERR_NVS_NEW_VERSION_FOUND) {
        ESP_LOGW(TAG, "NVS пошкоджено або нова версія (%s) — стираю", esp_err_to_name(err));
        ESP_ERROR_CHECK(nvs_flash_erase());
        err = nvs_flash_init();
    }
    ESP_ERROR_CHECK(err);
}

extern "C" void app_main() {
    nvs_init();
    diag_init();
    settings_init();
    status_led_start();
    reset_button_start();

    // Створюємо event loop заздалегідь, щоб не пропустити перше IP_EVENT_STA_GOT_IP
    // (esp_matter::start() коректно обробляє вже створений loop).
    ESP_ERROR_CHECK(esp_netif_init());
    esp_err_t err = esp_event_loop_create_default();
    if (err != ESP_OK && err != ESP_ERR_INVALID_STATE) ESP_ERROR_CHECK(err);
    if (esp_event_handler_register(WIFI_EVENT, WIFI_EVENT_STA_START, on_wifi_start, nullptr) != ESP_OK)
        ESP_LOGW(TAG, "Wi-Fi start handler not registered");
    if (esp_event_handler_register(IP_EVENT, IP_EVENT_STA_GOT_IP, on_got_ip, nullptr) != ESP_OK)
        ESP_LOGW(TAG, "IP event handler not registered");

    node::config_t cfg;
    node_t *node = node::create(&cfg, attr_cb, nullptr);
    if (!node) { ESP_LOGE(TAG, "node::create failed"); return; }
    endpoint::on_off_plug_in_unit::config_t ep_cfg;
    endpoint_t *ep = endpoint::on_off_plug_in_unit::create(node, &ep_cfg, ENDPOINT_FLAG_NONE, nullptr);
    if (!ep) { ESP_LOGE(TAG, "endpoint create failed"); return; }
    uint16_t ep_id = endpoint::get_id(ep);

    err = esp_matter::start(app_event_cb);
    if (err != ESP_OK) { ESP_LOGE(TAG, "esp_matter::start failed: %s", esp_err_to_name(err)); return; }

    // Початковий стан індикації: подія відкриття вікна могла прийти ще до старту
    chip::DeviceLayer::PlatformMgr().LockChipStack();
    if (chip::Server::GetInstance().GetCommissioningWindowManager().IsCommissioningWindowOpen()) {
        status_led_set_awaiting_commissioning(true);
        pairing_timer_start(PAIRING_TIMEOUT_SEC);
    }
    chip::DeviceLayer::PlatformMgr().UnlockChipStack();

    web_cfg_start();
    pc_monitor_start(ep_id);
    diag_start();
}
