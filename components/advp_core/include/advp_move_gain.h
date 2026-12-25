#pragma once

/* Vertical gain correction for plain `move` commands (2026-12-24 measurement):
 * after the pacing fix, a tap aimed at y=588pt consistently landed at ~640pt
 * (the VPN row, +52pt), i.e. actual Y gain was ~1.088x what the app's
 * 0.78pt/unit model intends. Scaling DY by 588/640 ~= 0.92 in firmware
 * cancels it without an app build. X showed no such error and is untouched;
 * flick/digitizer/utype/keyboard do not pass through here.
 * Re-measure if app calibration or pacing changes. */
#define ADVP_MOVE_Y_GAIN_NUM 92L   /* 0.92 = 588/640 */
#define ADVP_MOVE_Y_GAIN_DEN 100L

/* Scale one DY by the Y gain, carrying the sub-unit remainder in *carry
 * (hundredths of a unit, -99..99) so a chain of small moves accumulates to
 * the same total as one large move instead of truncating each step.
 * Truncation is toward zero for both signs, so +dy then -dy returns to the
 * start (carry included). Caller resets *carry to 0 on `reset`. */
static inline long advp_move_scale_y(long dy, long *carry)
{
    long total = dy * ADVP_MOVE_Y_GAIN_NUM + *carry;
    long scaled = total / ADVP_MOVE_Y_GAIN_DEN;
    *carry = total - scaled * ADVP_MOVE_Y_GAIN_DEN;
    return scaled;
}
