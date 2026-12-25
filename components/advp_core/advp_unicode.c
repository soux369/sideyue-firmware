#include "advp_unicode.h"

#include <string.h>

static int hex_digit(char c)
{
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    return -1;
}

advp_utype_err_t advp_utype_decode(const char *hex, uint16_t *units, size_t cap, size_t *count)
{
    size_t len = strlen(hex);
    if (len == 0 || len % 4 != 0) return ADVP_UTYPE_INVALID_HEX;
    size_t n = len / 4;
    if (n > ADVP_UTYPE_MAX_UNITS || n > cap) return ADVP_UTYPE_TOO_LONG;
    for (size_t i = 0; i < n; i++) {
        int d[4];
        for (int j = 0; j < 4; j++) {
            d[j] = hex_digit(hex[i * 4 + j]);
            if (d[j] < 0) return ADVP_UTYPE_INVALID_HEX;
        }
        /* UTF-16LE: the first hex pair is the low byte. */
        units[i] = (uint16_t)((d[0] << 4 | d[1]) | (d[2] << 4 | d[3]) << 8);
    }
    for (size_t i = 0; i < n; i++) {
        uint16_t u = units[i];
        if (u == 0x0000 || u == 0xFEFF || u == 0x007F) return ADVP_UTYPE_INVALID_UNIT;
        if (u < 0x0020 && u != 0x0009 && u != 0x000A && u != 0x000D) return ADVP_UTYPE_INVALID_UNIT;
        if (u >= 0xD800 && u <= 0xDBFF) {   /* high surrogate: only with its low half right after */
            if (i + 1 >= n || units[i + 1] < 0xDC00 || units[i + 1] > 0xDFFF) return ADVP_UTYPE_INVALID_UNIT;
            i++;
        } else if (u >= 0xDC00 && u <= 0xDFFF) {
            return ADVP_UTYPE_INVALID_UNIT;
        }
    }
    *count = n;
    return ADVP_UTYPE_OK;
}
