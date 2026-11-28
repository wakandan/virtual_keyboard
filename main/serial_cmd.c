// Text commands on the COM port, for testing without the network:
//   status | wake | type <text> | key <combo> | stop | wol | reboot
// Only reachable by whatever is plugged into the COM port.

#include "serial_cmd.h"

#include <stdio.h>
#include <string.h>
#include "driver/uart.h"
#include "esp_log.h"
#include "esp_system.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "keys.h"
#include "net.h"
#include "tailnet.h"
#include "typer.h"
#include "usb_hid.h"

static const char *TAG = "serial";

static void print_status(void)
{
    usb_status_t usb;
    net_status_t wifi;
    tailnet_status_t ts;
    usb_hid_get_status(&usb);
    net_get_status(&wifi);
    tailnet_get_status(&ts);
    ESP_LOGI(TAG, "mac=%s remote_wake=%d caps=%d sleeps=%lu | wifi=%s ip=%s rssi=%d | tailscale=%s %s",
             usb.suspended ? "asleep" : (usb.mounted ? "awake" : "disconnected"),
             usb.remote_wakeup_en, usb.caps_lock, (unsigned long)usb.suspend_count,
             wifi.connected ? "up" : "down", wifi.ip, wifi.rssi, ts.state, ts.ip);
}

static void run_line(char *line)
{
    char *arg = strchr(line, ' ');
    if (arg) {
        *arg++ = '\0';
    }
    if (strcmp(line, "status") == 0) {
        print_status();
    } else if (strcmp(line, "wake") == 0) {
        typer_wake();
        ESP_LOGI(TAG, "ok: wake queued");
    } else if (strcmp(line, "type") == 0 && arg) {
        typer_text(arg, strlen(arg));
        ESP_LOGI(TAG, "ok: typing %u chars", (unsigned)strlen(arg));
    } else if (strcmp(line, "key") == 0 && arg) {
        uint8_t mods, keys[6];
        int n;
        if (keys_parse_combo(arg, &mods, keys, &n)) {
            typer_combo(mods, keys);
            ESP_LOGI(TAG, "ok: key %s", arg);
        } else {
            ESP_LOGW(TAG, "unknown key: %s", arg);
        }
    } else if (strcmp(line, "stop") == 0) {
        typer_stop();
    } else if (strcmp(line, "wol") == 0) {
        esp_err_t err = net_send_wol(CONFIG_VK_MAC_WOL_ADDR);
        ESP_LOGI(TAG, "wol: %s", esp_err_to_name(err));
    } else if (strcmp(line, "reboot") == 0) {
        esp_restart();
    } else if (line[0]) {
        ESP_LOGW(TAG, "commands: status | wake | type <text> | key <combo> | stop | wol | reboot");
    }
}

static void serial_task(void *arg)
{
    (void)arg;
    char line[256];
    size_t len = 0;
    for (;;) {
        uint8_t c;
        if (uart_read_bytes(UART_NUM_0, &c, 1, portMAX_DELAY) != 1) {
            continue;
        }
        if (c == '\r' || c == '\n') {
            line[len] = '\0';
            run_line(line);
            len = 0;
        } else if (len < sizeof(line) - 1) {
            line[len++] = (char)c;
        }
    }
}

void serial_cmd_start(void)
{
    if (uart_driver_install(UART_NUM_0, 512, 0, 0, NULL, 0) != ESP_OK) {
        ESP_LOGW(TAG, "Serial commands unavailable");
        return;
    }
    xTaskCreate(serial_task, "serial_cmd", 4096, NULL, 3, NULL);
}
