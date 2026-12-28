#include "advp_status.h"

#include <stdio.h>

static const char *or_empty(const char *s)
{
    return s ? s : "";
}

int advp_battery_percent_from_mv(int mv)
{
    if (mv <= 0) return -1;
    if (mv <= 3300) return 0;
    if (mv >= 4200) return 100;
    /* Piecewise-linear 1S LiPo discharge curve (mV, %). */
    static const struct { int mv; int pct; } table[] = {
        { 3300,   0 },
        { 3500,   5 },
        { 3600,  15 },
        { 3700,  35 },
        { 3800,  55 },
        { 3900,  70 },
        { 4000,  85 },
        { 4100,  95 },
        { 4200, 100 },
    };
    size_t count = sizeof(table) / sizeof(table[0]);
    for (size_t i = 1; i < count; i++) {
        if (mv <= table[i].mv) {
            int x0 = table[i - 1].mv, y0 = table[i - 1].pct;
            int x1 = table[i].mv, y1 = table[i].pct;
            return y0 + (mv - x0) * (y1 - y0) / (x1 - x0);
        }
    }
    return 100;
}

int advp_status_json(const advp_status_t *s, char *out, size_t cap)
{
    /* The cuts keep the longest base line at 176 bytes (host-tests/test_status.c).
     * When has_battery is true, ,"bat":<0..100> is inserted before the closing '}'
     * only if the full result still fits inside cap (preserving ADVP_STATUS_MAX). */
    int n = snprintf(out, cap,
                     "{\"fw\":\"%.31s\",\"proto\":2,\"board\":\"%.24s\",\"up\":%lld,\"hid\":\"%s\","
                     "\"muse\":\"%.4s\",\"job\":\"%.11s\",\"ble\":{\"mtu\":%u}}",
                     or_empty(s->fw), or_empty(s->board), (long long)s->up_ms, s->hid ? "ok" : "off", or_empty(s->muse),
                     or_empty(s->job), (unsigned)s->mtu);
    if (n > 0 && (size_t)n < cap && s->has_battery && s->battery <= 100 && out[n - 1] == '}') {
        char bat[16];
        int bn = snprintf(bat, sizeof(bat), ",\"bat\":%u}", (unsigned)s->battery);
        if (bn > 0 && (size_t)(n - 1 + bn) < cap) {
            snprintf(out + n - 1, cap - (size_t)(n - 1), "%s", bat);
            n = n - 1 + bn;
        }
    }
    if (n > 0 && (size_t)n < cap && s->ota && s->ota[0] != '\0' && out[n - 1] == '}') {
        char ota[24];
        int on = snprintf(ota, sizeof(ota), ",\"ota\":\"%.9s\"}", s->ota);
        if (on > 0 && (size_t)(n - 1 + on) < cap) {
            snprintf(out + n - 1, cap - (size_t)(n - 1), "%s", ota);
            n = n - 1 + on;
        }
    }
    return n;
}
