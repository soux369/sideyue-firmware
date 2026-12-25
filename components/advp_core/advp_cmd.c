#include "advp.h"
#include "advp_enroll.h"
#include "advp_move_gain.h"
#include "advp_unicode.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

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
#define KEY_MS 30
#define TYPE_BUDGET_MS 4000
#define UTYPE_STEP_MS 8   /* between Unicode reports; iOS commits a unit when the value changes */
#define IDLE_RELEASE_MS 5000   /* a button left down is lifted once nothing was sent for this long */

static long s_move_y_carry;   /* sub-unit remainder of the Y-gain scaling, see advp_move_gain.h */
static QueueHandle_t s_queue;   /* of char *, owned by the worker once queued */
static uint8_t s_buttons, s_modifiers, s_keys[6];
static int64_t s_last_report_us, s_release_at_us;
static bool s_failed;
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

static bool hid_ready(void)
{
    advp_link_t link;
    advp_link(&link);
    return link.hid;
}

/* A report the stack has no buffer for is tried again for 100 ms; anything else fails the whole command. */
static void mouse(int8_t dx, int8_t dy, int8_t wheel, int8_t pan)
{
    int64_t start = esp_timer_get_time();
    while (!s_failed && !advp_hid_mouse(s_buttons, dx, dy, wheel, pan)) {
        if (!hid_ready() || esp_timer_get_time() - start > 100000) s_failed = true;
        else vTaskDelay(1);
    }
    s_last_report_us = esp_timer_get_time();
}

static void keyboard(void)
{
    int64_t start = esp_timer_get_time();
    while (!s_failed && !advp_hid_keyboard(s_modifiers, s_keys)) {
        if (!hid_ready() || esp_timer_get_time() - start > 100000) s_failed = true;
        else vTaskDelay(1);
    }
    s_last_report_us = esp_timer_get_time();
}

/* Dive Yue digitizer state: last contact point, for clean lift at the same x,y. */
static bool s_touch_down;
static uint16_t s_touch_x, s_touch_y;

static void touch_report(bool tip, long x, long y)
{
    if (x < 0) x = 0;
    if (x > 10000) x = 10000;
    if (y < 0) y = 0;
    if (y > 10000) y = 10000;
    s_touch_down = tip;
    s_touch_x = (uint16_t)x; s_touch_y = (uint16_t)y;
    int64_t start = esp_timer_get_time();
    while (!s_failed && !advp_hid_touch(tip, (uint16_t)x, (uint16_t)y)) {
        if (!hid_ready() || esp_timer_get_time() - start > 100000) s_failed = true;
        else vTaskDelay(1);
    }
    s_last_report_us = esp_timer_get_time();
}

static void touch_lift(void)
{
    if (!s_touch_down) return;
    /* Tip=0 at last x,y first, then count=0: skipping makes iOS jump the contact to (0,0). */
    touch_report(false, s_touch_x, s_touch_y);
    vTaskDelay(pdMS_TO_TICKS(12));
    touch_report(false, s_touch_x, s_touch_y);
}

/* One Unicode code unit (0 = release), retried like the other reports. */
static void unicode_report(uint16_t unit)
{
    int64_t start = esp_timer_get_time();
    while (!s_failed && !advp_hid_unicode(unit)) {
        if (!hid_ready() || esp_timer_get_time() - start > 100000) s_failed = true;
        else vTaskDelay(1);
    }
    s_last_report_us = esp_timer_get_time();
}

static void release_all(void)
{
    touch_lift();
    advp_hid_unicode(0);
    s_buttons = s_modifiers = 0;
    memset(s_keys, 0, sizeof(s_keys));
    s_release_at_us = 0;
    mouse(0, 0, 0, 0);
    keyboard();
    advp_hid_consumer(0);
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
        vTaskDelay(pdMS_TO_TICKS(capped ? MOVE_STEP_MS : STEP_MS));
    }
}

static void home(bool down)
{
    /* Left first, then along the left edge: pushing along the top edge from the right opened Control Center. */
    for (int i = 0; i < 25 && !s_failed; i++) { mouse(-127, 0, 0, 0); vTaskDelay(pdMS_TO_TICKS(4)); }
    for (int i = 0; i < 10 && !s_failed; i++) { mouse(0, down ? 127 : -127, 0, 0); vTaskDelay(pdMS_TO_TICKS(4)); }
}

/* US layout: the usage for an ASCII character, and whether it needs Shift. */
static bool ascii_key(char c, uint8_t *usage, bool *shift)
{
    /* Usages 0x1E to 0x38 in order; NUL where the key has no ASCII character (Esc, the non-US key). */
    static const char plain[] = "1234567890\n\0\b\t -=[]\\\0;'`,./";
    static const char shifted[] = "!@#$%^&*()\0\0\0\0\0_+{}|\0:\"~<>?";
    *shift = false;
    if (c >= 'a' && c <= 'z') { *usage = (uint8_t)(0x04 + c - 'a'); return true; }
    if (c >= 'A' && c <= 'Z') { *usage = (uint8_t)(0x04 + c - 'A'); *shift = true; return true; }
    for (unsigned i = 0; c && i < sizeof(plain) - 1; i++) {
        if (plain[i] == c || shifted[i] == c) {
            *usage = (uint8_t)(0x1E + i);
            *shift = shifted[i] == c;
            return true;
        }
    }
    return false;
}

static bool press_token(const char *token)
{
    static const struct { const char *name; uint8_t usage, modifier; } named[] = {
        { "enter", 0x28, 0 }, { "esc", 0x29, 0 }, { "backspace", 0x2A, 0 }, { "tab", 0x2B, 0 }, { "space", 0x2C, 0 },
        { "right", 0x4F, 0 }, { "left", 0x50, 0 }, { "down", 0x51, 0 }, { "up", 0x52, 0 },
        { "ctrl", 0, 0x01 }, { "shift", 0, 0x02 }, { "alt", 0, 0x04 }, { "cmd", 0, 0x08 },
    };
    uint8_t usage = 0;
    bool shift = false;
    for (size_t i = 0; i < sizeof(named) / sizeof(named[0]); i++) {
        if (strcmp(token, named[i].name) == 0) {
            usage = named[i].usage;
            s_modifiers |= named[i].modifier;
            goto found;
        }
    }
    if (strlen(token) != 1 || !ascii_key(token[0], &usage, &shift)) return false;
    if (shift) s_modifiers |= 0x02;
found:
    for (int i = 0; usage && i < 6; i++) {
        if (!s_keys[i]) { s_keys[i] = usage; break; }
    }
    keyboard();
    return true;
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
    size_t sent = 0;
    uint16_t prev = 0;
    for (size_t i = 0; i < n && !s_failed; i++) {
        if (units[i] == prev) {
            unicode_report(0);
            if (s_failed) break;
            vTaskDelay(pdMS_TO_TICKS(UTYPE_STEP_MS));
        }
        unicode_report(units[i]);
        if (s_failed) break;
        sent = i + 1;
        prev = units[i];
        vTaskDelay(pdMS_TO_TICKS(UTYPE_STEP_MS));
    }
    if (!s_failed) unicode_report(0);
    if (s_failed) snprintf(reply, cap, "err utyped %u of %u: report failed", (unsigned)sent, (unsigned)n);
    else snprintf(reply, cap, "ok %u", (unsigned)n);
}

static void run(const char *line, char *reply, size_t cap)
{
    char verb[12] = "";
    long a = 0, b = 0, c = DEFAULT_SPEED;
    const char *rest = strchr(line, ' ');
    size_t verb_len = rest ? (size_t)(rest - line) : strlen(line);
    if (verb_len >= sizeof(verb)) { snprintf(reply, cap, "err unknown command"); return; }
    memcpy(verb, line, verb_len);
    rest = rest ? rest + 1 : "";
    sscanf(rest, "%ld %ld %ld", &a, &b, &c);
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
    if (advp_cmd_ext(verb, rest, reply, cap)) return;
    if (strcmp(verb, "utype") == 0) { utype(rest, reply, cap); return; }
    if (!hid_ready()) { snprintf(reply, cap, "err Bluetooth HID not paired"); return; }

    bool stroke = strcmp(verb, "move") == 0 || strcmp(verb, "flick") == 0;
    bool too_far = a < -MAX_MOVE_UNITS || a > MAX_MOVE_UNITS || b < -MAX_MOVE_UNITS || b > MAX_MOVE_UNITS;
    if (stroke && too_far) { snprintf(reply, cap, "err out of range (max %d)", MAX_MOVE_UNITS); return; }

    s_failed = false;
    if (strcmp(verb, "reset") == 0) {
        s_move_y_carry = 0;
        release_all();
    } else if (strcmp(verb, "home") == 0) {
        s_move_y_carry = 0;   /* edge slam re-anchors the pointer; drop stale remainder */
        home(strcmp(rest, "down") == 0);
    } else if (strcmp(verb, "move") == 0) {
        /* Y-gain correction (2026-12-24: y=588pt landed ~640pt); flick stays unscaled. */
        move_paced(a, advp_move_scale_y(b, &s_move_y_carry), c, true);
    } else if (strcmp(verb, "click") == 0) {
        s_buttons |= 1; mouse(0, 0, 0, 0);
        vTaskDelay(pdMS_TO_TICKS(CLICK_MS));
        s_buttons &= (uint8_t)~1; mouse(0, 0, 0, 0);
    } else if (strcmp(verb, "press") == 0) {
        s_release_at_us = 0;
        s_buttons |= 1; mouse(0, 0, 0, 0);
    } else if (strcmp(verb, "press_for") == 0) {
        if (a < 1 || a > 60000) { snprintf(reply, cap, "err usage: press_for MS (1-60000)"); return; }
        s_buttons |= 1; mouse(0, 0, 0, 0);
        s_release_at_us = esp_timer_get_time() + a * 1000;
    } else if (strcmp(verb, "release") == 0) {
        s_release_at_us = 0;
        s_buttons &= (uint8_t)~1; mouse(0, 0, 0, 0);
    } else if (strcmp(verb, "flick") == 0) {
        s_release_at_us = 0;
        s_buttons |= 1; mouse(0, 0, 0, 0);
        move_paced(a, b, c, false);
        s_buttons &= (uint8_t)~1; mouse(0, 0, 0, 0);
    } else if (strcmp(verb, "touch") == 0) {
        /* touch X Y [HOLD_MS]: absolute tap, X/Y normalized 0..10000. */
        /* Default hold 100 ms with a mid-hold Tip=1 re-report: a single
           60 ms pulse could be compressed to 1-2 frames by BLE connection
           interval phase and dropped by UISwitch gesture filtering
           (measured 2026-12-25). The mid report
           makes contact continuation explicit across connection events. */
        long hold = c == DEFAULT_SPEED ? 100 : c;
        if (hold < 10 || hold > 5000) { snprintf(reply, cap, "err usage: touch X Y [HOLD_MS]"); return; }
        touch_report(true, a, b);
        if (hold >= 40) {
            vTaskDelay(pdMS_TO_TICKS((int)(hold / 2)));
            touch_report(true, a, b);
            vTaskDelay(pdMS_TO_TICKS((int)(hold - hold / 2)));
        } else {
            vTaskDelay(pdMS_TO_TICKS((int)hold));
        }
        touch_lift();
    } else if (strcmp(verb, "touchdown") == 0) {
        touch_report(true, a, b);
    } else if (strcmp(verb, "touchmove") == 0) {
        touch_report(true, a, b);
    } else if (strcmp(verb, "touchup") == 0) {
        touch_lift();
    } else if (strcmp(verb, "touchswipe") == 0) {
        /* touchswipe X1 Y1 X2 Y2 [MS] -- parsed from rest directly (needs 5 numbers). */
        long x1, y1, x2, y2, ms = 260;
        if (sscanf(rest, "%ld %ld %ld %ld %ld", &x1, &y1, &x2, &y2, &ms) < 4 || ms < 40 || ms > 5000) {
            snprintf(reply, cap, "err usage: touchswipe X1 Y1 X2 Y2 [MS]"); return;
        }
        int steps = 20;
        for (int i = 0; i <= steps && !s_failed; i++) {
            touch_report(true, x1 + (x2 - x1) * i / steps, y1 + (y2 - y1) * i / steps);
            vTaskDelay(pdMS_TO_TICKS((int)(ms / steps)));
        }
        touch_lift();
    } else if (strcmp(verb, "scroll") == 0) {
        mouse(0, 0, (int8_t)a, (int8_t)b);
    } else if (strcmp(verb, "key") == 0) {
        if (strcmp(rest, "eject") == 0) {
            /* Consumer Eject shows or hides the on-screen keyboard; 40 ms as the earlier firmware held it. */
            if (!advp_hid_consumer(0x00B8)) s_failed = true;
            vTaskDelay(pdMS_TO_TICKS(40));
            advp_hid_consumer(0);
        } else {
            char combo[48];
            strlcpy(combo, rest, sizeof(combo));
            bool known = true;
            for (char *save = NULL, *t = strtok_r(combo, "+", &save); t && known; t = strtok_r(NULL, "+", &save)) known = press_token(t);
            vTaskDelay(pdMS_TO_TICKS(KEY_MS));
            s_modifiers = 0;
            memset(s_keys, 0, sizeof(s_keys));
            keyboard();
            if (!known) { snprintf(reply, cap, "err unknown key"); return; }
        }
    } else if (strcmp(verb, "type") == 0) {
        int64_t start = esp_timer_get_time();
        size_t total = strlen(rest), typed = 0;
        for (; typed < total && !s_failed; typed++) {
            uint8_t usage;
            bool shift;
            if (!ascii_key(rest[typed], &usage, &shift) || esp_timer_get_time() - start > TYPE_BUDGET_MS * 1000LL) break;
            s_modifiers = shift ? 0x02 : 0;
            s_keys[0] = usage;
            keyboard();
            vTaskDelay(pdMS_TO_TICKS(STEP_MS));
            s_modifiers = 0;
            s_keys[0] = 0;
            keyboard();
            vTaskDelay(pdMS_TO_TICKS(STEP_MS));
        }
        if (typed < total) {
            snprintf(reply, cap, "err typed %u of %u: %s", (unsigned)typed, (unsigned)total,
                     esp_timer_get_time() - start > TYPE_BUDGET_MS * 1000LL ? "budget" : "asleep");
            return;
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
    for (;;) {
        char *line;
        if (xQueueReceive(s_queue, &line, pdMS_TO_TICKS(50)) == pdTRUE) {
            char reply[96];
            char *space = strchr(line, ' ');
            char out[112];
            if (!space || space == line || (size_t)(space - line) >= sizeof(s_replies[0].id)) {
                snprintf(out, sizeof(out), "%.11s err missing request id", line);
            } else {
                *space = '\0';
                run(space + 1, reply, sizeof(reply));
                snprintf(out, sizeof(out), "%s %s", line, reply);
                if (strncmp(space + 1, "result", 6) != 0) {
                    unsigned slot = s_reply_next++ % 8;
                    strlcpy(s_replies[slot].id, line, sizeof(s_replies[slot].id));
                    strlcpy(s_replies[slot].text, reply, sizeof(s_replies[slot].text));
                }
            }
            advp_notify_line(out);
            free(line);
        }
        int64_t now = esp_timer_get_time();
        bool timed_out = s_release_at_us && now >= s_release_at_us;
        bool forgotten = s_buttons && !s_release_at_us && now - s_last_report_us > IDLE_RELEASE_MS * 1000LL;
        if ((timed_out || forgotten || (s_failed && hid_ready())) && hid_ready()) {
            s_failed = false;
            release_all();
        }
    }
}

void advp_cmd_start(void)
{
    if (s_queue) return;
    s_queue = xQueueCreate(6, sizeof(char *));
    /* 4 KB: the deepest path, snprintf from run(), needs about 1.5 KB. */
    if (!s_queue || xTaskCreate(worker, "advp_hid", 4096, NULL, 5, NULL) != pdPASS) s_queue = NULL;
}

bool advp_queue_app_command(const char *line)
{
    char *copy = s_queue ? strdup(line) : NULL;
    if (!copy) return false;
    if (xQueueSend(s_queue, &copy, 0) == pdTRUE) return true;
    free(copy);
    return false;
}
