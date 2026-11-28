// Web page + API. Everything except the page itself needs the password,
// sent either as the session cookie set by /api/login or as
// "Authorization: Bearer <password>" (handy for curl and iOS Shortcuts).

#include "web.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include "cJSON.h"
#include "esp_app_desc.h"
#include "esp_heap_caps.h"
#include "esp_http_server.h"
#include "esp_log.h"
#include "esp_ota_ops.h"
#include "esp_system.h"
#include "esp_timer.h"
#include "lwip/sockets.h"
#include "mbedtls/platform_util.h"
#include "mbedtls/sha256.h"
#include "keys.h"
#include "logbuf.h"
#include "net.h"
#include "tailnet.h"
#include "typer.h"
#include "usb_hid.h"

_Static_assert(sizeof(CONFIG_VK_ACCESS_TOKEN) > 8,
               "Set CONFIG_VK_ACCESS_TOKEN (8+ characters) in sdkconfig.credentials");

static const char *TAG = "web";

extern const uint8_t index_gz_start[] asm("_binary_index_html_gz_start");
extern const uint8_t index_gz_end[] asm("_binary_index_html_gz_end");

#define MAX_TEXT_BYTES (16 * 1024)

static httpd_handle_t s_server;
static char s_session[33];
static int64_t s_last_login_fail_us;

// ---- Helpers ------------------------------------------------------------------

static void make_session_value(void)
{
    static const char salt[] = "mac-keyboard-session:";
    uint8_t hash[32];
    mbedtls_sha256_context ctx;
    mbedtls_sha256_init(&ctx);
    mbedtls_sha256_starts(&ctx, 0);
    mbedtls_sha256_update(&ctx, (const uint8_t *)salt, sizeof(salt) - 1);
    mbedtls_sha256_update(&ctx, (const uint8_t *)CONFIG_VK_ACCESS_TOKEN, strlen(CONFIG_VK_ACCESS_TOKEN));
    mbedtls_sha256_finish(&ctx, hash);
    mbedtls_sha256_free(&ctx);
    for (int i = 0; i < 16; i++) {
        sprintf(&s_session[i * 2], "%02x", hash[i]);
    }
}

static bool ct_equal(const char *a, const char *b)
{
    size_t la = strlen(a), lb = strlen(b);
    unsigned char diff = la != lb;
    for (size_t i = 0; i < la && i < lb; i++) {
        diff |= (unsigned char)(a[i] ^ b[i]);
    }
    return diff == 0;
}

static uint32_t client_ipv4(httpd_req_t *req)
{
    struct sockaddr_in6 addr;
    socklen_t len = sizeof(addr);
    if (getpeername(httpd_req_to_sockfd(req), (struct sockaddr *)&addr, &len) != 0) {
        return 0;
    }
    if (addr.sin6_family == AF_INET) {
        return ntohl(((struct sockaddr_in *)&addr)->sin_addr.s_addr);
    }
    if (addr.sin6_family == AF_INET6) {
        const uint32_t *w = addr.sin6_addr.un.u32_addr;
        if (w[0] == 0 && w[1] == 0 && w[2] == htonl(0xFFFF)) {
            return ntohl(w[3]);  // IPv4-mapped
        }
    }
    return 0;
}

static esp_err_t send_error(httpd_req_t *req, const char *status, const char *code, const char *message)
{
    cJSON *o = cJSON_CreateObject();
    cJSON_AddStringToObject(o, "error", code);
    cJSON_AddStringToObject(o, "message", message);
    char *s = cJSON_PrintUnformatted(o);
    cJSON_Delete(o);
    httpd_resp_set_status(req, status);
    httpd_resp_set_type(req, "application/json");
    httpd_resp_set_hdr(req, "Cache-Control", "no-store");
    esp_err_t r = httpd_resp_sendstr(req, s ? s : "{}");
    free(s);
    return r;
}

static esp_err_t send_json(httpd_req_t *req, cJSON *o)
{
    char *s = cJSON_PrintUnformatted(o);
    cJSON_Delete(o);
    httpd_resp_set_type(req, "application/json");
    httpd_resp_set_hdr(req, "Cache-Control", "no-store");
    esp_err_t r = httpd_resp_sendstr(req, s ? s : "{}");
    free(s);
    return r;
}

static esp_err_t send_ok(httpd_req_t *req)
{
    cJSON *o = cJSON_CreateObject();
    cJSON_AddBoolToObject(o, "ok", true);
    return send_json(req, o);
}

static bool network_allowed(httpd_req_t *req)
{
#if CONFIG_VK_ALLOW_LAN
    (void)req;
    return true;
#else
    return tailnet_is_tailscale_ip(client_ipv4(req));
#endif
}

static bool authorized(httpd_req_t *req, bool *via_bearer)
{
    char buf[128];
    *via_bearer = false;
    if (httpd_req_get_hdr_value_str(req, "Authorization", buf, sizeof(buf)) == ESP_OK &&
        strncmp(buf, "Bearer ", 7) == 0 && ct_equal(buf + 7, CONFIG_VK_ACCESS_TOKEN)) {
        *via_bearer = true;
        return true;
    }
    size_t n = sizeof(buf);
    return httpd_req_get_cookie_val(req, "vk", buf, &n) == ESP_OK && ct_equal(buf, s_session);
}

// Checks network, password, and (for cookie sessions) the anti-CSRF header.
// Returns true if the request may proceed; otherwise an error was already sent.
static bool guard(httpd_req_t *req, bool changes_something)
{
    if (!network_allowed(req)) {
        send_error(req, "403 Forbidden", "tailscale_only", "This keyboard only answers over Tailscale.");
        return false;
    }
    bool bearer;
    if (!authorized(req, &bearer)) {
        send_error(req, "401 Unauthorized", "sign_in", "Sign in with the keyboard's password.");
        return false;
    }
    if (changes_something && !bearer) {
        char x[8];
        if (httpd_req_get_hdr_value_str(req, "X-VK", x, sizeof(x)) != ESP_OK) {
            send_error(req, "403 Forbidden", "missing_header", "Requests from the page must include X-VK.");
            return false;
        }
    }
    return true;
}

// Reads the whole body into a NUL-terminated buffer. Caller frees it.
static char *read_body(httpd_req_t *req, size_t max, size_t *out_len)
{
    size_t len = req->content_len;
    if (len > max) {
        send_error(req, "413 Payload Too Large", "too_large", "That's more than the board can take at once.");
        return NULL;
    }
    char *buf = heap_caps_malloc(len + 1, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (!buf) {
        send_error(req, "500 Internal Server Error", "no_memory", "The board is out of memory.");
        return NULL;
    }
    size_t got = 0;
    int timeouts = 0;
    while (got < len) {
        int r = httpd_req_recv(req, buf + got, len - got);
        if (r == HTTPD_SOCK_ERR_TIMEOUT && ++timeouts < 5) {
            continue;
        }
        if (r <= 0) {
            free(buf);
            send_error(req, "400 Bad Request", "body", "The request body didn't arrive.");
            return NULL;
        }
        got += r;
    }
    buf[len] = '\0';
    *out_len = len;
    return buf;
}

static void wipe_free(char *buf, size_t len)
{
    if (buf) {
        mbedtls_platform_zeroize(buf, len);
        free(buf);
    }
}

static void restart_cb(void *arg)
{
    (void)arg;
    esp_restart();
}

static void restart_soon(void)
{
    static esp_timer_handle_t t;
    if (!t) {
        const esp_timer_create_args_t a = {.callback = restart_cb, .name = "restart"};
        esp_timer_create(&a, &t);
    }
    esp_timer_start_once(t, 800 * 1000);
}

// ---- Page -----------------------------------------------------------------------

static esp_err_t h_index(httpd_req_t *req)
{
    if (!network_allowed(req)) {
        httpd_resp_set_status(req, "403 Forbidden");
        return httpd_resp_sendstr(req, "This keyboard only answers over Tailscale.");
    }
    httpd_resp_set_type(req, "text/html; charset=utf-8");
    httpd_resp_set_hdr(req, "Content-Encoding", "gzip");
    httpd_resp_set_hdr(req, "Cache-Control", "no-cache");
    httpd_resp_set_hdr(req, "X-Content-Type-Options", "nosniff");
    httpd_resp_set_hdr(req, "Referrer-Policy", "no-referrer");
    httpd_resp_set_hdr(req, "Content-Security-Policy",
                       "default-src 'self'; script-src 'self' 'unsafe-inline'; style-src 'self' 'unsafe-inline'; "
                       "img-src 'self' data:; connect-src 'self' ws: wss:; frame-ancestors 'none'");
    return httpd_resp_send(req, (const char *)index_gz_start, index_gz_end - index_gz_start);
}

// ---- Session ----------------------------------------------------------------------

static esp_err_t h_login(httpd_req_t *req)
{
    if (!network_allowed(req)) {
        return send_error(req, "403 Forbidden", "tailscale_only", "This keyboard only answers over Tailscale.");
    }
    int64_t now = esp_timer_get_time();
    if (s_last_login_fail_us && now - s_last_login_fail_us < 1000 * 1000) {
        return send_error(req, "429 Too Many Requests", "slow_down", "Wait a second and try again.");
    }
    size_t len;
    char *body = read_body(req, 512, &len);
    if (!body) {
        return ESP_OK;
    }
    cJSON *j = cJSON_Parse(body);
    const cJSON *pw = cJSON_GetObjectItem(j, "password");
    bool ok = cJSON_IsString(pw) && ct_equal(pw->valuestring, CONFIG_VK_ACCESS_TOKEN);
    if (cJSON_IsString(pw)) {
        mbedtls_platform_zeroize(pw->valuestring, strlen(pw->valuestring));
    }
    cJSON_Delete(j);
    wipe_free(body, len);
    if (!ok) {
        s_last_login_fail_us = now;
        ESP_LOGW(TAG, "Wrong password from the web page");
        return send_error(req, "401 Unauthorized", "wrong_password", "That password isn't right.");
    }
    char cookie[96];
    snprintf(cookie, sizeof(cookie), "vk=%s; Path=/; Max-Age=31536000; HttpOnly; SameSite=Strict", s_session);
    httpd_resp_set_hdr(req, "Set-Cookie", cookie);
    return send_ok(req);
}

static esp_err_t h_logout(httpd_req_t *req)
{
    httpd_resp_set_hdr(req, "Set-Cookie", "vk=; Path=/; Max-Age=0; HttpOnly; SameSite=Strict");
    return send_ok(req);
}

// ---- Status -------------------------------------------------------------------------

static esp_err_t h_status(httpd_req_t *req)
{
    if (!guard(req, false)) {
        return ESP_OK;
    }
    int64_t now = esp_timer_get_time();
    usb_status_t usb;
    typer_status_t ty;
    tailnet_status_t ts;
    net_status_t wifi;
    usb_hid_get_status(&usb);
    typer_get_status(&ty);
    tailnet_get_status(&ts);
    net_get_status(&wifi);

    cJSON *o = cJSON_CreateObject();

    cJSON *mac = cJSON_AddObjectToObject(o, "mac");
    const char *state = usb.suspended ? "asleep" : (usb.mounted ? "awake" : "disconnected");
    cJSON_AddStringToObject(mac, "state", state);
    cJSON_AddBoolToObject(mac, "remote_wake", usb.remote_wakeup_en);
    cJSON_AddBoolToObject(mac, "caps_lock", usb.caps_lock);
    cJSON_AddNumberToObject(mac, "since_s", usb.changed_us ? (double)((now - usb.changed_us) / 1000000) : -1);
    cJSON_AddNumberToObject(mac, "sleeps", usb.suspend_count);

    cJSON *typing = cJSON_AddObjectToObject(o, "typing");
    cJSON_AddBoolToObject(typing, "busy", ty.busy || ty.queued_bytes > 0);
    cJSON_AddNumberToObject(typing, "typed", ty.typed);
    cJSON_AddNumberToObject(typing, "total", ty.total);
    cJSON_AddNumberToObject(typing, "skipped", ty.skipped);
    cJSON_AddNumberToObject(typing, "queued", ty.queued_bytes);

    cJSON *wake = cJSON_AddObjectToObject(o, "last_wake");
    cJSON_AddStringToObject(wake, "result", ty.last_wake);
    cJSON_AddNumberToObject(wake, "ago_s", ty.last_wake_us ? (double)((now - ty.last_wake_us) / 1000000) : -1);

    cJSON *t = cJSON_AddObjectToObject(o, "tailscale");
    cJSON_AddBoolToObject(t, "enabled", ts.enabled);
    cJSON_AddStringToObject(t, "state", ts.state);
    cJSON_AddStringToObject(t, "ip", ts.ip);
    cJSON_AddNumberToObject(t, "peers", ts.peers);
    cJSON_AddStringToObject(t, "name", CONFIG_VK_DEVICE_NAME);

    cJSON *w = cJSON_AddObjectToObject(o, "wifi");
    cJSON_AddBoolToObject(w, "connected", wifi.connected);
    cJSON_AddStringToObject(w, "ssid", wifi.ssid);
    cJSON_AddStringToObject(w, "ip", wifi.ip);
    cJSON_AddNumberToObject(w, "rssi", wifi.rssi);
    cJSON_AddStringToObject(w, "problem", wifi.last_problem);

    cJSON *b = cJSON_AddObjectToObject(o, "board");
    cJSON_AddStringToObject(b, "version", esp_app_get_description()->version);
    cJSON_AddNumberToObject(b, "uptime_s", (double)(now / 1000000));
    cJSON_AddNumberToObject(b, "heap", esp_get_free_heap_size());

    cJSON_AddBoolToObject(o, "wol", strlen(CONFIG_VK_MAC_WOL_ADDR) > 0);
    cJSON_AddStringToObject(o, "screen_url", CONFIG_VK_MAC_SCREEN_URL);
    cJSON_AddStringToObject(o, "via", tailnet_is_tailscale_ip(client_ipv4(req)) ? "tailscale" : "lan");
    return send_json(req, o);
}

// ---- Actions -------------------------------------------------------------------------

static esp_err_t h_wake(httpd_req_t *req)
{
    if (!guard(req, true)) {
        return ESP_OK;
    }
    // Optional body: seconds to wait before waking (for testing a sleeping Mac).
    int delay_s = 0;
    if (req->content_len > 0 && req->content_len < 8) {
        char buf[8] = {0};
        if (httpd_req_recv(req, buf, req->content_len) > 0) {
            delay_s = atoi(buf);
        }
    }
    if (delay_s > 0) {
        if (delay_s > 120 || typer_wake_after((uint32_t)delay_s * 1000) != ESP_OK) {
            return send_error(req, "400 Bad Request", "bad_delay", "Use a delay of 1 to 120 seconds.");
        }
        ESP_LOGI(TAG, "Will wake the Mac in %d s", delay_s);
        return send_ok(req);
    }
    if (typer_wake() != ESP_OK) {
        return send_error(req, "503 Service Unavailable", "busy", "The board is busy. Try again.");
    }
    return send_ok(req);
}

static esp_err_t h_unlock(httpd_req_t *req)
{
    if (!guard(req, true)) {
        return ESP_OK;
    }
    size_t len;
    char *body = read_body(req, 1024, &len);
    if (!body) {
        return ESP_OK;
    }
    cJSON *j = cJSON_Parse(body);
    wipe_free(body, len);
    const cJSON *pw = cJSON_GetObjectItem(j, "password");
    bool force = cJSON_IsTrue(cJSON_GetObjectItem(j, "force"));
    esp_err_t result = ESP_OK;

    usb_status_t usb;
    usb_hid_get_status(&usb);
    if (!cJSON_IsString(pw) || pw->valuestring[0] == '\0') {
        result = send_error(req, "400 Bad Request", "no_password", "Enter your Mac's login password.");
    } else if (!usb.mounted && !usb.suspended) {
        result = send_error(req, "409 Conflict", "disconnected", "The board isn't plugged into your Mac.");
    } else if (!usb.suspended && !force) {
        // Typing a password into an unlocked Mac would land in whatever app is open.
        result = send_error(req, "409 Conflict", "awake",
                            "Your Mac is already awake. If it isn't showing the lock screen, "
                            "the password will be typed into whatever is open.");
    } else if (typer_unlock(pw->valuestring, strlen(pw->valuestring)) != ESP_OK) {
        result = send_error(req, "503 Service Unavailable", "busy", "The board is busy. Try again.");
    } else {
        ESP_LOGI(TAG, "Unlock requested");
        result = send_ok(req);
    }
    if (cJSON_IsString(pw)) {
        mbedtls_platform_zeroize(pw->valuestring, strlen(pw->valuestring));
    }
    cJSON_Delete(j);
    return result;
}

static esp_err_t h_type(httpd_req_t *req)
{
    if (!guard(req, true)) {
        return ESP_OK;
    }
    size_t len;
    char *body = read_body(req, MAX_TEXT_BYTES, &len);
    if (!body) {
        return ESP_OK;
    }
    esp_err_t err = typer_text(body, len);
    wipe_free(body, len);
    if (err != ESP_OK) {
        return send_error(req, "503 Service Unavailable", "busy",
                          "There's already a lot queued. Wait for it to finish or press Stop.");
    }
    cJSON *o = cJSON_CreateObject();
    cJSON_AddBoolToObject(o, "ok", true);
    cJSON_AddNumberToObject(o, "chars", len);
    return send_json(req, o);
}

static esp_err_t h_key(httpd_req_t *req)
{
    if (!guard(req, true)) {
        return ESP_OK;
    }
    size_t len;
    char *body = read_body(req, 95, &len);
    if (!body) {
        return ESP_OK;
    }
    uint8_t mods, keys[6];
    int n;
    bool ok = keys_parse_combo(body, &mods, keys, &n);
    free(body);
    if (!ok) {
        return send_error(req, "400 Bad Request", "unknown_key",
                          "Unknown key or shortcut. Examples: return, cmd+space, ctrl+cmd+q, f5.");
    }
    if (typer_combo(mods, keys) != ESP_OK) {
        return send_error(req, "503 Service Unavailable", "busy", "The board is busy. Try again.");
    }
    return send_ok(req);
}

static esp_err_t h_stop(httpd_req_t *req)
{
    if (!guard(req, true)) {
        return ESP_OK;
    }
    typer_stop();
    return send_ok(req);
}

static esp_err_t h_wol(httpd_req_t *req)
{
    if (!guard(req, true)) {
        return ESP_OK;
    }
    if (strlen(CONFIG_VK_MAC_WOL_ADDR) == 0) {
        return send_error(req, "409 Conflict", "no_wol_address", "Add your Mac's Wi-Fi address to the settings first.");
    }
    if (net_send_wol(CONFIG_VK_MAC_WOL_ADDR) != ESP_OK) {
        return send_error(req, "500 Internal Server Error", "wol_failed", "Couldn't send the Wake-on-LAN packet.");
    }
    return send_ok(req);
}

static esp_err_t h_logs(httpd_req_t *req)
{
    if (!guard(req, false)) {
        return ESP_OK;
    }
    char *buf = heap_caps_malloc(32 * 1024, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (!buf) {
        return send_error(req, "500 Internal Server Error", "no_memory", "The board is out of memory.");
    }
    size_t n = logbuf_read(buf, 32 * 1024);
    httpd_resp_set_type(req, "text/plain; charset=utf-8");
    httpd_resp_set_hdr(req, "Cache-Control", "no-store");
    esp_err_t r = httpd_resp_send(req, buf, n);
    free(buf);
    return r;
}

static esp_err_t h_reboot(httpd_req_t *req)
{
    if (!guard(req, true)) {
        return ESP_OK;
    }
    ESP_LOGW(TAG, "Restart requested from the web page");
    restart_soon();
    return send_ok(req);
}

// Firmware update: POST the raw .bin. The new image must confirm itself after
// booting (see app_main), or the board rolls back to this one.
static esp_err_t h_ota(httpd_req_t *req)
{
    if (!guard(req, true)) {
        return ESP_OK;
    }
    const esp_partition_t *part = esp_ota_get_next_update_partition(NULL);
    if (!part || req->content_len == 0 || req->content_len > part->size) {
        return send_error(req, "400 Bad Request", "bad_image", "Send the firmware .bin file from the build folder.");
    }
    esp_ota_handle_t ota;
    esp_err_t begin = esp_ota_begin(part, OTA_WITH_SEQUENTIAL_WRITES, &ota);
    if (begin == ESP_ERR_OTA_ROLLBACK_INVALID_STATE) {
        return send_error(req, "409 Conflict", "ota_on_trial",
                          "The board is still checking its new firmware. Try again in a minute.");
    }
    if (begin != ESP_OK) {
        return send_error(req, "500 Internal Server Error", "ota_begin", "Couldn't start the update.");
    }
    ESP_LOGI(TAG, "Firmware update: receiving %u bytes", (unsigned)req->content_len);
    char *buf = malloc(4096);
    size_t remaining = req->content_len;
    int timeouts = 0;
    bool failed = buf == NULL;
    while (!failed && remaining > 0) {
        int r = httpd_req_recv(req, buf, remaining < 4096 ? remaining : 4096);
        if (r == HTTPD_SOCK_ERR_TIMEOUT && ++timeouts < 10) {
            continue;
        }
        if (r <= 0 || esp_ota_write(ota, buf, r) != ESP_OK) {
            failed = true;
            break;
        }
        remaining -= r;
    }
    free(buf);
    if (failed) {
        esp_ota_abort(ota);
        return send_error(req, "400 Bad Request", "ota_transfer", "The upload was interrupted. Nothing changed.");
    }
    if (esp_ota_end(ota) != ESP_OK || esp_ota_set_boot_partition(part) != ESP_OK) {
        return send_error(req, "400 Bad Request", "ota_invalid", "That file isn't valid firmware. Nothing changed.");
    }
    ESP_LOGI(TAG, "Firmware update written; restarting");
    restart_soon();
    return send_ok(req);
}

// ---- Live control over WebSocket --------------------------------------------------
// Binary frames, first byte is the command:
//   1 usage        key down          2 usage        key up
//   3 dx dy (i16)  move pointer      4 buttons      set mouse buttons
//   5 v h (i8)     scroll            6              release everything
//   7 text...      type text         8 mods keys..  shortcut
//   9              wake

static bool same_origin(httpd_req_t *req)
{
    char origin[128], host[96];
    if (httpd_req_get_hdr_value_str(req, "Origin", origin, sizeof(origin)) != ESP_OK) {
        return true;  // not a browser
    }
    if (httpd_req_get_hdr_value_str(req, "Host", host, sizeof(host)) != ESP_OK) {
        return false;
    }
    const char *o = strstr(origin, "://");
    return o && strcasecmp(o + 3, host) == 0;
}

static void handle_ws_frame(const uint8_t *p, size_t n)
{
    if (n == 0) {
        return;
    }
    switch (p[0]) {
    case 1:
    case 2:
        if (n >= 2) {
            typer_key(p[1], p[0] == 1);
        }
        break;
    case 3:
        if (n >= 5) {
            typer_mouse_move((int16_t)(p[1] | (p[2] << 8)), (int16_t)(p[3] | (p[4] << 8)));
        }
        break;
    case 4:
        if (n >= 2) {
            typer_mouse_buttons(p[1]);
        }
        break;
    case 5:
        if (n >= 3) {
            typer_mouse_wheel((int8_t)p[1], (int8_t)p[2]);
        }
        break;
    case 6:
        typer_release_all();
        break;
    case 7:
        typer_text((const char *)p + 1, n - 1);
        break;
    case 8:
        if (n >= 2) {
            uint8_t keys[6] = {0};
            for (size_t i = 2; i < n && i < 8; i++) {
                keys[i - 2] = p[i];
            }
            typer_combo(p[1], keys);
        }
        break;
    case 9:
        typer_wake();
        break;
    default:
        break;
    }
}

static esp_err_t h_ws(httpd_req_t *req)
{
    if (req->method == HTTP_GET) {
        bool bearer;
        if (!network_allowed(req) || !same_origin(req) || !authorized(req, &bearer)) {
            ESP_LOGW(TAG, "Rejected live-control connection");
            return ESP_FAIL;  // closes the socket
        }
        ESP_LOGI(TAG, "Live control connected");
        return ESP_OK;
    }
    httpd_ws_frame_t f = {0};
    esp_err_t err = httpd_ws_recv_frame(req, &f, 0);
    if (err != ESP_OK) {
        return err;
    }
    uint8_t buf[512];
    if (f.len > sizeof(buf)) {
        return ESP_FAIL;
    }
    f.payload = buf;
    if (f.len && (err = httpd_ws_recv_frame(req, &f, f.len)) != ESP_OK) {
        return err;
    }
    if (f.type == HTTPD_WS_TYPE_BINARY) {
        handle_ws_frame(buf, f.len);
    }
    return ESP_OK;
}

// If a live-control page disconnects mid-press, don't leave keys stuck down.
static void on_close(httpd_handle_t hd, int fd)
{
    if (httpd_ws_get_fd_info(hd, fd) == HTTPD_WS_CLIENT_WEBSOCKET) {
        ESP_LOGI(TAG, "Live control disconnected");
        typer_release_all();
    }
    close(fd);
}

// ---- Server ---------------------------------------------------------------------------

esp_err_t web_start(void)
{
    make_session_value();

    httpd_config_t cfg = HTTPD_DEFAULT_CONFIG();
    cfg.max_uri_handlers = 20;
    cfg.max_open_sockets = 7;
    cfg.lru_purge_enable = true;
    cfg.stack_size = 8192;
    cfg.recv_wait_timeout = 15;
    cfg.send_wait_timeout = 15;
    cfg.close_fn = on_close;
    esp_err_t err = httpd_start(&s_server, &cfg);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "Web server failed to start: %s", esp_err_to_name(err));
        return err;
    }

    const httpd_uri_t routes[] = {
        {.uri = "/", .method = HTTP_GET, .handler = h_index},
        {.uri = "/api/status", .method = HTTP_GET, .handler = h_status},
        {.uri = "/api/login", .method = HTTP_POST, .handler = h_login},
        {.uri = "/api/logout", .method = HTTP_POST, .handler = h_logout},
        {.uri = "/api/wake", .method = HTTP_POST, .handler = h_wake},
        {.uri = "/api/unlock", .method = HTTP_POST, .handler = h_unlock},
        {.uri = "/api/type", .method = HTTP_POST, .handler = h_type},
        {.uri = "/api/key", .method = HTTP_POST, .handler = h_key},
        {.uri = "/api/stop", .method = HTTP_POST, .handler = h_stop},
        {.uri = "/api/wol", .method = HTTP_POST, .handler = h_wol},
        {.uri = "/api/logs", .method = HTTP_GET, .handler = h_logs},
        {.uri = "/api/reboot", .method = HTTP_POST, .handler = h_reboot},
        {.uri = "/api/ota", .method = HTTP_POST, .handler = h_ota},
        {.uri = "/ws", .method = HTTP_GET, .handler = h_ws, .is_websocket = true},
    };
    for (size_t i = 0; i < sizeof(routes) / sizeof(routes[0]); i++) {
        httpd_register_uri_handler(s_server, &routes[i]);
    }
    ESP_LOGI(TAG, "Web page ready on port 80");
    return ESP_OK;
}
