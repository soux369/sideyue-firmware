#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "advp_status.h"

static int failures;
#define CHECK(cond, ...) do { if (!(cond)) { failures++; printf("FAIL line %d: ", __LINE__); printf(__VA_ARGS__); printf("\n"); } } while (0)

/* True when out holds "key":"<n times c>" exactly. */
static int has_field(const char *out, const char *key, char c, size_t n)
{
    char want[96];
    int at = snprintf(want, sizeof(want), "\"%s\":\"", key);
    memset(want + at, c, n);
    strcpy(want + at + n, "\"");
    return strstr(out, want) != NULL;
}

int main(void)
{
    char out[256];
    advp_status_t s = { .fw = "0.1.0", .board = "xiao-esp32s3", .muse = "app", .job = "", .up_ms = 12345, .hid = true, .mtu = 185 };
    int n = advp_status_json(&s, out, sizeof(out));
    const char *want = "{\"fw\":\"0.1.0\",\"proto\":2,\"board\":\"xiao-esp32s3\",\"up\":12345,\"hid\":\"ok\","
                       "\"muse\":\"app\",\"job\":\"\",\"ble\":{\"mtu\":185}}";
    CHECK(n == (int)strlen(want) && strcmp(out, want) == 0, "typical status:\n  got  %s\n  want %s", out, want);

    s.hid = false;
    advp_status_json(&s, out, sizeof(out));
    CHECK(strstr(out, "\"hid\":\"off\"") != NULL, "hid off: %s", out);

    char fw[64], board[64], job[64];
    memset(fw, '9', sizeof(fw) - 1), fw[sizeof(fw) - 1] = '\0';
    memset(board, 'b', sizeof(board) - 1), board[sizeof(board) - 1] = '\0';
    memset(job, 'j', sizeof(job) - 1), job[sizeof(job) - 1] = '\0';
    advp_status_t worst = { .fw = fw, .board = board, .muse = "down-and-more", .job = job, .up_ms = INT64_MAX, .hid = false,
                            .mtu = UINT16_MAX };
    n = advp_status_json(&worst, out, sizeof(out));
    printf("status: longest line is %d bytes (limit %d)\n", n, ADVP_STATUS_MAX);
    CHECK(n > 0 && n < ADVP_STATUS_MAX, "longest status is %d bytes, must stay under %d", n, ADVP_STATUS_MAX);
    CHECK(has_field(out, "fw", '9', 31), "fw cut to 31: %s", out);
    CHECK(has_field(out, "board", 'b', 24), "board cut to 24: %s", out);
    CHECK(has_field(out, "job", 'j', 11), "job cut to 11: %s", out);
    CHECK(strstr(out, "\"muse\":\"down\"") != NULL, "muse cut to 4: %s", out);
    CHECK(out[n - 1] == '}' && out[n - 2] == '}', "still closes the object: %s", out);

    char small[ADVP_STATUS_MAX];
    n = advp_status_json(&worst, small, sizeof(small));
    CHECK(n > 0 && n < (int)sizeof(small), "the longest status fits an ADVP_STATUS_MAX buffer");

    advp_status_t empty = { 0 };
    n = advp_status_json(&empty, out, sizeof(out));
    CHECK(n > 0 && strstr(out, "\"board\":\"\"") != NULL, "missing strings come out empty: %s", out);
    CHECK(strstr(out, "\"bat\":") == NULL, "battery omitted when has_battery is false: %s", out);

    advp_status_t with_bat = s;
    with_bat.hid = true;
    with_bat.has_battery = true;
    with_bat.battery = 87;
    n = advp_status_json(&with_bat, out, sizeof(out));
    CHECK(n > 0 && n < ADVP_STATUS_MAX && strstr(out, ",\"bat\":87}") != NULL, "battery field present: %s", out);
    CHECK(strstr(out, "\"ota\":") == NULL, "ota omitted when NULL: %s", out);

    advp_status_t with_ota = s;
    with_ota.hid = true;
    with_ota.ota = "rx";
    n = advp_status_json(&with_ota, out, sizeof(out));
    CHECK(n > 0 && n < ADVP_STATUS_MAX && strstr(out, ",\"ota\":\"rx\"}") != NULL, "ota field present: %s", out);

    advp_status_t worst_bat = worst;
    worst_bat.has_battery = true;
    worst_bat.battery = 100;
    worst_bat.ota = "verifying";
    n = advp_status_json(&worst_bat, small, sizeof(small));
    CHECK(n > 0 && n < (int)sizeof(small), "worst status with battery+ota never overflows ADVP_STATUS_MAX: n=%d", n);
    CHECK(small[n - 1] == '}' && small[n - 2] == '}', "worst status with battery+ota still closes object: %s", small);

    CHECK(advp_battery_percent_from_mv(0) == -1, "0 mV -> unavailable");
    CHECK(advp_battery_percent_from_mv(-100) == -1, "negative mV -> unavailable");
    CHECK(advp_battery_percent_from_mv(3200) == 0, "3200 mV -> 0%%");
    CHECK(advp_battery_percent_from_mv(3300) == 0, "3300 mV -> 0%%");
    CHECK(advp_battery_percent_from_mv(3700) == 35, "3700 mV -> 35%%");
    CHECK(advp_battery_percent_from_mv(4200) == 100, "4200 mV -> 100%%");
    CHECK(advp_battery_percent_from_mv(4350) == 100, "4350 mV -> 100%%");

    printf(failures ? "status: %d failure(s)\n" : "status: all cases pass\n", failures);
    return failures != 0;
}
