// web_cfg.cpp — веб-сторінка налаштувань
//
// Безпека:
//  - пароль необов'язковий; поки його не задано, сторінка відкрита (з попередженням);
//  - коли пароль задано — вхід через форму, сесія в cookie (HttpOnly, SameSite=Strict),
//    вихід після CONFIG_WOL_WEB_IDLE_TIMEOUT_S секунд без запитів;
//  - 5 невдалих спроб -> блокування на 60 с, далі подвоєння до 15 хв (глобально для пристрою);
//  - Host має бути IP-адресою або *.local (захист від DNS rebinding);
//  - POST з чужим Origin відхиляється (CSRF), cookie SameSite=Strict.
#include "web_cfg.h"
#include "settings.h"
#include "wol.h"
#include "diag.h"
#include <esp_http_server.h>
#include <esp_log.h>
#include <esp_timer.h>
#include <esp_random.h>
#include <lwip/sockets.h>
#include <string>
#include <algorithm>
#include <string.h>
#include <strings.h>
#include <stdlib.h>
#include <stdio.h>
#include <ctype.h>
#include "sdkconfig.h"

static const char *TAG = "web";

static constexpr int64_t IDLE_TIMEOUT_US = (int64_t)CONFIG_WOL_WEB_IDLE_TIMEOUT_S * 1000000;
static constexpr int     MAX_SESSIONS    = 4;
static constexpr int     MAX_FAILS       = 5;     // невдалих спроб до блокування
static constexpr int     LOCK_BASE_S     = 60;    // перше блокування
static constexpr int     LOCK_MAX_S      = 900;   // максимум (15 хв)
static constexpr size_t  BODY_MAX        = 1024;

static int64_t now_us() { return esp_timer_get_time(); }

// ---------------------------------------------------------------------------
// Утиліти
// ---------------------------------------------------------------------------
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

static void wipe(std::string &s) { std::fill(s.begin(), s.end(), 0); s.clear(); }

static void client_ip(httpd_req_t *req, char *out, size_t len) {
    strncpy(out, "?", len);
    sockaddr_in6 a = {};
    socklen_t al = sizeof(a);
    int fd = httpd_req_to_sockfd(req);
    if (fd < 0 || getpeername(fd, (sockaddr *)&a, &al) != 0) return;
    if (a.sin6_family == AF_INET6) inet_ntop(AF_INET6, &a.sin6_addr, out, len);
    else if (a.sin6_family == AF_INET) inet_ntop(AF_INET, &((sockaddr_in *)&a)->sin_addr, out, len);
}

// ---------------------------------------------------------------------------
// Перевірка Host і Origin
// ---------------------------------------------------------------------------
// Host має бути IP-літералом або іменем *.local. Чужий домен, перенаправлений на IP плати
// (DNS rebinding), прийде з Host = цей домен і буде відхилений.
static bool host_ok(httpd_req_t *req, char *host, size_t len) {
    if (httpd_req_get_hdr_value_str(req, "Host", host, len) != ESP_OK) return false;
    char name[64];
    if (host[0] == '[') return strchr(host, ']') != nullptr;          // IPv6-літерал
    strncpy(name, host, sizeof(name) - 1);
    name[sizeof(name) - 1] = 0;
    char *colon = strchr(name, ':');
    if (colon) *colon = 0;
    in_addr a;
    if (inet_pton(AF_INET, name, &a) == 1) return true;
    size_t n = strlen(name);
    if (n > 0 && name[n - 1] == '.') name[--n] = 0;                    // "x.local."
    return n > 6 && strcasecmp(name + n - 6, ".local") == 0;
}

// Якщо браузер надіслав Origin, він має збігатися з http://<Host>
static bool same_origin(httpd_req_t *req, const char *host) {
    char origin[96];
    if (httpd_req_get_hdr_value_str(req, "Origin", origin, sizeof(origin)) != ESP_OK) return true;
    return std::string(origin) == std::string("http://") + host;
}

// ---------------------------------------------------------------------------
// Сесії (лише в задачі httpd — обробники виконуються послідовно, м'ютекс не потрібен)
// ---------------------------------------------------------------------------
struct session_t { char tok[33]; int64_t last_us; bool used; };
static session_t g_sess[MAX_SESSIONS];
static char      g_cookie_hdr[96];       // має жити до відправки відповіді

static bool tok_eq(const char *a, const char *b) {
    uint8_t d = 0;
    for (int i = 0; i < 32; i++) d |= (uint8_t)(a[i] ^ b[i]);
    return d == 0;
}

enum class sess_state { none, valid, expired };

// Знайти сесію за cookie; дійсна — оновити час активності
static sess_state find_session(httpd_req_t *req, int *idx) {
    *idx = -1;
    char sid[40];
    size_t len = sizeof(sid);
    if (httpd_req_get_cookie_val(req, "sid", sid, &len) != ESP_OK) return sess_state::none;
    if (strlen(sid) != 32) return sess_state::expired;
    int64_t t = now_us();
    for (int i = 0; i < MAX_SESSIONS; i++) {
        if (!g_sess[i].used || !tok_eq(g_sess[i].tok, sid)) continue;
        if (t - g_sess[i].last_us > IDLE_TIMEOUT_US) {
            g_sess[i].used = false;
            return sess_state::expired;
        }
        g_sess[i].last_us = t;
        *idx = i;
        return sess_state::valid;
    }
    return sess_state::expired;                      // невідомий токен (наприклад, після перезавантаження)
}

// Нова сесія + заголовок Set-Cookie. Якщо таблиця повна — витісняється найдавніша.
static int new_session(httpd_req_t *req) {
    int slot = 0;
    for (int i = 0; i < MAX_SESSIONS; i++) {
        if (!g_sess[i].used) { slot = i; break; }
        if (g_sess[i].last_us < g_sess[slot].last_us) slot = i;
    }
    uint8_t rnd[16];
    esp_fill_random(rnd, sizeof(rnd));
    for (int i = 0; i < 16; i++) snprintf(&g_sess[slot].tok[i * 2], 3, "%02x", rnd[i]);
    g_sess[slot].last_us = now_us();
    g_sess[slot].used = true;
    snprintf(g_cookie_hdr, sizeof(g_cookie_hdr), "sid=%s; Path=/; HttpOnly; SameSite=Strict", g_sess[slot].tok);
    httpd_resp_set_hdr(req, "Set-Cookie", g_cookie_hdr);
    return slot;
}

static void drop_sessions_except(int keep) {
    for (int i = 0; i < MAX_SESSIONS; i++) if (i != keep) g_sess[i].used = false;
}

static void clear_cookie(httpd_req_t *req) {
    httpd_resp_set_hdr(req, "Set-Cookie", "sid=; Path=/; HttpOnly; SameSite=Strict; Max-Age=0");
}

// ---------------------------------------------------------------------------
// Блокування після невдалих спроб
// ---------------------------------------------------------------------------
static int     g_fails       = 0;
static int     g_lock_s      = LOCK_BASE_S;
static int64_t g_locked_until = 0;

static int lock_left_s() {
    int64_t left = g_locked_until - now_us();
    return left > 0 ? (int)((left + 999999) / 1000000) : 0;
}

static void note_fail(const char *ip) {
    g_fails++;
    ESP_LOGW(TAG, "Невірний пароль з %s (спроба %d з %d)", ip, g_fails, MAX_FAILS);
    if (g_fails >= MAX_FAILS) {
        g_locked_until = now_us() + (int64_t)g_lock_s * 1000000;
        ESP_LOGW(TAG, "Вхід заблоковано на %d с", g_lock_s);
        g_lock_s = std::min(g_lock_s * 2, LOCK_MAX_S);
        g_fails = 0;
    }
}

static void note_success() { g_fails = 0; g_lock_s = LOCK_BASE_S; g_locked_until = 0; }

// ---------------------------------------------------------------------------
// Сторінки
// ---------------------------------------------------------------------------
static const char *PAGE_HEAD = R"HTML(<!DOCTYPE html><html lang="uk"><head><meta charset="UTF-8">
<meta name="viewport" content="width=device-width, initial-scale=1">
<title>ESP32 Wake-on-LAN</title>
<style>
body{font-family:sans-serif;background:#121417;color:#e6edf3;display:flex;justify-content:center;padding:24px}
.c{background:#1c2128;border:1px solid #30363d;border-radius:12px;padding:20px;max-width:420px;width:100%}
label{display:block;margin-top:12px;font-size:14px}
input{width:100%;box-sizing:border-box;padding:10px;border-radius:8px;border:1px solid #30363d;background:#0d1117;color:#fff;font-size:15px}
button{width:100%;margin-top:16px;padding:11px;border:0;border-radius:8px;color:#fff;font-size:15px;font-weight:600;background:#238636}
h3{margin:20px 0 0;font-size:15px;color:#8b949e}
.w{background:#1f6feb}.g{background:#30363d}.m{margin-top:14px;padding:10px;border-radius:8px;background:#1f2937;border:1px solid #3b82f6}
.warn{margin-top:10px;padding:10px;border-radius:8px;background:#3d2a00;border:1px solid #d29922;font-size:14px}
pre{white-space:pre-wrap;font-size:13px;color:#8b949e;margin:8px 0 0}
small{color:#8b949e}
</style></head><body><div class="c"><h2>Wake-on-LAN</h2>)HTML";

static const char *PAGE_TAIL = "</div></body></html>";

static esp_err_t send_html(httpd_req_t *req, const char *status, const std::string &h) {
    if (status) httpd_resp_set_status(req, status);
    httpd_resp_set_type(req, "text/html; charset=utf-8");
    httpd_resp_set_hdr(req, "Cache-Control", "no-store");
    httpd_resp_set_hdr(req, "X-Frame-Options", "DENY");
    return httpd_resp_send(req, h.c_str(), h.size());
}

static esp_err_t send_login(httpd_req_t *req, const char *status, const std::string &msg) {
    std::string h = PAGE_HEAD;
    if (!msg.empty()) h += "<div class=\"m\">" + html_escape(msg) + "</div>";
    int left = lock_left_s();
    h += R"HTML(<form action="/login" method="POST">
<label>Пароль</label><input name="pass" type="password" maxlength="64" autocomplete="current-password" autofocus required>)HTML";
    h += left ? "<button type=\"submit\" disabled>Заблоковано</button>" : "<button type=\"submit\">Увійти</button>";
    h += "</form>";
    if (left)   // після закінчення блокування оновити сторінку, щоб кнопка стала активною
        h += "<script>setTimeout(function(){location.href='/'}," + std::to_string(left * 1000 + 500) + ")</script>";
    h += PAGE_TAIL;
    return send_html(req, status, h);
}

static esp_err_t send_page(httpd_req_t *req, const std::string &msg) {
    pc_cfg_t c = settings_get();
    char mac[18];
    mac_to_str(c.mac, mac);
    bool has_pass = settings_has_password();

    std::string h = PAGE_HEAD;
    if (!has_pass)
        h += "<div class=\"warn\">Пароль не задано — сторінка відкрита для всіх у мережі. Задайте пароль нижче.</div>";
    if (!msg.empty()) h += "<div class=\"m\">" + html_escape(msg) + "</div>";

    // Задані IP і MAC у сторінку не віддаються: лише хвіст у placeholder, порожнє поле = не змінювати
    bool ip_set  = ip_valid(c.ip);
    bool mac_set = !mac_is_zero(c.mac);
    h += "<form action=\"/save\" method=\"POST\"><label>IP-адреса ПК";
    if (ip_set) {
        const char *last = strrchr(c.ip, '.');
        h += " <small>(порожньо = не змінювати)</small></label><input name=\"ip\" placeholder=\"•••.•••.•••";
        h += html_escape(last ? last : "");
        h += "\" autocomplete=\"off\">";
    } else {
        h += "</label><input name=\"ip\" placeholder=\"192.168.1.10\" required>";
    }
    h += "<label>MAC-адреса ПК";
    if (mac_set) {
        h += " <small>(порожньо = не змінювати)</small></label><input name=\"mac\" placeholder=\"••:••:••:••:";
        h += mac + 12;                       // останні два байти "EE:FF"
        h += "\" autocomplete=\"off\">";
    } else {
        h += "</label><input name=\"mac\" placeholder=\"AA:BB:CC:DD:EE:FF\" required>";
    }
    h += R"HTML(
<label>UDP-порт WoL (за замовчуванням 9)</label><input name="port" type="number" min="1" max="65535" value=")HTML";
    h += std::to_string(c.port);
    h += R"HTML(" required>
<h3>Пароль веб-інтерфейсу</h3>
<label>Новий пароль <small>(8–64 символи; порожньо = не змінювати)</small></label><input name="pass" type="password" minlength="8" maxlength="64" autocomplete="new-password">
<label>Повторіть пароль</label><input name="pass2" type="password" minlength="8" maxlength="64" autocomplete="new-password">
<button type="submit">Зберегти налаштування</button></form>
<form action="/wake" method="POST"><button class="w" type="submit">Тест: увімкнути ПК зараз</button></form>)HTML";

    char st[512];
    diag_status_text(st, sizeof(st));
    h += "<h3>Стан</h3><pre>" + html_escape(st) + "</pre>";

    if (has_pass) {
        h += "<form action=\"/logout\" method=\"POST\"><button class=\"g\" type=\"submit\">Вийти</button></form>";
        h += "<small>Вихід автоматично після " + std::to_string(CONFIG_WOL_WEB_IDLE_TIMEOUT_S / 60) +
             " хв бездіяльності.</small>";
        // Через час бездіяльності перейти на сторінку входу (сервер теж закриє сесію)
        h += "<script>setTimeout(function(){location.href='/'}," +
             std::to_string((CONFIG_WOL_WEB_IDLE_TIMEOUT_S + 1) * 1000) + ")</script>";
    }
    h += PAGE_TAIL;
    return send_html(req, nullptr, h);
}

static esp_err_t redirect_root(httpd_req_t *req) {
    httpd_resp_set_status(req, "303 See Other");
    httpd_resp_set_hdr(req, "Location", "/");
    httpd_resp_set_hdr(req, "Cache-Control", "no-store");
    return httpd_resp_send(req, nullptr, 0);
}

static esp_err_t forbidden(httpd_req_t *req, const char *why) {
    char ip[48];
    client_ip(req, ip, sizeof(ip));
    ESP_LOGW(TAG, "403 з %s: %s", ip, why);
    httpd_resp_set_status(req, "403 Forbidden");
    httpd_resp_set_type(req, "text/plain; charset=utf-8");
    return httpd_resp_sendstr(req, "Запит відхилено");
}

// ---------------------------------------------------------------------------
// Тіло форми
// ---------------------------------------------------------------------------
static bool read_body(httpd_req_t *req, std::string &out) {
    size_t total = req->content_len;
    if (total == 0 || total > BODY_MAX) return false;
    out.resize(total);
    size_t got = 0;
    while (got < total) {
        int r = httpd_req_recv(req, &out[got], total - got);
        if (r <= 0) return false;
        got += r;
    }
    return true;
}

// false — значення не вмістилося в буфер (замість тихого «порожнього» значення)
static bool form_val(const std::string &body, const char *key, std::string &out) {
    char buf[256];
    out.clear();
    esp_err_t e = httpd_query_key_value(body.c_str(), key, buf, sizeof(buf));
    if (e == ESP_ERR_NOT_FOUND) return true;
    if (e != ESP_OK) return false;
    out = url_decode(buf);
    memset(buf, 0, sizeof(buf));
    return true;
}

// ---------------------------------------------------------------------------
// Обробники
// ---------------------------------------------------------------------------
// Спільна перевірка: Host, Origin (для POST), сесія. true — можна продовжувати.
// Якщо false — відповідь уже надіслано.
static bool guard(httpd_req_t *req, bool post, int *sess, esp_err_t *ret) {
    char host[64];
    *sess = -1;
    if (!host_ok(req, host, sizeof(host))) { *ret = forbidden(req, "Host"); return false; }
    if (post && !same_origin(req, host))   { *ret = forbidden(req, "Origin"); return false; }
    if (!settings_has_password()) return true;
    sess_state s = find_session(req, sess);
    if (s == sess_state::valid) return true;
    if (s == sess_state::expired) clear_cookie(req);
    *ret = send_login(req, post ? "401 Unauthorized" : nullptr,
                      s == sess_state::expired ? "Сесію завершено через бездіяльність — увійдіть знову" : "");
    return false;
}

static esp_err_t h_root(httpd_req_t *req) {
    int s; esp_err_t r;
    if (!guard(req, false, &s, &r)) return r;
    return send_page(req, "");
}

static esp_err_t h_login(httpd_req_t *req) {
    char host[64], ip[48];
    if (!host_ok(req, host, sizeof(host))) return forbidden(req, "Host");
    if (!same_origin(req, host))           return forbidden(req, "Origin");
    if (!settings_has_password())          return redirect_root(req);

    int left = lock_left_s();
    if (left) {
        static char retry[12];                       // заголовок має жити до відправки
        snprintf(retry, sizeof(retry), "%d", left);
        httpd_resp_set_hdr(req, "Retry-After", retry);
        return send_login(req, "429 Too Many Requests",
                          "Забагато невдалих спроб. Спробуйте через " + std::to_string(left) + " с");
    }

    std::string body, pass;
    bool ok = read_body(req, body) && form_val(body, "pass", pass);
    wipe(body);
    client_ip(req, ip, sizeof(ip));
    if (!ok || !settings_check_password(pass.c_str())) {
        wipe(pass);
        note_fail(ip);
        left = lock_left_s();
        return send_login(req, "401 Unauthorized",
                          left ? "Невірний пароль. Вхід заблоковано на " + std::to_string(left) + " с"
                               : std::string("Невірний пароль"));
    }
    wipe(pass);
    note_success();
    new_session(req);
    ESP_LOGI(TAG, "Вхід з %s", ip);
    return redirect_root(req);
}

static esp_err_t h_logout(httpd_req_t *req) {
    int s; esp_err_t r;
    if (!guard(req, true, &s, &r)) return r;
    if (s >= 0) g_sess[s].used = false;
    clear_cookie(req);
    return redirect_root(req);
}

static esp_err_t h_save(httpd_req_t *req) {
    int s; esp_err_t r;
    if (!guard(req, true, &s, &r)) return r;

    std::string body, ip, mac, port, pass, pass2;
    if (!read_body(req, body)) return send_page(req, "Помилка: порожній або завеликий запит");
    bool ok = form_val(body, "ip", ip) && form_val(body, "mac", mac) && form_val(body, "port", port) &&
              form_val(body, "pass", pass) && form_val(body, "pass2", pass2);
    wipe(body);
    if (!ok) { wipe(pass); wipe(pass2); return send_page(req, "Помилка: одне з полів задовге"); }
    if (pass != pass2) { wipe(pass); wipe(pass2); return send_page(req, "Помилка: паролі не збігаються"); }
    wipe(pass2);

    // Порожні IP / MAC = залишити поточні (на сторінці вони приховані)
    pc_cfg_t cur = settings_get();
    if (ip.empty())  ip = cur.ip;
    if (mac.empty()) { char m[18]; mac_to_str(cur.mac, m); mac = m; }

    const char *err = settings_set(ip.c_str(), mac.c_str(), atoi(port.c_str()));
    if (err) { wipe(pass); return send_page(req, err); }

    if (!pass.empty()) {
        err = settings_set_password(pass.c_str());
        wipe(pass);
        if (err) return send_page(req, err);
        // Новий пароль: інші сесії анулюються, поточний користувач лишається в системі
        drop_sessions_except(s);
        if (s < 0) new_session(req);
        ESP_LOGI(TAG, "Пароль веб-інтерфейсу змінено");
        return send_page(req, "Налаштування і пароль збережено");
    }
    return send_page(req, "Налаштування збережено");
}

static esp_err_t h_wake(httpd_req_t *req) {
    int s; esp_err_t r;
    if (!guard(req, true, &s, &r)) return r;
    std::string msg;
    wol_send(msg);
    return send_page(req, msg);
}

void web_cfg_start() {
    httpd_config_t cfg = HTTPD_DEFAULT_CONFIG();
    cfg.stack_size        = 6144;
    cfg.task_priority     = 3;      // нижче за задачі Matter і pc_monitor: PBKDF2 займає ~0.1-0.3 с
    cfg.max_open_sockets  = 3;      // LWIP_MAX_SOCKETS=10 ділимо з Matter, mDNS, ping і WoL
    cfg.lru_purge_enable  = true;   // при нестачі закривати найстаріше з'єднання
    cfg.recv_wait_timeout = 5;      // завислий клієнт не тримає сокет
    cfg.send_wait_timeout = 5;
    httpd_handle_t srv = nullptr;
    if (httpd_start(&srv, &cfg) != ESP_OK) { ESP_LOGE(TAG, "httpd_start failed"); return; }

    const httpd_uri_t routes[] = {
        {.uri = "/",       .method = HTTP_GET,  .handler = h_root,   .user_ctx = nullptr},
        {.uri = "/login",  .method = HTTP_POST, .handler = h_login,  .user_ctx = nullptr},
        {.uri = "/logout", .method = HTTP_POST, .handler = h_logout, .user_ctx = nullptr},
        {.uri = "/save",   .method = HTTP_POST, .handler = h_save,   .user_ctx = nullptr},
        {.uri = "/wake",   .method = HTTP_POST, .handler = h_wake,   .user_ctx = nullptr},
    };
    for (const auto &u : routes) httpd_register_uri_handler(srv, &u);

    ESP_LOGI(TAG, "Web UI started on port %d%s", cfg.server_port,
             settings_has_password() ? "" : " (БЕЗ ПАРОЛЯ — задайте його на сторінці)");
}
