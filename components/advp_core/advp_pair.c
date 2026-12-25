#include "advp_pair.h"

#include <stdio.h>
#include <string.h>

#ifdef ESP_PLATFORM
#include "esp_log.h"
static const char *TAG = "advp.pair";
#define PAIR_LOGI(fmt, ...) ESP_LOGI(TAG, fmt, ##__VA_ARGS__)
#else
#define PAIR_LOGI(fmt, ...) ((void)0)
#endif

void advp_pair_zero(void *buf, size_t len)
{
    volatile uint8_t *p = (volatile uint8_t *)buf;
    while (len--) *p++ = 0;
}

static const char B64_ENC[65] =
    "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";

static int b64_val(unsigned char c)
{
    if (c >= 'A' && c <= 'Z') return c - 'A';
    if (c >= 'a' && c <= 'z') return c - 'a' + 26;
    if (c >= '0' && c <= '9') return c - '0' + 52;
    if (c == '+') return 62;
    if (c == '/') return 63;
    return -1;
}

int advp_pair_b64_encode(const uint8_t *in, size_t in_len, char *out, size_t out_cap)
{
    if (!out || out_cap == 0) return -1;
    if (in_len > 0 && !in) return -1;
    size_t need = ((in_len + 2) / 3) * 4;
    if (need + 1 > out_cap) return -1;

    size_t i = 0, o = 0;
    while (i + 3 <= in_len) {
        uint32_t v = ((uint32_t)in[i] << 16) | ((uint32_t)in[i + 1] << 8) | in[i + 2];
        out[o++] = B64_ENC[(v >> 18) & 0x3F];
        out[o++] = B64_ENC[(v >> 12) & 0x3F];
        out[o++] = B64_ENC[(v >> 6) & 0x3F];
        out[o++] = B64_ENC[v & 0x3F];
        i += 3;
    }
    if (i < in_len) {
        uint32_t v = (uint32_t)in[i] << 16;
        if (i + 1 < in_len) v |= (uint32_t)in[i + 1] << 8;
        out[o++] = B64_ENC[(v >> 18) & 0x3F];
        out[o++] = B64_ENC[(v >> 12) & 0x3F];
        out[o++] = (i + 1 < in_len) ? B64_ENC[(v >> 6) & 0x3F] : '=';
        out[o++] = '=';
    }
    out[o] = '\0';
    return (int)o;
}

int advp_pair_b64_decode(const char *in, size_t in_len, uint8_t *out, size_t out_cap)
{
    if (!in || (out_cap > 0 && !out)) return -1;
    if (in_len == 0) return 0;
    if (in_len % 4 != 0) return -1;

    size_t pad = 0;
    if (in[in_len - 1] == '=') pad++;
    if (in[in_len - 2] == '=') pad++;
    size_t need = (in_len / 4) * 3 - pad;
    if (need > out_cap) return -1;

    size_t o = 0;
    for (size_t i = 0; i < in_len; i += 4) {
        bool last = (i + 4 == in_len);
        int a = b64_val((unsigned char)in[i]);
        int b = b64_val((unsigned char)in[i + 1]);
        if (a < 0 || b < 0) return -1;

        int c, d;
        if (in[i + 2] == '=') {
            if (!last || in[i + 3] != '=') return -1;
            out[o++] = (uint8_t)((a << 2) | (b >> 4));
            continue;
        }
        c = b64_val((unsigned char)in[i + 2]);
        if (c < 0) return -1;

        if (in[i + 3] == '=') {
            if (!last) return -1;
            out[o++] = (uint8_t)((a << 2) | (b >> 4));
            out[o++] = (uint8_t)(((b & 0x0F) << 4) | (c >> 2));
            continue;
        }
        d = b64_val((unsigned char)in[i + 3]);
        if (d < 0) return -1;

        out[o++] = (uint8_t)((a << 2) | (b >> 4));
        out[o++] = (uint8_t)(((b & 0x0F) << 4) | (c >> 2));
        out[o++] = (uint8_t)(((c & 0x03) << 6) | d);
    }
    return (int)o;
}

static bool is_ws(char c)
{
    return c == ' ' || c == '\t' || c == '\r' || c == '\n';
}

bool advp_pair_split_line(const char *line, const char **id, size_t *id_len, const char **json)
{
    if (!line || !id || !id_len || !json) return false;
    if (line[0] == '{') {
        *id = NULL;
        *id_len = 0;
        *json = line;
        return true;
    }
    const char *p = line;
    while (*p >= '0' && *p <= '9') p++;
    size_t n = (size_t)(p - line);
    if (n > 0 && n < 12 && *p == ' ' && p[1] == '{') {
        *id = line;
        *id_len = n;
        *json = p + 1;
        return true;
    }
    return false;
}

static const char *skip_ws(const char *p)
{
    while (is_ws(*p)) p++;
    return p;
}

/* Reads a JSON string literal into dst (unquoted). Does not accept control chars; handles simple \" \\ \/ escapes. */
static const char *parse_json_string(const char *p, char *dst, size_t cap, size_t *out_len)
{
    if (*p != '"') return NULL;
    p++;
    size_t n = 0;
    while (*p && *p != '"') {
        unsigned char c = (unsigned char)*p++;
        if (c < 0x20) return NULL;
        if (c == '\\') {
            char esc = *p++;
            if (esc == '"' || esc == '\\' || esc == '/') c = (unsigned char)esc;
            else return NULL;
        }
        if (dst) {
            if (n + 1 >= cap) return NULL;
            dst[n] = (char)c;
        }
        n++;
    }
    if (*p != '"') return NULL;
    if (dst && cap > 0) dst[n] = '\0';
    if (out_len) *out_len = n;
    return p + 1;
}

/* Skips an unknown JSON primitive value (string, number, true, false, null). */
static const char *skip_json_primitive(const char *p)
{
    if (*p == '"') return parse_json_string(p, NULL, 0, NULL);
    if (strncmp(p, "true", 4) == 0) return p + 4;
    if (strncmp(p, "false", 5) == 0) return p + 5;
    if (strncmp(p, "null", 4) == 0) return p + 4;
    if (*p == '-' || (*p >= '0' && *p <= '9')) {
        if (*p == '-') p++;
        if (*p < '0' || *p > '9') return NULL;
        while (*p >= '0' && *p <= '9') p++;
        if (*p == '.') {
            p++;
            if (*p < '0' || *p > '9') return NULL;
            while (*p >= '0' && *p <= '9') p++;
        }
        return p;
    }
    return NULL;
}

bool advp_pair_parse_cmd(const char *json, advp_pair_cmd_t *out)
{
    if (!json || !out) return false;
    memset(out, 0, sizeof(*out));

    const char *p = skip_ws(json);
    if (*p != '{') return false;
    p = skip_ws(p + 1);
    if (*p == '}') return false;

    char pair_val[16] = "";
    bool has_pair = false;
    char d_val[((ADVP_PAIR_MAX_CHUNK + 2) / 3) * 4 + 1];
    size_t d_len = 0;
    bool has_d = false;
    bool ok = false;

    for (;;) {
        char key[16];
        size_t key_len = 0;
        p = parse_json_string(p, key, sizeof(key), &key_len);
        if (!p) goto cleanup;
        p = skip_ws(p);
        if (*p != ':') goto cleanup;
        p = skip_ws(p + 1);

        if (strcmp(key, "pair") == 0) {
            if (has_pair) goto cleanup;
            p = parse_json_string(p, pair_val, sizeof(pair_val), NULL);
            if (!p) goto cleanup;
            has_pair = true;
        } else if (strcmp(key, "d") == 0) {
            if (has_d) goto cleanup;
            p = parse_json_string(p, d_val, sizeof(d_val), &d_len);
            if (!p) goto cleanup;
            has_d = true;
        } else {
            p = skip_json_primitive(p);
            if (!p) goto cleanup;
        }

        p = skip_ws(p);
        if (*p == ',') {
            p = skip_ws(p + 1);
            continue;
        }
        if (*p == '}') {
            p = skip_ws(p + 1);
            if (*p != '\0') goto cleanup;
            break;
        }
        goto cleanup;
    }

    if (!has_pair) goto cleanup;
    if (strcmp(pair_val, "start") == 0) {
        out->type = ADVP_PAIR_CMD_START;
        ok = true;
    } else if (strcmp(pair_val, "stop") == 0) {
        out->type = ADVP_PAIR_CMD_STOP;
        ok = true;
    } else if (strcmp(pair_val, "tx") == 0) {
        if (!has_d) goto cleanup;
        int decoded = advp_pair_b64_decode(d_val, d_len, out->data, sizeof(out->data));
        if (decoded < 0) goto cleanup;
        out->type = ADVP_PAIR_CMD_TX;
        out->data_len = (size_t)decoded;
        ok = true;
    }

cleanup:
    advp_pair_zero(d_val, sizeof(d_val));
    if (!ok) advp_pair_zero(out, sizeof(*out));
    return ok;
}

int advp_pair_format_rx_part(const uint8_t *data, size_t len, bool more, char *out, size_t cap)
{
    if (!out || cap == 0 || len > ADVP_PAIR_MAX_CHUNK) return -1;
    if (len > 0 && !data) return -1;
    static const char prefix[] = "{\"pair\":\"rx\",\"d\":\"";
    static const char suffix[] = "\"}";
    static const char suffix_more[] = "\",\"c\":1}";
    const char *sfx = more ? suffix_more : suffix;
    size_t sfx_len = more ? sizeof(suffix_more) - 1 : sizeof(suffix) - 1;
    size_t b64_len = ((len + 2) / 3) * 4;
    size_t total = (sizeof(prefix) - 1) + b64_len + sfx_len;
    if (total + 1 > cap) return -1;

    memcpy(out, prefix, sizeof(prefix) - 1);
    int n = advp_pair_b64_encode(data, len, out + (sizeof(prefix) - 1), cap - (sizeof(prefix) - 1));
    if (n < 0 || (size_t)n != b64_len) return -1;
    memcpy(out + (sizeof(prefix) - 1) + b64_len, sfx, sfx_len + 1);
    return (int)total;
}

int advp_pair_format_rx(const uint8_t *data, size_t len, char *out, size_t cap)
{
    return advp_pair_format_rx_part(data, len, false, out, cap);
}

int advp_pair_format_state(advp_pair_state_t state, char *out, size_t cap)
{
    if (!out || cap == 0) return -1;
    const char *s = NULL;
    switch (state) {
    case ADVP_PAIR_STATE_ADVERTISING: s = "advertising"; break;
    case ADVP_PAIR_STATE_CONNECTED: s = "connected"; break;
    case ADVP_PAIR_STATE_SUBSCRIBED: s = "subscribed"; break;
    case ADVP_PAIR_STATE_DISCONNECTED: s = "disconnected"; break;
    default: return -1;
    }
    int n = snprintf(out, cap, "{\"pair\":\"state\",\"s\":\"%s\"}", s);
    return (n > 0 && (size_t)n < cap) ? n : -1;
}

size_t advp_pair_adv_payload_len(void)
{
    /* Flags (3 B) + Complete 128-bit UUID (2 + 16 B) + Complete Local Name (2 + 7 B) = 30 B. */
    return 3 + (2 + 16) + (2 + strlen(ADVP_PAIR_ADV_NAME));
}

int advp_pair_build_adv_payload(uint8_t *out, size_t cap)
{
    static const uint8_t svc_uuid_le[16] = { ADVP_PAIR_SVC_UUID128_LE_INIT };
    size_t name_len = strlen(ADVP_PAIR_ADV_NAME);
    size_t total = advp_pair_adv_payload_len();
    if (!out || cap < total || total > ADVP_PAIR_ADV_MAX_LEN) return -1;

    size_t pos = 0;
    /* AD #1: Flags (0x01) = LE General Discoverable | BR/EDR Not Supported (0x06) */
    out[pos++] = 2;
    out[pos++] = 0x01;
    out[pos++] = ADVP_PAIR_ADV_FLAGS;
    /* AD #2: Complete List of 128-bit Service Class UUIDs (0x07), little-endian */
    out[pos++] = 1 + sizeof(svc_uuid_le);
    out[pos++] = 0x07;
    memcpy(out + pos, svc_uuid_le, sizeof(svc_uuid_le));
    pos += sizeof(svc_uuid_le);
    /* AD #3: Complete Local Name (0x09) */
    out[pos++] = (uint8_t)(1 + name_len);
    out[pos++] = 0x09;
    memcpy(out + pos, ADVP_PAIR_ADV_NAME, name_len);
    pos += name_len;
    return (int)pos;
}

void advp_pair_init(advp_pair_t *p)
{
    if (!p) return;
    advp_pair_zero(p, sizeof(*p));
    p->state = ADVP_PAIR_STATE_IDLE;
}

bool advp_pair_active(const advp_pair_t *p)
{
    return p && p->state != ADVP_PAIR_STATE_IDLE;
}

advp_pair_state_t advp_pair_start(advp_pair_t *p, int64_t now_us)
{
    advp_pair_clear_last_tx(p);
    p->state = ADVP_PAIR_STATE_ADVERTISING;
    p->deadline_us = now_us + (int64_t)ADVP_PAIR_TIMEOUT_S * 1000000LL;
    PAIR_LOGI("state -> advertising (timeout=%ds)", ADVP_PAIR_TIMEOUT_S);
    return p->state;
}

bool advp_pair_stop(advp_pair_t *p)
{
    if (!p) return false;
    bool was_active = advp_pair_active(p);
    advp_pair_clear_last_tx(p);
    p->deadline_us = 0;
    p->state = ADVP_PAIR_STATE_IDLE;
    if (was_active) PAIR_LOGI("state -> idle (stopped)");
    return was_active;
}

bool advp_pair_expired(const advp_pair_t *p, int64_t now_us)
{
    return advp_pair_active(p) && now_us >= p->deadline_us;
}

bool advp_pair_on_connect(advp_pair_t *p)
{
    if (!p || p->state != ADVP_PAIR_STATE_ADVERTISING) return false;
    p->state = ADVP_PAIR_STATE_CONNECTED;
    PAIR_LOGI("state -> connected");
    return true;
}

bool advp_pair_on_subscribe(advp_pair_t *p, bool subscribed)
{
    if (!advp_pair_active(p)) return false;
    if (subscribed) {
        p->state = ADVP_PAIR_STATE_SUBSCRIBED;
        PAIR_LOGI("state -> subscribed");
        return true;
    }
    advp_pair_clear_last_tx(p);
    if (p->state == ADVP_PAIR_STATE_SUBSCRIBED) {
        p->state = ADVP_PAIR_STATE_ADVERTISING;
        PAIR_LOGI("state -> advertising (unsubscribed)");
        return true;
    }
    return false;
}

bool advp_pair_on_disconnect(advp_pair_t *p)
{
    if (!advp_pair_active(p)) return false;
    advp_pair_clear_last_tx(p);
    p->state = ADVP_PAIR_STATE_ADVERTISING;
    PAIR_LOGI("state -> advertising (disconnected)");
    return true;
}

void advp_pair_set_last_tx(advp_pair_t *p, const uint8_t *data, size_t len)
{
    if (!p) return;
    advp_pair_clear_last_tx(p);
    if (!data || len == 0) return;
    if (len > sizeof(p->last_tx)) len = sizeof(p->last_tx);
    memcpy(p->last_tx, data, len);
    p->last_tx_len = len;
}

void advp_pair_clear_last_tx(advp_pair_t *p)
{
    if (!p) return;
    advp_pair_zero(p->last_tx, sizeof(p->last_tx));
    p->last_tx_len = 0;
}
