#include "keys.h"

#include <ctype.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include "class/hid/hid.h"

// {needs_shift, keycode} for ASCII 0..127, US layout.
static const uint8_t ascii_map[128][2] = { HID_ASCII_TO_KEYCODE };

bool keys_from_ascii(char c, uint8_t *mods, uint8_t *code)
{
    unsigned char u = (unsigned char)c;
    if (u >= 128 || ascii_map[u][1] == 0) {
        return false;
    }
    *mods = ascii_map[u][0] ? MOD_SHIFT : 0;
    *code = ascii_map[u][1];
    return true;
}

bool keys_is_letter(uint8_t code)
{
    return code >= HID_KEY_A && code <= HID_KEY_Z;
}

typedef struct {
    const char *name;
    uint8_t code;
} named_key_t;

static const named_key_t named_keys[] = {
    {"enter", HID_KEY_ENTER},       {"return", HID_KEY_ENTER},
    {"esc", HID_KEY_ESCAPE},        {"escape", HID_KEY_ESCAPE},
    {"backspace", HID_KEY_BACKSPACE}, {"delete", HID_KEY_BACKSPACE},
    {"del", HID_KEY_DELETE},        {"forwarddelete", HID_KEY_DELETE},
    {"tab", HID_KEY_TAB},           {"space", HID_KEY_SPACE},
    {"up", HID_KEY_ARROW_UP},       {"down", HID_KEY_ARROW_DOWN},
    {"left", HID_KEY_ARROW_LEFT},   {"right", HID_KEY_ARROW_RIGHT},
    {"home", HID_KEY_HOME},         {"end", HID_KEY_END},
    {"pageup", HID_KEY_PAGE_UP},    {"pagedown", HID_KEY_PAGE_DOWN},
    {"capslock", HID_KEY_CAPS_LOCK},
    {"minus", HID_KEY_MINUS},       {"equal", HID_KEY_EQUAL},
    {"plus", HID_KEY_EQUAL},        {"comma", HID_KEY_COMMA},
    {"period", HID_KEY_PERIOD},     {"slash", HID_KEY_SLASH},
    {"grave", HID_KEY_GRAVE},       {"backtick", HID_KEY_GRAVE},
};

typedef struct {
    const char *name;
    uint8_t bit;
} named_mod_t;

static const named_mod_t named_mods[] = {
    {"cmd", MOD_GUI},   {"command", MOD_GUI}, {"meta", MOD_GUI}, {"gui", MOD_GUI},
    {"super", MOD_GUI}, {"win", MOD_GUI},
    {"ctrl", MOD_CTRL}, {"control", MOD_CTRL},
    {"opt", MOD_ALT},   {"option", MOD_ALT},  {"alt", MOD_ALT},
    {"shift", MOD_SHIFT},
};

static bool lookup_token(const char *tok, uint8_t *mods, uint8_t *code)
{
    for (size_t i = 0; i < sizeof(named_mods) / sizeof(named_mods[0]); i++) {
        if (strcasecmp(tok, named_mods[i].name) == 0) {
            *mods |= named_mods[i].bit;
            *code = 0;
            return true;
        }
    }
    for (size_t i = 0; i < sizeof(named_keys) / sizeof(named_keys[0]); i++) {
        if (strcasecmp(tok, named_keys[i].name) == 0) {
            *code = named_keys[i].code;
            return true;
        }
    }
    // f1..f24
    if ((tok[0] == 'f' || tok[0] == 'F') && isdigit((unsigned char)tok[1])) {
        int n = atoi(tok + 1);
        if (n >= 1 && n <= 12) {
            *code = HID_KEY_F1 + (n - 1);
            return true;
        }
        if (n >= 13 && n <= 24) {
            *code = HID_KEY_F13 + (n - 13);
            return true;
        }
        return false;
    }
    // A single character: letters are case-insensitive, symbols bring their shift.
    if (tok[0] != '\0' && tok[1] == '\0') {
        uint8_t m = 0;
        char c = (char)tolower((unsigned char)tok[0]);
        if (keys_from_ascii(c, &m, code)) {
            *mods |= m;
            return true;
        }
    }
    return false;
}

bool keys_parse_combo(const char *combo, uint8_t *mods, uint8_t keys[6], int *nkeys)
{
    char buf[96];
    size_t len = strlen(combo);
    while (len > 0 && isspace((unsigned char)combo[len - 1])) {
        len--;  // tolerate a trailing newline from curl/echo
    }
    if (len == 0 || len >= sizeof(buf)) {
        return false;
    }
    memcpy(buf, combo, len);
    buf[len] = '\0';

    *mods = 0;
    *nkeys = 0;
    memset(keys, 0, 6);

    char *save = NULL;
    for (char *tok = strtok_r(buf, "+", &save); tok; tok = strtok_r(NULL, "+", &save)) {
        while (isspace((unsigned char)*tok)) {
            tok++;
        }
        for (char *end = tok + strlen(tok); end > tok && isspace((unsigned char)end[-1]); end--) {
            end[-1] = '\0';
        }
        uint8_t code = 0;
        if (!lookup_token(tok, mods, &code)) {
            return false;
        }
        if (code != 0) {
            if (*nkeys >= 6) {
                return false;
            }
            keys[(*nkeys)++] = code;
        }
    }
    return *nkeys > 0 || *mods != 0;
}
