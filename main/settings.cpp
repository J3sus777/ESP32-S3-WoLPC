#include "settings.h"
#include <nvs.h>
#include <esp_random.h>
#include <esp_log.h>
#include <psa/crypto.h>
#include <string.h>
#include <stdlib.h>
#include <stdio.h>
#include <ctype.h>
#include <mutex>
#include <lwip/sockets.h>

static const char *TAG = "settings";
static const char *NS  = "wol_cfg";   // власний namespace, не чіпає дані Matter

static pc_cfg_t   g_cfg;
static bool       g_has_pass = false;
static uint8_t    g_salt[16];
static uint8_t    g_hash[32];
static std::mutex g_mtx;

bool ip_valid(const char *s) {
    if (!s) return false;
    in_addr a;
    if (inet_pton(AF_INET, s, &a) != 1) return false;
    return a.s_addr != 0;
}

bool mac_is_zero(const uint8_t mac[6]) {
    for (int i = 0; i < 6; i++) if (mac[i]) return false;
    return true;
}

bool mac_parse(const char *s, uint8_t out[6]) {
    if (!s || strlen(s) != 17) return false;
    for (int i = 0; i < 6; i++) {
        const char *p = s + i * 3;
        if (i < 5 && p[2] != ':' && p[2] != '-') return false;
        if (!isxdigit((unsigned char)p[0]) || !isxdigit((unsigned char)p[1])) return false;
        char hex[3] = {p[0], p[1], 0};
        out[i] = (uint8_t)strtoul(hex, nullptr, 16);
    }
    return true;
}

void mac_to_str(const uint8_t m[6], char out[18]) {
    snprintf(out, 18, "%02X:%02X:%02X:%02X:%02X:%02X", m[0], m[1], m[2], m[3], m[4], m[5]);
}

static bool hash_pass(const uint8_t salt[16], const char *pass, uint8_t out[32]) {
    size_t plen = strlen(pass);
    uint8_t *buf = (uint8_t *)malloc(16 + plen);
    if (!buf) return false;
    memcpy(buf, salt, 16);
    memcpy(buf + 16, pass, plen);
    size_t olen = 0;
    psa_status_t st = psa_hash_compute(PSA_ALG_SHA_256, buf, 16 + plen, out, 32, &olen);
    memset(buf, 0, 16 + plen);
    free(buf);
    return st == PSA_SUCCESS && olen == 32;
}

// Значення за замовчуванням: IP 0.0.0.0, MAC 00:00:00:00:00:00, порт 9, без пароля.
// Викликати під g_mtx.
static void load_defaults_locked() {
    memset(&g_cfg, 0, sizeof(g_cfg));
    strcpy(g_cfg.ip, "0.0.0.0");
    g_cfg.port = 9;
    g_has_pass = false;
    memset(g_salt, 0, sizeof(g_salt));
    memset(g_hash, 0, sizeof(g_hash));
}

void settings_init() {
    std::lock_guard<std::mutex> lk(g_mtx);
    load_defaults_locked();

    nvs_handle_t h;
    if (nvs_open(NS, NVS_READONLY, &h) != ESP_OK) return;

    char ip[16];
    size_t len = sizeof(ip);
    if (nvs_get_str(h, "ip", ip, &len) == ESP_OK) strcpy(g_cfg.ip, ip);

    uint8_t mac[6];
    size_t mlen = sizeof(mac);
    if (nvs_get_blob(h, "mac", mac, &mlen) == ESP_OK && mlen == 6) memcpy(g_cfg.mac, mac, 6);

    uint16_t port;
    if (nvs_get_u16(h, "port", &port) == ESP_OK && port >= 1) g_cfg.port = port;

    size_t slen = sizeof(g_salt), hlen = sizeof(g_hash);
    g_has_pass = nvs_get_blob(h, "pw_salt", g_salt, &slen) == ESP_OK && slen == 16 &&
                 nvs_get_blob(h, "pw_hash", g_hash, &hlen) == ESP_OK && hlen == 32;
    nvs_close(h);
}

pc_cfg_t settings_get() {
    std::lock_guard<std::mutex> lk(g_mtx);
    return g_cfg;
}

const char *settings_set(const char *ip, const char *mac, int port) {
    uint8_t m[6];
    if (!ip_valid(ip) || strlen(ip) > 15)          return "Помилка: некоректна IP-адреса";
    if (!mac_parse(mac, m) || mac_is_zero(m))      return "Помилка: некоректна MAC-адреса (формат AA:BB:CC:DD:EE:FF)";
    if (port < 1 || port > 65535)                  return "Помилка: порт WoL має бути від 1 до 65535";

    nvs_handle_t h;
    if (nvs_open(NS, NVS_READWRITE, &h) != ESP_OK) return "Помилка: не вдалося відкрити NVS";
    bool ok = nvs_set_str(h, "ip", ip) == ESP_OK &&
              nvs_set_blob(h, "mac", m, 6) == ESP_OK &&
              nvs_set_u16(h, "port", (uint16_t)port) == ESP_OK &&
              nvs_commit(h) == ESP_OK;
    nvs_close(h);
    if (!ok) return "Помилка: не вдалося записати в NVS";

    std::lock_guard<std::mutex> lk(g_mtx);
    strcpy(g_cfg.ip, ip);
    memcpy(g_cfg.mac, m, 6);
    g_cfg.port = (uint16_t)port;
    return nullptr;
}

bool settings_has_password() {
    std::lock_guard<std::mutex> lk(g_mtx);
    return g_has_pass;
}

bool settings_check_password(const char *pass) {
    uint8_t salt[16], ref[32], h[32];
    {
        std::lock_guard<std::mutex> lk(g_mtx);
        if (!g_has_pass) return true;
        memcpy(salt, g_salt, 16);
        memcpy(ref, g_hash, 32);
    }
    if (!pass || !hash_pass(salt, pass, h)) return false;
    uint8_t diff = 0;
    for (int i = 0; i < 32; i++) diff |= h[i] ^ ref[i];   // порівняння за сталий час
    return diff == 0;
}

const char *settings_set_password(const char *pass) {
    size_t n = pass ? strlen(pass) : 0;
    if (n < 6 || n > 64) return "Помилка: пароль має містити 6..64 символи";

    uint8_t salt[16], h[32];
    esp_fill_random(salt, sizeof(salt));
    if (!hash_pass(salt, pass, h)) return "Помилка: не вдалося обчислити хеш пароля";

    nvs_handle_t nh;
    if (nvs_open(NS, NVS_READWRITE, &nh) != ESP_OK) return "Помилка: не вдалося відкрити NVS";
    bool ok = nvs_set_blob(nh, "pw_salt", salt, 16) == ESP_OK &&
              nvs_set_blob(nh, "pw_hash", h, 32) == ESP_OK &&
              nvs_commit(nh) == ESP_OK;
    nvs_close(nh);
    if (!ok) return "Помилка: не вдалося записати пароль в NVS";

    std::lock_guard<std::mutex> lk(g_mtx);
    memcpy(g_salt, salt, 16);
    memcpy(g_hash, h, 32);
    g_has_pass = true;
    return nullptr;
}

void settings_erase() {
    nvs_handle_t h;
    esp_err_t err = nvs_open(NS, NVS_READWRITE, &h);
    if (err == ESP_OK) {
        err = nvs_erase_all(h);
        if (err == ESP_OK) err = nvs_commit(h);
        nvs_close(h);
    } else if (err == ESP_ERR_NVS_NOT_FOUND) {
        err = ESP_OK;                      // налаштувань ще не було — стирати нічого
    }
    if (err != ESP_OK) ESP_LOGE(TAG, "Не вдалося стерти налаштування WoL: %s", esp_err_to_name(err));

    // Скинути й копію в пам'яті, щоб веб-сторінка одразу показувала значення за замовчуванням
    std::lock_guard<std::mutex> lk(g_mtx);
    load_defaults_locked();
    ESP_LOGW(TAG, "Налаштування WoL скинуто: IP 0.0.0.0, MAC 00:00:00:00:00:00, порт 9, без пароля");
}
