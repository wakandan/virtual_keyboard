#pragma once

#include <stddef.h>

// Keeps the most recent log output in memory so it can be read from the web page.
void logbuf_init(void);
// Copies the buffered log (oldest first) into dst. Returns bytes written.
size_t logbuf_read(char *dst, size_t cap);
