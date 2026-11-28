#pragma once

#include <stdbool.h>
#include <stdint.h>

// Modifier bits in a keyboard report (same as HID / TinyUSB).
#define MOD_CTRL  0x01
#define MOD_SHIFT 0x02
#define MOD_ALT   0x04  // Option on a Mac
#define MOD_GUI   0x08  // Command on a Mac

// Map a printable ASCII char (plus \n \t \b) to a key + modifiers for a US layout.
bool keys_from_ascii(char c, uint8_t *mods, uint8_t *code);

// True for HID usages a-z, so Caps Lock can be compensated for.
bool keys_is_letter(uint8_t code);

// Parse "cmd+shift+4", "ctrl+cmd+q", "enter", "f5", "opt+cmd+esc" ...
// Fills up to 6 keys. Returns false if any part is unknown.
bool keys_parse_combo(const char *combo, uint8_t *mods, uint8_t keys[6], int *nkeys);
