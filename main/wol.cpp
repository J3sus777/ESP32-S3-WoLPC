// wol.cpp
#include "wol.h"
#include "pc_monitor.h"
#include "settings.h"
#include <esp_log.h>
#include <esp_netif.h>
#include <lwip/sockets.h>
#include <string.h>

static const char *TAG = "wol";

static bool send_to(int s, uint32_t addr_be, uint16_t port, const uint8_t *pkt, size_t len) {
    sockaddr_in a = {};
    a.sin_family      = AF_INET;
    a.sin_port        = htons(port);
    a.sin_addr.s_addr = addr_be;
    return sendto(s, pkt, len, 0, (sockaddr *)&a, sizeof(a)) == (int)len;
}

bool wol_send(std::string &msg) {
    pc_cfg_t c = settings_get();
    if (mac_is_zero(c.mac)) { msg = "Помилка: вкажіть MAC-адресу ПК"; return false; }

    uint8_t pkt[102];
    memset(pkt, 0xFF, 6);
    for (int i = 1; i <= 16; i++) memcpy(&pkt[i * 6], c.mac, 6);

    int s = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
    if (s < 0) { msg = "Помилка: не вдалося створити сокет"; return false; }
    int yes = 1;
    setsockopt(s, SOL_SOCKET, SO_BROADCAST, &yes, sizeof(yes));

    int sent = 0;

    // 1) глобальний broadcast
    sent += send_to(s, htonl(INADDR_BROADCAST), c.port, pkt, sizeof(pkt));

    // 2) broadcast вашої підмережі
    esp_netif_t *netif = esp_netif_get_handle_from_ifkey("WIFI_STA_DEF");
    esp_netif_ip_info_t info;
    if (netif && esp_netif_get_ip_info(netif, &info) == ESP_OK && info.ip.addr != 0) {
        uint32_t bc = (info.ip.addr & info.netmask.addr) | ~info.netmask.addr;
        if (bc != htonl(INADDR_BROADCAST)) sent += send_to(s, bc, c.port, pkt, sizeof(pkt));
    }

    // 3) unicast на IP ПК (корисний, якщо ARP-запис ще живий)
    if (ip_valid(c.ip)) {
        in_addr ia;
        if (inet_pton(AF_INET, c.ip, &ia) == 1) sent += send_to(s, ia.s_addr, c.port, pkt, sizeof(pkt));
    }
    close(s);

    msg = "Magic Packet надіслано (відправок: " + std::to_string(sent) + "), UDP-порт " + std::to_string(c.port);
    ESP_LOGI(TAG, "%s", msg.c_str());
    if (sent > 0) pc_monitor_note_wake();
    return sent > 0;
}