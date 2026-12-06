// web_cfg.cpp
#include "web_cfg.h"
#include "settings.h"
#include "wol.h"
#include <esp_http_server.h>
#include <esp_log.h>
#include <string>
#include <algorithm>
#include <string.h>
#include <stdlib.h>
#include <ctype.h>

static const char *TAG = "web";

static std::string url_decode(const char *s) {
    std::string out;
    for (; *s; s++) {
        if (*s == '+') out += ' ';
        else if (*s == '%' && isxdigit((unsigned char)s[1]) && isxdigit((unsigned char)s[2])) {
            char h[3] = {s[1], s[2], 0};
            out += (char)strtol(h, nullptr, 16);
            s += 2;
        } else out += *s;
    }
    return out;
}

static std::string html_escape(const std::string &s) {
    std::string o;
    for (char c : s) {
        switch (c) {
        case '&': o += "&amp;"; break;
        case '<': o += "&lt;"; break;
        case '>': o += "&gt;"; break;
        case '"': o += "&quot;"; break;
        case '\'': o += "&#39;"; break;
        default: o += c;
        }
    }
    return o;
}

// ---- HTTP Basic auth ----
static int b64val(char c) {
    if (c >= 'A' && c <= 'Z') return c - 'A';
    if (c >= 'a' && c <= 'z') return c - 'a' + 26;
    if (c >= '0' && c <= '9') return c - '0' + 52;
    if (c == '+') return 62;
    if (c == '/') return 63;
    return -1;
}

static bool b64_decode(const char *in, std::string &out) {
    out.clear();
    int buf = 0, bits = 0;
    for (; *in && *in != '='; in++) {
        int v = b64val(*in);
        if (v < 0) return false;
        buf = (buf << 6) | v;
        bits += 6;
        if (bits >= 8) {
            bits -= 8;
            out += (char)((buf >> bits) & 0xFF);
        }
    }
    return true;
}

static bool authorized(httpd_req_t *req) {
    if (!settings_has_password()) return true;          // пароль ще не задано
    char hdr[160];
    if (httpd_req_get_hdr_value_str(req, "Authorization", hdr, sizeof(hdr)) != ESP_OK) return false;
    if (strncmp(hdr, "Basic ", 6) != 0) return false;
    std::string dec;
    if (!b64_decode(hdr + 6, dec)) return false;
    size_t colon = dec.find(':');
    if (colon == std::string::npos) return false;
    bool ok = settings_check_password(dec.c_str() + colon + 1);   // ім'я користувача будь-яке
    std::fill(dec.begin(), dec.end(), 0);
    return ok;
}

static esp_err_t deny(httpd_req_t *req) {
    httpd_resp_set_status(req, "401 Unauthorized");
    httpd_resp_set_hdr(req, "WWW-Authenticate", "Basic realm=\"ESP32 WoL\", charset=\"UTF-8\"");
    httpd_resp_set_type(req, "text/plain; charset=utf-8");
    return httpd_resp_sendstr(req, "Потрібен пароль");
}

// Простий захист від CSRF: якщо браузер надіслав Origin, він має збігатися з Host.
static bool same_origin(httpd_req_t *req) {
    char origin[96], host[64];
    if (httpd_req_get_hdr_value_str(req, "Origin", origin, sizeof(origin)) != ESP_OK) return true;
    if (httpd_req_get_hdr_value_str(req, "Host", host, sizeof(host)) != ESP_OK) return false;
    return std::string(origin) == std::string("http://") + host;
}

// ---- сторінка ----
static std::string page(const std::string &msg) {
    pc_cfg_t c = settings_get();
    char mac[18];
    mac_to_str(c.mac, mac);
    bool has_pass = settings_has_password();

    std::string h = R"HTML(<!DOCTYPE html><html lang="uk"><head><meta charset="UTF-8">
<meta name="viewport" content="width=device-width, initial-scale=1">
<title>ESP32 Wake-on-LAN</title>
<style>
body{font-family:sans-serif;background:#121417;color:#e6edf3;display:flex;justify-content:center;padding:24px}
.c{background:#1c2128;border:1px solid #30363d;border-radius:12px;padding:20px;max-width:420px;width:100%}
label{display:block;margin-top:12px;font-size:14px}
input{width:100%;box-sizing:border-box;padding:10px;border-radius:8px;border:1px solid #30363d;background:#0d1117;color:#fff;font-size:15px}
button{width:100%;margin-top:16px;padding:11px;border:0;border-radius:8px;color:#fff;font-size:15px;font-weight:600;background:#238636}
h3{margin:20px 0 0;font-size:15px;color:#8b949e}
.w{background:#1f6feb}.m{margin-top:14px;padding:10px;border-radius:8px;background:#1f2937;border:1px solid #3b82f6}
.warn{margin-top:10px;padding:10px;border-radius:8px;background:#3d2a00;border:1px solid #d29922;font-size:14px}
small{color:#8b949e}
</style></head><body><div class="c"><h2>Wake-on-LAN</h2>)HTML";
    if (!has_pass)
        h += "<div class=\"warn\">Пароль не задано — сторінка відкрита для всіх у мережі. Задайте пароль нижче.</div>";
    if (!msg.empty()) h += "<div class=\"m\">" + html_escape(msg) + "</div>";

    h += R"HTML(<form action="/save" method="POST">
<label>IP-адреса ПК</label><input name="ip" value=")HTML";
    h += html_escape(c.ip);
    h += R"HTML(" required>
<label>MAC-адреса ПК</label><input name="mac" value=")HTML";
    h += mac;
    h += R"HTML(" placeholder="AA:BB:CC:DD:EE:FF" required>
<label>UDP-порт WoL (за замовчуванням 9)</label><input name="port" type="number" min="1" max="65535" value=")HTML";
    h += std::to_string(c.port);
    h += R"HTML(" required>
<h3>Пароль веб-інтерфейсу</h3>
<label>Новий пароль <small>(порожньо = не змінювати)</small></label><input name="pass" type="password" maxlength="64" autocomplete="new-password">
<label>Повторіть пароль</label><input name="pass2" type="password" maxlength="64" autocomplete="new-password">
<button type="submit">Зберегти налаштування</button></form>
<form action="/wake" method="POST"><button class="w" type="submit">Тест: увімкнути ПК зараз</button></form>
</div></body></html>)HTML";
    return h;
}

static esp_err_t send_page(httpd_req_t *req, const std::string &msg) {
    std::string h = page(msg);
    httpd_resp_set_type(req, "text/html; charset=utf-8");
    httpd_resp_set_hdr(req, "Cache-Control", "no-store");
    return httpd_resp_send(req, h.c_str(), HTTPD_RESP_USE_STRLEN);
}

static bool read_body(httpd_req_t *req, std::string &out) {
    size_t total = req->content_len;
    if (total == 0 || total > 1024) return false;
    out.resize(total);
    size_t got = 0;
    while (got < total) {
        int r = httpd_req_recv(req, &out[got], total - got);
        if (r <= 0) return false;
        got += r;
    }
    return true;
}

static std::string form_val(const std::string &body, const char *key) {
    char buf[200];
    if (httpd_query_key_value(body.c_str(), key, buf, sizeof(buf)) != ESP_OK) return "";
    return url_decode(buf);
}

static esp_err_t h_root(httpd_req_t *req) {
    if (!authorized(req)) return deny(req);
    return send_page(req, "");
}

static esp_err_t h_save(httpd_req_t *req) {
    if (!authorized(req)) return deny(req);
    if (!same_origin(req)) return send_page(req, "Помилка: запит з іншого сайту відхилено");
    std::string body;
    if (!read_body(req, body)) return send_page(req, "Помилка: порожній або завеликий запит");

    std::string ip = form_val(body, "ip"), mac = form_val(body, "mac"), port = form_val(body, "port");
    std::string pass = form_val(body, "pass"), pass2 = form_val(body, "pass2");
    std::fill(body.begin(), body.end(), 0);

    if (pass != pass2) return send_page(req, "Помилка: паролі не збігаються");

    const char *err = settings_set(ip.c_str(), mac.c_str(), atoi(port.c_str()));
    if (err) return send_page(req, err);

    if (!pass.empty()) {
        err = settings_set_password(pass.c_str());
        std::fill(pass.begin(), pass.end(), 0);
        std::fill(pass2.begin(), pass2.end(), 0);
        if (err) return send_page(req, err);
        return send_page(req, "Налаштування і пароль збережено (браузер попросить увійти знову)");
    }
    return send_page(req, "Налаштування збережено");
}

static esp_err_t h_wake(httpd_req_t *req) {
    if (!authorized(req)) return deny(req);
    if (!same_origin(req)) return send_page(req, "Помилка: запит з іншого сайту відхилено");
    std::string msg;
    wol_send(msg);
    return send_page(req, msg);
}

void web_cfg_start() {
    httpd_config_t cfg = HTTPD_DEFAULT_CONFIG();
    cfg.stack_size       = 6144;
    cfg.max_open_sockets = 3;      // LWIP_MAX_SOCKETS=10 ділимо з Matter, mDNS, ping і WoL    cfg.lru_purge_enable = true;   // при нестачі закривати найстаріше з'єднання
    httpd_handle_t srv = nullptr;
    if (httpd_start(&srv, &cfg) != ESP_OK) { ESP_LOGE(TAG, "httpd_start failed"); return; }

    httpd_uri_t root = {}; root.uri = "/";         root.method = HTTP_GET;  root.handler = h_root;
    httpd_uri_t save = {}; save.uri = "/save";     save.method = HTTP_POST; save.handler = h_save;
    httpd_uri_t wake = {}; wake.uri = "/wake";     wake.method = HTTP_POST; wake.handler = h_wake;
    httpd_register_uri_handler(srv, &root);
    httpd_register_uri_handler(srv, &save);
    httpd_register_uri_handler(srv, &wake);
    ESP_LOGI(TAG, "Web UI started on port %d%s", cfg.server_port,
             settings_has_password() ? "" : " (БЕЗ ПАРОЛЯ — задайте його на сторінці)");
}
