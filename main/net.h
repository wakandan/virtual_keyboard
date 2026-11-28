#pragma once

#include <stdbool.h>
#include <stdint.h>
#include "esp_err.h"

esp_err_t net_start(void);
bool net_wait_connected(uint32_t timeout_ms);
bool net_is_connected(void);
// True once after Wi-Fi came back following a drop (so Tailscale can rebind).
bool net_take_reconnected(void);

typedef struct {
    bool connected;
    char ssid[33];
    char ip[16];
    int rssi;
    const char *last_problem;  // human-readable reason for the last disconnect, or ""
} net_status_t;
void net_get_status(net_status_t *out);

// Send a Wake-on-LAN magic packet on the local network. mac = "aa:bb:cc:dd:ee:ff".
esp_err_t net_send_wol(const char *mac);
