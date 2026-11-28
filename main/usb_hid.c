// USB side: the board shows up on the Mac as a keyboard and a mouse.
// The configuration descriptor advertises remote wakeup, so while the Mac
// sleeps (USB bus suspended) we can signal it to wake up.

#include "usb_hid.h"

#include <stdio.h>
#include <string.h>
#include "esp_log.h"
#include "esp_mac.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "tinyusb.h"
#include "tinyusb_default_config.h"
#include "class/hid/hid_device.h"

static const char *TAG = "usb";

enum { ITF_KEYBOARD = 0, ITF_MOUSE, ITF_COUNT };
#define EP_KEYBOARD 0x81
#define EP_MOUSE    0x82

static const uint8_t report_desc_keyboard[] = { TUD_HID_REPORT_DESC_KEYBOARD() };
static const uint8_t report_desc_mouse[] = { TUD_HID_REPORT_DESC_MOUSE() };

#define CONFIG_TOTAL_LEN (TUD_CONFIG_DESC_LEN + ITF_COUNT * TUD_HID_DESC_LEN)

// Both interfaces use the boot protocol (no report IDs), so they also work
// before macOS fully loads, e.g. at the FileVault unlock screen.
static const uint8_t config_desc[] = {
    TUD_CONFIG_DESCRIPTOR(1, ITF_COUNT, 0, CONFIG_TOTAL_LEN, TUSB_DESC_CONFIG_ATT_REMOTE_WAKEUP, 100),
    TUD_HID_DESCRIPTOR(ITF_KEYBOARD, 4, HID_ITF_PROTOCOL_KEYBOARD, sizeof(report_desc_keyboard), EP_KEYBOARD, 8, 1),
    TUD_HID_DESCRIPTOR(ITF_MOUSE, 5, HID_ITF_PROTOCOL_MOUSE, sizeof(report_desc_mouse), EP_MOUSE, 8, 1),
};

static const tusb_desc_device_t device_desc = {
    .bLength = sizeof(tusb_desc_device_t),
    .bDescriptorType = TUSB_DESC_DEVICE,
    .bcdUSB = 0x0200,
    .bDeviceClass = 0x00,
    .bDeviceSubClass = 0x00,
    .bDeviceProtocol = 0x00,
    .bMaxPacketSize0 = CFG_TUD_ENDPOINT0_SIZE,
    .idVendor = 0x303A,   // Espressif
    .idProduct = 0x4004,  // TinyUSB HID
    .bcdDevice = 0x0100,
    .iManufacturer = 1,
    .iProduct = 2,
    .iSerialNumber = 3,
    .bNumConfigurations = 1,
};

static char serial_str[13];
static const char *string_desc[] = {
    (const char[]){0x09, 0x04},  // English
    "DIY",
    "Mac Remote Keyboard",
    serial_str,
    "Keyboard",
    "Mouse",
};

static volatile bool s_remote_wakeup_en;
static volatile uint8_t s_leds;
static volatile uint32_t s_suspend_count;
static volatile int64_t s_changed_us;

// ---- TinyUSB callbacks -----------------------------------------------------

uint8_t const *tud_hid_descriptor_report_cb(uint8_t instance)
{
    return instance == ITF_KEYBOARD ? report_desc_keyboard : report_desc_mouse;
}

uint16_t tud_hid_get_report_cb(uint8_t instance, uint8_t report_id, hid_report_type_t report_type,
                               uint8_t *buffer, uint16_t reqlen)
{
    (void)instance; (void)report_id; (void)report_type; (void)buffer; (void)reqlen;
    return 0;
}

void tud_hid_set_report_cb(uint8_t instance, uint8_t report_id, hid_report_type_t report_type,
                           uint8_t const *buffer, uint16_t bufsize)
{
    (void)report_id;
    if (instance == ITF_KEYBOARD && report_type == HID_REPORT_TYPE_OUTPUT && bufsize >= 1) {
        s_leds = buffer[0];
    }
}

static void usb_event_cb(tinyusb_event_t *event, void *arg)
{
    (void)arg;
    switch (event->id) {
    case TINYUSB_EVENT_ATTACHED:
        ESP_LOGI(TAG, "Connected to the Mac");
        s_changed_us = esp_timer_get_time();
        break;
    case TINYUSB_EVENT_DETACHED:
        ESP_LOGW(TAG, "Disconnected from the Mac");
        s_changed_us = esp_timer_get_time();
        break;
    case TINYUSB_EVENT_SUSPENDED:
        s_remote_wakeup_en = event->suspended.remote_wakeup;
        s_suspend_count++;
        s_changed_us = esp_timer_get_time();
        ESP_LOGI(TAG, "Mac went to sleep (remote wake %s)",
                 s_remote_wakeup_en ? "allowed" : "NOT allowed");
        break;
    case TINYUSB_EVENT_RESUMED:
        s_changed_us = esp_timer_get_time();
        ESP_LOGI(TAG, "Mac woke up");
        break;
    default:
        break;
    }
}

// ---- Public API -------------------------------------------------------------

esp_err_t usb_hid_init(void)
{
    uint8_t mac[6];
    esp_read_mac(mac, ESP_MAC_WIFI_STA);
    snprintf(serial_str, sizeof(serial_str), "%02X%02X%02X%02X%02X%02X",
             mac[0], mac[1], mac[2], mac[3], mac[4], mac[5]);

    tinyusb_config_t cfg = TINYUSB_DEFAULT_CONFIG(usb_event_cb);
    cfg.descriptor.device = &device_desc;
    cfg.descriptor.string = string_desc;
    cfg.descriptor.string_count = sizeof(string_desc) / sizeof(string_desc[0]);
    cfg.descriptor.full_speed_config = config_desc;
    esp_err_t err = tinyusb_driver_install(&cfg);
    if (err == ESP_OK) {
        ESP_LOGI(TAG, "USB keyboard + mouse ready");
    }
    return err;
}

void usb_hid_get_status(usb_status_t *out)
{
    out->mounted = tud_mounted();
    out->suspended = tud_suspended();
    out->remote_wakeup_en = s_remote_wakeup_en;
    out->caps_lock = (s_leds & KEYBOARD_LED_CAPSLOCK) != 0;
    out->suspend_count = s_suspend_count;
    out->changed_us = s_changed_us;
}

const char *usb_wake_result_str(usb_wake_result_t r)
{
    switch (r) {
    case USB_WAKE_OK: return "woke";
    case USB_WAKE_ALREADY_AWAKE: return "already_awake";
    case USB_WAKE_NO_USB: return "no_usb";
    case USB_WAKE_NOT_ALLOWED: return "not_allowed";
    case USB_WAKE_TIMEOUT: return "timeout";
    }
    return "unknown";
}

usb_wake_result_t usb_hid_wake(uint32_t timeout_ms)
{
    if (!tud_suspended()) {
        return tud_mounted() ? USB_WAKE_ALREADY_AWAKE : USB_WAKE_NO_USB;
    }
    if (!s_remote_wakeup_en) {
        return USB_WAKE_NOT_ALLOWED;
    }
    const int64_t deadline = esp_timer_get_time() + (int64_t)timeout_ms * 1000;
    // Signal once, and again every second if the Mac hasn't resumed yet.
    int64_t next_signal = 0;
    while (tud_suspended()) {
        int64_t now = esp_timer_get_time();
        if (now >= deadline) {
            ESP_LOGW(TAG, "Wake signalled but the Mac did not resume");
            return USB_WAKE_TIMEOUT;
        }
        if (now >= next_signal) {
            ESP_LOGI(TAG, "Sending USB wake signal");
            tud_remote_wakeup();
            next_signal = now + 1000 * 1000;
        }
        vTaskDelay(pdMS_TO_TICKS(10));
    }
    return USB_WAKE_OK;
}

// Wait until the endpoint can take another report.
static bool wait_ready(uint8_t itf)
{
    const int64_t deadline = esp_timer_get_time() + 200 * 1000;
    while (!tud_hid_n_ready(itf)) {
        if (!tud_mounted() || tud_suspended() || esp_timer_get_time() > deadline) {
            return false;
        }
        vTaskDelay(1);
    }
    return true;
}

bool usb_hid_keyboard(uint8_t mods, const uint8_t keys[6])
{
    if (!wait_ready(ITF_KEYBOARD)) {
        return false;
    }
    return tud_hid_n_keyboard_report(ITF_KEYBOARD, 0, mods, keys);
}

bool usb_hid_mouse(uint8_t buttons, int8_t x, int8_t y, int8_t wheel, int8_t pan)
{
    if (!wait_ready(ITF_MOUSE)) {
        return false;
    }
    return tud_hid_n_mouse_report(ITF_MOUSE, 0, buttons, x, y, wheel, pan);
}
