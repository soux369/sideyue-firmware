#pragma once

/* "utype <hex>": the argument is UTF-16LE bytes in hex, 4 hex chars per code unit (e.g. U+3042 is "4230").
 * Pure decoding and validation, so it runs in host tests; advp_cmd.c sends the units. */

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* One command carries at most this many UTF-16 code units (480 hex chars, inside the 510-byte command line). */
#define ADVP_UTYPE_MAX_UNITS 120

typedef enum {
    ADVP_UTYPE_OK = 0,
    ADVP_UTYPE_INVALID_HEX,   /* not a multiple of 4 hex chars, or a non-hex character */
    ADVP_UTYPE_TOO_LONG,      /* more than ADVP_UTYPE_MAX_UNITS code units (or than cap) */
    ADVP_UTYPE_INVALID_UNIT,  /* NUL/BOM/DEL, a C0 control other than tab/LF/CR, or an unpaired surrogate */
} advp_utype_err_t;

/* Decodes the whole argument before returning OK, so a rejected line types nothing. On OK, *count units
 * (1..cap) are in units[]; an empty argument is INVALID_HEX. */
advp_utype_err_t advp_utype_decode(const char *hex, uint16_t *units, size_t cap, size_t *count);

#ifdef __cplusplus
}
#endif
