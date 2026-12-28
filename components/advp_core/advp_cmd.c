#include "advp.h"
#include "advp_enroll.h"
#include "advp_internal.h"
#include "advp_key.h"
#include "advp_move_gain.h"
#include "advp_unicode.h"

#include <errno.h>
#include <math.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "esp_log.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/queue.h"
#include "freertos/task.h"

/* Pointer pacing (2026-12-24 drift fix): iOS pointer acceleration engages on large/fast relative
 * reports, so a plain move is split into reports of at most MOVE_MAX_STEP_UNITS units, one every
 * MOVE_STEP_MS, whatever speed the app asked for. Total displacement in units is preserved exactly
 * (rounding carried report to report); only the report size/rate changes, keeping iOS in its
 * near-linear gain region so taps stop drifting ~1 row inconsistently. Flick (button held, scroll
 * drag) keeps the requested speed: it needs velocity, and the finger-follow scroll is not subject
 * to pointer acceleration the same way. */
#define STEP_MS 8
#define MOVE_STEP_MS 10
#define MOVE_MAX_STEP_UNITS 7 /* 7, not 8: per-axis rounding can add ~0.7 to a diagonal step, keeping it <=8 */
#define DEFAULT_SPEED 10
#define MAX_SPEED 40
/* |DX|, |DY| of move and flick: 3.5 screen heights (about 1100 units each); keeps move_paced()'s dx * i in 32 bits. */
#define MAX_MOVE_UNITS 4000
#define CLICK_MS 60
#define KEY_MS 50
#define KEY_MOD_MS 20
#define CONSUMER_MS 40
#define TYPE_BUDGET_MS 4000
#define UTYPE_STEP_MS 8   /* between Unicode reports; iOS commits a unit when the value changes */
#define REPORT_RETRY_US 100000
#define UTYPE_RETRY_US 250000
#define IDLE_RELEASE_MS 5000   /* a button or touch left down is lifted once nothing was sent for this long */

static long s_move_y_carry;   /* sub-unit remainder of the Y-gain scaling, see advp_move_gain.h */
static QueueHandle_t s_queue;   /* of char *, owned by the worker once queued */
static uint8_t s_buttons, s_modifiers, s_keys[6];
static int64_t s_last_report_us, s_release_at_us;
static bool s_failed;
static bool s_touch_down;
static uint32_t s_cmd_reports;
static uint32_t s_utype_retries;
static atomic_uint s_disconnect_gen;
static unsigned s_seen_disconnect_gen;
static bool s_cmd_active;
static struct {
    char id[12];
    char text[40];
} s_replies[8];
static unsigned s_reply_next;

__attribute__((weak)) bool advp_cmd_ext(const char *verb, const char *rest, char *reply, size_t cap)
{
    (void)verb;
    (void)rest;
    (void)reply;
    (void)cap;
    return false;
}

void advp_cmd_on_disconnect(void)
{
    atomic_fetch_add(&s_disconnect_gen, 1);
}

static bool cmd_disconnected(void)
{
    return s_seen_disconnect_gen != atomic_load(&s_disconnect_gen);
}

static bool parse_long_tok(const char **p, long *out)
{
    const char *s = *p;
    while (*s == ' ' || *s == '\t') s++;
    if (*s == '\0') return false;
    errno = 0;
    char *end = NULL;
    long v = strtol(s, &end, 10);
    if (end == s || errno == ERANGE) return false;
    if (*end != '\0' && *end != ' ' && *end != '\t') return false;
    *out = v;
    *p = end;
    return true;
}

static int parse_longs(const char *s, long *vals, int max_vals)
{
    int n = 0;
    const char *p = s;
    for (;;) {
        while (*p == ' ' || *p == '\t') p++;
        if (*p == '\0') return n;
        if (n >= max_vals) return -1;
        if (!parse_long_tok(&p, &vals[n])) return -1;
        n++;
    }
}

static void reset_motion_state(void)
{
    s_move_y_carry = 0;
    s_buttons = s_modifiers = 0;
    memset(s_keys, 0, sizeof(s_keys));
    s_release_at_us = 0;
    s_touch_down = false;
    s_failed = false;
}

/* Rounds up to at least 1 tick when ms > 0 so sub-tick delays never collapse to vTaskDelay(0). */
static void delay_ms(uint32_t ms)
{
    if (ms == 0 || (s_cmd_active && cmd_disconnected())) return;
    TickType_t ticks = (TickType_t)(((uint64_t)ms * configTICK_RATE_HZ + 999) / 1000);
    if (ticks == 0) ticks = 1;
    vTaskDelay(ticks);
}

static bool hid_ready(void)
{
    advp_link_t link;
    advp_link(&link);
    return link.hid;
}

static bool keyboard_ready(void)
{
    advp_link_t link;
    advp_link(&link);
    return link.keyboard;
}

static bool consumer_ready(void)
{
    advp_link_t link;
    advp_link(&link);
    return link.consumer;
}

static bool touch_ready(void)
{
    advp_link_t link;
    advp_link(&link);
    return link.touch;
}

static bool unicode_ready(void)
{
    advp_link_t link;
    advp_link(&link);
    return link.unicode;
}

/* A report the stack has no buffer for is tried again for REPORT_RETRY_US; anything else fails the whole command. */
static void mouse(int8_t dx, int8_t dy, int8_t wheel, int8_t pan)
{
    if (s_cmd_active && cmd_disconnected()) { s_failed = true; return; }
    int64_t start = esp_timer_get_time();
    while (!s_failed && !advp_hid_mouse(s_buttons, dx, dy, wheel, pan)) {
        if ((s_cmd_active && cmd_disconnected()) || !hid_ready() || esp_timer_get_time() - start > REPORT_RETRY_US) s_failed = true;
        else delay_ms(2);
    }
    if (!s_failed) s_cmd_reports++;
    s_last_report_us = esp_timer_get_time();
}

static void keyboard(void)
{
    if (s_cmd_active && cmd_disconnected()) { s_failed = true; return; }
    int64_t start = esp_timer_get_time();
    while (!s_failed && !advp_hid_keyboard(s_modifiers, s_keys)) {
        if ((s_cmd_active && cmd_disconnected()) || !keyboard_ready() || esp_timer_get_time() - start > REPORT_RETRY_US) s_failed = true;
        else delay_ms(2);
    }
    if (!s_failed) s_cmd_reports++;
    s_last_report_us = esp_timer_get_time();
}

static void consumer_report(uint16_t usage)
{
    if (s_cmd_active && cmd_disconnected()) { s_failed = true; return; }
    int64_t start = esp_timer_get_time();
    while (!s_failed && !advp_hid_consumer(usage)) {
        if ((s_cmd_active && cmd_disconnected()) || !consumer_ready() || esp_timer_get_time() - start > REPORT_RETRY_US) s_failed = true;
        else delay_ms(2);
    }
    if (!s_failed) s_cmd_reports++;
    s_last_report_us = esp_timer_get_time();
}

static void send_consumer(uint16_t usage)
{
    consumer_report(usage);
    delay_ms(CONSUMER_MS);
    consumer_report(0);
}

/* Dive Yue digitizer state: last contact point, for clean lift at the same x,y. */
static uint16_t s_touch_x, s_touch_y;

static void touch_report(bool tip, long x, long y)
{
    if (s_cmd_active && cmd_disconnected()) { s_failed = true; return; }
    if (x < 0) x = 0;
    if (x > 10000) x = 10000;
    if (y < 0) y = 0;
    if (y > 10000) y = 10000;
    s_touch_down = tip;
    s_touch_x = (uint16_t)x; s_touch_y = (uint16_t)y;
    int64_t start = esp_timer_get_time();
    while (!s_failed && !advp_hid_touch(tip, (uint16_t)x, (uint16_t)y)) {
        if ((s_cmd_active && cmd_disconnected()) || !touch_ready() || esp_timer_get_time() - start > REPORT_RETRY_US) s_failed = true;
        else delay_ms(2);
    }
    if (!s_failed) s_cmd_reports++;
    s_last_report_us = esp_timer_get_time();
}

static void touch_lift(void)
{
    if (!s_touch_down) return;
    /* Tip=0, ContactCount=0 at last x,y: keeping last x,y avoids iOS jumping the contact to (0,0). */
    touch_report(false, s_touch_x, s_touch_y);
}

/* One Unicode code unit (0 = release), retried with extra headroom to avoid drops on long bursts. */
static void unicode_report(uint16_t unit)
{
    if (s_cmd_active && cmd_disconnected()) { s_failed = true; return; }
    int64_t start = esp_timer_get_time();
    while (!s_failed && !advp_hid_unicode(unit)) {
        if ((s_cmd_active && cmd_disconnected()) || !unicode_ready() || esp_timer_get_time() - start > UTYPE_RETRY_US) s_failed = true;
        else { s_utype_retries++; delay_ms(2); }
    }
    if (!s_failed) s_cmd_reports++;
    s_last_report_us = esp_timer_get_time();
}

static void release_all(void)
{
    bool failed = false;
    s_failed = false;
    touch_lift();
    failed |= s_failed;
    if (unicode_ready()) { s_failed = false; unicode_report(0); failed |= s_failed; }
    s_buttons = s_modifiers = 0;
    memset(s_keys, 0, sizeof(s_keys));
    s_release_at_us = 0;
    s_failed = false;
    mouse(0, 0, 0, 0);
    failed |= s_failed;
    if (keyboard_ready()) { s_failed = false; keyboard(); failed |= s_failed; }
    if (consumer_ready()) { s_failed = false; consumer_report(0); failed |= s_failed; }
    s_failed = failed;
}

/* capped=true for plain pointer moves (drift fix above); false for flick drags. */
static void move_paced(long dx, long dy, long speed, bool capped)
{
    if (speed < 1) speed = 1;
    if (speed > MAX_SPEED) speed = MAX_SPEED;
    if (capped && speed > MOVE_MAX_STEP_UNITS) speed = MOVE_MAX_STEP_UNITS;
    long n = (long)ceil(sqrt((double)dx * dx + (double)dy * dy) / (double)speed);
    long sent_x = 0, sent_y = 0;
    for (long i = 1; i <= n && !s_failed; i++) {
        /* The rounding is carried from report to report so the sum is exactly (dx, dy). */
        long x = dx * i / n - sent_x, y = dy * i / n - sent_y;
        sent_x += x;
        sent_y += y;
        mouse((int8_t)x, (int8_t)y, 0, 0);
        delay_ms(capped ? MOVE_STEP_MS : STEP_MS);
    }
}

static void home(bool down)
{
    /* Left first, then along the left edge: pushing along the top edge from the right opened Control Center. */
    for (int i = 0; i < 25 && !s_failed; i++) { mouse(-127, 0, 0, 0); delay_ms(4); }
    for (int i = 0; i < 10 && !s_failed; i++) { mouse(0, down ? 127 : -127, 0, 0); delay_ms(4); }
}

/* "enroll.open [SECONDS]": only a trusted phone's line reaches run(). */
static void enroll_open(const char *rest, char *reply, size_t cap)
{
    unsigned seconds;
    if (advp_enroll_parse_seconds(rest, &seconds)) snprintf(reply, cap, "ok %u", advp_enroll_open(seconds));
    else snprintf(reply, cap, "err usage: enroll.open [SECONDS] (1-%d)", ADVP_ENROLL_MAX_S);
}

/* "utype <hex utf16le>": Japanese etc. straight into the focused field via Usage Page 0x10, no IME.
 * The argument is fully validated before the first report, so a rejected line types nothing. Distinct
 * units follow each other directly (iOS commits on change); a repeat of the previous unit, and the end
 * of the string, go through a 0 release. Reply "ok <units>", or "err utyped <k> of <n>: report failed"
 * when a report fails part-way (k units were sent; k == n means only the final release failed). */
static void utype(const char *rest, char *reply, size_t cap)
{
    if (!rest[0] || strchr(rest, ' ')) { snprintf(reply, cap, "err usage: utype <hex utf16le>"); return; }
    uint16_t units[ADVP_UTYPE_MAX_UNITS];
    size_t n = 0;
    switch (advp_utype_decode(rest, units, ADVP_UTYPE_MAX_UNITS, &n)) {
    case ADVP_UTYPE_INVALID_HEX: snprintf(reply, cap, "err utype invalid hex"); return;
    case ADVP_UTYPE_TOO_LONG: snprintf(reply, cap, "err utype too long (max %d code units)", ADVP_UTYPE_MAX_UNITS); return;
    case ADVP_UTYPE_INVALID_UNIT: snprintf(reply, cap, "err utype invalid code unit"); return;
    case ADVP_UTYPE_OK: break;
    }
    advp_link_t link;
    advp_link(&link);
    if (!link.hid) { snprintf(reply, cap, "err Bluetooth HID not paired"); return; }
    if (!link.unicode) { snprintf(reply, cap, "err unicode not subscribed"); return; }
    s_failed = false;
    s_cmd_reports = 0;
    s_utype_retries = 0;
    uint32_t tx_ok_before = 0, tx_fail_before = 0;
    advp_hid_tx_stats(&tx_ok_before, &tx_fail_before);
    int64_t start_us = esp_timer_get_time();
    size_t sent = 0;
    uint16_t prev = 0;
    for (size_t i = 0; i < n && !s_failed; i++) {
        if (units[i] == prev) {
            unicode_report(0);
            if (s_failed) break;
            delay_ms(UTYPE_STEP_MS);
        }
        unicode_report(units[i]);
        if (s_failed) break;
        sent = i + 1;
        prev = units[i];
        delay_ms(UTYPE_STEP_MS);
    }
    if (!s_failed) unicode_report(0);
    int elapsed_ms = (int)((esp_timer_get_time() - start_us) / 1000);
    uint32_t tx_ok_after = 0, tx_fail_after = 0;
    advp_hid_tx_stats(&tx_ok_after, &tx_fail_after);
    uint32_t dropped = tx_fail_after - tx_fail_before;
    if (dropped > 0 || s_utype_retries > 0) {
        ESP_LOGW("advp.cmd", "utype stats: units=%u/%u ms=%d drop=%lu retry=%lu",
                 (unsigned)sent, (unsigned)n, elapsed_ms, (unsigned long)dropped, (unsigned long)s_utype_retries);
    }
    if (s_failed) {
        snprintf(reply, cap, "err utyped %u of %u: report failed", (unsigned)sent, (unsigned)n);
    } else if (dropped > 0 || s_utype_retries > 0) {
        snprintf(reply, cap, "ok %u %dms d=%lu r=%lu", (unsigned)n, elapsed_ms,
                 (unsigned long)dropped, (unsigned long)s_utype_retries);
    } else {
        snprintf(reply, cap, "ok %u %dms", (unsigned)n, elapsed_ms);
    }
}

static void run(const char *line, char *reply, size_t cap)
{
    char verb[12] = "";
    const char *rest = strchr(line, ' ');
    size_t verb_len = rest ? (size_t)(rest - line) : strlen(line);
    if (verb_len >= sizeof(verb)) { snprintf(reply, cap, "err unknown command"); return; }
    memcpy(verb, line, verb_len);
    rest = rest ? rest + 1 : "";
    snprintf(reply, cap, "ok");

    if (strcmp(verb, "result") == 0) {
        for (unsigned i = 0; i < 8; i++) {
            if (rest[0] && strcmp(s_replies[i].id, rest) == 0) { snprintf(reply, cap, "ok %s", s_replies[i].text); return; }
        }
        snprintf(reply, cap, "err unknown id (not among the last 8 replies)");
        return;
    }
    if (strcmp(verb, "enroll.open") == 0) { enroll_open(rest, reply, cap); return; }
    if (strcmp(verb, "ping") == 0) return;
    if (strcmp(verb, "pace") == 0) { snprintf(reply, cap, "ok 3"); return; }
    if (strcmp(verb, "battery") == 0 || strcmp(verb, "bat") == 0) {
        snprintf(reply, cap, "ok %d", advp_battery_percent());
        return;
    }
    if (advp_cmd_ext(verb, rest, reply, cap)) return;
    if (strcmp(verb, "utype") == 0) { utype(rest, reply, cap); return; }
    if (!hid_ready()) { snprintf(reply, cap, "err Bluetooth HID not paired"); return; }

    s_failed = false;
    s_cmd_reports = 0;
    uint32_t tx_ok_before = 0, tx_fail_before = 0;
    advp_hid_tx_stats(&tx_ok_before, &tx_fail_before);
    if (strcmp(verb, "reset") == 0) {
        s_move_y_carry = 0;
        release_all();
    } else if (strcmp(verb, "home") == 0) {
        s_move_y_carry = 0;   /* edge slam re-anchors the pointer; drop stale remainder */
        home(strcmp(rest, "down") == 0);
    } else if (strcmp(verb, "move") == 0) {
        long v[3];
        int argc = parse_longs(rest, v, 3);
        if (argc < 2) { snprintf(reply, cap, "err usage: move DX DY [SPEED]"); return; }
        if (v[0] < -MAX_MOVE_UNITS || v[0] > MAX_MOVE_UNITS || v[1] < -MAX_MOVE_UNITS || v[1] > MAX_MOVE_UNITS) {
            snprintf(reply, cap, "err out of range (max %d)", MAX_MOVE_UNITS); return;
        }
        /* Y-gain correction (2026-12-24: y=588pt landed ~640pt); flick stays unscaled. */
        move_paced(v[0], advp_move_scale_y(v[1], &s_move_y_carry), argc == 3 ? v[2] : DEFAULT_SPEED, true);
    } else if (strcmp(verb, "click") == 0) {
        s_buttons |= 1; mouse(0, 0, 0, 0);
        delay_ms(CLICK_MS);
        s_buttons &= (uint8_t)~1; mouse(0, 0, 0, 0);
        if (!s_failed) {
            uint32_t ok_a = 0, fail_a = 0;
            advp_hid_tx_stats(&ok_a, &fail_a);
            uint32_t drop = fail_a - tx_fail_before;
            if (drop) snprintf(reply, cap, "ok click %lu d=%lu", (unsigned long)s_cmd_reports, (unsigned long)drop);
            else snprintf(reply, cap, "ok click %lu", (unsigned long)s_cmd_reports);
        }
    } else if (strcmp(verb, "press") == 0) {
        s_release_at_us = 0;
        s_buttons |= 1; mouse(0, 0, 0, 0);
    } else if (strcmp(verb, "press_for") == 0) {
        long v[1];
        if (parse_longs(rest, v, 1) != 1 || v[0] < 1 || v[0] > 60000) {
            snprintf(reply, cap, "err usage: press_for MS (1-60000)"); return;
        }
        s_buttons |= 1; mouse(0, 0, 0, 0);
        s_release_at_us = esp_timer_get_time() + v[0] * 1000;
    } else if (strcmp(verb, "release") == 0) {
        s_release_at_us = 0;
        s_buttons &= (uint8_t)~1; mouse(0, 0, 0, 0);
    } else if (strcmp(verb, "flick") == 0) {
        long v[3];
        int argc = parse_longs(rest, v, 3);
        if (argc < 2) { snprintf(reply, cap, "err usage: flick DX DY [SPEED]"); return; }
        if (v[0] < -MAX_MOVE_UNITS || v[0] > MAX_MOVE_UNITS || v[1] < -MAX_MOVE_UNITS || v[1] > MAX_MOVE_UNITS) {
            snprintf(reply, cap, "err out of range (max %d)", MAX_MOVE_UNITS); return;
        }
        s_release_at_us = 0;
        s_buttons |= 1; mouse(0, 0, 0, 0);
        move_paced(v[0], v[1], argc == 3 ? v[2] : DEFAULT_SPEED, false);
        s_buttons &= (uint8_t)~1; mouse(0, 0, 0, 0);
    } else if (strcmp(verb, "touch") == 0) {
        /* touch X Y [HOLD_MS]: absolute tap, X/Y normalized 0..10000. */
        /* Default hold 100 ms with a mid-hold Tip=1 re-report: a single
           60 ms pulse could be compressed to 1-2 frames by BLE connection
           interval phase and dropped by UISwitch gesture filtering
           (measured 2026-12-25). The mid report
           makes contact continuation explicit across connection events. */
        long v[3];
        int argc = parse_longs(rest, v, 3);
        if (argc < 2) { snprintf(reply, cap, "err usage: touch X Y [HOLD_MS]"); return; }
        long hold = argc == 3 ? v[2] : 100;
        if (hold < 10 || hold > 5000) { snprintf(reply, cap, "err usage: touch X Y [HOLD_MS]"); return; }
        if (!touch_ready()) { snprintf(reply, cap, "err touch not subscribed"); return; }
        touch_report(true, v[0], v[1]);
        if (hold >= 40) {
            delay_ms((uint32_t)(hold / 2));
            touch_report(true, v[0], v[1]);
            delay_ms((uint32_t)(hold - hold / 2));
        } else {
            delay_ms((uint32_t)hold);
        }
        touch_lift();
        if (!s_failed) {
            uint32_t ok_a = 0, fail_a = 0;
            advp_hid_tx_stats(&ok_a, &fail_a);
            uint32_t drop = fail_a - tx_fail_before;
            if (drop) snprintf(reply, cap, "ok touch %lu %ld d=%lu", (unsigned long)s_cmd_reports, hold, (unsigned long)drop);
            else snprintf(reply, cap, "ok touch %lu %ld", (unsigned long)s_cmd_reports, hold);
        }
    } else if (strcmp(verb, "touchdown") == 0) {
        long v[2];
        if (parse_longs(rest, v, 2) != 2) { snprintf(reply, cap, "err usage: touchdown X Y"); return; }
        if (!touch_ready()) { snprintf(reply, cap, "err touch not subscribed"); return; }
        touch_report(true, v[0], v[1]);
        if (!s_failed) snprintf(reply, cap, "ok touch %lu", (unsigned long)s_cmd_reports);
    } else if (strcmp(verb, "touchmove") == 0) {
        long v[2];
        if (parse_longs(rest, v, 2) != 2) { snprintf(reply, cap, "err usage: touchmove X Y"); return; }
        if (!touch_ready()) { snprintf(reply, cap, "err touch not subscribed"); return; }
        touch_report(true, v[0], v[1]);
        if (!s_failed) snprintf(reply, cap, "ok touch %lu", (unsigned long)s_cmd_reports);
    } else if (strcmp(verb, "touchup") == 0) {
        if (!touch_ready()) { snprintf(reply, cap, "err touch not subscribed"); return; }
        touch_lift();
        if (!s_failed) snprintf(reply, cap, "ok touch %lu", (unsigned long)s_cmd_reports);
    } else if (strcmp(verb, "touchswipe") == 0) {
        /* touchswipe X1 Y1 X2 Y2 [MS] -- parsed from rest directly (needs 5 numbers). */
        long v[5];
        int argc = parse_longs(rest, v, 5);
        long ms = argc == 5 ? v[4] : 260;
        if (argc < 4 || ms < 40 || ms > 5000) {
            snprintf(reply, cap, "err usage: touchswipe X1 Y1 X2 Y2 [MS]"); return;
        }
        long x1 = v[0], y1 = v[1], x2 = v[2], y2 = v[3];
        if (!touch_ready()) { snprintf(reply, cap, "err touch not subscribed"); return; }
        if (x1 < 0) x1 = 0; else if (x1 > 10000) x1 = 10000;
        if (y1 < 0) y1 = 0; else if (y1 > 10000) y1 = 10000;
        if (x2 < 0) x2 = 0; else if (x2 > 10000) x2 = 10000;
        if (y2 < 0) y2 = 0; else if (y2 > 10000) y2 = 10000;
        /* ~13 ms per step (~1 report per 15 ms BLE connection interval), clamped to 4..40 steps. */
        int steps = (int)(ms / 13);
        if (steps < 4) steps = 4;
        if (steps > 40) steps = 40;
        uint32_t step_ms = (uint32_t)(ms / steps);
        if (step_ms < 1) step_ms = 1;
        for (int i = 0; i <= steps && !s_failed; i++) {
            touch_report(true, x1 + (x2 - x1) * i / steps, y1 + (y2 - y1) * i / steps);
            if (i < steps && !s_failed) delay_ms(step_ms);
        }
        touch_lift();
        if (!s_failed) {
            uint32_t ok_a = 0, fail_a = 0;
            advp_hid_tx_stats(&ok_a, &fail_a);
            uint32_t drop = fail_a - tx_fail_before;
            if (drop) snprintf(reply, cap, "ok swipe %lu %ld d=%lu", (unsigned long)s_cmd_reports, ms, (unsigned long)drop);
            else snprintf(reply, cap, "ok swipe %lu %ld", (unsigned long)s_cmd_reports, ms);
        }
    } else if (strcmp(verb, "scroll") == 0) {
        long v[2];
        int argc = parse_longs(rest, v, 2);
        if (argc < 1) { snprintf(reply, cap, "err usage: scroll WHEEL [PAN]"); return; }
        mouse(0, 0, advp_scroll_clamp(v[0]), advp_scroll_clamp(argc == 2 ? v[1] : 0));
    } else if (strcmp(verb, "consumer") == 0) {
        uint16_t usage = advp_consumer_parse(rest, true);
        if (!usage) { snprintf(reply, cap, "err unknown consumer key"); return; }
        if (!consumer_ready()) { snprintf(reply, cap, "err consumer not subscribed"); return; }
        send_consumer(usage);
        if (!s_failed) {
            uint32_t ok_a = 0, fail_a = 0;
            advp_hid_tx_stats(&ok_a, &fail_a);
            uint32_t drop = fail_a - tx_fail_before;
            if (drop) snprintf(reply, cap, "ok consumer %lu d=%lu", (unsigned long)s_cmd_reports, (unsigned long)drop);
            else snprintf(reply, cap, "ok consumer %lu", (unsigned long)s_cmd_reports);
        }
    } else if (strcmp(verb, "key") == 0) {
        uint16_t consumer = advp_consumer_parse(rest, false);
        if (consumer) {
            if (!consumer_ready()) { snprintf(reply, cap, "err consumer not subscribed"); return; }
            send_consumer(consumer);
        } else {
            advp_key_combo_t combo;
            if (!advp_key_parse_combo(rest, &combo)) { snprintf(reply, cap, "err unknown key"); return; }
            if (!keyboard_ready()) { snprintf(reply, cap, "err keyboard not subscribed"); return; }
            /* Send modifiers before keys and release keys before modifiers, matching a physical
             * keyboard so iOS reliably triggers Cmd+H/Tab/Space/F/L across BLE connection intervals. */
            if (combo.modifiers && combo.key_count) {
                s_modifiers = combo.modifiers;
                memset(s_keys, 0, sizeof(s_keys));
                keyboard();
                delay_ms(KEY_MOD_MS);
                memcpy(s_keys, combo.keys, sizeof(s_keys));
                keyboard();
                delay_ms(KEY_MS);
                memset(s_keys, 0, sizeof(s_keys));
                keyboard();
                delay_ms(KEY_MOD_MS);
                s_modifiers = 0;
                keyboard();
            } else {
                s_modifiers = combo.modifiers;
                memcpy(s_keys, combo.keys, sizeof(s_keys));
                keyboard();
                delay_ms(KEY_MS);
                s_modifiers = 0;
                memset(s_keys, 0, sizeof(s_keys));
                keyboard();
            }
        }
        if (!s_failed) {
            uint32_t ok_a = 0, fail_a = 0;
            advp_hid_tx_stats(&ok_a, &fail_a);
            uint32_t drop = fail_a - tx_fail_before;
            if (drop) snprintf(reply, cap, "ok key %lu d=%lu", (unsigned long)s_cmd_reports, (unsigned long)drop);
            else snprintf(reply, cap, "ok key %lu", (unsigned long)s_cmd_reports);
        }
    } else if (strcmp(verb, "type") == 0) {
        if (!keyboard_ready()) { snprintf(reply, cap, "err keyboard not subscribed"); return; }
        int64_t start = esp_timer_get_time();
        size_t total = strlen(rest), typed = 0;
        const char *reason = NULL;
        for (; typed < total && !s_failed; typed++) {
            uint8_t usage;
            bool shift;
            if (!advp_key_from_ascii(rest[typed], &usage, &shift)) {
                reason = "unsupported char";
                break;
            }
            if (esp_timer_get_time() - start > TYPE_BUDGET_MS * 1000LL) {
                reason = "budget";
                break;
            }
            s_modifiers = shift ? 0x02 : 0;
            s_keys[0] = usage;
            keyboard();
            if (s_failed) {
                reason = cmd_disconnected() ? "disconnected" : "report failed";
                break;
            }
            delay_ms(STEP_MS);
            s_keys[0] = 0;   /* key lifts before Shift, never the other way round */
            keyboard();
            s_modifiers = 0;
            if (shift) keyboard();
            delay_ms(STEP_MS);
        }
        if (typed < total) {
            if (!reason) reason = cmd_disconnected() ? "disconnected" : "report failed";
            snprintf(reply, cap, "err typed %u of %u: %s", (unsigned)typed, (unsigned)total, reason);
            return;
        }
        if (!s_failed) {
            uint32_t ok_a = 0, fail_a = 0;
            advp_hid_tx_stats(&ok_a, &fail_a);
            uint32_t drop = fail_a - tx_fail_before;
            if (drop) snprintf(reply, cap, "ok %u d=%lu", (unsigned)typed, (unsigned long)drop);
            else snprintf(reply, cap, "ok %u", (unsigned)typed);
        }
    } else {
        snprintf(reply, cap, "err unknown command");
        return;
    }
    if (s_failed) snprintf(reply, cap, "err Bluetooth HID report failed");
}

static void worker(void *arg)
{
    (void)arg;
    static bool s_hwm_warned;
    for (;;) {
        TickType_t wait = portMAX_DELAY;
        if (s_release_at_us || s_buttons || s_touch_down) wait = pdMS_TO_TICKS(50);
        else if (s_failed) wait = pdMS_TO_TICKS(200);
        char *line;
        if (xQueueReceive(s_queue, &line, wait) == pdTRUE) {
            unsigned gen = atomic_load(&s_disconnect_gen);
            if (gen != s_seen_disconnect_gen) {
                s_seen_disconnect_gen = gen;
                reset_motion_state();
            }
            char reply[96];
            char *space = strchr(line, ' ');
            char out[112];
            if (!space || space == line || (size_t)(space - line) >= sizeof(s_replies[0].id)) {
                snprintf(out, sizeof(out), "%.11s err missing request id", line);
            } else {
                *space = '\0';
                s_cmd_active = true;
                run(space + 1, reply, sizeof(reply));
                s_cmd_active = false;
                bool disc = cmd_disconnected();
                if (disc && (strncmp(reply, "ok", 2) == 0 || strcmp(reply, "err Bluetooth HID report failed") == 0)) {
                    snprintf(reply, sizeof(reply), "err Bluetooth HID disconnected");
                }
                snprintf(out, sizeof(out), "%s %s", line, reply);
                if (strncmp(space + 1, "result", 6) != 0) {
                    unsigned slot = s_reply_next++ % 8;
                    strlcpy(s_replies[slot].id, line, sizeof(s_replies[slot].id));
                    strlcpy(s_replies[slot].text, reply, sizeof(s_replies[slot].text));
                }
            }
            advp_post_reply_line(out);
            free(line);
            if (!s_hwm_warned) {
                UBaseType_t hwm = uxTaskGetStackHighWaterMark(NULL);
                if (hwm < 1024) {
                    s_hwm_warned = true;
                    ESP_LOGW("advp.cmd", "advp_hid stack low: %u bytes free", (unsigned)hwm);
                }
            }
        }
        unsigned gen = atomic_load(&s_disconnect_gen);
        if (gen != s_seen_disconnect_gen) {
            s_seen_disconnect_gen = gen;
            reset_motion_state();
        }
        int64_t now = esp_timer_get_time();
        bool timed_out = s_release_at_us && now >= s_release_at_us;
        bool forgotten = (s_buttons || s_touch_down) && !s_release_at_us && now - s_last_report_us > IDLE_RELEASE_MS * 1000LL;
        if ((timed_out || forgotten || (s_failed && hid_ready())) && hid_ready()) {
            s_failed = false;
            release_all();
        }
    }
}

void advp_cmd_start(void)
{
    if (s_queue) return;
    s_queue = xQueueCreate(8, sizeof(char *));
    /* 8 KB: covers utype[120], NimBLE notify/ATT callbacks, and ESP_LOG headroom. */
    if (!s_queue || xTaskCreate(worker, "advp_hid", 8192, NULL, 5, NULL) != pdPASS) s_queue = NULL;
}

bool advp_queue_app_command(const char *line)
{
    char *copy = s_queue ? strdup(line) : NULL;
    if (!copy) return false;
    if (xQueueSend(s_queue, &copy, 0) == pdTRUE) return true;
    free(copy);
    return false;
}
