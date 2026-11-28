#include "schedule.h"
#include <stdlib.h>
#include <time.h>
#include "esp_log.h"
#include "esp_netif_sntp.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "net.h"
#include "schedule_due.h"
#include "typer.h"

static const char *TAG = "schedule";

static void local_time(struct tm *out)
{
    time_t now = time(NULL);
    localtime_r(&now, out);
}

static void format_local(const struct tm *local, char out[20])
{
    strftime(out, 20, "%Y-%m-%d %H:%M:%S", local);
}

void schedule_get_status(schedule_status_t *out)
{
    struct tm local;
    local_time(&local);
    out->clock_set = schedule_clock_set(&local);
    if (out->clock_set) {
        format_local(&local, out->local);
    } else {
        out->local[0] = '\0';
    }
}

static void schedule_task(void *arg)
{
    // NTP needs a network, so start it once Wi-Fi has an address.
    while (!net_wait_connected(1000)) {
        // Wi-Fi is not up yet; keep waiting.
    }
    esp_sntp_config_t sntp = ESP_NETIF_SNTP_DEFAULT_CONFIG(CONFIG_VK_NTP_SERVER);
    sntp.wait_for_sync = false;  // the loop below watches the clock itself
    ESP_ERROR_CHECK(esp_netif_sntp_init(&sntp));

    int last_woke_day = -1;
    bool announced = false;
    for (;;) {
        vTaskDelay(pdMS_TO_TICKS(1000));
        struct tm local;
        local_time(&local);
        if (!schedule_clock_set(&local)) {
            continue;
        }
        if (!announced) {
            announced = true;
            char now[20];
            format_local(&local, now);
            ESP_LOGI(TAG, "Clock set to %s (%s); the Mac is woken daily at %02d:%02d", now, CONFIG_VK_TIMEZONE,
                     CONFIG_VK_WAKE_HOUR, CONFIG_VK_WAKE_MINUTE);
        }
        if (schedule_wake_due(&local, CONFIG_VK_WAKE_HOUR, CONFIG_VK_WAKE_MINUTE, last_woke_day)) {
            esp_err_t err = typer_wake();
            if (err == ESP_OK) {
                last_woke_day = schedule_day_key(&local);
                ESP_LOGI(TAG, "Daily wake queued");
            } else {
                ESP_LOGE(TAG, "Couldn't queue the daily wake (%s); retrying within the minute", esp_err_to_name(err));
            }
        }
    }
}

esp_err_t schedule_start(void)
{
    setenv("TZ", CONFIG_VK_TIMEZONE, 1);
    tzset();
    return xTaskCreate(schedule_task, "schedule", 4096, NULL, 2, NULL) == pdPASS ? ESP_OK : ESP_ERR_NO_MEM;
}
