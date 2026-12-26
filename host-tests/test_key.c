#include <stdint.h>
#include <stdio.h>

#include "advp_key.h"

static int failures;
#define CHECK(cond, ...) do { if (!(cond)) { failures++; printf("FAIL line %d: ", __LINE__); printf(__VA_ARGS__); printf("\n"); } } while (0)

static void check_single(const char *s, uint8_t mod, uint8_t key)
{
    advp_key_combo_t c;
    bool ok = advp_key_parse_combo(s, &c);
    CHECK(ok && c.modifiers == mod && c.key_count == (key ? 1 : 0) && c.keys[0] == key,
          "combo '%s': ok=%d mod=0x%02x cnt=%u k0=0x%02x (exp mod=0x%02x k0=0x%02x)",
          s, ok, c.modifiers, c.key_count, c.keys[0], mod, key);
}

int main(void)
{
    /* (1) Escape and missing named keys (case-insensitive). */
    check_single("esc", 0, 0x29);
    check_single("escape", 0, 0x29);
    check_single("Escape", 0, 0x29);
    check_single("ESC", 0, 0x29);
    check_single("return", 0, 0x28);
    check_single("enter", 0, 0x28);
    check_single("delete", 0, 0x4C);
    check_single("del", 0, 0x4C);
    check_single("insert", 0, 0x49);
    check_single("home", 0, 0x4A);
    check_single("end", 0, 0x4D);
    check_single("pageup", 0, 0x4B);
    check_single("pgdn", 0, 0x4E);
    check_single("capslock", 0, 0x39);
    check_single("f1", 0, 0x3A);
    check_single("F12", 0, 0x45);
    check_single("+", ADVP_KEY_MOD_LSHIFT, 0x2E);
    check_single("A", ADVP_KEY_MOD_LSHIFT, 0x04);

    /* (2) Cmd (Left GUI = 0x08) combos for iOS: no unintended Shift on uppercase letter. */
    check_single("cmd+h", ADVP_KEY_MOD_LGUI, 0x0B);
    check_single("Cmd+H", ADVP_KEY_MOD_LGUI, 0x0B);
    check_single("H+cmd", ADVP_KEY_MOD_LGUI, 0x0B);
    check_single("cmd+tab", ADVP_KEY_MOD_LGUI, 0x2B);
    check_single("Cmd+Tab", ADVP_KEY_MOD_LGUI, 0x2B);
    check_single("cmd+space", ADVP_KEY_MOD_LGUI, 0x2C);
    check_single("Cmd+Space", ADVP_KEY_MOD_LGUI, 0x2C);
    check_single("cmd+f", ADVP_KEY_MOD_LGUI, 0x09);
    check_single("Cmd+F", ADVP_KEY_MOD_LGUI, 0x09);
    check_single("cmd+l", ADVP_KEY_MOD_LGUI, 0x0F);
    check_single("Cmd+L", ADVP_KEY_MOD_LGUI, 0x0F);
    check_single("command+shift+h", ADVP_KEY_MOD_LGUI | ADVP_KEY_MOD_LSHIFT, 0x0B);
    check_single("gui+escape", ADVP_KEY_MOD_LGUI, 0x29);
    check_single("ctrl+alt+del", ADVP_KEY_MOD_LCTRL | ADVP_KEY_MOD_LALT, 0x4C);
    check_single("cmd", ADVP_KEY_MOD_LGUI, 0);

    /* Invalid combos rejected without partial state. */
    advp_key_combo_t bad;
    CHECK(!advp_key_parse_combo("", &bad), "empty combo");
    CHECK(!advp_key_parse_combo("unknownkey", &bad), "unknown key");
    CHECK(!advp_key_parse_combo("cmd+unknownkey", &bad), "cmd+unknown");
    CHECK(!advp_key_parse_combo("cmd+", &bad), "trailing plus");
    CHECK(!advp_key_parse_combo("+cmd", &bad), "leading plus");
    CHECK(!advp_key_parse_combo("a+b+c+d+e+f+g", &bad), "more than 6 keys");

    /* (3) Consumer Control Page (0x0C) usages. */
    CHECK(advp_consumer_parse("ac_home", false) == 0x0223, "ac_home");
    CHECK(advp_consumer_parse("AC_HOME", false) == 0x0223, "AC_HOME");
    CHECK(advp_consumer_parse("play_pause", false) == 0x00CD, "play_pause");
    CHECK(advp_consumer_parse("next_track", false) == 0x00B5, "next_track");
    CHECK(advp_consumer_parse("prev_track", false) == 0x00B6, "prev_track");
    CHECK(advp_consumer_parse("stop", false) == 0x00B7, "stop");
    CHECK(advp_consumer_parse("vol_up", false) == 0x00E9, "vol_up");
    CHECK(advp_consumer_parse("vol_down", false) == 0x00EA, "vol_down");
    CHECK(advp_consumer_parse("mute", false) == 0x00E2, "mute");
    CHECK(advp_consumer_parse("bright_up", false) == 0x006F, "bright_up");
    CHECK(advp_consumer_parse("bright_down", false) == 0x0070, "bright_down");
    CHECK(advp_consumer_parse("eject", false) == 0x00B8, "eject");
    CHECK(advp_consumer_parse("0x0223", false) == 0, "hex disallowed when allow_hex=false");
    CHECK(advp_consumer_parse("0x0223", true) == 0x0223, "hex allowed when allow_hex=true");
    CHECK(advp_consumer_parse("0x0000", true) == 0, "hex zero rejected");
    CHECK(advp_consumer_parse("0x0400", true) == 0, "hex > 0x03FF rejected");
    CHECK(advp_consumer_parse("not_a_key", true) == 0, "unknown consumer rejected");

    /* (4) Mouse wheel scroll clamp to Report Map [-127, 127]. */
    CHECK(advp_scroll_clamp(0) == 0, "scroll 0");
    CHECK(advp_scroll_clamp(-5) == -5, "scroll -5");
    CHECK(advp_scroll_clamp(127) == 127, "scroll 127");
    CHECK(advp_scroll_clamp(-127) == -127, "scroll -127");
    CHECK(advp_scroll_clamp(200) == 127, "scroll clamp high");
    CHECK(advp_scroll_clamp(-128) == -127, "scroll clamp -128");
    CHECK(advp_scroll_clamp(-999) == -127, "scroll clamp low");

    printf(failures ? "key: %d failure(s)\n" : "key: all cases pass\n", failures);
    return failures != 0;
}
