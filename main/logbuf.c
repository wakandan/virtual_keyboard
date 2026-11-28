#include "logbuf.h"

#include <stdarg.h>
#include <stdio.h>
#include <string.h>
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "freertos/FreeRTOS.h"

#define LOGBUF_SIZE (32 * 1024)

static char *s_buf;
static size_t s_head;
static bool s_full;
static portMUX_TYPE s_lock = portMUX_INITIALIZER_UNLOCKED;
static vprintf_like_t s_next;

static void append(const char *src, size_t n)
{
    portENTER_CRITICAL(&s_lock);
    for (size_t i = 0; i < n; i++) {
        s_buf[s_head++] = src[i];
        if (s_head == LOGBUF_SIZE) {
            s_head = 0;
            s_full = true;
        }
    }
    portEXIT_CRITICAL(&s_lock);
}

static int log_hook(const char *fmt, va_list args)
{
    char line[160];
    va_list copy;
    va_copy(copy, args);
    int n = vsnprintf(line, sizeof(line), fmt, copy);
    va_end(copy);
    if (n > 0) {
        size_t len = (size_t)n < sizeof(line) ? (size_t)n : sizeof(line) - 1;
        if ((size_t)n >= sizeof(line)) {
            line[len - 1] = '\n';  // keep truncated lines on their own row
        }
        append(line, len);
    }
    return s_next ? s_next(fmt, args) : vprintf(fmt, args);
}

void logbuf_init(void)
{
    s_buf = heap_caps_malloc(LOGBUF_SIZE, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (!s_buf) {
        return;
    }
    s_next = esp_log_set_vprintf(log_hook);
}

size_t logbuf_read(char *dst, size_t cap)
{
    if (!s_buf || cap == 0) {
        return 0;
    }
    portENTER_CRITICAL(&s_lock);
    size_t total = s_full ? LOGBUF_SIZE : s_head;
    size_t start = s_full ? s_head : 0;
    portEXIT_CRITICAL(&s_lock);

    size_t n = total < cap ? total : cap;
    size_t skip = total - n;  // keep the newest data if dst is small
    // Copy in small chunks so interrupts are never held off for long.
    for (size_t done = 0; done < n;) {
        size_t chunk = n - done < 512 ? n - done : 512;
        portENTER_CRITICAL(&s_lock);
        for (size_t i = 0; i < chunk; i++) {
            dst[done + i] = s_buf[(start + skip + done + i) % LOGBUF_SIZE];
        }
        portEXIT_CRITICAL(&s_lock);
        done += chunk;
    }
    return n;
}
