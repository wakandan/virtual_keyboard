#include "typer.h"

#include <string.h>
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/ringbuf.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#include "class/hid/hid.h"
#include "keys.h"
#include "usb_hid.h"

static const char *TAG = "typer";

#define RB_SIZE         (64 * 1024)
#define TEXT_CHUNK      4096
#define STALE_KEY_US    (30LL * 1000 * 1000)

typedef enum {
    ACT_TEXT = 1,
    ACT_SECRET_TEXT,
    ACT_COMBO,
    ACT_KEY,
    ACT_MOUSE_MOVE,
    ACT_MOUSE_BUTTONS,
    ACT_MOUSE_WHEEL,
    ACT_RELEASE_ALL,
    ACT_WAKE,
    ACT_DELAY,
} action_type_t;

typedef struct {
    uint8_t type;
    uint8_t mods;
    uint8_t keys[6];
    int16_t a;      // dx | wheel | usage | buttons | delay ms
    int16_t b;      // dy | pan   | key down (1/0)
    uint32_t gen;
    uint16_t len;
    char text[];
} action_t;

static RingbufHandle_t s_rb;
static StaticRingbuffer_t s_rb_struct;
static SemaphoreHandle_t s_enqueue_lock;
static volatile uint32_t s_gen;
static volatile bool s_release_pending;
// Single writer each: the web server task enqueues, the typer task dequeues.
static volatile uint32_t s_enq_bytes, s_deq_bytes;

// State owned by the typer task
static uint8_t s_held_mods;
static uint8_t s_held_keys[6];
static uint8_t s_mouse_buttons;
static int64_t s_last_live_us;

// Status (read by other tasks)
static volatile bool s_busy;
static volatile uint32_t s_typed, s_total, s_skipped;
static const char *volatile s_last_wake = "";
static volatile int64_t s_last_wake_us;

static void delay_ms(uint32_t ms)
{
    if (ms) {
        vTaskDelay(pdMS_TO_TICKS(ms));
    }
}

// ---- Queueing ---------------------------------------------------------------

static esp_err_t enqueue(const action_t *hdr, const char *text, size_t len)
{
    action_t *slot = NULL;
    size_t size = sizeof(action_t) + len;
    if (xRingbufferSendAcquire(s_rb, (void **)&slot, size, pdMS_TO_TICKS(50)) != pdTRUE || !slot) {
        return ESP_ERR_NO_MEM;
    }
    memcpy(slot, hdr, sizeof(action_t));
    slot->gen = s_gen;
    slot->len = (uint16_t)len;
    if (len) {
        memcpy(slot->text, text, len);
    }
    xRingbufferSendComplete(s_rb, slot);
    s_enq_bytes += size;
    return ESP_OK;
}

static esp_err_t enqueue_simple(uint8_t type, int16_t a, int16_t b)
{
    action_t hdr = {.type = type, .a = a, .b = b};
    return enqueue(&hdr, NULL, 0);
}

esp_err_t typer_text(const char *text, size_t len)
{
    xSemaphoreTake(s_enqueue_lock, portMAX_DELAY);
    esp_err_t err = ESP_OK;
    for (size_t off = 0; off < len && err == ESP_OK; off += TEXT_CHUNK) {
        size_t n = len - off < TEXT_CHUNK ? len - off : TEXT_CHUNK;
        action_t hdr = {.type = ACT_TEXT};
        err = enqueue(&hdr, text + off, n);
    }
    xSemaphoreGive(s_enqueue_lock);
    return err;
}

esp_err_t typer_combo(uint8_t mods, const uint8_t keys[6])
{
    action_t hdr = {.type = ACT_COMBO, .mods = mods};
    memcpy(hdr.keys, keys, 6);
    return enqueue(&hdr, NULL, 0);
}

esp_err_t typer_key(uint8_t usage, bool down) { return enqueue_simple(ACT_KEY, usage, down ? 1 : 0); }
esp_err_t typer_mouse_move(int16_t dx, int16_t dy) { return enqueue_simple(ACT_MOUSE_MOVE, dx, dy); }
esp_err_t typer_mouse_buttons(uint8_t buttons) { return enqueue_simple(ACT_MOUSE_BUTTONS, buttons, 0); }
esp_err_t typer_mouse_wheel(int8_t v, int8_t h) { return enqueue_simple(ACT_MOUSE_WHEEL, v, h); }
esp_err_t typer_release_all(void) { return enqueue_simple(ACT_RELEASE_ALL, 0, 0); }
esp_err_t typer_wake(void) { return enqueue_simple(ACT_WAKE, 0, 0); }

esp_err_t typer_wake_after(uint32_t ms)
{
    if (ms > 120000) {
        return ESP_ERR_INVALID_ARG;
    }
    xSemaphoreTake(s_enqueue_lock, portMAX_DELAY);
    esp_err_t err = ESP_OK;
    while (ms > 0 && err == ESP_OK) {
        uint32_t chunk = ms > 30000 ? 30000 : ms;  // delays are stored as int16 ms
        err = enqueue_simple(ACT_DELAY, (int16_t)chunk, 0);
        ms -= chunk;
    }
    if (err == ESP_OK) {
        err = enqueue_simple(ACT_WAKE, 0, 0);
    }
    xSemaphoreGive(s_enqueue_lock);
    return err;
}

esp_err_t typer_unlock(const char *password, size_t len)
{
    if (len == 0 || len > 256) {
        return ESP_ERR_INVALID_SIZE;
    }
    xSemaphoreTake(s_enqueue_lock, portMAX_DELAY);
    esp_err_t err = enqueue_simple(ACT_WAKE, 0, 0);
    if (err == ESP_OK) {
        err = enqueue_simple(ACT_DELAY, CONFIG_VK_UNLOCK_DELAY_MS, 0);
    }
    if (err == ESP_OK) {
        action_t hdr = {.type = ACT_SECRET_TEXT};
        err = enqueue(&hdr, password, len);
    }
    if (err == ESP_OK) {
        action_t hdr = {.type = ACT_COMBO, .keys = {HID_KEY_ENTER}};
        err = enqueue(&hdr, NULL, 0);
    }
    xSemaphoreGive(s_enqueue_lock);
    return err;
}

void typer_stop(void)
{
    s_gen++;
    s_release_pending = true;
    ESP_LOGI(TAG, "Stopped: queued input dropped");
}

void typer_get_status(typer_status_t *out)
{
    out->busy = s_busy;
    out->typed = s_typed;
    out->total = s_total;
    out->skipped = s_skipped;
    out->queued_bytes = s_enq_bytes - s_deq_bytes;
    out->last_wake = s_last_wake;
    out->last_wake_us = s_last_wake_us;
}

// ---- Output (typer task only) -------------------------------------------------

static void send_keyboard(void)
{
    usb_hid_keyboard(s_held_mods, s_held_keys);
}

static void release_all(void)
{
    s_held_mods = 0;
    memset(s_held_keys, 0, sizeof(s_held_keys));
    s_mouse_buttons = 0;
    usb_status_t st;
    usb_hid_get_status(&st);
    if (st.mounted && !st.suspended) {
        send_keyboard();
        usb_hid_mouse(0, 0, 0, 0, 0);
    }
}

// Net-zero pointer wiggle: counts as user activity, so the display turns on.
static void nudge(void)
{
    usb_hid_mouse(s_mouse_buttons, 1, 0, 0, 0);
    delay_ms(20);
    usb_hid_mouse(s_mouse_buttons, -1, 0, 0, 0);
}

static void record_wake(usb_wake_result_t r)
{
    s_last_wake = usb_wake_result_str(r);
    s_last_wake_us = esp_timer_get_time();
}

// Make sure the Mac is listening before we send input. Wakes it if asleep.
static bool ensure_awake(void)
{
    usb_status_t st;
    usb_hid_get_status(&st);
    if (!st.suspended) {
        return st.mounted;
    }
    usb_wake_result_t r = usb_hid_wake(4000);
    record_wake(r);
    if (r != USB_WAKE_OK) {
        ESP_LOGW(TAG, "Couldn't wake the Mac (%s)", usb_wake_result_str(r));
        return false;
    }
    delay_ms(800);  // let macOS finish waking before the first input
    nudge();
    delay_ms(300);
    return true;
}

static void do_wake(void)
{
    usb_status_t st;
    usb_hid_get_status(&st);
    if (st.suspended) {
        usb_wake_result_t r = usb_hid_wake(4000);
        record_wake(r);
        if (r == USB_WAKE_OK) {
            ESP_LOGI(TAG, "Mac is awake");
            delay_ms(500);
            nudge();
            delay_ms(500);
            nudge();  // a second nudge in case the first landed mid-wake
        } else {
            ESP_LOGW(TAG, "Wake failed: %s", usb_wake_result_str(r));
        }
    } else if (st.mounted) {
        // System awake but the display may be off: a nudge turns it on.
        record_wake(USB_WAKE_ALREADY_AWAKE);
        nudge();
    } else {
        record_wake(USB_WAKE_NO_USB);
    }
}

static void tap(uint8_t mods, uint8_t code, uint32_t hold_ms)
{
    uint8_t keys[6] = {code};
    if (mods) {
        uint8_t none[6] = {0};
        usb_hid_keyboard(mods, none);  // Shift lands before the key
        delay_ms(3);
    }
    usb_hid_keyboard(mods, keys);
    delay_ms(hold_ms);
    uint8_t none[6] = {0};
    usb_hid_keyboard(mods, none);
    if (mods) {
        usb_hid_keyboard(0, none);
    }
}

static bool text_has_letters(const char *t, size_t n)
{
    for (size_t i = 0; i < n; i++) {
        char c = t[i] | 0x20;
        if (c >= 'a' && c <= 'z') {
            return true;
        }
    }
    return false;
}

static void caps_lock_tap(void)
{
    tap(0, HID_KEY_CAPS_LOCK, 120);  // macOS ignores very short Caps Lock taps
    delay_ms(150);
}

static void type_text(action_t *a)
{
    if (!ensure_awake()) {
        return;
    }
    // The text path drives its own reports; clear any live-held keys first.
    s_held_mods = 0;
    memset(s_held_keys, 0, sizeof(s_held_keys));
    send_keyboard();

    // On a Mac, Shift doesn't undo Caps Lock, so turn it off while typing.
    usb_status_t st;
    usb_hid_get_status(&st);
    bool restore_caps = st.caps_lock && text_has_letters(a->text, a->len);
    if (restore_caps) {
        caps_lock_tap();
    }

    s_busy = true;
    s_total = a->len;
    s_typed = 0;
    s_skipped = 0;
    for (uint16_t i = 0; i < a->len; i++) {
        if (a->gen != s_gen) {
            break;  // stopped
        }
        char c = a->text[i];
        uint8_t mods, code;
        if (c == '\r' || !keys_from_ascii(c, &mods, &code)) {
            if (c != '\r') {
                s_skipped++;
            }
            s_typed++;
            continue;
        }
        usb_hid_get_status(&st);
        if (st.suspended && !ensure_awake()) {
            break;
        }
        tap(mods, code, CONFIG_VK_KEY_HOLD_MS);
        delay_ms(CONFIG_VK_KEY_GAP_MS);
        s_typed++;
    }
    if (restore_caps) {
        caps_lock_tap();
    }
    s_busy = false;
}

static void do_combo(const action_t *a)
{
    if (!ensure_awake()) {
        return;
    }
    uint8_t none[6] = {0};
    if (a->mods) {
        usb_hid_keyboard(a->mods, none);  // modifiers first, like a person would
        delay_ms(15);
    }
    usb_hid_keyboard(a->mods, a->keys);
    delay_ms(40);
    usb_hid_keyboard(a->mods, none);
    delay_ms(10);
    usb_hid_keyboard(0, none);
    // Leave live-held keys as they were
    if (s_held_mods || s_held_keys[0]) {
        send_keyboard();
    }
}

static void do_key(uint8_t usage, bool down)
{
    s_last_live_us = esp_timer_get_time();
    if (usage >= HID_KEY_CONTROL_LEFT && usage <= HID_KEY_GUI_RIGHT) {
        uint8_t bit = 1 << (usage - HID_KEY_CONTROL_LEFT);
        s_held_mods = down ? (s_held_mods | bit) : (s_held_mods & ~bit);
    } else if (down) {
        bool present = false;
        for (int i = 0; i < 6; i++) {
            present |= s_held_keys[i] == usage;
        }
        for (int i = 0; i < 6 && !present; i++) {
            if (s_held_keys[i] == 0) {
                s_held_keys[i] = usage;
                present = true;
            }
        }
    } else {
        for (int i = 0; i < 6; i++) {
            if (s_held_keys[i] == usage) {
                s_held_keys[i] = 0;
            }
        }
        // Keep the array packed so slot 0 is always used first.
        int w = 0;
        for (int r = 0; r < 6; r++) {
            if (s_held_keys[r]) {
                s_held_keys[w++] = s_held_keys[r];
            }
        }
        while (w < 6) {
            s_held_keys[w++] = 0;
        }
    }
    if (down && !ensure_awake()) {
        return;
    }
    send_keyboard();
}

static void do_mouse_move(int16_t dx, int16_t dy)
{
    s_last_live_us = esp_timer_get_time();
    if (!ensure_awake()) {
        return;
    }
    while (dx || dy) {
        int8_t sx = dx > 127 ? 127 : (dx < -127 ? -127 : dx);
        int8_t sy = dy > 127 ? 127 : (dy < -127 ? -127 : dy);
        usb_hid_mouse(s_mouse_buttons, sx, sy, 0, 0);
        dx -= sx;
        dy -= sy;
    }
}

static void run(action_t *a)
{
    switch (a->type) {
    case ACT_TEXT:
    case ACT_SECRET_TEXT:
        type_text(a);
        break;
    case ACT_COMBO:
        do_combo(a);
        break;
    case ACT_KEY:
        do_key((uint8_t)a->a, a->b != 0);
        break;
    case ACT_MOUSE_MOVE:
        do_mouse_move(a->a, a->b);
        break;
    case ACT_MOUSE_BUTTONS:
        s_last_live_us = esp_timer_get_time();
        s_mouse_buttons = (uint8_t)a->a;
        if (ensure_awake() || !s_mouse_buttons) {
            usb_hid_mouse(s_mouse_buttons, 0, 0, 0, 0);
        }
        break;
    case ACT_MOUSE_WHEEL:
        if (ensure_awake()) {
            usb_hid_mouse(s_mouse_buttons, 0, 0, (int8_t)a->a, (int8_t)a->b);
        }
        break;
    case ACT_RELEASE_ALL:
        release_all();
        break;
    case ACT_WAKE:
        do_wake();
        break;
    case ACT_DELAY:
        delay_ms((uint32_t)a->a);
        break;
    default:
        break;
    }
}

static void typer_task(void *arg)
{
    (void)arg;
    for (;;) {
        size_t size = 0;
        action_t *a = xRingbufferReceive(s_rb, &size, pdMS_TO_TICKS(100));
        if (s_release_pending) {
            s_release_pending = false;
            release_all();
        }
        if (a) {
            if (a->gen == s_gen) {
                run(a);
            }
            if (a->type == ACT_SECRET_TEXT) {
                memset(a->text, 0, a->len);
            }
            vRingbufferReturnItem(s_rb, a);
            s_deq_bytes += size;
        } else if ((s_held_mods || s_held_keys[0] || s_mouse_buttons) &&
                   esp_timer_get_time() - s_last_live_us > STALE_KEY_US) {
            ESP_LOGW(TAG, "Releasing keys held for over 30 s");
            release_all();
        }
    }
}

esp_err_t typer_init(void)
{
    uint8_t *storage = heap_caps_malloc(RB_SIZE, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (!storage) {
        storage = heap_caps_malloc(RB_SIZE / 4, MALLOC_CAP_8BIT);
        if (!storage) {
            return ESP_ERR_NO_MEM;
        }
        s_rb = xRingbufferCreateStatic(RB_SIZE / 4, RINGBUF_TYPE_NOSPLIT, storage, &s_rb_struct);
    } else {
        s_rb = xRingbufferCreateStatic(RB_SIZE, RINGBUF_TYPE_NOSPLIT, storage, &s_rb_struct);
    }
    s_enqueue_lock = xSemaphoreCreateMutex();
    if (!s_rb || !s_enqueue_lock) {
        return ESP_ERR_NO_MEM;
    }
    // Above the web server so typing stays smooth while pages load.
    if (xTaskCreatePinnedToCore(typer_task, "typer", 4096, NULL, 6, NULL, 1) != pdPASS) {
        return ESP_ERR_NO_MEM;
    }
    return ESP_OK;
}
