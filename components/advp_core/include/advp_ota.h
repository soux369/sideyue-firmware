#pragma once

/* Pure BLE OTA protocol parser, state machine, and signature-gate contract.
 * No ESP-IDF headers so every transition runs under host-tests with ASan/UBSan. */

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define ADVP_OTA_SHA256_LEN 32
#define ADVP_OTA_PUBKEY_LEN 65       /* Uncompressed ECDSA P-256 (0x04 || X || Y) */
#define ADVP_OTA_SIG_RAW_LEN 64      /* Raw ECDSA P-256 r || s */
#define ADVP_OTA_SIG_MAX_LEN 80      /* Covers raw 64 B or DER <= 72 B */
#define ADVP_OTA_MAX_CHUNK_RAW 270   /* Base64 length 360 B -> fits CMD_MAX=510 */
#define ADVP_OTA_PROGRESS_STEP 5     /* Emit "ota progress <pct>" every 5% (and at 0%/100%) */

typedef enum {
    ADVP_OTA_STATE_IDLE = 0,
    ADVP_OTA_STATE_RX,
    ADVP_OTA_STATE_VERIFYING,
    ADVP_OTA_STATE_DONE,
    ADVP_OTA_STATE_ERR,
} advp_ota_state_t;

typedef enum {
    ADVP_OTA_OK = 0,
    ADVP_OTA_ERR_USAGE,
    ADVP_OTA_ERR_BUSY,
    ADVP_OTA_ERR_NOT_STARTED,
    ADVP_OTA_ERR_SIZE,
    ADVP_OTA_ERR_HASH_FORMAT,
    ADVP_OTA_ERR_UNSIGNED,
    ADVP_OTA_ERR_SIG_FORMAT,
    ADVP_OTA_ERR_KEY_UNCONFIGURED,
    ADVP_OTA_ERR_SEQ_MISMATCH,
    ADVP_OTA_ERR_CHUNK_FORMAT,
    ADVP_OTA_ERR_INCOMPLETE,
    ADVP_OTA_ERR_HASH_MISMATCH,
    ADVP_OTA_ERR_BAD_SIG,
    ADVP_OTA_ERR_WRITE_FAILED,
    ADVP_OTA_ERR_END_FAILED,
} advp_ota_err_t;

typedef struct {
    advp_ota_state_t state;
    uint32_t expected_size;
    uint32_t received;
    uint32_t max_size;
    uint8_t expected_sha256[ADVP_OTA_SHA256_LEN];
    uint8_t sig[ADVP_OTA_SIG_MAX_LEN];
    size_t sig_len;
    int last_progress_pct;   /* -1 before first emitted progress */
    advp_ota_err_t last_err;
} advp_ota_t;

typedef struct {
    uint32_t size;
    uint8_t sha256[ADVP_OTA_SHA256_LEN];
    uint8_t sig[ADVP_OTA_SIG_MAX_LEN];
    size_t sig_len;
} advp_ota_begin_t;

typedef struct {
    uint32_t offset;
    uint8_t data[ADVP_OTA_MAX_CHUNK_RAW];
    size_t data_len;
} advp_ota_chunk_t;

/* Reset state machine. max_size is the target OTA partition size in bytes. */
void advp_ota_init(advp_ota_t *ota, uint32_t max_size);

/* Short state name for status JSON ("rx", "verifying", "done", "err"); NULL when idle. */
const char *advp_ota_state_status_str(advp_ota_state_t state);

/* Short reason token for "ota err <reason>". */
const char *advp_ota_err_str(advp_ota_err_t err);

/* True when the given 65-byte P-256 public key is still an unconfigured placeholder (all 0x00 or 0xFF). */
bool advp_ota_pubkey_is_placeholder(const uint8_t pubkey[ADVP_OTA_PUBKEY_LEN]);

/* Parse "<size> <sha256_hex> <sig_hex>". Rejects missing/empty/"none" signature as ADVP_OTA_ERR_UNSIGNED. */
advp_ota_err_t advp_ota_parse_begin(const char *args, uint32_t max_size, advp_ota_begin_t *out);

/* Parse "<offset> <base64_data>" into raw chunk bytes. */
advp_ota_err_t advp_ota_parse_chunk(const char *args, advp_ota_chunk_t *out);

/* Transition IDLE/DONE/ERR -> RX. Rejects placeholder public key (fail-closed) when key_configured is false. */
advp_ota_err_t advp_ota_begin(advp_ota_t *ota, const advp_ota_begin_t *req, bool key_configured);

/* Validate chunk offset & size against current session. On ADVP_OTA_OK, call commit_chunk() then advp_ota_chunk_committed(). */
advp_ota_err_t advp_ota_check_chunk(const advp_ota_t *ota, uint32_t offset, size_t len);

/* Record a successfully written chunk. Sets *emit_pct (0..100) and returns true when progress should be emitted. */
bool advp_ota_chunk_committed(advp_ota_t *ota, size_t len, int *emit_pct);

/* Compute current integer percentage (0..100). */
int advp_ota_progress_pct(const advp_ota_t *ota);

/* Check that all bytes were received before moving to VERIFYING. */
advp_ota_err_t advp_ota_prepare_verify(advp_ota_t *ota);

/* Verify hash equality and signature via caller callback. Fail-closed on placeholder key or missing signature. */
typedef bool (*advp_ota_verify_fn)(const uint8_t pubkey[ADVP_OTA_PUBKEY_LEN],
                                   const uint8_t sha256[ADVP_OTA_SHA256_LEN],
                                   const uint8_t *sig, size_t sig_len, void *ctx);

advp_ota_err_t advp_ota_verify(advp_ota_t *ota,
                               const uint8_t pubkey[ADVP_OTA_PUBKEY_LEN],
                               const uint8_t actual_sha256[ADVP_OTA_SHA256_LEN],
                               advp_ota_verify_fn verify_fn, void *ctx);

/* Mark session DONE or ERR / ABORT back to IDLE. */
void advp_ota_mark_done(advp_ota_t *ota);
void advp_ota_mark_error(advp_ota_t *ota, advp_ota_err_t err);
void advp_ota_abort(advp_ota_t *ota);

/* Format reply event lines (guaranteed null-terminated when cap > 0). */
int advp_ota_format_progress(int pct, char *out, size_t cap);
int advp_ota_format_done(char *out, size_t cap);
int advp_ota_format_err(advp_ota_err_t err, char *out, size_t cap);

#ifdef __cplusplus
}
#endif
