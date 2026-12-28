#pragma once

/* Shared inside advp_core (advp_ble.c: link state, advp_gatt.c: the GATT table, advp_trust.c: enrolment and
 * bonds); not for the rest of the firmware. */

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "advp_enroll.h"
#include "host/ble_hs.h"

#define REPORT_MOUSE 1
#define REPORT_KEYBOARD 2
#define REPORT_CONSUMER 3
#define REPORT_TOUCH 4   /* Dive Yue: single-contact digitizer, absolute 0..10000 */
#define REPORT_UNICODE 5 /* Dive Yue: Unicode (Usage Page 0x10), one UTF-16 code unit per report */

typedef struct {
    uint16_t reply, status, battery, input[REPORT_UNICODE + 1];   /* filled by NimBLE when the table is registered */
    uint16_t pair_rx, pair_tx;
} advp_handles_t;

extern advp_handles_t advp_handles;
extern uint8_t advp_keyboard_leds;

/* The enrolled phone's encrypted, bonded link. */
bool advp_trusted(uint16_t conn);
/* advp_status_json() for this moment; usable when 0 < result < cap. */
int advp_status_now(char *out, size_t cap);

/* On the host task, for a bonded, encrypted central (its identity address): the enrolment rules of advp_enroll.h,
 * with the list saved and a phone dropped from it unpaired. */
advp_peer_t advp_trust_peer(const ble_addr_t *addr, bool subscribed);
/* Notifies the HID worker that the phone link dropped or the host reset. */
void advp_cmd_on_disconnect(void);

/* Pairing relay handlers (called on the NimBLE host task from advp_gatt.c). */
bool advp_pair_handle_line(const char *line);
bool advp_pair_on_rx(uint16_t conn, const uint8_t *data, size_t len);
bool advp_pair_on_tx_read(uint16_t conn, uint8_t *out, size_t cap, size_t *out_len);
