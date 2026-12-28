/* GATT/HID service layout modeled on the Muse Gadget SDK (esp32/components/muse_gadget_ble/mg_hogp.c,
 * commit 6a1630e), Copyright (c) Meta Platforms, Inc. and affiliates. Licensed under the Apache License,
 * Version 2.0. Modified for AgentFlick. */

#include "advp.h"
#include "advp_enroll.h"
#include "advp_internal.h"
#include "advp_pair.h"
#include "advp_status.h"

#include <stdio.h>
#include <string.h>

#include "esp_app_desc.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "host/ble_gap.h"
#include "host/ble_hs.h"
#include "nimble/nimble_npl.h"
#include "nimble/nimble_port.h"
#include "sdkconfig.h"

static const char *TAG = "advp.ble";

/* Guards link state shared with the HID worker and esp_timer tasks. */
static portMUX_TYPE s_link_lock = portMUX_INITIALIZER_UNLOCKED;
static uint16_t s_conn = BLE_HS_CONN_HANDLE_NONE;
static uint16_t s_mtu = 23;
static bool s_reply_sub, s_status_sub, s_battery_sub, s_in_sub[REPORT_UNICODE + 1];
static int s_last_bat_pct = -1;
static uint16_t s_bat_tick;
static uint32_t s_hid_tx_ok, s_hid_tx_fail;
static bool s_encrypted, s_bonded, s_peer_is_phone;
static bool s_pair_active;
static bool s_conn_params_requested;
/* A refused central's bond, dropped once its link is down: dropped earlier, the subscriptions it still writes
 * would be stored again for a peer with no bond. */
static bool s_unpair_on_disconnect;
static ble_addr_t s_unpair_addr;
static struct ble_npl_callout s_untrusted_timer;
static advp_pair_t s_pair;
static uint16_t s_pair_conn = BLE_HS_CONN_HANDLE_NONE;
static uint16_t s_pair_mtu = 23;
static uint16_t s_pair_sub_conn = BLE_HS_CONN_HANDLE_NONE;
static struct ble_npl_callout s_pair_timer;
static struct ble_npl_callout s_pair_rx_timer;
static struct ble_npl_callout s_pair_tx_timer;
static bool s_pair_rx_inflight;

#define REPLY_QUEUE_DEPTH 8
#define REPLY_LINE_MAX 128
static portMUX_TYPE s_reply_lock = portMUX_INITIALIZER_UNLOCKED;
static char s_reply_q[REPLY_QUEUE_DEPTH][REPLY_LINE_MAX];
static uint8_t s_reply_head, s_reply_count;
static bool s_reply_ev_pending;
static struct ble_npl_event s_reply_ev;

static void reply_schedule_host(void);
static void pair_rx_queue_clear(void);
static void pair_tx_queue_clear(void);
static bool pair_tx_enqueue(const uint8_t *data, size_t len);

/* ---- Weak defaults for the board around the core ---- */

__attribute__((weak)) const char *advp_board_id(void) { return CONFIG_IDF_TARGET; }
__attribute__((weak)) const char *advp_muse_state(void) { return "app"; }
__attribute__((weak)) const char *advp_status_job(void) { return ""; }
__attribute__((weak)) void advp_job_tick(void) {}
__attribute__((weak)) void advp_job_link_ready(void) {}
__attribute__((weak)) bool advp_pair_adv_start(void) { return false; }
__attribute__((weak)) void advp_pair_adv_stop(void) {}
__attribute__((weak)) int advp_battery_percent(void) { return -1; }
__attribute__((weak)) const char *advp_ota_status_state(void) { return NULL; }

void advp_hid_tx_stats(uint32_t *ok_out, uint32_t *fail_out)
{
    taskENTER_CRITICAL(&s_link_lock);
    if (ok_out) *ok_out = s_hid_tx_ok;
    if (fail_out) *fail_out = s_hid_tx_fail;
    taskEXIT_CRITICAL(&s_link_lock);
}

/* ---- Who is on the link: only an enrolled phone gets reports and the command link ---- */

static void refuse(const struct ble_gap_conn_desc *d)
{
    if (s_unpair_on_disconnect) return;
    s_unpair_on_disconnect = true;
    s_unpair_addr = d->peer_id_addr;
    ESP_LOGW(TAG, "a central bonded but cannot enrol now: dropping its bond and link");
    ble_gap_terminate(s_conn, BLE_ERR_REM_USER_CONN_TERM);
}

static bool advp_trusted_locked(uint16_t conn)
{
    return conn == s_conn && conn != BLE_HS_CONN_HANDLE_NONE && s_encrypted && s_bonded && s_peer_is_phone;
}

static void note_peer(void)
{
    uint16_t conn;
    bool sub;
    taskENTER_CRITICAL(&s_link_lock);
    conn = s_conn;
    sub = s_reply_sub || s_status_sub || s_in_sub[REPORT_MOUSE];
    taskEXIT_CRITICAL(&s_link_lock);

    struct ble_gap_conn_desc d;
    bool enc = false, bonded = false, is_phone = false;
    advp_peer_t peer = ADVP_PEER_STRANGER;
    if (conn != BLE_HS_CONN_HANDLE_NONE && ble_gap_conn_find(conn, &d) == 0) {
        enc = d.sec_state.encrypted;
        bonded = d.sec_state.bonded;
        if (enc && bonded) {
            peer = advp_trust_peer(&d.peer_id_addr, sub);
            is_phone = peer == ADVP_PEER_PHONE || peer == ADVP_PEER_ENROLLED;
        }
    }

    taskENTER_CRITICAL(&s_link_lock);
    if (s_conn == conn) {
        s_encrypted = enc;
        s_bonded = bonded;
        s_peer_is_phone = is_phone;
    }
    taskEXIT_CRITICAL(&s_link_lock);

    if (enc && bonded && peer == ADVP_PEER_REFUSED) refuse(&d);
}

static void check_untrusted_link(struct ble_npl_event *ev)
{
    (void)ev;
    if (s_conn == BLE_HS_CONN_HANDLE_NONE) return;
    note_peer();
    if (advp_trusted(s_conn)) return;
    if (advp_trust_enrolment_possible()) {
        ble_npl_callout_reset(&s_untrusted_timer, ble_npl_time_ms_to_ticks32(ADVP_UNTRUSTED_LINK_S * 1000));
        return;
    }
    ESP_LOGW(TAG, "a central that is not an enrolled phone held the link for %d s: dropping it", ADVP_UNTRUSTED_LINK_S);
    ble_gap_terminate(s_conn, BLE_ERR_REM_USER_CONN_TERM);
}

bool advp_trusted(uint16_t conn)
{
    taskENTER_CRITICAL(&s_link_lock);
    bool ok = advp_trusted_locked(conn);
    taskEXIT_CRITICAL(&s_link_lock);
    return ok;
}

void advp_link(advp_link_t *out)
{
    taskENTER_CRITICAL(&s_link_lock);
    bool trusted = advp_trusted_locked(s_conn);
    out->connected = s_conn != BLE_HS_CONN_HANDLE_NONE;
    out->encrypted = s_encrypted;
    out->bonded = s_bonded;
    out->app = trusted && s_reply_sub;
    out->hid = trusted && s_in_sub[REPORT_MOUSE];
    out->keyboard = trusted && s_in_sub[REPORT_KEYBOARD];
    out->consumer = trusted && s_in_sub[REPORT_CONSUMER];
    out->touch = trusted && s_in_sub[REPORT_TOUCH];
    out->unicode = trusted && s_in_sub[REPORT_UNICODE];
    out->mtu = s_mtu;
    taskEXIT_CRITICAL(&s_link_lock);
}

static void request_low_latency_params(uint16_t conn)
{
    if (conn == BLE_HS_CONN_HANDLE_NONE || s_conn_params_requested) return;
    s_conn_params_requested = true;
    /* Apple Accessory Design Guidelines compliant low-latency HID parameters:
     * 15-30 ms connection interval, 0 slave latency, 4000 ms supervision timeout. */
    struct ble_gap_upd_params upd = {
        .itvl_min = 12,
        .itvl_max = 24,
        .latency = 0,
        .supervision_timeout = 400,
        .min_ce_len = 0,
        .max_ce_len = 0,
    };
    int rc = ble_gap_update_params(conn, &upd);
    if (rc != 0) ESP_LOGW(TAG, "conn param update request failed: conn=%u rc=%d", conn, rc);
}

/* ---- Notifications ---- */

static uint16_t conn_mtu(uint16_t conn, uint16_t cached)
{
    /* ble_att_mtu is the negotiated value for THIS connection. The old
     * max(cached, eff) could overstate it (e.g. 512 cached from the HID link
     * applied to a 185 pair link), letting oversize notifies through to be
     * dropped silently by the stack instead of failing here. */
    uint16_t eff = ble_att_mtu(conn);
    if (eff >= 23) return eff;
    return cached < 23 ? 23 : cached;
}

static bool notify_conn(uint16_t conn, uint16_t mtu, uint16_t handle, const void *data, size_t len)
{
    if (conn == BLE_HS_CONN_HANDLE_NONE) {
        ESP_LOGW(TAG, "notify skipped: no conn (handle=%u len=%zu)", handle, len);
        return false;
    }
    mtu = conn_mtu(conn, mtu);
    if (len + 3 > mtu) {
        ESP_LOGW(TAG, "notify too large: conn=%u handle=%u len=%zu mtu=%u", conn, handle, len, mtu);
        return false;
    }
    struct os_mbuf *om = ble_hs_mbuf_from_flat(data, (uint16_t)len);
    if (!om) {
        ESP_LOGW(TAG, "notify mbuf alloc failed: conn=%u handle=%u len=%zu", conn, handle, len);
        return false;
    }
    /* ble_gatts_notify_custom consumes om on success AND failure (frees the chain itself);
     * freeing here too would double-free. */
    int rc = ble_gatts_notify_custom(conn, handle, om);
    if (rc != 0) {
        ESP_LOGW(TAG, "notify failed: conn=%u handle=%u len=%zu mtu=%u rc=%d", conn, handle, len, mtu, rc);
        return false;
    }
    return true;
}

static bool notify_reply_direct(const char *line)
{
    uint16_t conn, mtu;
    bool ok;
    taskENTER_CRITICAL(&s_link_lock);
    conn = s_conn;
    mtu = s_mtu;
    ok = advp_trusted_locked(conn) && s_reply_sub;
    taskEXIT_CRITICAL(&s_link_lock);
    return ok && notify_conn(conn, mtu, advp_handles.reply, line, strlen(line));
}

static void reply_schedule_host(void)
{
    bool post = false;
    taskENTER_CRITICAL(&s_reply_lock);
    if (s_reply_count > 0 && !s_reply_ev_pending) {
        s_reply_ev_pending = true;
        post = true;
    }
    taskEXIT_CRITICAL(&s_reply_lock);
    if (post) ble_npl_eventq_put(nimble_port_get_dflt_eventq(), &s_reply_ev);
}

static void reply_queue_clear(void)
{
    taskENTER_CRITICAL(&s_reply_lock);
    s_reply_head = s_reply_count = 0;
    taskEXIT_CRITICAL(&s_reply_lock);
}

bool advp_post_reply_line(const char *line)
{
    if (!line) return false;
    size_t len = strlen(line);
    if (len >= REPLY_LINE_MAX) return false;
    bool queued = false;
    bool post = false;
    taskENTER_CRITICAL(&s_reply_lock);
    if (s_reply_count < REPLY_QUEUE_DEPTH) {
        uint8_t tail = (uint8_t)((s_reply_head + s_reply_count) % REPLY_QUEUE_DEPTH);
        memcpy(s_reply_q[tail], line, len + 1);
        s_reply_count++;
        queued = true;
        if (!s_reply_ev_pending) {
            s_reply_ev_pending = true;
            post = true;
        }
    }
    taskEXIT_CRITICAL(&s_reply_lock);
    if (post) ble_npl_eventq_put(nimble_port_get_dflt_eventq(), &s_reply_ev);
    return queued;
}

static void reply_drain(struct ble_npl_event *ev)
{
    (void)ev;
    taskENTER_CRITICAL(&s_reply_lock);
    s_reply_ev_pending = false;
    taskEXIT_CRITICAL(&s_reply_lock);

    for (;;) {
        if (s_pair_rx_inflight) return;
        char buf[REPLY_LINE_MAX];
        bool have = false;
        taskENTER_CRITICAL(&s_reply_lock);
        if (s_reply_count > 0) {
            memcpy(buf, s_reply_q[s_reply_head], sizeof(buf));
            s_reply_head = (uint8_t)((s_reply_head + 1) % REPLY_QUEUE_DEPTH);
            s_reply_count--;
            have = true;
        }
        taskEXIT_CRITICAL(&s_reply_lock);
        if (!have) break;
        if (!notify_reply_direct(buf)) {
            ESP_LOGW(TAG, "queued reply notify failed (len=%zu)", strlen(buf));
        }
    }
}

bool advp_notify_line(const char *line)
{
    /* Serialize with any in-flight pair_rx notify so its NOTIFY_TX is never
     * misattributed to a command/state reply on the shared reply handle. */
    if (s_pair_rx_inflight) return advp_post_reply_line(line);
    return notify_reply_direct(line);
}

static bool hid_send(uint8_t report, const void *data, size_t len)
{
    uint16_t conn, mtu;
    bool ok;
    taskENTER_CRITICAL(&s_link_lock);
    conn = s_conn;
    mtu = s_mtu;
    ok = advp_trusted_locked(conn) && s_in_sub[report];
    taskEXIT_CRITICAL(&s_link_lock);
    return ok && notify_conn(conn, mtu, advp_handles.input[report], data, len);
}

bool advp_hid_mouse(uint8_t buttons, int8_t dx, int8_t dy, int8_t wheel, int8_t pan)
{
    uint8_t r[5] = { buttons, (uint8_t)dx, (uint8_t)dy, (uint8_t)wheel, (uint8_t)pan };
    return hid_send(REPORT_MOUSE, r, sizeof(r));
}

bool advp_hid_keyboard(uint8_t modifiers, const uint8_t keys[6])
{
    uint8_t r[8] = { modifiers, 0 };
    memcpy(r + 2, keys, 6);
    return hid_send(REPORT_KEYBOARD, r, sizeof(r));
}

bool advp_hid_consumer(uint16_t usage)
{
    uint8_t r[2] = { (uint8_t)usage, (uint8_t)(usage >> 8) };
    return hid_send(REPORT_CONSUMER, r, sizeof(r));
}

/* Dive Yue digitizer report: tip(1B) contact-id(1B) x(2B LE) y(2B LE) contact-count(1B). */
bool advp_hid_touch(bool tip, uint16_t x, uint16_t y)
{
    if (x > 10000) x = 10000;
    if (y > 10000) y = 10000;
    uint8_t r[7] = { tip ? 1 : 0, 0, (uint8_t)x, (uint8_t)(x >> 8),
                     (uint8_t)y, (uint8_t)(y >> 8), tip ? 1 : 0 };
    return hid_send(REPORT_TOUCH, r, sizeof(r));
}

/* Dive Yue Unicode report: one UTF-16 code unit, little-endian; 0 is the release. */
bool advp_hid_unicode(uint16_t unit)
{
    uint8_t r[2] = { (uint8_t)unit, (uint8_t)(unit >> 8) };
    return hid_send(REPORT_UNICODE, r, sizeof(r));
}

/* ---- Pairing relay: opaque chunk bridge between setup GATT and AdvLink ---- */

static void set_pair_active(bool active)
{
    taskENTER_CRITICAL(&s_link_lock);
    s_pair_active = active;
    taskEXIT_CRITICAL(&s_link_lock);
}

bool advp_pair_is_active(void)
{
    taskENTER_CRITICAL(&s_link_lock);
    bool active = s_pair_active;
    taskEXIT_CRITICAL(&s_link_lock);
    return active;
}

bool advp_is_pair_conn(uint16_t conn_handle)
{
    return s_pair_conn != BLE_HS_CONN_HANDLE_NONE && conn_handle == s_pair_conn && conn_handle != s_conn;
}

static const char *pair_state_name(advp_pair_state_t state)
{
    switch (state) {
    case ADVP_PAIR_STATE_ADVERTISING: return "advertising";
    case ADVP_PAIR_STATE_CONNECTED: return "connected";
    case ADVP_PAIR_STATE_SUBSCRIBED: return "subscribed";
    case ADVP_PAIR_STATE_DISCONNECTED: return "disconnected";
    default: return "idle";
    }
}

static void pair_notify_state(advp_pair_state_t state)
{
    char json[64];
    int n = advp_pair_format_state(state, json, sizeof(json));
    bool sent = n > 0 && advp_notify_line(json);
    ESP_LOGI(TAG, "pair state->app: s=%s sent=%d (s_conn=%u trusted=%d reply_sub=%d mtu=%u)",
             pair_state_name(state), sent, s_conn, advp_trusted(s_conn), s_reply_sub, s_mtu);
}

static void pair_stop_internal(bool notify_app)
{
    ble_npl_callout_stop(&s_pair_timer);
    pair_rx_queue_clear();
    pair_tx_queue_clear();
    bool was_active = advp_pair_stop(&s_pair);
    set_pair_active(false);
    uint16_t pconn = s_pair_conn;
    s_pair_conn = BLE_HS_CONN_HANDLE_NONE;
    s_pair_mtu = 23;
    if (pconn != BLE_HS_CONN_HANDLE_NONE && pconn != s_conn && s_pair_sub_conn == pconn) {
        s_pair_sub_conn = BLE_HS_CONN_HANDLE_NONE;
    }
    /* Keep s_pair_sub_conn when it belongs to s_conn so a same-link retry still works;
     * DISCONNECT clears it if that link drops. */
    if (!was_active) return;
    ESP_LOGI(TAG, "pair stop: notify_app=%d prev_pair_conn=%u", notify_app, pconn);
    advp_pair_adv_stop();
    if (pconn != BLE_HS_CONN_HANDLE_NONE && pconn != s_conn) {
        int rc = ble_gap_terminate(pconn, BLE_ERR_REM_USER_CONN_TERM);
        ESP_LOGI(TAG, "pair terminate conn=%u rc=%d", pconn, rc);
    }
    if (notify_app) pair_notify_state(ADVP_PAIR_STATE_DISCONNECTED);
}

static void check_pair_timeout(struct ble_npl_event *ev)
{
    (void)ev;
    if (advp_pair_expired(&s_pair, esp_timer_get_time())) {
        ESP_LOGI(TAG, "pair relay timed out");
        pair_stop_internal(true);
    }
}

bool advp_pair_handle_line(const char *line)
{
    const char *id = NULL, *json = NULL;
    size_t id_len = 0;
    if (!advp_pair_split_line(line, &id, &id_len, &json)) return false;

    advp_pair_cmd_t cmd;
    bool ok = advp_pair_parse_cmd(json, &cmd);
    const char *err = "invalid pair command";

    if (ok) {
        switch (cmd.type) {
        case ADVP_PAIR_CMD_START:
            ESP_LOGI(TAG, "pair cmd: start (s_conn=%u mtu=%u)", s_conn, s_mtu);
            pair_stop_internal(false);
            advp_pair_start(&s_pair, esp_timer_get_time());
            set_pair_active(true);
            ble_npl_callout_reset(&s_pair_timer, ble_npl_time_ms_to_ticks32(ADVP_PAIR_TIMEOUT_S * 1000));
            if (advp_pair_adv_start()) {
                ESP_LOGI(TAG, "pair relay advertising started");
                pair_notify_state(ADVP_PAIR_STATE_ADVERTISING);
            } else {
                ESP_LOGW(TAG, "pair relay advertising failed");
                pair_stop_internal(false);
                ok = false;
                err = "pair advertising failed";
            }
            break;
        case ADVP_PAIR_CMD_STOP:
            ESP_LOGI(TAG, "pair cmd: stop");
            pair_stop_internal(true);
            break;
        case ADVP_PAIR_CMD_TX:
            if (!advp_pair_active(&s_pair) || s_pair_conn == BLE_HS_CONN_HANDLE_NONE ||
                s_pair_sub_conn != s_pair_conn) {
                ESP_LOGW(TAG, "pair tx rejected: len=%zu active=%d pair_conn=%u sub_conn=%u",
                         cmd.data_len, advp_pair_active(&s_pair), s_pair_conn, s_pair_sub_conn);
                ok = false;
                err = "pair tx not subscribed";
            } else {
                advp_pair_set_last_tx(&s_pair, cmd.data, cmd.data_len);
                /* Queue + pace + NOTIFY_TX-ack retry (pair_tx_drain below).
                 * Immediate notify returned rc=0 yet chunks vanished with no
                 * rx ever coming back (wifi_scan_result 160+107, resend x3,
                 * disconnect): rc=0 only means queued in NimBLE, and a later
                 * ACL/mbuf drop was invisible to the app, which had already
                 * been told "ok". The fork's updateValue backpressure is the
                 * equivalent guarantee; this is the board-side version. */
                bool queued = pair_tx_enqueue(cmd.data, cmd.data_len);
                ESP_LOGI(TAG, "pair tx queued: conn=%u len=%zu mtu=%u queued=%d",
                         s_pair_conn, cmd.data_len,
                         conn_mtu(s_pair_conn, s_pair_mtu), queued);
                if (!queued) {
                    ok = false;
                    err = "pair tx queue full";
                }
            }
            break;
        default:
            ok = false;
            break;
        }
    } else {
        ESP_LOGW(TAG, "pair cmd parse failed");
    }
    advp_pair_zero(&cmd, sizeof(cmd));

    if (id && id_len > 0) {
        char reply[64];
        if (ok) snprintf(reply, sizeof(reply), "%.*s ok", (int)id_len, id);
        else snprintf(reply, sizeof(reply), "%.*s err %s", (int)id_len, id, err);
        bool sent = advp_notify_line(reply);
        if (!sent) ESP_LOGW(TAG, "pair cmd reply notify failed (ok=%d)", ok);
    }
    return ok;
}

/* Pair TX relay queue: one notify in flight, gated on NOTIFY_TX (which NimBLE
 * raises synchronously inside ble_gatts_notify_custom, so s_pair_tx_inflight is
 * set BEFORE the call), paced, retried on explicit failure only. A duplicate
 * chunk is worse than a lost one (the peer assembler resets on out-of-order
 * index), so the 1s ack watchdog pops without resending.
 * Depth 8 (~4 KB at ADVP_PAIR_MAX_CHUNK=512) holds a full multi-chunk message
 * plus surrounding control frames without increasing RAM over 16x256 B. */
#define PAIR_TX_QUEUE_DEPTH 8
#define PAIR_TX_PACE_MS 150
static struct { uint16_t len; uint8_t data[ADVP_PAIR_MAX_CHUNK]; } s_pair_tx_q[PAIR_TX_QUEUE_DEPTH];
static uint8_t s_pair_tx_head, s_pair_tx_count, s_pair_tx_retries;
static bool s_pair_tx_inflight;

static void pair_tx_pop(void)
{
    advp_pair_zero(s_pair_tx_q[s_pair_tx_head].data, sizeof(s_pair_tx_q[s_pair_tx_head].data));
    s_pair_tx_head = (s_pair_tx_head + 1) % PAIR_TX_QUEUE_DEPTH;
    if (s_pair_tx_count > 0) s_pair_tx_count--;
    s_pair_tx_retries = 0;
    s_pair_tx_inflight = false;
}

static void pair_tx_drain(struct ble_npl_event *ev)
{
    (void)ev;
    if (s_pair_tx_count == 0) return;
    if (s_pair_tx_inflight) {
        /* Ack watchdog (1s): no NOTIFY_TX arrived. Assume delivered and move
         * on; resending could duplicate a chunk and reset the peer. */
        ESP_LOGW(TAG, "pair tx ack timeout: len=%u q=%u (assuming delivered)",
                 s_pair_tx_q[s_pair_tx_head].len, s_pair_tx_count);
        pair_tx_pop();
        if (s_pair_tx_count > 0)
            ble_npl_callout_reset(&s_pair_tx_timer, ble_npl_time_ms_to_ticks32(PAIR_TX_PACE_MS));
        return;
    }
    if (s_pair_conn == BLE_HS_CONN_HANDLE_NONE || s_pair_sub_conn != s_pair_conn) return;
    uint16_t len = s_pair_tx_q[s_pair_tx_head].len;
    uint16_t mtu = conn_mtu(s_pair_conn, s_pair_mtu);
    s_pair_tx_inflight = true;
    bool sent = notify_conn(s_pair_conn, mtu, advp_handles.pair_tx,
                            s_pair_tx_q[s_pair_tx_head].data, len);
    ESP_LOGI(TAG, "pair tx notify: conn=%u len=%u mtu=%u sent=%d q=%u retry=%u",
             s_pair_conn, len, mtu, sent, s_pair_tx_count, s_pair_tx_retries);
    if (!sent) {
        if (!s_pair_tx_inflight) return;
        s_pair_tx_inflight = false;
        if (s_pair_tx_retries < 40) {
            s_pair_tx_retries++;
            ble_npl_callout_reset(&s_pair_tx_timer, ble_npl_time_ms_to_ticks32(50));
        } else {
            ESP_LOGW(TAG, "pair tx dropped after retries len=%u", len);
            pair_tx_pop();
            if (s_pair_tx_count > 0)
                ble_npl_callout_reset(&s_pair_tx_timer, ble_npl_time_ms_to_ticks32(PAIR_TX_PACE_MS));
        }
        return;
    }
    /* NOTIFY_TX normally already ran synchronously inside notify_conn and
     * popped/rescheduled the queue; only arm the 1s ack watchdog if it has not. */
    if (s_pair_tx_inflight)
        ble_npl_callout_reset(&s_pair_tx_timer, ble_npl_time_ms_to_ticks32(1000));
}

/* Called from BLE_GAP_EVENT_NOTIFY_TX for the pair_tx handle. */
static void pair_tx_on_notify_tx(int status)
{
    if (!s_pair_tx_inflight) return;
    ble_npl_callout_stop(&s_pair_tx_timer);
    s_pair_tx_inflight = false;
    if (status == 0) {
        pair_tx_pop();
        if (s_pair_tx_count > 0)
            ble_npl_callout_reset(&s_pair_tx_timer, ble_npl_time_ms_to_ticks32(PAIR_TX_PACE_MS));
    } else if (s_pair_tx_retries < 40) {
        ESP_LOGW(TAG, "pair tx notify_tx failed status=%d len=%u retry=%u",
                 status, s_pair_tx_q[s_pair_tx_head].len, s_pair_tx_retries);
        s_pair_tx_retries++;
        ble_npl_callout_reset(&s_pair_tx_timer, ble_npl_time_ms_to_ticks32(50));
    } else {
        ESP_LOGW(TAG, "pair tx dropped after notify_tx retries status=%d", status);
        pair_tx_pop();
        if (s_pair_tx_count > 0)
            ble_npl_callout_reset(&s_pair_tx_timer, ble_npl_time_ms_to_ticks32(PAIR_TX_PACE_MS));
    }
}

static bool pair_tx_enqueue(const uint8_t *data, size_t len)
{
    if (len > ADVP_PAIR_MAX_CHUNK || s_pair_tx_count >= PAIR_TX_QUEUE_DEPTH) {
        ESP_LOGW(TAG, "pair tx queue full/oversize len=%zu q=%u", len, s_pair_tx_count);
        return false;
    }
    uint8_t tail = (s_pair_tx_head + s_pair_tx_count) % PAIR_TX_QUEUE_DEPTH;
    memcpy(s_pair_tx_q[tail].data, data, len);
    s_pair_tx_q[tail].len = (uint16_t)len;
    s_pair_tx_count++;
    if (!s_pair_tx_inflight)
        ble_npl_callout_reset(&s_pair_tx_timer, 0);
    return true;
}

static void pair_tx_queue_clear(void)
{
    ble_npl_callout_stop(&s_pair_tx_timer);
    for (uint8_t i = 0; i < PAIR_TX_QUEUE_DEPTH; i++)
        advp_pair_zero(s_pair_tx_q[i].data, sizeof(s_pair_tx_q[i].data));
    s_pair_tx_head = s_pair_tx_count = s_pair_tx_retries = 0;
    s_pair_tx_inflight = false;
}

/* Pair RX relay queue: with negotiated MTU=512, the Muse app bursts
 * write-without-response chunks up to 509 B (observed provision_v2 as
 * 509 B x3 + 9 B x1). ADVP_PAIR_MAX_CHUNK=512 accepts the full ATT write;
 * depth 8 (~4 KB) holds all 4 provision fragments plus surrounding messages.
 * Relay to the phone keeps one notify in flight, gated on NOTIFY_TX for the
 * reply handle (which NimBLE raises synchronously inside ble_gatts_notify_custom,
 * so s_pair_rx_inflight is set BEFORE the call), raw piece capped at
 * PAIR_RX_MAX_RAW_PIECE (60 B, <=106 B JSON) regardless of MTU, PAIR_RX_PACE_MS
 * (300 ms) pacing after each ack/timeout, retry only on explicit failure, and
 * no per-piece logging on the success path. */
#define PAIR_RX_QUEUE_DEPTH 8
#define PAIR_RX_MAX_RAW_PIECE 60
#define PAIR_RX_PACE_MS 300
static struct { uint16_t len; uint8_t data[ADVP_PAIR_MAX_CHUNK]; } s_pair_rx_q[PAIR_RX_QUEUE_DEPTH];
static uint8_t s_pair_rx_head, s_pair_rx_count, s_pair_rx_retries;
static size_t s_pair_rx_off, s_pair_rx_chunk;

static void pair_rx_advance(void)
{
    s_pair_rx_off += s_pair_rx_chunk;
    s_pair_rx_chunk = 0;
    s_pair_rx_retries = 0;
    if (s_pair_rx_off >= s_pair_rx_q[s_pair_rx_head].len) {
        advp_pair_zero(s_pair_rx_q[s_pair_rx_head].data, sizeof(s_pair_rx_q[s_pair_rx_head].data));
        s_pair_rx_head = (s_pair_rx_head + 1) % PAIR_RX_QUEUE_DEPTH;
        if (s_pair_rx_count > 0) s_pair_rx_count--;
        s_pair_rx_off = 0;
    }
}

static void pair_rx_schedule(uint32_t ms)
{
    if (s_pair_rx_count > 0)
        ble_npl_callout_reset(&s_pair_rx_timer, ble_npl_time_ms_to_ticks32(ms));
}

/* Called from BLE_GAP_EVENT_NOTIFY_TX for the reply handle. */
static void pair_rx_on_notify_tx(int status)
{
    if (!s_pair_rx_inflight) return;
    ble_npl_callout_stop(&s_pair_rx_timer);
    s_pair_rx_inflight = false;
    if (status == 0) {
        pair_rx_advance();
        pair_rx_schedule(PAIR_RX_PACE_MS);
    } else if (s_pair_rx_retries < 40) {
        ESP_LOGW(TAG, "pair rx notify_tx failed status=%d len=%u off=%zu retry=%u",
                 status, s_pair_rx_q[s_pair_rx_head].len, s_pair_rx_off, s_pair_rx_retries);
        s_pair_rx_retries++;
        pair_rx_schedule(50);
    } else {
        ESP_LOGW(TAG, "pair rx relay dropped after notify_tx retries status=%d", status);
        s_pair_rx_chunk = s_pair_rx_q[s_pair_rx_head].len - s_pair_rx_off;
        pair_rx_advance();
        pair_rx_schedule(PAIR_RX_PACE_MS);
    }
    reply_schedule_host();
}

static void pair_rx_drain(struct ble_npl_event *ev)
{
    (void)ev;
    if (s_pair_rx_count == 0) return;
    if (s_pair_rx_inflight) {
        /* Ack timeout: assume delivered (a duplicate fragment would reset the
         * app assembler), move on like the pair TX queue does. */
        ESP_LOGW(TAG, "pair rx ack timeout: len=%u off=%zu q=%u (assuming delivered)",
                 s_pair_rx_q[s_pair_rx_head].len, s_pair_rx_off, s_pair_rx_count);
        s_pair_rx_inflight = false;
        pair_rx_advance();
        pair_rx_schedule(PAIR_RX_PACE_MS);
        reply_schedule_host();
        return;
    }
    uint16_t len = s_pair_rx_q[s_pair_rx_head].len;
    const uint8_t *data = s_pair_rx_q[s_pair_rx_head].data;
    uint16_t mtu = conn_mtu(s_conn, s_mtu);
    /* Never emit a notify longer than the real negotiated MTU allows, and cap
     * raw pieces at PAIR_RX_MAX_RAW_PIECE (60 B -> <=106 B JSON) regardless of
     * MTU: the previous 182 B notify cap (117 B raw) + 60 ms pacing still lost
     * provision_v2 fragments 0-2 on real hardware. Smaller pieces with 300 ms
     * spacing keep each notify well under the link budget and avoid bursting.
     * Pieces carry a continuation marker (,"c":1) and the app reassembles the
     * raw chunk before feeding its fragment assembler, so splitting mid-chunk
     * is safe. Overhead with the marker is 26 B (18 prefix + 8 suffix). */
    size_t limit = mtu > 3 ? (size_t)(mtu - 3) : 20;
    size_t budget = limit > 26 ? limit - 26 : 4;
    size_t max_raw = (budget / 4) * 3;
    if (max_raw > PAIR_RX_MAX_RAW_PIECE) max_raw = PAIR_RX_MAX_RAW_PIECE;
    if (max_raw == 0) max_raw = 3;
    size_t remaining = len - s_pair_rx_off;
    size_t chunk = remaining > max_raw ? max_raw : remaining;
    bool more = remaining > chunk;
    if (more && s_pair_rx_off == 0)
        ESP_LOGI(TAG, "pair rx split: len=%u mtu=%u limit=%zu piece=%zu q=%u",
                 len, mtu, limit, chunk, s_pair_rx_count);
    char json[ADVP_PAIR_JSON_MAX];
    int n = advp_pair_format_rx_part(data + s_pair_rx_off, chunk, more, json, sizeof(json));
    s_pair_rx_chunk = chunk;
    s_pair_rx_inflight = true;
    bool ok = n > 0 && notify_reply_direct(json);
    advp_pair_zero(json, sizeof(json));
    if (!ok) {
        s_pair_rx_inflight = false;
        reply_schedule_host();
        if (s_pair_rx_retries < 40) {
            ESP_LOGW(TAG, "pair rx->app failed: raw_len=%u chunk=%zu json_len=%d q=%u retry=%u mtu=%u",
                     len, chunk, n, s_pair_rx_count, s_pair_rx_retries, mtu);
            s_pair_rx_retries++;
            pair_rx_schedule(50);
        } else {
            ESP_LOGW(TAG, "pair rx relay dropped after retries len=%u", len);
            s_pair_rx_chunk = len - s_pair_rx_off;
            pair_rx_advance();
            pair_rx_schedule(PAIR_RX_PACE_MS);
        }
        return;
    }
    /* NOTIFY_TX normally already ran inside advp_notify_line and advanced the
     * queue; only arm the ack timeout if it has not. */
    if (s_pair_rx_inflight)
        ble_npl_callout_reset(&s_pair_rx_timer, ble_npl_time_ms_to_ticks32(1000));
}

static bool pair_rx_enqueue(const uint8_t *data, size_t len)
{
    if (len > ADVP_PAIR_MAX_CHUNK || s_pair_rx_count >= PAIR_RX_QUEUE_DEPTH) {
        ESP_LOGW(TAG, "pair rx queue full/oversize len=%zu q=%u", len, s_pair_rx_count);
        return false;
    }
    uint8_t tail = (s_pair_rx_head + s_pair_rx_count) % PAIR_RX_QUEUE_DEPTH;
    memcpy(s_pair_rx_q[tail].data, data, len);
    s_pair_rx_q[tail].len = (uint16_t)len;
    s_pair_rx_count++;
    if (s_pair_rx_count == 1)
        ble_npl_callout_reset(&s_pair_rx_timer, 0);
    return true;
}

static void pair_rx_queue_clear(void)
{
    ble_npl_callout_stop(&s_pair_rx_timer);
    for (uint8_t i = 0; i < PAIR_RX_QUEUE_DEPTH; i++)
        advp_pair_zero(s_pair_rx_q[i].data, sizeof(s_pair_rx_q[i].data));
    s_pair_rx_head = s_pair_rx_count = s_pair_rx_retries = 0;
    s_pair_rx_inflight = false;
    s_pair_rx_off = s_pair_rx_chunk = 0;
    reply_schedule_host();
}

bool advp_pair_on_rx(uint16_t conn, const uint8_t *data, size_t len)
{
    if (!advp_pair_active(&s_pair)) {
        ESP_LOGW(TAG, "pair rx ignored: inactive (conn=%u len=%zu)", conn, len);
        return false;
    }
    if (s_pair_conn == BLE_HS_CONN_HANDLE_NONE) {
        s_pair_conn = conn;
        s_pair_mtu = conn_mtu(conn, (conn == s_conn) ? s_mtu : 23);
        bool sub_ok = (s_pair_sub_conn == s_pair_conn);
        ESP_LOGI(TAG, "pair rx bound conn=%u mtu=%u (pair_tx_sub=%d sub_conn=%u)",
                 s_pair_conn, s_pair_mtu, sub_ok, s_pair_sub_conn);
        if (sub_ok) {
            if (advp_pair_on_subscribe(&s_pair, true)) pair_notify_state(ADVP_PAIR_STATE_SUBSCRIBED);
        }
    } else if (conn != s_pair_conn) {
        ESP_LOGW(TAG, "pair rx ignored: conn=%u != pair_conn=%u (len=%zu)", conn, s_pair_conn, len);
        return false;
    }
    return pair_rx_enqueue(data, len);
}

bool advp_pair_on_tx_read(uint16_t conn, uint8_t *out, size_t cap, size_t *out_len)
{
    if (!advp_pair_active(&s_pair)) return false;
    if (s_pair_conn != BLE_HS_CONN_HANDLE_NONE && conn != s_pair_conn) return false;
    size_t n = s_pair.last_tx_len;
    if (n > cap) n = cap;
    if (n > 0) memcpy(out, s_pair.last_tx, n);
    *out_len = n;
    return true;
}

/* ---- Status: what the app's readiness gate reads ("hid":"ok") ---- */

int advp_status_now(char *out, size_t cap)
{
    advp_link_t link;
    advp_link(&link);
    int bat = advp_battery_percent();
    bool has_bat = (bat >= 0 && bat <= 100);
    advp_status_t s = {
        .fw = esp_app_get_description()->version,
        .board = advp_board_id(),
        .muse = advp_muse_state(),
        .job = advp_status_job(),
        .up_ms = esp_timer_get_time() / 1000,
        .hid = link.hid,
        .mtu = link.mtu,
        .has_battery = has_bat,
        .battery = has_bat ? (uint8_t)bat : 0,
        .ota = advp_ota_status_state(),
    };
    return advp_status_json(&s, out, cap);
}

static void every_second(void *arg)
{
    (void)arg;
    advp_job_tick();
    /* ペアリング中継中は1秒ごとのstatus notifyを止め、中継notifyと競合させない */
    uint16_t conn, mtu;
    bool send, send_bat;
    taskENTER_CRITICAL(&s_link_lock);
    conn = s_conn;
    mtu = s_mtu;
    send = advp_trusted_locked(conn) && s_status_sub && !s_pair_active;
    send_bat = advp_trusted_locked(conn) && s_battery_sub && !s_pair_active;
    taskEXIT_CRITICAL(&s_link_lock);
    if (send) {
        char json[ADVP_STATUS_MAX];
        int n = advp_status_now(json, sizeof(json));
        if (n > 0 && n < (int)sizeof(json)) notify_conn(conn, mtu, advp_handles.status, json, (size_t)n);
    }
    if (send_bat && advp_handles.battery) {
        int bat = advp_battery_percent();
        if (bat >= 0 && bat <= 100) {
            s_bat_tick++;
            if (bat != s_last_bat_pct || s_bat_tick >= 60) {
                uint8_t val = (uint8_t)bat;
                if (notify_conn(conn, mtu, advp_handles.battery, &val, 1)) {
                    s_last_bat_pct = bat;
                    s_bat_tick = 0;
                }
            }
        }
    }
}

/* ---- What the host calls ---- */

void advp_configure_host(void)
{
    /* Bonds with both sides' identity keys: an iPhone reconnects from a private address, and only its IRK
     * finds the bond again. The pairing method is left to the host (Just Works in musedive_host.c). */
    ble_hs_cfg.sm_bonding = 1;
    ble_hs_cfg.sm_sc = 1;
    ble_hs_cfg.sm_our_key_dist |= BLE_SM_PAIR_KEY_DIST_ENC | BLE_SM_PAIR_KEY_DIST_ID;
    ble_hs_cfg.sm_their_key_dist |= BLE_SM_PAIR_KEY_DIST_ENC | BLE_SM_PAIR_KEY_DIST_ID;
    ble_npl_callout_init(&s_untrusted_timer, nimble_port_get_dflt_eventq(), check_untrusted_link, NULL);
    s_pair_sub_conn = BLE_HS_CONN_HANDLE_NONE;
    advp_pair_init(&s_pair);
    set_pair_active(false);
    ble_npl_event_init(&s_reply_ev, reply_drain, NULL);
    ble_npl_callout_init(&s_pair_timer, nimble_port_get_dflt_eventq(), check_pair_timeout, NULL);
    ble_npl_callout_init(&s_pair_rx_timer, nimble_port_get_dflt_eventq(), pair_rx_drain, NULL);
    ble_npl_callout_init(&s_pair_tx_timer, nimble_port_get_dflt_eventq(), pair_tx_drain, NULL);
    advp_cmd_start();
    static esp_timer_handle_t timer;
    if (!timer) {
        const esp_timer_create_args_t args = { .callback = every_second, .name = "advp" };
        if (esp_timer_create(&args, &timer) == ESP_OK) esp_timer_start_periodic(timer, 1000000);
    }
}

static void forget_link_state(void)
{
    taskENTER_CRITICAL(&s_link_lock);
    s_reply_sub = s_status_sub = s_battery_sub = false;
    memset(s_in_sub, 0, sizeof(s_in_sub));
    taskEXIT_CRITICAL(&s_link_lock);
    s_last_bat_pct = -1;
    s_bat_tick = 0;
}

void advp_on_host_reset(void)
{
    ble_npl_callout_stop(&s_untrusted_timer);
    ble_npl_callout_stop(&s_pair_timer);
    reply_queue_clear();
    pair_rx_queue_clear();
    pair_tx_queue_clear();
    advp_pair_stop(&s_pair);
    taskENTER_CRITICAL(&s_link_lock);
    s_conn = BLE_HS_CONN_HANDLE_NONE;
    s_mtu = 23;
    s_encrypted = s_bonded = s_peer_is_phone = false;
    s_pair_active = false;
    taskEXIT_CRITICAL(&s_link_lock);
    s_pair_conn = BLE_HS_CONN_HANDLE_NONE;
    s_pair_mtu = 23;
    s_pair_sub_conn = BLE_HS_CONN_HANDLE_NONE;
    s_conn_params_requested = false;
    s_unpair_on_disconnect = false;
    forget_link_state();
    advp_cmd_on_disconnect();
}

/* Phone link on s_conn; an optional unbonded setup link may share s_conn or use s_pair_conn while pairing is active. */
int advp_gap_event(struct ble_gap_event *ev)
{
    switch (ev->type) {
    case BLE_GAP_EVENT_CONNECT:
        ESP_LOGI(TAG, "GAP connect: status=%d conn=%u (s_conn=%u pair_active=%d pair_conn=%u)",
                 ev->connect.status, ev->connect.conn_handle, s_conn, advp_pair_active(&s_pair), s_pair_conn);
        if (ev->connect.status == 0) {
            if (s_conn == BLE_HS_CONN_HANDLE_NONE) {
                uint16_t mtu = conn_mtu(ev->connect.conn_handle, 23);
                taskENTER_CRITICAL(&s_link_lock);
                s_conn = ev->connect.conn_handle;
                s_mtu = mtu;
                taskEXIT_CRITICAL(&s_link_lock);
                s_conn_params_requested = false;
                forget_link_state();
                note_peer();
                ble_npl_callout_reset(&s_untrusted_timer, ble_npl_time_ms_to_ticks32(ADVP_UNTRUSTED_LINK_S * 1000));
            } else if (advp_pair_active(&s_pair) && s_pair_conn == BLE_HS_CONN_HANDLE_NONE) {
                s_pair_conn = ev->connect.conn_handle;
                s_pair_mtu = conn_mtu(s_pair_conn, 23);
                ESP_LOGI(TAG, "pair link connected: conn=%u mtu=%u (hid_conn=%u)", s_pair_conn, s_pair_mtu, s_conn);
                if (advp_pair_on_connect(&s_pair)) pair_notify_state(ADVP_PAIR_STATE_CONNECTED);
            } else {
                ESP_LOGW(TAG, "unexpected extra conn=%u: terminating", ev->connect.conn_handle);
                ble_gap_terminate(ev->connect.conn_handle, BLE_ERR_REM_USER_CONN_TERM);
            }
        } else if (advp_pair_active(&s_pair) && s_pair_conn == BLE_HS_CONN_HANDLE_NONE) {
            ESP_LOGW(TAG, "pair connect failed (status=%d): restarting pair adv", ev->connect.status);
            advp_pair_adv_start();
        }
        break;
    case BLE_GAP_EVENT_DISCONNECT:
        ESP_LOGI(TAG, "GAP disconnect: conn=%u reason=0x%x (s_conn=%u pair_conn=%u)",
                 ev->disconnect.conn.conn_handle, ev->disconnect.reason, s_conn, s_pair_conn);
        if (ev->disconnect.conn.conn_handle == s_pair_sub_conn) s_pair_sub_conn = BLE_HS_CONN_HANDLE_NONE;
        if (ev->disconnect.conn.conn_handle == s_conn) {
            reply_queue_clear();
            pair_stop_internal(false);
            taskENTER_CRITICAL(&s_link_lock);
            s_conn = BLE_HS_CONN_HANDLE_NONE;
            taskEXIT_CRITICAL(&s_link_lock);
            s_conn_params_requested = false;
            ble_npl_callout_stop(&s_untrusted_timer);
            forget_link_state();
            note_peer();
            advp_cmd_on_disconnect();
            if (s_unpair_on_disconnect) {
                s_unpair_on_disconnect = false;
                ble_gap_unpair(&s_unpair_addr);
            }
        } else if (ev->disconnect.conn.conn_handle == s_pair_conn) {
            pair_tx_queue_clear();
            s_pair_conn = BLE_HS_CONN_HANDLE_NONE;
            s_pair_mtu = 23;
            if (advp_pair_on_disconnect(&s_pair)) {
                pair_notify_state(ADVP_PAIR_STATE_DISCONNECTED);
                if (advp_pair_adv_start()) pair_notify_state(ADVP_PAIR_STATE_ADVERTISING);
            }
        } else if (advp_pair_active(&s_pair) && s_pair_conn == BLE_HS_CONN_HANDLE_NONE) {
            ESP_LOGI(TAG, "extra conn disconnected while pair active: restarting pair adv");
            advp_pair_adv_start();
        }
        break;
    case BLE_GAP_EVENT_ADV_COMPLETE:
        ESP_LOGI(TAG, "GAP adv complete: reason=%d (pair_active=%d pair_conn=%u)",
                 ev->adv_complete.reason, advp_pair_active(&s_pair), s_pair_conn);
        if (advp_pair_active(&s_pair) && s_pair_conn == BLE_HS_CONN_HANDLE_NONE) {
            advp_pair_adv_start();
        }
        break;
    case BLE_GAP_EVENT_ENC_CHANGE:
        ESP_LOGI(TAG, "GAP enc_change: conn=%u status=%d (s_conn=%u pair_conn=%u)",
                 ev->enc_change.conn_handle, ev->enc_change.status, s_conn, s_pair_conn);
        if (ev->enc_change.conn_handle != s_conn) break;
        note_peer();
        if (advp_trusted(s_conn)) {
            request_low_latency_params(s_conn);
            taskENTER_CRITICAL(&s_link_lock);
            bool rsub = s_reply_sub;
            taskEXIT_CRITICAL(&s_link_lock);
            if (rsub) advp_job_link_ready();
        }
        break;
    case BLE_GAP_EVENT_CONN_UPDATE: {
        struct ble_gap_conn_desc d;
        if (ble_gap_conn_find(ev->conn_update.conn_handle, &d) == 0) {
            ESP_LOGI(TAG, "GAP conn_update: conn=%u status=%d itvl=%u(%.2fms) lat=%u sup=%ums",
                     ev->conn_update.conn_handle, ev->conn_update.status,
                     d.conn_itvl, d.conn_itvl * 1.25f, d.conn_latency, d.supervision_timeout * 10);
        }
        break;
    }
    case BLE_GAP_EVENT_NOTIFY_TX:
        if (ev->notify_tx.status != 0 || ev->notify_tx.attr_handle == advp_handles.pair_tx) {
            ESP_LOGI(TAG, "GAP notify_tx: conn=%u attr=%u status=%d indication=%u",
                     ev->notify_tx.conn_handle, ev->notify_tx.attr_handle,
                     ev->notify_tx.status, ev->notify_tx.indication);
        }
        if (ev->notify_tx.attr_handle == advp_handles.pair_tx &&
            ev->notify_tx.conn_handle == s_pair_conn)
            pair_tx_on_notify_tx(ev->notify_tx.status);
        if (ev->notify_tx.attr_handle == advp_handles.reply &&
            ev->notify_tx.conn_handle == s_conn)
            pair_rx_on_notify_tx(ev->notify_tx.status);
        if (ev->notify_tx.conn_handle == s_conn) {
            for (int id = REPORT_MOUSE; id <= REPORT_UNICODE; id++) {
                if (advp_handles.input[id] && ev->notify_tx.attr_handle == advp_handles.input[id]) {
                    taskENTER_CRITICAL(&s_link_lock);
                    if (ev->notify_tx.status == 0) s_hid_tx_ok++;
                    else s_hid_tx_fail++;
                    taskEXIT_CRITICAL(&s_link_lock);
                    break;
                }
            }
        }
        break;
    case BLE_GAP_EVENT_MTU:
        ESP_LOGI(TAG, "GAP mtu: conn=%u mtu=%u (s_conn=%u pair_conn=%u)",
                 ev->mtu.conn_handle, ev->mtu.value, s_conn, s_pair_conn);
        if (ev->mtu.conn_handle == s_conn) {
            taskENTER_CRITICAL(&s_link_lock);
            s_mtu = ev->mtu.value;
            taskEXIT_CRITICAL(&s_link_lock);
            if (s_pair_conn == s_conn) s_pair_mtu = ev->mtu.value;
        } else if (ev->mtu.conn_handle == s_pair_conn) {
            s_pair_mtu = ev->mtu.value;
        }
        break;
    case BLE_GAP_EVENT_SUBSCRIBE:
        if (ev->subscribe.attr_handle == advp_handles.pair_tx) {
            if (ev->subscribe.cur_notify) {
                if (s_pair_conn == BLE_HS_CONN_HANDLE_NONE || ev->subscribe.conn_handle == s_pair_conn)
                    s_pair_sub_conn = ev->subscribe.conn_handle;
            } else if (s_pair_sub_conn == ev->subscribe.conn_handle) {
                s_pair_sub_conn = BLE_HS_CONN_HANDLE_NONE;
            }
            ESP_LOGI(TAG, "pair CCCD subscribe: conn=%u attr=%u cur_notify=%u cur_indicate=%u reason=%u (active=%d pair_conn=%u)",
                     ev->subscribe.conn_handle, ev->subscribe.attr_handle,
                     ev->subscribe.cur_notify, ev->subscribe.cur_indicate, ev->subscribe.reason,
                     advp_pair_active(&s_pair), s_pair_conn);
            if (!advp_pair_active(&s_pair)) break;
            if (s_pair_conn == BLE_HS_CONN_HANDLE_NONE) {
                s_pair_conn = ev->subscribe.conn_handle;
                s_pair_mtu = conn_mtu(s_pair_conn, (s_pair_conn == s_conn) ? s_mtu : 23);
            }
            if (ev->subscribe.conn_handle != s_pair_conn) break;
            if (ev->subscribe.cur_notify) {
                if (advp_pair_on_subscribe(&s_pair, true)) pair_notify_state(ADVP_PAIR_STATE_SUBSCRIBED);
            } else {
                bool was_sub = advp_pair_on_subscribe(&s_pair, false);
                if (was_sub) pair_notify_state(ADVP_PAIR_STATE_DISCONNECTED);
                if (s_pair_conn == s_conn) {
                    s_pair_conn = BLE_HS_CONN_HANDLE_NONE;
                    s_pair_mtu = 23;
                    if (was_sub && advp_pair_adv_start()) pair_notify_state(ADVP_PAIR_STATE_ADVERTISING);
                }
            }
            break;
        }
        if (ev->subscribe.conn_handle != s_conn) {
            ESP_LOGI(TAG, "non-hid CCCD subscribe ignored: conn=%u attr=%u cur_notify=%u",
                     ev->subscribe.conn_handle, ev->subscribe.attr_handle, ev->subscribe.cur_notify);
            break;
        }
        if (ev->subscribe.cur_notify && ev->subscribe.reason == BLE_GAP_SUBSCRIBE_REASON_WRITE) {
            struct ble_gap_conn_desc d;
            if (ble_gap_conn_find(ev->subscribe.conn_handle, &d) != 0 || !d.sec_state.encrypted) {
                ESP_LOGW(TAG, "unencrypted CCCD subscribe ignored: conn=%u attr=%u",
                         ev->subscribe.conn_handle, ev->subscribe.attr_handle);
                break;
            }
        }
        ESP_LOGI(TAG, "hid/link CCCD subscribe: conn=%u attr=%u cur_notify=%u cur_indicate=%u reason=%u",
                 ev->subscribe.conn_handle, ev->subscribe.attr_handle,
                 ev->subscribe.cur_notify, ev->subscribe.cur_indicate, ev->subscribe.reason);
        taskENTER_CRITICAL(&s_link_lock);
        if (ev->subscribe.attr_handle == advp_handles.reply) s_reply_sub = ev->subscribe.cur_notify;
        if (ev->subscribe.attr_handle == advp_handles.status) s_status_sub = ev->subscribe.cur_notify;
        if (advp_handles.battery && ev->subscribe.attr_handle == advp_handles.battery) {
            s_battery_sub = ev->subscribe.cur_notify;
            if (s_battery_sub) {
                s_last_bat_pct = -1;
                s_bat_tick = 60;
            }
        }
        for (int id = REPORT_MOUSE; id <= REPORT_UNICODE; id++) {
            if (ev->subscribe.attr_handle == advp_handles.input[id]) s_in_sub[id] = ev->subscribe.cur_notify;
        }
        taskEXIT_CRITICAL(&s_link_lock);
        note_peer();
        if (advp_trusted(s_conn)) {
            request_low_latency_params(s_conn);
            taskENTER_CRITICAL(&s_link_lock);
            bool rsub = s_reply_sub;
            taskEXIT_CRITICAL(&s_link_lock);
            if (rsub) advp_job_link_ready();
        }
        break;
    default:
        break;
    }
    return 0;
}
