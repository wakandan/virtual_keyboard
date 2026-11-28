#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include "esp_err.h"

// Everything here queues work for one task that owns the USB keyboard/mouse,
// so requests return immediately and run in order. Anything that would send
// input to a sleeping Mac wakes it first.

esp_err_t typer_init(void);

esp_err_t typer_text(const char *text, size_t len);
esp_err_t typer_combo(uint8_t mods, const uint8_t keys[6]);
esp_err_t typer_key(uint8_t usage, bool down);  // live key passthrough
esp_err_t typer_mouse_move(int16_t dx, int16_t dy);
esp_err_t typer_mouse_buttons(uint8_t buttons);
esp_err_t typer_mouse_wheel(int8_t vertical, int8_t horizontal);
esp_err_t typer_release_all(void);
esp_err_t typer_wake(void);
// Wake after a pause (up to 120 s). Handy for testing: put the Mac to sleep, then wait.
esp_err_t typer_wake_after(uint32_t ms);
// Wake, wait for the lock screen, type the password, press Return.
// The password is wiped from memory once typed and never logged.
esp_err_t typer_unlock(const char *password, size_t len);
// Drop everything queued and release all keys and buttons.
void typer_stop(void);

typedef struct {
    bool busy;              // typing text right now
    uint32_t typed;         // characters done in the current text
    uint32_t total;         // characters in the current text
    uint32_t skipped;       // characters that can't be typed (non-ASCII)
    size_t queued_bytes;    // work waiting in the queue
    const char *last_wake;  // result of the last wake attempt, or ""
    int64_t last_wake_us;
} typer_status_t;

void typer_get_status(typer_status_t *out);
