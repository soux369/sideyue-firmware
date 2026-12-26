#pragma once

#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* USB HID Keyboard/Keypad Page (0x07) modifier bits (Usages 0xE0..0xE7). */
#define ADVP_KEY_MOD_LCTRL  0x01
#define ADVP_KEY_MOD_LSHIFT 0x02
#define ADVP_KEY_MOD_LALT   0x04
#define ADVP_KEY_MOD_LGUI   0x08
#define ADVP_KEY_MOD_RCTRL  0x10
#define ADVP_KEY_MOD_RSHIFT 0x20
#define ADVP_KEY_MOD_RALT   0x40
#define ADVP_KEY_MOD_RGUI   0x80

/* Report Map Consumer Control (Usage Page 0x0C) logical maximum. */
#define ADVP_CONSUMER_MAX 0x03FF

typedef struct {
    uint8_t modifiers;
    uint8_t keys[6];
    uint8_t key_count;
} advp_key_combo_t;

/* US layout: ASCII char -> HID Keyboard usage (Page 0x07) and whether Shift is needed. */
bool advp_key_from_ascii(char c, uint8_t *usage, bool *shift);

/* Parse a key combo string such as "escape", "cmd+h", "Cmd+Tab", or "ctrl+shift+f12".
 * Named keys and modifiers are matched case-insensitively. When a non-Shift modifier
 * (ctrl/alt/gui) is present, single uppercase letters A-Z map to their key usage without
 * adding an implicit Shift (use "shift+..." when Shift is intended).
 * Returns false on empty input, unknown tokens, or more than 6 simultaneous non-modifier keys. */
bool advp_key_parse_combo(const char *combo, advp_key_combo_t *out);

/* Lookup a Consumer Control usage (Page 0x0C, 0x0001..0x03FF) by case-insensitive name,
 * or by hex ("0x0223") when allow_hex is true. Returns 0 if unknown or out of range. */
uint16_t advp_consumer_parse(const char *name, bool allow_hex);

/* Clamp a scroll delta to the HID Report Map logical range [-127, 127]. */
int8_t advp_scroll_clamp(long v);

#ifdef __cplusplus
}
#endif
