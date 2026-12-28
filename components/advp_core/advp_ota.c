#include "advp_ota.h"

#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static int hex_val(char c)
{
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    return -1;
}

static bool hex_decode(const char *hex, size_t hex_len, uint8_t *out, size_t out_cap, size_t *out_len)
{
    if (!hex || (hex_len & 1) != 0) return false;
    size_t n = hex_len / 2;
    if (n > out_cap) return false;
    for (size_t i = 0; i < n; i++) {
        int hi = hex_val(hex[2 * i]);
        int lo = hex_val(hex[2 * i + 1]);
        if (hi < 0 || lo < 0) return false;
        out[i] = (uint8_t)((hi << 4) | lo);
    }
    if (out_len) *out_len = n;
    return true;
}

static int b64_val(unsigned char c)
{
    if (c >= 'A' && c <= 'Z') return (int)(c - 'A');
    if (c >= 'a' && c <= 'z') return (int)(c - 'a') + 26;
    if (c >= '0' && c <= '9') return (int)(c - '0') + 52;
    if (c == '+') return 62;
    if (c == '/') return 63;
    return -1;
}

static bool b64_decode(const char *in, size_t in_len, uint8_t *out, size_t out_cap, size_t *out_len)
{
    if (!in || in_len == 0 || (in_len % 4) != 0) return false;
    size_t o = 0;
    for (size_t i = 0; i < in_len; i += 4) {
        char c0 = in[i], c1 = in[i + 1], c2 = in[i + 2], c3 = in[i + 3];
        int v0 = b64_val((unsigned char)c0);
        int v1 = b64_val((unsigned char)c1);
        if (v0 < 0 || v1 < 0) return false;

        int pad = 0;
        if (c2 == '=') {
            if (c3 != '=' || i + 4 != in_len) return false;
            pad = 2;
        } else if (c3 == '=') {
            if (i + 4 != in_len) return false;
            pad = 1;
        }

        int v2 = (pad >= 2) ? 0 : b64_val((unsigned char)c2);
        int v3 = (pad >= 1) ? 0 : b64_val((unsigned char)c3);
        if (v2 < 0 || v3 < 0) return false;

        uint32_t triple = ((uint32_t)v0 << 18) | ((uint32_t)v1 << 12) | ((uint32_t)v2 << 6) | (uint32_t)v3;
        if (o >= out_cap) return false;
        out[o++] = (uint8_t)((triple >> 16) & 0xFF);
        if (pad < 2) {
            if (o >= out_cap) return false;
            out[o++] = (uint8_t)((triple >> 8) & 0xFF);
        }
        if (pad < 1) {
            if (o >= out_cap) return false;
            out[o++] = (uint8_t)(triple & 0xFF);
        }
    }
    *out_len = o;
    return true;
}

static bool parse_u32(const char *tok, size_t len, uint32_t *out)
{
    if (!tok || len == 0 || len > 10) return false;
    char buf[12];
    memcpy(buf, tok, len);
    buf[len] = '\0';
    for (size_t i = 0; i < len; i++) {
        if (buf[i] < '0' || buf[i] > '9') return false;
    }
    errno = 0;
    char *end = NULL;
    unsigned long v = strtoul(buf, &end, 10);
    if (errno == ERANGE || end != buf + len || v > UINT32_MAX) return false;
    *out = (uint32_t)v;
    return true;
}

static const char *skip_ws(const char *p)
{
    while (p && (*p == ' ' || *p == '\t')) p++;
    return p;
}

static const char *next_tok(const char **p, size_t *len_out)
{
    const char *s = skip_ws(*p);
    if (!s || *s == '\0') {
        *p = s;
        *len_out = 0;
        return NULL;
    }
    const char *e = s;
    while (*e != '\0' && *e != ' ' && *e != '\t') e++;
    *len_out = (size_t)(e - s);
    *p = e;
    return s;
}

void advp_ota_init(advp_ota_t *ota, uint32_t max_size)
{
    if (!ota) return;
    memset(ota, 0, sizeof(*ota));
    ota->state = ADVP_OTA_STATE_IDLE;
    ota->max_size = max_size;
    ota->last_progress_pct = -1;
}

const char *advp_ota_state_status_str(advp_ota_state_t state)
{
    switch (state) {
    case ADVP_OTA_STATE_RX: return "rx";
    case ADVP_OTA_STATE_VERIFYING: return "verifying";
    case ADVP_OTA_STATE_DONE: return "done";
    case ADVP_OTA_STATE_ERR: return "err";
    case ADVP_OTA_STATE_IDLE:
    default: return NULL;
    }
}

const char *advp_ota_err_str(advp_ota_err_t err)
{
    switch (err) {
    case ADVP_OTA_OK: return "ok";
    case ADVP_OTA_ERR_USAGE: return "usage";
    case ADVP_OTA_ERR_BUSY: return "busy";
    case ADVP_OTA_ERR_NOT_STARTED: return "not_started";
    case ADVP_OTA_ERR_SIZE: return "bad_size";
    case ADVP_OTA_ERR_HASH_FORMAT: return "bad_hash";
    case ADVP_OTA_ERR_UNSIGNED: return "unsigned";
    case ADVP_OTA_ERR_SIG_FORMAT: return "bad_sig_format";
    case ADVP_OTA_ERR_KEY_UNCONFIGURED: return "key_unconfigured";
    case ADVP_OTA_ERR_SEQ_MISMATCH: return "seq_mismatch";
    case ADVP_OTA_ERR_CHUNK_FORMAT: return "bad_chunk";
    case ADVP_OTA_ERR_INCOMPLETE: return "incomplete";
    case ADVP_OTA_ERR_HASH_MISMATCH: return "hash_mismatch";
    case ADVP_OTA_ERR_BAD_SIG: return "bad_sig";
    case ADVP_OTA_ERR_WRITE_FAILED: return "write_failed";
    case ADVP_OTA_ERR_END_FAILED: return "end_failed";
    default: return "internal";
    }
}

bool advp_ota_pubkey_is_placeholder(const uint8_t pubkey[ADVP_OTA_PUBKEY_LEN])
{
    if (!pubkey) return true;
    /* Uncompressed EC point must start with 0x04; all-zero / all-0xFF are also placeholders. */
    if (pubkey[0] != 0x04) return true;
    bool all_zero = true;
    bool all_ff = true;
    for (size_t i = 1; i < ADVP_OTA_PUBKEY_LEN; i++) {
        if (pubkey[i] != 0x00) all_zero = false;
        if (pubkey[i] != 0xFF) all_ff = false;
    }
    return all_zero || all_ff;
}

advp_ota_err_t advp_ota_parse_begin(const char *args, uint32_t max_size, advp_ota_begin_t *out)
{
    if (!args || !out) return ADVP_OTA_ERR_USAGE;
    memset(out, 0, sizeof(*out));
    const char *p = args;
    size_t size_len = 0, hash_len = 0, sig_len = 0, extra_len = 0;

    const char *size_tok = next_tok(&p, &size_len);
    const char *hash_tok = next_tok(&p, &hash_len);
    if (!size_tok || !hash_tok) return ADVP_OTA_ERR_USAGE;

    uint32_t size = 0;
    if (!parse_u32(size_tok, size_len, &size)) return ADVP_OTA_ERR_SIZE;
    if (size == 0 || (max_size > 0 && size > max_size)) return ADVP_OTA_ERR_SIZE;

    if (hash_len != ADVP_OTA_SHA256_LEN * 2) return ADVP_OTA_ERR_HASH_FORMAT;
    if (!hex_decode(hash_tok, hash_len, out->sha256, sizeof(out->sha256), NULL)) {
        return ADVP_OTA_ERR_HASH_FORMAT;
    }

    const char *sig_tok = next_tok(&p, &sig_len);
    if (!sig_tok || sig_len == 0 || (sig_len == 4 && memcmp(sig_tok, "none", 4) == 0)) {
        return ADVP_OTA_ERR_UNSIGNED;
    }
    if (next_tok(&p, &extra_len) != NULL) return ADVP_OTA_ERR_USAGE;

    size_t decoded_sig_len = 0;
    if (!hex_decode(sig_tok, sig_len, out->sig, sizeof(out->sig), &decoded_sig_len) ||
        decoded_sig_len < ADVP_OTA_SIG_RAW_LEN) {
        return ADVP_OTA_ERR_SIG_FORMAT;
    }

    out->size = size;
    out->sig_len = decoded_sig_len;
    return ADVP_OTA_OK;
}

advp_ota_err_t advp_ota_parse_chunk(const char *args, advp_ota_chunk_t *out)
{
    if (!args || !out) return ADVP_OTA_ERR_USAGE;
    memset(out, 0, sizeof(*out));
    const char *p = args;
    size_t off_len = 0, data_len = 0, extra_len = 0;

    const char *off_tok = next_tok(&p, &off_len);
    const char *data_tok = next_tok(&p, &data_len);
    if (!off_tok || !data_tok || next_tok(&p, &extra_len) != NULL) {
        return ADVP_OTA_ERR_CHUNK_FORMAT;
    }

    uint32_t offset = 0;
    if (!parse_u32(off_tok, off_len, &offset)) return ADVP_OTA_ERR_CHUNK_FORMAT;

    size_t raw_len = 0;
    if (!b64_decode(data_tok, data_len, out->data, sizeof(out->data), &raw_len) || raw_len == 0) {
        return ADVP_OTA_ERR_CHUNK_FORMAT;
    }

    out->offset = offset;
    out->data_len = raw_len;
    return ADVP_OTA_OK;
}

advp_ota_err_t advp_ota_begin(advp_ota_t *ota, const advp_ota_begin_t *req, bool key_configured)
{
    if (!ota || !req) return ADVP_OTA_ERR_USAGE;
    if (ota->state == ADVP_OTA_STATE_RX || ota->state == ADVP_OTA_STATE_VERIFYING) {
        return ADVP_OTA_ERR_BUSY;
    }
    if (req->sig_len == 0) return ADVP_OTA_ERR_UNSIGNED;
    if (!key_configured) return ADVP_OTA_ERR_KEY_UNCONFIGURED;
    if (req->size == 0 || (ota->max_size > 0 && req->size > ota->max_size)) {
        return ADVP_OTA_ERR_SIZE;
    }

    ota->state = ADVP_OTA_STATE_RX;
    ota->expected_size = req->size;
    ota->received = 0;
    memcpy(ota->expected_sha256, req->sha256, ADVP_OTA_SHA256_LEN);
    memcpy(ota->sig, req->sig, req->sig_len);
    ota->sig_len = req->sig_len;
    ota->last_progress_pct = -1;
    ota->last_err = ADVP_OTA_OK;
    return ADVP_OTA_OK;
}

advp_ota_err_t advp_ota_check_chunk(const advp_ota_t *ota, uint32_t offset, size_t len)
{
    if (!ota || ota->state != ADVP_OTA_STATE_RX) return ADVP_OTA_ERR_NOT_STARTED;
    if (len == 0 || len > ADVP_OTA_MAX_CHUNK_RAW) return ADVP_OTA_ERR_CHUNK_FORMAT;
    if (offset != ota->received) return ADVP_OTA_ERR_SEQ_MISMATCH;
    if (len > (size_t)(ota->expected_size - ota->received)) return ADVP_OTA_ERR_SIZE;
    return ADVP_OTA_OK;
}

int advp_ota_progress_pct(const advp_ota_t *ota)
{
    if (!ota || ota->expected_size == 0) return 0;
    uint64_t pct = ((uint64_t)ota->received * 100ULL) / (uint64_t)ota->expected_size;
    return pct > 100 ? 100 : (int)pct;
}

bool advp_ota_chunk_committed(advp_ota_t *ota, size_t len, int *emit_pct)
{
    if (!ota || ota->state != ADVP_OTA_STATE_RX) return false;
    ota->received += (uint32_t)len;
    int pct = advp_ota_progress_pct(ota);
    bool emit = (ota->last_progress_pct < 0) ||
                (pct == 100 && ota->last_progress_pct < 100) ||
                (pct - ota->last_progress_pct >= ADVP_OTA_PROGRESS_STEP);
    if (emit) {
        ota->last_progress_pct = pct;
        if (emit_pct) *emit_pct = pct;
    }
    return emit;
}

advp_ota_err_t advp_ota_prepare_verify(advp_ota_t *ota)
{
    if (!ota || ota->state != ADVP_OTA_STATE_RX) return ADVP_OTA_ERR_NOT_STARTED;
    if (ota->received != ota->expected_size) return ADVP_OTA_ERR_INCOMPLETE;
    ota->state = ADVP_OTA_STATE_VERIFYING;
    return ADVP_OTA_OK;
}

advp_ota_err_t advp_ota_verify(advp_ota_t *ota,
                               const uint8_t pubkey[ADVP_OTA_PUBKEY_LEN],
                               const uint8_t actual_sha256[ADVP_OTA_SHA256_LEN],
                               advp_ota_verify_fn verify_fn, void *ctx)
{
    if (!ota || ota->state != ADVP_OTA_STATE_VERIFYING) return ADVP_OTA_ERR_NOT_STARTED;
    if (ota->sig_len == 0) {
        advp_ota_mark_error(ota, ADVP_OTA_ERR_UNSIGNED);
        return ADVP_OTA_ERR_UNSIGNED;
    }
    if (advp_ota_pubkey_is_placeholder(pubkey)) {
        advp_ota_mark_error(ota, ADVP_OTA_ERR_KEY_UNCONFIGURED);
        return ADVP_OTA_ERR_KEY_UNCONFIGURED;
    }
    if (!actual_sha256 || memcmp(actual_sha256, ota->expected_sha256, ADVP_OTA_SHA256_LEN) != 0) {
        advp_ota_mark_error(ota, ADVP_OTA_ERR_HASH_MISMATCH);
        return ADVP_OTA_ERR_HASH_MISMATCH;
    }
    if (!verify_fn || !verify_fn(pubkey, actual_sha256, ota->sig, ota->sig_len, ctx)) {
        advp_ota_mark_error(ota, ADVP_OTA_ERR_BAD_SIG);
        return ADVP_OTA_ERR_BAD_SIG;
    }
    return ADVP_OTA_OK;
}

void advp_ota_mark_done(advp_ota_t *ota)
{
    if (!ota) return;
    ota->state = ADVP_OTA_STATE_DONE;
    ota->last_err = ADVP_OTA_OK;
}

void advp_ota_mark_error(advp_ota_t *ota, advp_ota_err_t err)
{
    if (!ota) return;
    ota->state = ADVP_OTA_STATE_ERR;
    ota->last_err = err;
}

void advp_ota_abort(advp_ota_t *ota)
{
    if (!ota) return;
    uint32_t max_size = ota->max_size;
    advp_ota_init(ota, max_size);
}

int advp_ota_format_progress(int pct, char *out, size_t cap)
{
    if (pct < 0) pct = 0;
    if (pct > 100) pct = 100;
    return snprintf(out, cap, "ota progress %d", pct);
}

int advp_ota_format_done(char *out, size_t cap)
{
    return snprintf(out, cap, "ota done");
}

int advp_ota_format_err(advp_ota_err_t err, char *out, size_t cap)
{
    return snprintf(out, cap, "ota err %s", advp_ota_err_str(err));
}
