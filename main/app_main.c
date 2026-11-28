#include <string.h>
#include "esp_app_desc.h"
#include "esp_log.h"
#include "esp_ota_ops.h"
#include "esp_system.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "nvs_flash.h"
#include "board_led.h"
#include "logbuf.h"
#include "net.h"
#include "schedule.h"
#include "serial_cmd.h"
#include "tailnet.h"
#include "typer.h"
#include "usb_hid.h"
#include "web.h"

static const char *TAG = "main";

#define SECONDS(s) ((int64_t)(s) * 1000 * 1000)

static bool s_on_trial;  // freshly updated firmware that hasn't proven itself yet

static void check_trial(void)
{
    esp_ota_img_states_t st;
    if (esp_ota_get_state_partition(esp_ota_get_running_partition(), &st) == ESP_OK &&
        st == ESP_OTA_IMG_PENDING_VERIFY) {
        s_on_trial = true;
        ESP_LOGW(TAG, "New firmware on trial; it confirms itself once it's online");
    }
}

static void log_status(void)
{
    usb_status_t usb;
    net_status_t wifi;
    tailnet_status_t ts;
    schedule_status_t sched;
    usb_hid_get_status(&usb);
    net_get_status(&wifi);
    tailnet_get_status(&ts);
    schedule_get_status(&sched);
    ESP_LOGI(TAG, "Mac %s | Wi-Fi %s %d dBm | Tailscale %s %s | clock %s | free heap %lu",
             usb.suspended ? "asleep" : (usb.mounted ? "awake" : "not connected"),
             wifi.connected ? wifi.ip : "offline", wifi.rssi,
             ts.state, ts.ip, sched.clock_set ? sched.local : "not set",
             (unsigned long)esp_get_free_heap_size());
}

void app_main(void)
{
    logbuf_init();
    // MicroLink logs every path probe, the whole relay map and a heartbeat every
    // few seconds. Keep the log readable: warnings only, errors only for the chattiest.
    static const char *const chatty[] = {"ml_net_io", "ml_stun", "ml_udp", "ml_coord"};
    for (size_t i = 0; i < sizeof(chatty) / sizeof(chatty[0]); i++) {
        esp_log_level_set(chatty[i], ESP_LOG_WARN);
    }
    static const char *const noisy[] = {"ml_derp", "ml_wg_mgr", "httpd_uri", "httpd_txrx"};
    for (size_t i = 0; i < sizeof(noisy) / sizeof(noisy[0]); i++) {
        esp_log_level_set(noisy[i], ESP_LOG_ERROR);
    }
    ESP_LOGI(TAG, "Mac keyboard %s", esp_app_get_description()->version);

    esp_err_t err = nvs_flash_init();
    if (err == ESP_ERR_NVS_NO_FREE_PAGES || err == ESP_ERR_NVS_NEW_VERSION_FOUND) {
        ESP_ERROR_CHECK(nvs_flash_erase());
        err = nvs_flash_init();
    }
    ESP_ERROR_CHECK(err);
    check_trial();
    board_led_off();

    // USB first, so the Mac sees the keyboard within a second of power-up.
    ESP_ERROR_CHECK(usb_hid_init());
    ESP_ERROR_CHECK(typer_init());
    ESP_ERROR_CHECK(net_start());
    ESP_ERROR_CHECK(web_start());
    ESP_ERROR_CHECK(schedule_start());
#if CONFIG_VK_SERIAL_COMMANDS
    serial_cmd_start();
#endif

    const int64_t boot = esp_timer_get_time();
    int64_t last_report = 0;
    bool tailnet_started = false;
    for (;;) {
        if (!tailnet_started) {
            if (net_wait_connected(1000)) {
                tailnet_start();
                tailnet_started = true;
            }
        } else {
            vTaskDelay(pdMS_TO_TICKS(1000));
        }
        if (net_take_reconnected()) {
            tailnet_rebind();
        }

        const int64_t now = esp_timer_get_time();
        if (s_on_trial) {
            if (net_is_connected() && now - boot > SECONDS(20)) {
                esp_ota_mark_app_valid_cancel_rollback();
                s_on_trial = false;
                ESP_LOGI(TAG, "New firmware confirmed");
            } else if (now - boot > SECONDS(180)) {
                ESP_LOGE(TAG, "New firmware never got online; rolling back");
                esp_restart();
            }
        }
        if (now - last_report > SECONDS(60)) {
            last_report = now;
            log_status();
        }
    }
}
