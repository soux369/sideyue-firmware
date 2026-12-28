#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "advp_ota.h"

static int failures;
#define CHECK(cond, ...) do { if (!(cond)) { failures++; printf("FAIL line %d: ", __LINE__); printf(__VA_ARGS__); printf("\n"); } } while (0)

static bool stub_verify_ok(const uint8_t pubkey[ADVP_OTA_PUBKEY_LEN],
                           const uint8_t sha256[ADVP_OTA_SHA256_LEN],
                           const uint8_t *sig, size_t sig_len, void *ctx)
{
    (void)pubkey;
    (void)sha256;
    (void)sig;
    (void)sig_len;
    bool *called = (bool *)ctx;
    if (called) *called = true;
    return true;
}

static bool stub_verify_fail(const uint8_t pubkey[ADVP_OTA_PUBKEY_LEN],
                             const uint8_t sha256[ADVP_OTA_SHA256_LEN],
                             const uint8_t *sig, size_t sig_len, void *ctx)
{
    (void)pubkey;
    (void)sha256;
    (void)sig;
    (void)sig_len;
    (void)ctx;
    return false;
}

int main(void)
{
    const char *hash_hex = "0123456789abcdef0123456789abcdef0123456789abcdef0123456789abcdef";
    const char *sig_hex =
        "aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa"
        "bbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbb";

    uint8_t placeholder_zero[ADVP_OTA_PUBKEY_LEN] = { 0 };
    uint8_t placeholder_ff[ADVP_OTA_PUBKEY_LEN];
    memset(placeholder_ff, 0xFF, sizeof(placeholder_ff));
    placeholder_ff[0] = 0x04;
    uint8_t real_key[ADVP_OTA_PUBKEY_LEN];
    memset(real_key, 0x11, sizeof(real_key));
    real_key[0] = 0x04;

    CHECK(advp_ota_pubkey_is_placeholder(placeholder_zero), "all-zero key is placeholder");
    CHECK(advp_ota_pubkey_is_placeholder(placeholder_ff), "0x04 + all-0xFF key is placeholder");
    CHECK(!advp_ota_pubkey_is_placeholder(real_key), "configured P-256 key is not placeholder");

    advp_ota_t ota;
    advp_ota_init(&ota, 1024);
    CHECK(ota.state == ADVP_OTA_STATE_IDLE, "initial state idle");
    CHECK(advp_ota_state_status_str(ota.state) == NULL, "idle status omitted");

    /* Unsigned rejected */
    advp_ota_begin_t req;
    char args[300];
    snprintf(args, sizeof(args), "10 %s", hash_hex);
    CHECK(advp_ota_parse_begin(args, 1024, &req) == ADVP_OTA_ERR_UNSIGNED, "missing signature rejected");
    snprintf(args, sizeof(args), "10 %s none", hash_hex);
    CHECK(advp_ota_parse_begin(args, 1024, &req) == ADVP_OTA_ERR_UNSIGNED, "'none' signature rejected");

    /* Oversized rejected */
    snprintf(args, sizeof(args), "2048 %s %s", hash_hex, sig_hex);
    CHECK(advp_ota_parse_begin(args, 1024, &req) == ADVP_OTA_ERR_SIZE, "oversized image rejected");

    /* Valid parse, placeholder key fails closed */
    snprintf(args, sizeof(args), "6 %s %s", hash_hex, sig_hex);
    CHECK(advp_ota_parse_begin(args, 1024, &req) == ADVP_OTA_OK, "valid begin parses");
    CHECK(advp_ota_begin(&ota, &req, false) == ADVP_OTA_ERR_KEY_UNCONFIGURED, "placeholder key fails closed");
    CHECK(ota.state == ADVP_OTA_STATE_IDLE, "failed begin keeps idle state");

    /* Valid begin with configured key */
    CHECK(advp_ota_begin(&ota, &req, true) == ADVP_OTA_OK, "begin succeeds with configured key");
    CHECK(strcmp(advp_ota_state_status_str(ota.state), "rx") == 0, "state rx");
    CHECK(advp_ota_begin(&ota, &req, true) == ADVP_OTA_ERR_BUSY, "second begin while rx returns busy");

    /* Chunk parse + sequence check */
    advp_ota_chunk_t ch;
    CHECK(advp_ota_parse_chunk("0 YWJj", &ch) == ADVP_OTA_OK && ch.offset == 0 && ch.data_len == 3 &&
          memcmp(ch.data, "abc", 3) == 0, "chunk base64 decodes 'abc'");
    CHECK(advp_ota_check_chunk(&ota, 3, 3) == ADVP_OTA_ERR_SEQ_MISMATCH, "wrong offset rejected");
    CHECK(advp_ota_check_chunk(&ota, 0, 3) == ADVP_OTA_OK, "matching offset accepted");
    int pct = -1;
    CHECK(advp_ota_chunk_committed(&ota, 3, &pct) && pct == 50, "progress emitted at 50%% (got %d)", pct);

    /* Finish before complete rejected */
    CHECK(advp_ota_prepare_verify(&ota) == ADVP_OTA_ERR_INCOMPLETE, "incomplete finish rejected");

    /* Final chunk */
    CHECK(advp_ota_parse_chunk("3 ZGVm", &ch) == ADVP_OTA_OK && ch.offset == 3 && ch.data_len == 3 &&
          memcmp(ch.data, "def", 3) == 0, "chunk base64 decodes 'def'");
    CHECK(advp_ota_check_chunk(&ota, 3, 3) == ADVP_OTA_OK, "second chunk accepted");
    CHECK(advp_ota_chunk_committed(&ota, 3, &pct) && pct == 100, "progress emitted at 100%% (got %d)", pct);

    /* Tampered hash rejected */
    CHECK(advp_ota_prepare_verify(&ota) == ADVP_OTA_OK, "prepare_verify ok");
    CHECK(strcmp(advp_ota_state_status_str(ota.state), "verifying") == 0, "state verifying");
    uint8_t bad_hash[ADVP_OTA_SHA256_LEN];
    memcpy(bad_hash, req.sha256, sizeof(bad_hash));
    bad_hash[0] ^= 0x01;
    CHECK(advp_ota_verify(&ota, real_key, bad_hash, stub_verify_ok, NULL) == ADVP_OTA_ERR_HASH_MISMATCH,
          "tampered hash rejected");
    CHECK(strcmp(advp_ota_state_status_str(ota.state), "err") == 0, "state err after hash mismatch");

    /* Bad signature rejected */
    CHECK(advp_ota_begin(&ota, &req, true) == ADVP_OTA_OK, "restart after error");
    CHECK(advp_ota_chunk_committed(&ota, 6, &pct), "commit all bytes");
    CHECK(advp_ota_prepare_verify(&ota) == ADVP_OTA_OK, "prepare_verify ok");
    CHECK(advp_ota_verify(&ota, real_key, req.sha256, stub_verify_fail, NULL) == ADVP_OTA_ERR_BAD_SIG,
          "bad signature rejected");

    /* Valid hash + valid signature accepted */
    CHECK(advp_ota_begin(&ota, &req, true) == ADVP_OTA_OK, "restart after bad sig");
    CHECK(advp_ota_chunk_committed(&ota, 6, &pct), "commit all bytes");
    CHECK(advp_ota_prepare_verify(&ota) == ADVP_OTA_OK, "prepare_verify ok");
    bool called = false;
    CHECK(advp_ota_verify(&ota, real_key, req.sha256, stub_verify_ok, &called) == ADVP_OTA_OK && called,
          "valid signature accepted");
    advp_ota_mark_done(&ota);
    CHECK(strcmp(advp_ota_state_status_str(ota.state), "done") == 0, "state done");

    /* Reply formatting */
    char line[64];
    advp_ota_format_progress(42, line, sizeof(line));
    CHECK(strcmp(line, "ota progress 42") == 0, "format progress: %s", line);
    advp_ota_format_done(line, sizeof(line));
    CHECK(strcmp(line, "ota done") == 0, "format done: %s", line);
    advp_ota_format_err(ADVP_OTA_ERR_BAD_SIG, line, sizeof(line));
    CHECK(strcmp(line, "ota err bad_sig") == 0, "format err: %s", line);

    /* Abort resets to idle */
    advp_ota_abort(&ota);
    CHECK(ota.state == ADVP_OTA_STATE_IDLE && advp_ota_state_status_str(ota.state) == NULL, "abort resets to idle");

    printf(failures ? "ota: %d failure(s)\n" : "ota: all cases pass\n", failures);
    return failures != 0;
}
