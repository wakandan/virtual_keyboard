#include "tailnet.h"

#include <string.h>
#include "esp_log.h"
#include "microlink.h"

static const char *TAG = "tailscale";

static microlink_t *s_ml;

static const char *state_name(microlink_state_t s)
{
    switch (s) {
    case ML_STATE_IDLE: return "idle";
    case ML_STATE_WIFI_WAIT: return "waiting_for_wifi";
    case ML_STATE_CONNECTING: return "connecting";
    case ML_STATE_REGISTERING: return "registering";
    case ML_STATE_CONNECTED: return "connected";
    case ML_STATE_RECONNECTING: return "reconnecting";
    case ML_STATE_ERROR: return "error";
    }
    return "unknown";
}

static void on_state(microlink_t *ml, microlink_state_t state, void *arg)
{
    (void)arg;
    if (state == ML_STATE_CONNECTED) {
        char ip[16];
        microlink_ip_to_str(microlink_get_vpn_ip(ml), ip);
        ESP_LOGI(TAG, "On the tailnet as %s (%s)", CONFIG_VK_DEVICE_NAME, ip);
    } else {
        ESP_LOGI(TAG, "State: %s", state_name(state));
    }
}

void tailnet_start(void)
{
    if (s_ml) {
        return;
    }
    if (strlen(CONFIG_VK_TS_AUTH_KEY) == 0) {
        ESP_LOGW(TAG, "No auth key set; local network only");
        return;
    }
    microlink_config_t cfg = {
        .auth_key = CONFIG_VK_TS_AUTH_KEY,
        .device_name = CONFIG_VK_DEVICE_NAME,
        .enable_derp = true,
        .enable_stun = true,
        .enable_disco = true,
        .max_peers = CONFIG_ML_MAX_PEERS,
    };
    s_ml = microlink_init(&cfg);
    if (!s_ml) {
        ESP_LOGE(TAG, "Couldn't start the Tailscale client");
        return;
    }
    microlink_set_state_callback(s_ml, on_state, NULL);
    if (microlink_start(s_ml) != ESP_OK) {
        ESP_LOGE(TAG, "Couldn't connect to Tailscale");
    }
}

void tailnet_rebind(void)
{
    if (s_ml) {
        ESP_LOGI(TAG, "Wi-Fi changed; moving the tunnel over");
        microlink_rebind(s_ml);
    }
}

void tailnet_get_status(tailnet_status_t *out)
{
    memset(out, 0, sizeof(*out));
    out->enabled = strlen(CONFIG_VK_TS_AUTH_KEY) > 0;
    if (!s_ml) {
        out->state = out->enabled ? "starting" : "off";
        return;
    }
    out->state = state_name(microlink_get_state(s_ml));
    if (microlink_is_connected(s_ml)) {
        microlink_ip_to_str(microlink_get_vpn_ip(s_ml), out->ip);
        out->peers = microlink_get_peer_count(s_ml);
    }
}
