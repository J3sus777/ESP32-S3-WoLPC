#pragma once
#include <stdint.h>

struct pc_cfg_t {
    char     ip[16];        // "192.168.1.10"
    uint8_t  mac[6];
    uint16_t port;          // WoL UDP-порт, за замовчуванням 9
};

void        settings_init();                     // завантажити з NVS (або значення за замовчуванням)
pc_cfg_t    settings_get();                      // копія поточних налаштувань
// nullptr = успіх, інакше текст помилки
const char *settings_set(const char *ip, const char *mac, int port);

// Пароль веб-інтерфейсу (PBKDF2-HMAC-SHA256 з сіллю; старий SHA-256 мігрується при вході)
bool        settings_has_password();
bool        settings_check_password(const char *pass);
const char *settings_set_password(const char *pass);   // nullptr = успіх

void        settings_erase();                    // стерти всі налаштування WoL (для factory reset)

bool ip_valid(const char *s);
bool mac_parse(const char *s, uint8_t out[6]);
bool mac_is_zero(const uint8_t mac[6]);
void mac_to_str(const uint8_t mac[6], char out[18]);
