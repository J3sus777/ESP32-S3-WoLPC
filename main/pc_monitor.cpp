#include "pc_monitor.h"
#include "settings.h"
#include <esp_matter.h>
#include <esp_log.h>
#include <esp_timer.h>
#include <esp_netif.h>
#include <freertos/FreeRTOS.h>
#include <freertos/task.h>
#include <freertos/semphr.h>
#include <ping/ping_sock.h>
#include <lwip/ip_addr.h>
#include <lwip/inet.h>
#include <atomic>
#include <platform/CHIPDeviceLayer.h>

using namespace esp_matter;
using namespace chip::app::Clusters;

static const char *TAG = "pcmon";

static constexpr int PING_INTERVAL_MS = 5000;   // перевіряти кожні 5 с
static constexpr int PING_TIMEOUT_MS  = 800;
static constexpr int WAKE_GRACE_MS    = 20000;  // 20 с після Magic Packet показувати «увімкнено»
static constexpr int FAIL_THRESHOLD   = 3;      // скільки невдалих ping поспіль = ПК вимкнений

static uint16_t              g_ep          = 0;
static std::atomic<bool>     g_online      {false};
static std::atomic<int64_t>  g_wake_ms     {0};
static std::atomic<int>      g_fails       {0};
static std::atomic<bool>     g_self_update {false};
static std::atomic<bool>     g_ping_ok     {false};
static SemaphoreHandle_t     g_done        = nullptr;

static int64_t now_ms() { return esp_timer_get_time() / 1000; }

static bool in_grace() {
    return g_wake_ms > 0 && (now_ms() - g_wake_ms) < WAKE_GRACE_MS;
}

void pc_monitor_note_wake()        { g_wake_ms = now_ms(); g_fails = 0; }
bool pc_monitor_is_self_update()   { return g_self_update; }
bool pc_monitor_online()           { return g_online; }

// ---- ICMP ping ----
static void on_success(esp_ping_handle_t, void *) { g_ping_ok = true; }
static void on_timeout(esp_ping_handle_t, void *) {}
static void on_end(esp_ping_handle_t h, void *) {
    esp_ping_delete_session(h);
    xSemaphoreGive(g_done);
}

static bool ping_once(const char *ip) {
    ip_addr_t target;
    if (!ipaddr_aton(ip, &target)) return false;

    esp_ping_config_t cfg = ESP_PING_DEFAULT_CONFIG();
    cfg.target_addr     = target;
    cfg.count           = 1;
    cfg.timeout_ms      = PING_TIMEOUT_MS;
    cfg.task_stack_size = 3072;

    esp_ping_callbacks_t cbs = {};
    cbs.on_ping_success = on_success;
    cbs.on_ping_timeout = on_timeout;
    cbs.on_ping_end     = on_end;

    g_ping_ok = false;
    xSemaphoreTake(g_done, 0);   // скинути старий сигнал

    esp_ping_handle_t h = nullptr;
    if (esp_ping_new_session(&cfg, &cbs, &h) != ESP_OK) return false;
    if (esp_ping_start(h) != ESP_OK) { esp_ping_delete_session(h); return false; }

    xSemaphoreTake(g_done, pdMS_TO_TICKS(PING_TIMEOUT_MS + 2000));
    return g_ping_ok;
}

static bool have_ip() {
    esp_netif_t *n = esp_netif_get_handle_from_ifkey("WIFI_STA_DEF");
    esp_netif_ip_info_t i;
    return n && esp_netif_get_ip_info(n, &i) == ESP_OK && i.ip.addr != 0;
}

// ---- синхронізація з Matter ----
static void sync_matter(bool desired) {
    chip::DeviceLayer::PlatformMgr().LockChipStack();

    attribute_t *a = attribute::get(g_ep, OnOff::Id, OnOff::Attributes::OnOff::Id);
    esp_matter_attr_val_t cur = esp_matter_invalid(nullptr);
    if (a && attribute::get_val(a, &cur) == ESP_OK && cur.val.b != desired) {
        esp_matter_attr_val_t v = esp_matter_bool(desired);
        g_self_update = true;                      // щоб attr_cb не відправив WoL
        attribute::update(g_ep, OnOff::Id, OnOff::Attributes::OnOff::Id, &v);
        g_self_update = false;
        ESP_LOGI(TAG, "Matter OnOff -> %s", desired ? "ON" : "OFF");
    }

    chip::DeviceLayer::PlatformMgr().UnlockChipStack();
}

static void monitor_task(void *) {
    bool last_online = false;
    for (;;) {
        pc_cfg_t c = settings_get();

        if (!ip_valid(c.ip)) {
            g_fails = 0;
            g_online = false;
        } else if (have_ip()) {
            bool ok = ping_once(c.ip);
            ESP_LOGI(TAG, "ping %s -> %s (fails=%d)", c.ip, ok ? "OK" : "FAIL", (int)g_fails);
            if (ok) {
                g_fails = 0;
                g_online = true;
            } else if (!in_grace()) {
                if (++g_fails >= FAIL_THRESHOLD) g_online = false;
            }
        }

        if (g_online != last_online) {
            last_online = g_online;
            ESP_LOGI(TAG, "PC is %s", g_online ? "ONLINE" : "OFFLINE");
        }

        sync_matter(g_online || in_grace());
        vTaskDelay(pdMS_TO_TICKS(PING_INTERVAL_MS));
    }
}

void pc_monitor_start(uint16_t endpoint_id) {
    g_ep   = endpoint_id;
    g_done = xSemaphoreCreateBinary();
    xTaskCreate(monitor_task, "pc_monitor", 4096, nullptr, 5, nullptr);
}