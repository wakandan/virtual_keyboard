#pragma once

#include <stdbool.h>
#include <stdint.h>
#include "esp_err.h"

typedef enum {
    USB_WAKE_OK = 0,        // Mac was asleep and resumed
    USB_WAKE_ALREADY_AWAKE, // bus was not suspended
    USB_WAKE_NO_USB,        // not plugged into a host
    USB_WAKE_NOT_ALLOWED,   // host suspended us without enabling remote wakeup
    USB_WAKE_TIMEOUT,       // wakeup signalled but host did not resume
} usb_wake_result_t;

typedef struct {
    bool mounted;            // host configured the device
    bool suspended;          // host suspended the bus (Mac asleep)
    bool remote_wakeup_en;   // host allows us to wake it
    bool caps_lock;          // Caps Lock LED from the host
    uint32_t suspend_count;  // times the Mac went to sleep since boot
    int64_t changed_us;      // esp_timer time of the last sleep/wake change
} usb_status_t;

esp_err_t usb_hid_init(void);
void usb_hid_get_status(usb_status_t *out);
const char *usb_wake_result_str(usb_wake_result_t r);

// These must only be called from the typer task.
usb_wake_result_t usb_hid_wake(uint32_t timeout_ms);
bool usb_hid_keyboard(uint8_t mods, const uint8_t keys[6]);
bool usb_hid_mouse(uint8_t buttons, int8_t x, int8_t y, int8_t wheel, int8_t pan);
