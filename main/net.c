#include "net.h"

#include <stdio.h>
#include <string.h>
#include "esp_event.h"
#include "esp_log.h"
#include "esp_netif.h"
#include "esp_timer.h"
#include "esp_wifi.h"
#include "freertos/FreeRTOS.h"
#include "freertos/event_groups.h"
#include "lwip/sockets.h"
#include "mdns.h"

static const char *TAG = "wifi";

#define BIT_CONNECTED BIT0

static EventGroupHandle_t s_events;
static esp_netif_t *s_netif;
static esp_timer_handle_t s_retry_timer;
static uint32_t s_retry_ms = 1000;
static bool s_had_ip;
static volatile bool s_reconnected;
static const char *volatile s_last_problem = "";

static const char *reason_hint(uint8_t reason)
{
    switch (reason) {
    case WIFI_REASON_NO_AP_FOUND:
        return "Network not found. Check the name, and that it's a 2.4 GHz network.";
    case WIFI_REASON_AUTH_FAIL:
    case WIFI_REASON_4WAY_HANDSHAKE_TIMEOUT:
    case WIFI_REASON_HANDSHAKE_TIMEOUT:
        return "Wi-Fi password rejected.";
    case WIFI_REASON_ASSOC_FAIL:
    case WIFI_REASON_AUTH_EXPIRE:
        return "The router refused the connection.";
    case WIFI_REASON_BEACON_TIMEOUT:
        return "Lost the Wi-Fi signal.";
    default:
        return "Wi-Fi dropped.";
    }
}

static void retry_cb(void *arg)
{
    (void)arg;
    esp_wifi_connect();
}

static void on_event(void *arg, esp_event_base_t base, int32_t id, void *data)
{
    (void)arg;
    if (base == WIFI_EVENT && id == WIFI_EVENT_STA_START) {
        esp_wifi_connect();
    } else if (base == WIFI_EVENT && id == WIFI_EVENT_STA_DISCONNECTED) {
        wifi_event_sta_disconnected_t *d = data;
        xEventGroupClearBits(s_events, BIT_CONNECTED);
        s_last_problem = reason_hint(d->reason);
        ESP_LOGW(TAG, "Disconnected (reason %d): %s Retrying in %lu ms",
                 d->reason, s_last_problem, (unsigned long)s_retry_ms);
        esp_timer_start_once(s_retry_timer, (uint64_t)s_retry_ms * 1000);
        s_retry_ms = s_retry_ms * 2 > 30000 ? 30000 : s_retry_ms * 2;
    } else if (base == IP_EVENT && id == IP_EVENT_STA_GOT_IP) {
        ip_event_got_ip_t *e = data;
        ESP_LOGI(TAG, "Connected, IP " IPSTR, IP2STR(&e->ip_info.ip));
        s_retry_ms = 1000;
        s_last_problem = "";
        if (s_had_ip) {
            s_reconnected = true;
        }
        s_had_ip = true;
        xEventGroupSetBits(s_events, BIT_CONNECTED);
    }
}

static void start_mdns(void)
{
    if (mdns_init() != ESP_OK) {
        ESP_LOGW(TAG, "mDNS unavailable");
        return;
    }
    mdns_hostname_set(CONFIG_VK_DEVICE_NAME);
    mdns_instance_name_set("Mac keyboard");
    mdns_service_add(NULL, "_http", "_tcp", 80, NULL, 0);
    ESP_LOGI(TAG, "Local address: http://%s.local", CONFIG_VK_DEVICE_NAME);
}

esp_err_t net_start(void)
{
    if (strlen(CONFIG_VK_WIFI_SSID) == 0) {
        ESP_LOGE(TAG, "No Wi-Fi network set. Fill in sdkconfig.credentials and rebuild.");
        s_last_problem = "No Wi-Fi network configured.";
    }
    s_events = xEventGroupCreate();
    ESP_ERROR_CHECK(esp_netif_init());
    ESP_ERROR_CHECK(esp_event_loop_create_default());
    s_netif = esp_netif_create_default_wifi_sta();
    esp_netif_set_hostname(s_netif, CONFIG_VK_DEVICE_NAME);

    wifi_init_config_t init = WIFI_INIT_CONFIG_DEFAULT();
    ESP_ERROR_CHECK(esp_wifi_init(&init));
    ESP_ERROR_CHECK(esp_event_handler_instance_register(WIFI_EVENT, ESP_EVENT_ANY_ID, on_event, NULL, NULL));
    ESP_ERROR_CHECK(esp_event_handler_instance_register(IP_EVENT, IP_EVENT_STA_GOT_IP, on_event, NULL, NULL));

    const esp_timer_create_args_t targs = {.callback = retry_cb, .name = "wifi_retry"};
    ESP_ERROR_CHECK(esp_timer_create(&targs, &s_retry_timer));

    wifi_config_t wc = {0};
    strncpy((char *)wc.sta.ssid, CONFIG_VK_WIFI_SSID, sizeof(wc.sta.ssid) - 1);
    strncpy((char *)wc.sta.password, CONFIG_VK_WIFI_PASSWORD, sizeof(wc.sta.password) - 1);
    wc.sta.threshold.authmode = strlen(CONFIG_VK_WIFI_PASSWORD) ? WIFI_AUTH_WPA2_PSK : WIFI_AUTH_OPEN;
    wc.sta.pmf_cfg.capable = true;
    wc.sta.sae_pwe_h2e = WPA3_SAE_PWE_BOTH;

    ESP_ERROR_CHECK(esp_wifi_set_mode(WIFI_MODE_STA));
    ESP_ERROR_CHECK(esp_wifi_set_storage(WIFI_STORAGE_RAM));
    ESP_ERROR_CHECK(esp_wifi_set_config(WIFI_IF_STA, &wc));
    ESP_ERROR_CHECK(esp_wifi_start());
    // Power save adds 100-300 ms per packet; the board runs on USB power anyway.
    esp_wifi_set_ps(WIFI_PS_NONE);

    start_mdns();
    ESP_LOGI(TAG, "Joining \"%s\"...", CONFIG_VK_WIFI_SSID);
    return ESP_OK;
}

bool net_wait_connected(uint32_t timeout_ms)
{
    return xEventGroupWaitBits(s_events, BIT_CONNECTED, pdFALSE, pdTRUE, pdMS_TO_TICKS(timeout_ms)) & BIT_CONNECTED;
}

bool net_is_connected(void)
{
    return (xEventGroupGetBits(s_events) & BIT_CONNECTED) != 0;
}

bool net_take_reconnected(void)
{
    if (s_reconnected) {
        s_reconnected = false;
        return true;
    }
    return false;
}

void net_get_status(net_status_t *out)
{
    memset(out, 0, sizeof(*out));
    out->connected = net_is_connected();
    out->last_problem = s_last_problem;
    strncpy(out->ssid, CONFIG_VK_WIFI_SSID, sizeof(out->ssid) - 1);
    if (out->connected) {
        wifi_ap_record_t ap;
        if (esp_wifi_sta_get_ap_info(&ap) == ESP_OK) {
            out->rssi = ap.rssi;
        }
        esp_netif_ip_info_t ip;
        if (esp_netif_get_ip_info(s_netif, &ip) == ESP_OK) {
            snprintf(out->ip, sizeof(out->ip), IPSTR, IP2STR(&ip.ip));
        }
    }
}

esp_err_t net_send_wol(const char *mac_str)
{
    unsigned int m[6];
    if (!mac_str || sscanf(mac_str, "%x:%x:%x:%x:%x:%x", &m[0], &m[1], &m[2], &m[3], &m[4], &m[5]) != 6) {
        return ESP_ERR_INVALID_ARG;
    }
    if (!net_is_connected()) {
        return ESP_ERR_INVALID_STATE;
    }
    uint8_t pkt[102];
    memset(pkt, 0xFF, 6);
    for (int i = 0; i < 16; i++) {
        for (int j = 0; j < 6; j++) {
            pkt[6 + i * 6 + j] = (uint8_t)m[j];
        }
    }

    int sock = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
    if (sock < 0) {
        return ESP_FAIL;
    }
    int yes = 1;
    setsockopt(sock, SOL_SOCKET, SO_BROADCAST, &yes, sizeof(yes));

    // Send to the subnet broadcast and the global broadcast, ports 9 and 7.
    esp_netif_ip_info_t ip;
    uint32_t targets[2] = {htonl(INADDR_BROADCAST), htonl(INADDR_BROADCAST)};
    if (esp_netif_get_ip_info(s_netif, &ip) == ESP_OK) {
        targets[0] = ip.ip.addr | ~ip.netmask.addr;
    }
    const uint16_t ports[2] = {9, 7};
    int sent = 0;
    for (int t = 0; t < 2; t++) {
        for (int p = 0; p < 2; p++) {
            struct sockaddr_in to = {
                .sin_family = AF_INET,
                .sin_port = htons(ports[p]),
                .sin_addr.s_addr = targets[t],
            };
            if (sendto(sock, pkt, sizeof(pkt), 0, (struct sockaddr *)&to, sizeof(to)) == sizeof(pkt)) {
                sent++;
            }
        }
    }
    close(sock);
    ESP_LOGI(TAG, "Wake-on-LAN sent to %s (%d packets)", mac_str, sent);
    return sent ? ESP_OK : ESP_FAIL;
}
