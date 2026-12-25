#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "advp_unicode.h"

static int failures;
#define CHECK(cond, ...) do { if (!(cond)) { failures++; printf("FAIL line %d: ", __LINE__); printf(__VA_ARGS__); printf("\n"); } } while (0)

int main(void)
{
    uint16_t units[ADVP_UTYPE_MAX_UNITS];
    size_t n = 0;

    /* こんにちは (U+3053 U+3093 U+306B U+3061 U+306F) as UTF-16LE hex. */
    CHECK(advp_utype_decode("533093306b3061306f30", units, ADVP_UTYPE_MAX_UNITS, &n) == ADVP_UTYPE_OK && n == 5 &&
              units[0] == 0x3053 && units[1] == 0x3093 && units[2] == 0x306B && units[3] == 0x3061 && units[4] == 0x306F,
          "Japanese BMP decode: n=%u first=%04x", (unsigned)n, units[0]);
    /* Uppercase hex and a surrogate pair (U+1F979 = D83E DD79, LE hex 3ed879dd). */
    CHECK(advp_utype_decode("3ED879DD", units, ADVP_UTYPE_MAX_UNITS, &n) == ADVP_UTYPE_OK && n == 2 &&
              units[0] == 0xD83E && units[1] == 0xDD79,
          "surrogate pair decode: n=%u", (unsigned)n);
    /* Tab/LF/CR are the only C0 controls allowed. */
    CHECK(advp_utype_decode("09000a000d00", units, ADVP_UTYPE_MAX_UNITS, &n) == ADVP_UTYPE_OK && n == 3, "tab/LF/CR");

    CHECK(advp_utype_decode("", units, ADVP_UTYPE_MAX_UNITS, &n) == ADVP_UTYPE_INVALID_HEX, "empty");
    CHECK(advp_utype_decode("423", units, ADVP_UTYPE_MAX_UNITS, &n) == ADVP_UTYPE_INVALID_HEX, "odd hex length");
    CHECK(advp_utype_decode("42zz", units, ADVP_UTYPE_MAX_UNITS, &n) == ADVP_UTYPE_INVALID_HEX, "non-hex");
    CHECK(advp_utype_decode("0x4230", units, ADVP_UTYPE_MAX_UNITS, &n) == ADVP_UTYPE_INVALID_HEX, "0x prefix");
    CHECK(advp_utype_decode("0000", units, ADVP_UTYPE_MAX_UNITS, &n) == ADVP_UTYPE_INVALID_UNIT, "NUL");
    CHECK(advp_utype_decode("fffe", units, ADVP_UTYPE_MAX_UNITS, &n) == ADVP_UTYPE_INVALID_UNIT, "BOM");
    CHECK(advp_utype_decode("0800", units, ADVP_UTYPE_MAX_UNITS, &n) == ADVP_UTYPE_INVALID_UNIT, "backspace control");
    CHECK(advp_utype_decode("7f00", units, ADVP_UTYPE_MAX_UNITS, &n) == ADVP_UTYPE_INVALID_UNIT, "DEL");
    CHECK(advp_utype_decode("3ed8", units, ADVP_UTYPE_MAX_UNITS, &n) == ADVP_UTYPE_INVALID_UNIT, "lone high surrogate");
    CHECK(advp_utype_decode("79dd", units, ADVP_UTYPE_MAX_UNITS, &n) == ADVP_UTYPE_INVALID_UNIT, "lone low surrogate");
    CHECK(advp_utype_decode("3ed84230", units, ADVP_UTYPE_MAX_UNITS, &n) == ADVP_UTYPE_INVALID_UNIT, "high + BMP");

    static char hex[(ADVP_UTYPE_MAX_UNITS + 1) * 4 + 1];
    for (size_t i = 0; i < ADVP_UTYPE_MAX_UNITS + 1; i++) memcpy(hex + i * 4, "4230", 4);
    hex[ADVP_UTYPE_MAX_UNITS * 4] = '\0';
    CHECK(advp_utype_decode(hex, units, ADVP_UTYPE_MAX_UNITS, &n) == ADVP_UTYPE_OK && n == ADVP_UTYPE_MAX_UNITS,
          "exactly %d units", ADVP_UTYPE_MAX_UNITS);
    hex[ADVP_UTYPE_MAX_UNITS * 4] = '4';
    hex[(ADVP_UTYPE_MAX_UNITS + 1) * 4] = '\0';
    CHECK(advp_utype_decode(hex, units, ADVP_UTYPE_MAX_UNITS, &n) == ADVP_UTYPE_TOO_LONG, "%d units", ADVP_UTYPE_MAX_UNITS + 1);

    printf(failures ? "unicode: %d failure(s)\n" : "unicode: all cases pass\n", failures);
    return failures != 0;
}
