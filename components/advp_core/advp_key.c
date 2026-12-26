#include "advp_key.h"

#include <stddef.h>
#include <string.h>

static char ascii_lower(char c)
{
    return (c >= 'A' && c <= 'Z') ? (char)(c + ('a' - 'A')) : c;
}

static bool eq_ci(const char *a, const char *b)
{
    while (*a && *b) {
        if (ascii_lower(*a++) != ascii_lower(*b++)) return false;
    }
    return *a == '\0' && *b == '\0';
}

/* US layout: the usage for an ASCII character, and whether it needs Shift. */
bool advp_key_from_ascii(char c, uint8_t *usage, bool *shift)
{
    /* Usages 0x1E to 0x38 in order; NUL where the key has no ASCII character (Esc, non-US). */
    static const char plain[] = "1234567890\n\0\b\t -=[]\\\0;'`,./";
    static const char shifted[] = "!@#$%^&*()\0\0\0\0\0_+{}|\0:\"~<>?";
    if (!usage || !shift) return false;
    *shift = false;
    if (c >= 'a' && c <= 'z') {
        *usage = (uint8_t)(0x04 + c - 'a');
        return true;
    }
    if (c >= 'A' && c <= 'Z') {
        *usage = (uint8_t)(0x04 + c - 'A');
        *shift = true;
        return true;
    }
    for (unsigned i = 0; c && i < sizeof(plain) - 1; i++) {
        if (plain[i] == c || shifted[i] == c) {
            *usage = (uint8_t)(0x1E + i);
            *shift = (shifted[i] == c);
            return true;
        }
    }
    return false;
}

/* USB HID Usage Tables (Keyboard/Keypad Page 0x07). */
static const struct {
    const char *name;
    uint8_t usage;
    uint8_t modifier;
} k_named_keys[] = {
    { "enter", 0x28, 0 },
    { "return", 0x28, 0 },
    { "esc", 0x29, 0 },
    { "escape", 0x29, 0 },
    { "backspace", 0x2A, 0 },
    { "bs", 0x2A, 0 },
    { "bksp", 0x2A, 0 },
    { "tab", 0x2B, 0 },
    { "space", 0x2C, 0 },
    { "spc", 0x2C, 0 },
    { "minus", 0x2D, 0 },
    { "equal", 0x2E, 0 },
    { "equals", 0x2E, 0 },
    { "plus", 0x2E, ADVP_KEY_MOD_LSHIFT },
    { "capslock", 0x39, 0 },
    { "caps", 0x39, 0 },
    { "f1", 0x3A, 0 },
    { "f2", 0x3B, 0 },
    { "f3", 0x3C, 0 },
    { "f4", 0x3D, 0 },
    { "f5", 0x3E, 0 },
    { "f6", 0x3F, 0 },
    { "f7", 0x40, 0 },
    { "f8", 0x41, 0 },
    { "f9", 0x42, 0 },
    { "f10", 0x43, 0 },
    { "f11", 0x44, 0 },
    { "f12", 0x45, 0 },
    { "printscreen", 0x46, 0 },
    { "prtsc", 0x46, 0 },
    { "scrolllock", 0x47, 0 },
    { "pause", 0x48, 0 },
    { "insert", 0x49, 0 },
    { "ins", 0x49, 0 },
    { "home", 0x4A, 0 },
    { "pageup", 0x4B, 0 },
    { "pgup", 0x4B, 0 },
    { "delete", 0x4C, 0 },
    { "del", 0x4C, 0 },
    { "forwarddelete", 0x4C, 0 },
    { "end", 0x4D, 0 },
    { "pagedown", 0x4E, 0 },
    { "pgdn", 0x4E, 0 },
    { "right", 0x4F, 0 },
    { "left", 0x50, 0 },
    { "down", 0x51, 0 },
    { "up", 0x52, 0 },
    { "f13", 0x68, 0 },
    { "f14", 0x69, 0 },
    { "f15", 0x6A, 0 },
    { "f16", 0x6B, 0 },
    { "f17", 0x6C, 0 },
    { "f18", 0x6D, 0 },
    { "f19", 0x6E, 0 },
    { "f20", 0x6F, 0 },
    { "f21", 0x70, 0 },
    { "f22", 0x71, 0 },
    { "f23", 0x72, 0 },
    { "f24", 0x73, 0 },
    { "ctrl", 0, ADVP_KEY_MOD_LCTRL },
    { "control", 0, ADVP_KEY_MOD_LCTRL },
    { "lctrl", 0, ADVP_KEY_MOD_LCTRL },
    { "shift", 0, ADVP_KEY_MOD_LSHIFT },
    { "lshift", 0, ADVP_KEY_MOD_LSHIFT },
    { "alt", 0, ADVP_KEY_MOD_LALT },
    { "opt", 0, ADVP_KEY_MOD_LALT },
    { "option", 0, ADVP_KEY_MOD_LALT },
    { "lalt", 0, ADVP_KEY_MOD_LALT },
    { "cmd", 0, ADVP_KEY_MOD_LGUI },
    { "command", 0, ADVP_KEY_MOD_LGUI },
    { "gui", 0, ADVP_KEY_MOD_LGUI },
    { "meta", 0, ADVP_KEY_MOD_LGUI },
    { "super", 0, ADVP_KEY_MOD_LGUI },
    { "win", 0, ADVP_KEY_MOD_LGUI },
    { "lgui", 0, ADVP_KEY_MOD_LGUI },
    { "lcmd", 0, ADVP_KEY_MOD_LGUI },
    { "rctrl", 0, ADVP_KEY_MOD_RCTRL },
    { "rshift", 0, ADVP_KEY_MOD_RSHIFT },
    { "ralt", 0, ADVP_KEY_MOD_RALT },
    { "ropt", 0, ADVP_KEY_MOD_RALT },
    { "roption", 0, ADVP_KEY_MOD_RALT },
    { "rcmd", 0, ADVP_KEY_MOD_RGUI },
    { "rcommand", 0, ADVP_KEY_MOD_RGUI },
    { "rgui", 0, ADVP_KEY_MOD_RGUI },
    { "rmeta", 0, ADVP_KEY_MOD_RGUI },
};

static bool add_key(advp_key_combo_t *out, uint8_t usage)
{
    if (!usage) return true;
    for (uint8_t i = 0; i < out->key_count; i++) {
        if (out->keys[i] == usage) return true;
    }
    if (out->key_count >= 6) return false;
    out->keys[out->key_count++] = usage;
    return true;
}

static bool parse_one_token(const char *tok, size_t len, advp_key_combo_t *out, bool *upper_alpha)
{
    if (len == 0 || len >= 24) return false;
    char buf[24];
    memcpy(buf, tok, len);
    buf[len] = '\0';

    for (size_t i = 0; i < sizeof(k_named_keys) / sizeof(k_named_keys[0]); i++) {
        if (eq_ci(buf, k_named_keys[i].name)) {
            out->modifiers |= k_named_keys[i].modifier;
            return add_key(out, k_named_keys[i].usage);
        }
    }
    if (len != 1) return false;
    uint8_t usage = 0;
    bool shift = false;
    if (!advp_key_from_ascii(buf[0], &usage, &shift)) return false;
    if (buf[0] >= 'A' && buf[0] <= 'Z') {
        *upper_alpha = true;
    } else if (shift) {
        out->modifiers |= ADVP_KEY_MOD_LSHIFT;
    }
    return add_key(out, usage);
}

bool advp_key_parse_combo(const char *combo, advp_key_combo_t *out)
{
    if (!combo || !combo[0] || !out) return false;
    memset(out, 0, sizeof(*out));

    /* Special case: bare "+" means the plus character itself. */
    if (combo[0] == '+' && combo[1] == '\0') {
        out->modifiers = ADVP_KEY_MOD_LSHIFT;
        out->keys[0] = 0x2E;
        out->key_count = 1;
        return true;
    }

    bool upper_alpha = false;
    const char *p = combo;
    while (*p) {
        const char *sep = strchr(p, '+');
        size_t len = sep ? (size_t)(sep - p) : strlen(p);
        if (!parse_one_token(p, len, out, &upper_alpha)) return false;
        if (!sep) break;
        p = sep + 1;
        if (*p == '\0') return false; /* trailing '+' */
    }

    /* Only turn bare uppercase letters into Shift+letter when no non-Shift modifier is present,
     * so "Cmd+H" / "cmd+F" / "cmd+L" send Cmd+h/f/l rather than Cmd+Shift+h/f/l. */
    const uint8_t non_shift_mods = ADVP_KEY_MOD_LCTRL | ADVP_KEY_MOD_RCTRL |
                                   ADVP_KEY_MOD_LALT | ADVP_KEY_MOD_RALT |
                                   ADVP_KEY_MOD_LGUI | ADVP_KEY_MOD_RGUI;
    if (upper_alpha && !(out->modifiers & non_shift_mods)) {
        out->modifiers |= ADVP_KEY_MOD_LSHIFT;
    }

    return out->modifiers != 0 || out->key_count != 0;
}

/* USB HID Usage Tables (Consumer Page 0x0C). All values fit in Report ID 3 (0x0000..0x03FF). */
static const struct {
    const char *name;
    uint16_t usage;
} k_consumer_keys[] = {
    { "eject", 0x00B8 },
    { "ac_home", 0x0223 },
    { "achome", 0x0223 },
    { "ac_back", 0x0224 },
    { "acback", 0x0224 },
    { "ac_search", 0x0221 },
    { "acsearch", 0x0221 },
    { "play_pause", 0x00CD },
    { "playpause", 0x00CD },
    { "play", 0x00CD },
    { "next_track", 0x00B5 },
    { "nexttrack", 0x00B5 },
    { "next", 0x00B5 },
    { "prev_track", 0x00B6 },
    { "prevtrack", 0x00B6 },
    { "previous_track", 0x00B6 },
    { "prev", 0x00B6 },
    { "stop", 0x00B7 },
    { "vol_up", 0x00E9 },
    { "volup", 0x00E9 },
    { "volume_up", 0x00E9 },
    { "volumeup", 0x00E9 },
    { "vol_down", 0x00EA },
    { "voldown", 0x00EA },
    { "volume_down", 0x00EA },
    { "volumedown", 0x00EA },
    { "mute", 0x00E2 },
    { "bright_up", 0x006F },
    { "brightup", 0x006F },
    { "brightness_up", 0x006F },
    { "brightnessup", 0x006F },
    { "bright_down", 0x0070 },
    { "brightdown", 0x0070 },
    { "brightness_down", 0x0070 },
    { "brightnessdown", 0x0070 },
};

uint16_t advp_consumer_parse(const char *name, bool allow_hex)
{
    if (!name || !name[0]) return 0;
    for (size_t i = 0; i < sizeof(k_consumer_keys) / sizeof(k_consumer_keys[0]); i++) {
        if (eq_ci(name, k_consumer_keys[i].name)) return k_consumer_keys[i].usage;
    }
    if (allow_hex && name[0] == '0' && (name[1] == 'x' || name[1] == 'X') && name[2] != '\0') {
        uint32_t v = 0;
        const char *p = name + 2;
        if (strlen(p) > 4) return 0;
        while (*p) {
            char c = *p++;
            uint32_t d;
            if (c >= '0' && c <= '9') d = (uint32_t)(c - '0');
            else if (c >= 'a' && c <= 'f') d = (uint32_t)(10 + c - 'a');
            else if (c >= 'A' && c <= 'F') d = (uint32_t)(10 + c - 'A');
            else return 0;
            v = (v << 4) | d;
        }
        if (v >= 1 && v <= ADVP_CONSUMER_MAX) return (uint16_t)v;
    }
    return 0;
}

int8_t advp_scroll_clamp(long v)
{
    if (v < -127) return -127;
    if (v > 127) return 127;
    return (int8_t)v;
}
