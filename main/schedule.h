#pragma once

#include <stdbool.h>
#include "esp_err.h"

// Daily wake. Keeps the clock with NTP and, once a day at CONFIG_VK_WAKE_HOUR:
// CONFIG_VK_WAKE_MINUTE (in CONFIG_VK_TIMEZONE), queues the same wake as the
// page's Wake button. It only wakes the Mac; it never unlocks it.

esp_err_t schedule_start(void);

typedef struct {
    bool clock_set;  // NTP has set the clock
    char local[20];  // "YYYY-MM-DD HH:MM:SS" local time once the clock is set, else ""
} schedule_status_t;

void schedule_get_status(schedule_status_t *out);
