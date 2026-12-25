#pragma once

/* Pure C11 pairing relay protocol (JSON framing, base64 chunk codec, and session state machine).
 * Has no ESP-IDF or NimBLE dependencies so it can be unit-tested on the host. */

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define ADVP_PAIR_ADV_NAME "MG-dive"
#define ADVP_PAIR_ADV_FLAGS 0x06 /* LE General Discoverable | BR/EDR Not Supported */
#define ADVP_PAIR_ADV_MAX_LEN 31
/* Community Pairing v5 setup service UUID (7fdd3d1c-38ea-46cf-8b46-314ecf5f240c), little-endian wire order. */
#define ADVP_PAIR_SVC_UUID128_LE_INIT \
    0x0c, 0x24, 0x5f, 0xcf, 0x4e, 0x31, 0x46, 0x8b, \
    0xcf, 0x46, 0xea, 0x38, 0x1c, 0x3d, 0xdd, 0x7f
#define ADVP_PAIR_TIMEOUT_S 300
/* MTU=512 allows ATT writes up to 509 B (e.g. Muse app provision_v2 bursts 509 B x3 + 9 B). */
#define ADVP_PAIR_MAX_CHUNK 512
/* AdvLink RX notify JSON buffer: firmware splits raw chunks into <=60 B pieces (<=106 B JSON)
 * via advp_pair_format_rx_part; 512 B matches ATT preferred MTU and never holds a full 509 B chunk. */
#define ADVP_PAIR_JSON_MAX 512

typedef enum {
    ADVP_PAIR_CMD_NONE = 0,
    ADVP_PAIR_CMD_START,
    ADVP_PAIR_CMD_STOP,
    ADVP_PAIR_CMD_TX,
} advp_pair_cmd_type_t;

typedef struct {
    advp_pair_cmd_type_t type;
    uint8_t data[ADVP_PAIR_MAX_CHUNK];
    size_t data_len;
} advp_pair_cmd_t;

typedef enum {
    ADVP_PAIR_STATE_IDLE = 0,
    ADVP_PAIR_STATE_ADVERTISING,
    ADVP_PAIR_STATE_CONNECTED,
    ADVP_PAIR_STATE_SUBSCRIBED,
    ADVP_PAIR_STATE_DISCONNECTED,
} advp_pair_state_t;

typedef struct {
    advp_pair_state_t state;
    int64_t deadline_us;
    uint8_t last_tx[ADVP_PAIR_MAX_CHUNK];
    size_t last_tx_len;
} advp_pair_t;

/* Overwrites a buffer with zeros so relayed chunks are not left in memory. */
void advp_pair_zero(void *buf, size_t len);

/* Standard RFC 4648 base64 encode/decode. Returns output length, or -1 on invalid input or small buffer. */
int advp_pair_b64_encode(const uint8_t *in, size_t in_len, char *out, size_t out_cap);
int advp_pair_b64_decode(const char *in, size_t in_len, uint8_t *out, size_t out_cap);

/* Recognizes either a raw JSON relay line ("{...}") or an AdvLink-framed one ("<id> {...}").
 * When true, *json points to '{' and *id_len is 0 (raw) or the numeric id prefix length. */
bool advp_pair_split_line(const char *line, const char **id, size_t *id_len, const char **json);

/* Parses {"pair":"start"|"stop"} or {"pair":"tx","d":"<base64>"}. Returns false on malformed/unknown input. */
bool advp_pair_parse_cmd(const char *json, advp_pair_cmd_t *out);

/* Formats {"pair":"rx","d":"<base64>"} or {"pair":"state","s":"..."}. Returns length or -1 on error.
 * The _part variant adds a continuation marker (,"c":1) when more pieces of the same raw
 * chunk follow, so the app can reassemble a chunk that was split to fit the real ATT MTU
 * instead of feeding each piece to its fragment assembler as a standalone chunk.
 * Note: advp_pair_format_rx is unused in firmware (kept for host tests); a full 509 B chunk
 * needs 700 B JSON (> ADVP_PAIR_JSON_MAX) and safely returns -1 if cap is too small. */
int advp_pair_format_rx(const uint8_t *data, size_t len, char *out, size_t cap);
int advp_pair_format_rx_part(const uint8_t *data, size_t len, bool more, char *out, size_t cap);
int advp_pair_format_state(advp_pair_state_t state, char *out, size_t cap);

/* Byte length and exact LTV wire bytes of the legacy BLE advertisement payload
 * (flags + complete 128-bit setup service UUID + complete local name, 30 B; empty scan response). */
size_t advp_pair_adv_payload_len(void);
int advp_pair_build_adv_payload(uint8_t *out, size_t cap);

/* Session state machine (timeout is ADVP_PAIR_TIMEOUT_S from start). */
void advp_pair_init(advp_pair_t *p);
bool advp_pair_active(const advp_pair_t *p);
advp_pair_state_t advp_pair_start(advp_pair_t *p, int64_t now_us);
bool advp_pair_stop(advp_pair_t *p);
bool advp_pair_expired(const advp_pair_t *p, int64_t now_us);
bool advp_pair_on_connect(advp_pair_t *p);
bool advp_pair_on_subscribe(advp_pair_t *p, bool subscribed);
bool advp_pair_on_disconnect(advp_pair_t *p);
void advp_pair_set_last_tx(advp_pair_t *p, const uint8_t *data, size_t len);
void advp_pair_clear_last_tx(advp_pair_t *p);

#ifdef __cplusplus
}
#endif
