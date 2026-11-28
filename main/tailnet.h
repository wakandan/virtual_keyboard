#pragma once

#include <stdbool.h>
#include <stdint.h>

// Joins the tailnet with MicroLink (call once Wi-Fi is up).
void tailnet_start(void);
// Call after Wi-Fi reconnects so the tunnel moves to the new connection.
void tailnet_rebind(void);

typedef struct {
    bool enabled;       // an auth key is configured
    const char *state;  // "off", "connecting", "registering", "connected", ...
    char ip[16];        // 100.x.y.z once connected
    int peers;
} tailnet_status_t;
void tailnet_get_status(tailnet_status_t *out);

// True if the address is in Tailscale's 100.64.0.0/10 range (host byte order).
static inline bool tailnet_is_tailscale_ip(uint32_t ip)
{
    return (ip & 0xFFC00000u) == 0x64400000u;
}
