#include "diag.h"
#include <esp_system.h>
#include <esp_app_desc.h>
#include <esp_heap_caps.h>
#include <esp_timer.h>
#include <esp_log.h>
#include <esp_rom_sys.h>
#include <nvs.h>
#include <freertos/FreeRTOS.h>
#include <freertos/task.h>
#include <atomic>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "sdkconfig.h"

static const char *TAG = "diag";
static const char *NS  = "diag";

static esp_reset_reason_t    g_reason = ESP_RST_UNKNOWN;
static uint32_t              g_boots  = 0;
static std::atomic<uint32_t> g_failed_allocs{0};

static const char *reason_str(esp_reset_reason_t r) {
    switch (r) {
    case ESP_RST_POWERON:   return "POWERON";
    case ESP_RST_EXT:       return "EXT";
    case ESP_RST_SW:        return "SW";
    case ESP_RST_PANIC:     return "PANIC";
    case ESP_RST_INT_WDT:   return "INT_WDT";
    case ESP_RST_TASK_WDT:  return "TASK_WDT";
    case ESP_RST_WDT:       return "WDT";
    case ESP_RST_DEEPSLEEP: return "DEEPSLEEP";
    case ESP_RST_BROWNOUT:  return "BROWNOUT";
    case ESP_RST_SDIO:      return "SDIO";
    case ESP_RST_USB:       return "USB";
    case ESP_RST_JTAG:      return "JTAG";
    case ESP_RST_EFUSE:     return "EFUSE";
    case ESP_RST_PWR_GLITCH:return "PWR_GLITCH";
    case ESP_RST_CPU_LOCKUP:return "CPU_LOCKUP";
    default:                return "UNKNOWN";
    }
}

// Викликається з heap_caps_malloc при невдачі: лише esp_rom_printf, без виділень і без ESP_LOG.
static void on_alloc_failed(size_t size, uint32_t caps, const char *func) {
    g_failed_allocs++;
    esp_rom_printf("W diag: alloc failed: %u bytes, caps=0x%08x, in %s\n",
                   (unsigned)size, (unsigned)caps, func ? func : "?");
}

const char *diag_reset_reason()  { return reason_str(g_reason); }
uint32_t    diag_boot_count()    { return g_boots; }
uint32_t    diag_failed_allocs() { return g_failed_allocs; }

// Лічильники перезавантажень у NVS: "boots" і "rr_<код причини>". Один запис на старт.
static void count_boot() {
    nvs_handle_t h;
    if (nvs_open(NS, NVS_READWRITE, &h) != ESP_OK) { ESP_LOGW(TAG, "NVS недоступний"); return; }
    char key[8];
    snprintf(key, sizeof(key), "rr_%d", (int)g_reason);
    uint32_t by_reason = 0;
    nvs_get_u32(h, "boots", &g_boots);
    nvs_get_u32(h, key, &by_reason);
    g_boots++;
    by_reason++;
    nvs_set_u32(h, "boots", g_boots);
    nvs_set_u32(h, key, by_reason);
    nvs_commit(h);
    nvs_close(h);
    ESP_LOGI(TAG, "Прошивка %s, старт #%lu, причина: %s (вже %lu раз)", esp_app_get_description()->version, (unsigned long)g_boots, reason_str(g_reason),
             (unsigned long)by_reason);
}

void diag_init() {
    g_reason = esp_reset_reason();
    if (heap_caps_register_failed_alloc_callback(on_alloc_failed) != ESP_OK)
        ESP_LOGW(TAG, "failed-alloc callback не зареєстровано");
    count_boot();
    if (g_reason == ESP_RST_PANIC || g_reason == ESP_RST_INT_WDT || g_reason == ESP_RST_TASK_WDT ||
        g_reason == ESP_RST_WDT || g_reason == ESP_RST_BROWNOUT)
        ESP_LOGW(TAG, "Аварійне перезавантаження (%s). Core dump: idf.py -p COMx coredump-info",
                 reason_str(g_reason));
}

static void heap_line(const char *name, uint32_t caps) {
    size_t free_b  = heap_caps_get_free_size(caps);
    size_t min_b   = heap_caps_get_minimum_free_size(caps);
    size_t largest = heap_caps_get_largest_free_block(caps);
    unsigned frag  = free_b ? (unsigned)(largest * 100 / free_b) : 0;
    ESP_LOGI(TAG, "%-8s free=%u min=%u largest=%u (largest/free=%u%%)", name,
             (unsigned)free_b, (unsigned)min_b, (unsigned)largest, frag);
}

#if CONFIG_WOL_DIAG_VERBOSE && CONFIG_FREERTOS_USE_TRACE_FACILITY
static void task_table() {
    UBaseType_t n = uxTaskGetNumberOfTasks();
    TaskStatus_t *st = (TaskStatus_t *)heap_caps_malloc(n * sizeof(TaskStatus_t), MALLOC_CAP_DEFAULT);
    if (!st) { ESP_LOGW(TAG, "немає пам'яті для таблиці задач"); return; }
    n = uxTaskGetSystemState(st, n, nullptr);
    ESP_LOGI(TAG, "%-16s %4s %5s %10s", "task", "prio", "state", "stack_free");
    for (UBaseType_t i = 0; i < n; i++) {
        // У ESP-IDF watermark — у байтах
        ESP_LOGI(TAG, "%-16s %4u %5d %10u", st[i].pcTaskName, (unsigned)st[i].uxCurrentPriority,
                 (int)st[i].eCurrentState, (unsigned)st[i].usStackHighWaterMark);
    }
    free(st);
}
#endif

void diag_report() {
    int64_t up = esp_timer_get_time() / 1000000;
    ESP_LOGI(TAG, "uptime %lldh%02lldm, reset=%s, failed_allocs=%lu", up / 3600, (up / 60) % 60,
             reason_str(g_reason), (unsigned long)g_failed_allocs);
    heap_line("internal", MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
    heap_line("dma", MALLOC_CAP_DMA);
#if CONFIG_SPIRAM
    heap_line("spiram", MALLOC_CAP_SPIRAM);
#endif
#if CONFIG_WOL_DIAG_VERBOSE && CONFIG_FREERTOS_USE_TRACE_FACILITY
    task_table();
#endif
}

static void diag_task(void *) {
    for (;;) {
        vTaskDelay(pdMS_TO_TICKS(CONFIG_WOL_DIAG_INTERVAL_S * 1000));
        diag_report();
    }
}

void diag_start() {
    diag_report();
    if (CONFIG_WOL_DIAG_INTERVAL_S > 0)
        xTaskCreate(diag_task, "diag", 3072, nullptr, 1, nullptr);
}

void diag_status_text(char *buf, size_t len) {
    int64_t up = esp_timer_get_time() / 1000000;
    snprintf(buf, len,
             "Прошивка: %s\n"
             "Час роботи: %lld д %02lld:%02lld\n"
             "Остання причина перезавантаження: %s (старт #%lu)\n"
             "Внутрішня RAM: вільно %u КБ, мінімум %u КБ, найбільший блок %u КБ\n"
#if CONFIG_SPIRAM
             "PSRAM: вільно %u КБ\n"
#endif
             "Невдалих виділень пам'яті: %lu",
             esp_app_get_description()->version, up / 86400, (up / 3600) % 24, (up / 60) % 60,
             reason_str(g_reason), (unsigned long)g_boots,
             (unsigned)(heap_caps_get_free_size(MALLOC_CAP_INTERNAL) / 1024),
             (unsigned)(heap_caps_get_minimum_free_size(MALLOC_CAP_INTERNAL) / 1024),
             (unsigned)(heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL) / 1024),
#if CONFIG_SPIRAM
             (unsigned)(heap_caps_get_free_size(MALLOC_CAP_SPIRAM) / 1024),
#endif
             (unsigned long)g_failed_allocs);
}
