#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "advp_pair.h"

static int failures;
#define CHECK(cond, ...) do { if (!(cond)) { failures++; printf("FAIL line %d: ", __LINE__); printf(__VA_ARGS__); printf("\n"); } } while (0)

static void test_base64(void)
{
    char enc[((ADVP_PAIR_MAX_CHUNK + 2) / 3) * 4 + 1];
    uint8_t dec[ADVP_PAIR_MAX_CHUNK];

    CHECK(advp_pair_b64_encode(NULL, 0, enc, sizeof(enc)) == 0 && strcmp(enc, "") == 0, "empty encode");
    CHECK(advp_pair_b64_decode("", 0, dec, sizeof(dec)) == 0, "empty decode");

    const struct { const char *raw; const char *b64; } vecs[] = {
        { "f", "Zg==" },
        { "fo", "Zm8=" },
        { "foo", "Zm9v" },
        { "foob", "Zm9vYg==" },
        { "fooba", "Zm9vYmE=" },
        { "foobar", "Zm9vYmFy" },
    };
    for (size_t i = 0; i < sizeof(vecs) / sizeof(vecs[0]); i++) {
        size_t rlen = strlen(vecs[i].raw);
        int en = advp_pair_b64_encode((const uint8_t *)vecs[i].raw, rlen, enc, sizeof(enc));
        CHECK(en == (int)strlen(vecs[i].b64) && strcmp(enc, vecs[i].b64) == 0, "b64 encode '%s': got '%s'", vecs[i].raw, enc);
        int dn = advp_pair_b64_decode(vecs[i].b64, strlen(vecs[i].b64), dec, sizeof(dec));
        CHECK(dn == (int)rlen && memcmp(dec, vecs[i].raw, rlen) == 0, "b64 decode '%s'", vecs[i].b64);
    }

    uint8_t all[ADVP_PAIR_MAX_CHUNK];
    for (size_t i = 0; i < sizeof(all); i++) all[i] = (uint8_t)i;
    int en = advp_pair_b64_encode(all, sizeof(all), enc, sizeof(enc));
    int want_b64 = (int)(((sizeof(all) + 2) / 3) * 4);
    CHECK(en == want_b64, "MAX_CHUNK-byte b64 length: got %d want %d", en, want_b64);
    int dn = advp_pair_b64_decode(enc, (size_t)en, dec, sizeof(dec));
    CHECK(dn == (int)sizeof(all) && memcmp(dec, all, sizeof(all)) == 0, "MAX_CHUNK-byte round-trip");

    CHECK(advp_pair_b64_encode(all, sizeof(all), enc, 10) == -1, "encode rejects small cap");
    CHECK(advp_pair_b64_decode("abc", 3, dec, sizeof(dec)) == -1, "decode rejects bad length");
    CHECK(advp_pair_b64_decode("ab$d", 4, dec, sizeof(dec)) == -1, "decode rejects bad char");
    CHECK(advp_pair_b64_decode("a=cd", 4, dec, sizeof(dec)) == -1, "decode rejects mid padding");
    CHECK(advp_pair_b64_decode("Zm9v", 4, dec, 2) == -1, "decode rejects small cap");
}

static void test_split_line(void)
{
    const char *id = NULL, *json = NULL;
    size_t id_len = 99;

    CHECK(advp_pair_split_line("{\"pair\":\"start\"}", &id, &id_len, &json) && id == NULL && id_len == 0 && json[0] == '{',
          "raw JSON line");
    CHECK(advp_pair_split_line("42 {\"pair\":\"stop\"}", &id, &id_len, &json) && id_len == 2 && memcmp(id, "42", 2) == 0 &&
          strcmp(json, "{\"pair\":\"stop\"}") == 0, "id-prefixed JSON line");
    CHECK(!advp_pair_split_line("42 move 10 20", &id, &id_len, &json), "normal HID command is not pair JSON");
    CHECK(!advp_pair_split_line("abc {\"pair\":\"start\"}", &id, &id_len, &json), "non-numeric id rejected");
    CHECK(!advp_pair_split_line("123456789012 {\"pair\":\"start\"}", &id, &id_len, &json), "overlong id rejected");
    CHECK(!advp_pair_split_line("", &id, &id_len, &json), "empty line rejected");
}

static void test_parse_and_format(void)
{
    advp_pair_cmd_t cmd;

    CHECK(advp_pair_parse_cmd("{\"pair\":\"start\"}", &cmd) && cmd.type == ADVP_PAIR_CMD_START, "parse start");
    CHECK(advp_pair_parse_cmd(" { \"pair\" : \"stop\" } ", &cmd) && cmd.type == ADVP_PAIR_CMD_STOP, "parse stop with ws");
    CHECK(advp_pair_parse_cmd("{\"pair\":\"tx\",\"d\":\"SGVsbG8=\"}", &cmd) && cmd.type == ADVP_PAIR_CMD_TX &&
          cmd.data_len == 5 && memcmp(cmd.data, "Hello", 5) == 0, "parse tx");

    /* Community Pairing v5 chunk header [0xFE, 0x00, 0x01] = "/gAB", reversed key order + JSON escaped slash. */
    CHECK(advp_pair_parse_cmd("{\"d\":\"\\/gAB\",\"pair\":\"tx\"}", &cmd) && cmd.type == ADVP_PAIR_CMD_TX &&
          cmd.data_len == 3 && cmd.data[0] == 0xFE && cmd.data[1] == 0x00 && cmd.data[2] == 0x01,
          "parse tx reversed keys + escaped slash");

    /* Reject malformed / unknown commands. */
    const char *bad[] = {
        "", "{}", "{\"pair\":\"unknown\"}", "{\"pair\":\"tx\"}", "{\"pair\":\"tx\",\"d\":\"!!!\"}",
        "{\"pair\":\"start\"} trailing", "{\"pair\":\"start\",\"pair\":\"stop\"}",
        "{\"d\":\"SGVsbG8=\"}", "{\"pair\":123}",
    };
    for (size_t i = 0; i < sizeof(bad) / sizeof(bad[0]); i++) {
        CHECK(!advp_pair_parse_cmd(bad[i], &cmd) && cmd.type == ADVP_PAIR_CMD_NONE, "reject invalid: %s", bad[i]);
    }

    char out[ADVP_PAIR_JSON_MAX];
    const uint8_t chunk[4] = { 0xFE, 0x00, 0x01, 0x7B };
    int n = advp_pair_format_rx(chunk, sizeof(chunk), out, sizeof(out));
    CHECK(n > 0 && strcmp(out, "{\"pair\":\"rx\",\"d\":\"/gABew==\"}") == 0, "format rx: got %s", out);
    CHECK(advp_pair_format_rx(chunk, sizeof(chunk), out, 10) == -1, "format rx small cap");
    n = advp_pair_format_rx_part(chunk, sizeof(chunk), true, out, sizeof(out));
    CHECK(n > 0 && strcmp(out, "{\"pair\":\"rx\",\"d\":\"/gABew==\",\"c\":1}") == 0,
          "format rx part more: got %s", out);
    /* A 160 B fragment split at the 60 B raw piece cap:
     * 60 B -> 80 B b64 + 26 B overhead (with ,"c":1) = 106 B JSON;
     * final 40 B -> 56 B b64 + 20 B overhead = 76 B JSON. */
    uint8_t frag[160];
    memset(frag, 0xAB, sizeof(frag));
    frag[0] = 0xFE; frag[1] = 0x00; frag[2] = 0x04;
    n = advp_pair_format_rx_part(frag, 60, true, out, sizeof(out));
    CHECK(n == 106, "format rx 60B piece json len=%d want 106", n);
    n = advp_pair_format_rx_part(frag + 60, 60, true, out, sizeof(out));
    CHECK(n == 106, "format rx 60B piece #2 json len=%d want 106", n);
    n = advp_pair_format_rx_part(frag + 120, 40, false, out, sizeof(out));
    CHECK(n == 20 + 56, "format rx 40B tail json len=%d want 76", n);

    /* Measured MTU=512 write: 509 B chunk split at 60 B pieces (8x60 B + 29 B tail).
     * Full 509 B unsplit needs 700 B JSON, so ADVP_PAIR_JSON_MAX (512 B) must reject it safely. */
    uint8_t chunk509[509];
    for (size_t i = 0; i < sizeof(chunk509); i++) chunk509[i] = (uint8_t)(i & 0xFF);
    CHECK(advp_pair_format_rx(chunk509, sizeof(chunk509), out, sizeof(out)) == -1,
          "format rx 509B rejects ADVP_PAIR_JSON_MAX cap");
    char big_out[720];
    n = advp_pair_format_rx(chunk509, sizeof(chunk509), big_out, sizeof(big_out));
    CHECK(n == 20 + 680, "format rx 509B full json len=%d want 700", n);
    size_t off = 0;
    int pieces = 0;
    while (off < sizeof(chunk509)) {
        size_t rem = sizeof(chunk509) - off;
        size_t piece = rem > 60 ? 60 : rem;
        bool more = rem > piece;
        n = advp_pair_format_rx_part(chunk509 + off, piece, more, out, sizeof(out));
        int want = more ? 106 : (20 + (int)(((piece + 2) / 3) * 4));
        CHECK(n == want, "format rx 509B piece %d (len=%zu more=%d) got %d want %d",
              pieces, piece, more, n, want);
        off += piece;
        pieces++;
    }
    CHECK(pieces == 9, "509B chunk splits into 9 pieces (8x60 + 29): got %d", pieces);

    CHECK(advp_pair_format_state(ADVP_PAIR_STATE_ADVERTISING, out, sizeof(out)) > 0 &&
          strcmp(out, "{\"pair\":\"state\",\"s\":\"advertising\"}") == 0, "format advertising");
    CHECK(advp_pair_format_state(ADVP_PAIR_STATE_CONNECTED, out, sizeof(out)) > 0 &&
          strcmp(out, "{\"pair\":\"state\",\"s\":\"connected\"}") == 0, "format connected");
    CHECK(advp_pair_format_state(ADVP_PAIR_STATE_SUBSCRIBED, out, sizeof(out)) > 0 &&
          strcmp(out, "{\"pair\":\"state\",\"s\":\"subscribed\"}") == 0, "format subscribed");
    CHECK(advp_pair_format_state(ADVP_PAIR_STATE_DISCONNECTED, out, sizeof(out)) > 0 &&
          strcmp(out, "{\"pair\":\"state\",\"s\":\"disconnected\"}") == 0, "format disconnected");
    CHECK(advp_pair_format_state(ADVP_PAIR_STATE_IDLE, out, sizeof(out)) == -1, "format idle rejected");
}

static int hex_nibble(char c)
{
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    return -1;
}

static bool parse_uuid128_le(const char *uuid_str, uint8_t out_le[16])
{
    uint8_t be[16];
    size_t n = 0;
    for (const char *p = uuid_str; *p; p++) {
        if (*p == '-') continue;
        int hi = hex_nibble(*p++);
        int lo = *p ? hex_nibble(*p) : -1;
        if (hi < 0 || lo < 0 || n >= 16) return false;
        be[n++] = (uint8_t)((hi << 4) | lo);
    }
    if (n != 16) return false;
    for (size_t i = 0; i < 16; i++) out_le[i] = be[15 - i];
    return true;
}

static void test_adv_payload_bytes(void)
{
    uint8_t buf[ADVP_PAIR_ADV_MAX_LEN];
    memset(buf, 0xAA, sizeof(buf));

    CHECK(advp_pair_build_adv_payload(NULL, sizeof(buf)) == -1, "adv payload rejects NULL");
    CHECK(advp_pair_build_adv_payload(buf, 29) == -1, "adv payload rejects short cap");

    int len = advp_pair_build_adv_payload(buf, sizeof(buf));
    CHECK(len == 30 && (size_t)len == advp_pair_adv_payload_len() && len <= 31,
          "adv payload exact byte length: got %d", len);

    /* Walk LTV AD structures and verify flags, 128-bit UUID byte order, and local name. */
    size_t pos = 0;
    /* AD #1: Flags = LE General Discoverable (0x02) | BR/EDR Not Supported (0x04) = 0x06 */
    CHECK(pos + 3 <= (size_t)len && buf[pos] == 2 && buf[pos + 1] == 0x01 && buf[pos + 2] == 0x06,
          "AD flags bytes: got %02x %02x %02x", buf[0], buf[1], buf[2]);
    pos += 1 + buf[pos];

    /* AD #2: Complete 128-bit Service UUID 7fdd3d1c-38ea-46cf-8b46-314ecf5f240c in little-endian wire order */
    uint8_t expected_uuid_le[16];
    CHECK(parse_uuid128_le("7fdd3d1c-38ea-46cf-8b46-314ecf5f240c", expected_uuid_le), "parse canonical UUID");
    CHECK(pos + 18 <= (size_t)len && buf[pos] == 17 && buf[pos + 1] == 0x07,
          "AD uuid128 header: len=%u type=0x%02x", buf[pos], buf[pos + 1]);
    CHECK(memcmp(buf + pos + 2, expected_uuid_le, 16) == 0, "AD uuid128 little-endian byte order");
    pos += 1 + buf[pos];

    /* AD #3: Complete Local Name = "MG-dive" (scan response stays empty) */
    const uint8_t expected_name[7] = { 'M', 'G', '-', 'd', 'i', 'v', 'e' };
    CHECK(pos + 9 <= (size_t)len && buf[pos] == 8 && buf[pos + 1] == 0x09,
          "AD name header: len=%u type=0x%02x", buf[pos], buf[pos + 1]);
    CHECK(memcmp(buf + pos + 2, expected_name, sizeof(expected_name)) == 0, "AD name bytes");
    pos += 1 + buf[pos];

    CHECK(pos == (size_t)len, "AD structures consume exact payload (%zu == %d)", pos, len);
}

static void test_adv_and_state_machine(void)
{
    CHECK(strcmp(ADVP_PAIR_ADV_NAME, "MG-dive") == 0, "adv name is MG-dive");
    size_t adv_len = advp_pair_adv_payload_len();
    printf("pair: legacy adv payload is %zu bytes (limit 31)\n", adv_len);
    CHECK(adv_len == 30 && adv_len <= 31, "adv payload fits 31-byte legacy limit: %zu", adv_len);

    advp_pair_t p;
    advp_pair_init(&p);
    CHECK(!advp_pair_active(&p) && p.state == ADVP_PAIR_STATE_IDLE, "init idle");
    CHECK(!advp_pair_stop(&p), "stop while idle returns false");

    int64_t t0 = 1000000LL;
    CHECK(advp_pair_start(&p, t0) == ADVP_PAIR_STATE_ADVERTISING && advp_pair_active(&p), "start advertising");
    CHECK(!advp_pair_expired(&p, t0 + (int64_t)ADVP_PAIR_TIMEOUT_S * 1000000LL - 1), "not expired before 5 min");
    CHECK(advp_pair_expired(&p, t0 + (int64_t)ADVP_PAIR_TIMEOUT_S * 1000000LL), "expired at 5 min");

    CHECK(advp_pair_on_connect(&p) && p.state == ADVP_PAIR_STATE_CONNECTED, "connect transition");
    CHECK(advp_pair_on_subscribe(&p, true) && p.state == ADVP_PAIR_STATE_SUBSCRIBED, "subscribe transition");

    const uint8_t secret[4] = { 0xDE, 0xAD, 0xBE, 0xEF };
    advp_pair_set_last_tx(&p, secret, sizeof(secret));
    CHECK(p.last_tx_len == 4 && memcmp(p.last_tx, secret, 4) == 0, "last_tx stored for read");

    CHECK(advp_pair_on_disconnect(&p) && p.state == ADVP_PAIR_STATE_ADVERTISING, "disconnect returns to advertising");
    CHECK(p.last_tx_len == 0 && p.last_tx[0] == 0 && p.last_tx[3] == 0, "disconnect zeroes last_tx");

    advp_pair_set_last_tx(&p, secret, sizeof(secret));
    CHECK(advp_pair_stop(&p) && !advp_pair_active(&p), "stop deactivates");
    CHECK(p.last_tx_len == 0 && p.last_tx[0] == 0 && p.last_tx[3] == 0, "stop zeroes last_tx");
}

int main(void)
{
    test_base64();
    test_split_line();
    test_parse_and_format();
    test_adv_payload_bytes();
    test_adv_and_state_machine();
    printf(failures ? "pair: %d failure(s)\n" : "pair: all cases pass\n", failures);
    return failures != 0;
}
