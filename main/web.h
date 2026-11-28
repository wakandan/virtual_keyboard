#pragma once

#include "esp_err.h"

// Starts the web page + API on port 80 (reachable over Tailscale and, if allowed, the LAN).
esp_err_t web_start(void);
