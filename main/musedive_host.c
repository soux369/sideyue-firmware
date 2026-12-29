/* Taking a repeated pairing (BLE_GAP_EVENT_REPEAT_PAIRING) follows the Muse Gadget SDK
 * (esp32/components/muse_gadget_ble/mg_hogp.c, commit 6a1630e), Copyright (c) Meta Platforms, Inc. and
 * affiliates. Licensed under the Apache License, Version 2.0. Modified for MuseDive. */

#include "musedive.h"

#include <string.h>

#include "advp.h"
#include "advp_pair.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "host/ble_hs.h"
#include "host/util/util.h"
#include "nimble/nimble_port.h"
#include "nimble/nimble_port_freertos.h"
#include "services/gap/ble_svc_gap.h"
#include "services/gatt/ble_svc_gatt.h"

static const char *TAG = "musedive.host";

void ble_store_config_init(void);

static uint8_t s_own_addr_type;
static int64_t s_last_disconnect_us;
static int gap_event(struct ble_gap_event *ev, void *arg);

static void notify_pair_gatt_changed(void)
{
    uint16_t start_handle = advp_pair_svc_start_handle();
    if (start_handle == 0) {
        ESP_LOGW(TAG, "pair service handle not found; skipping Service Changed");
        return;
    }
    /* Pair is registered after AdvLink and HID (Battery is appended after Pair), so invalidating
     * [start_handle, 0xFFFF] refreshes cached iOS GATT tables without disturbing HID/AdvLink.
     * New services must be appended at the end of SERVICES[], never inserted, or bonded
     * iPhones keep stale handles for everything after the insertion point. */
    ble_svc_gatt_changed(start_handle, 0xFFFF);
    ESP_LOGI(TAG, "GATT Service Changed sent: handles=0x%04x..0xffff", start_handle);
}

/* Flags, HID 0x1812, the AdvLink UUID and the appearance take 29 of the 31 bytes; the name goes in the scan
 * response. Static UUID structs keep pointers valid across re-advertise calls.
 * Two-stage cadence: fast (20-30 ms) for 60 s after boot/disconnect for rapid iOS reconnection, then
 * power-saving (100-152.5 ms) indefinitely via BLE_GAP_EVENT_ADV_COMPLETE. */
#define ADV_FAST_DURATION_MS 60000
#define ADV_SLOW_ITVL_MIN 160 /* 100.0 ms (units of 0.625 ms) */
#define ADV_SLOW_ITVL_MAX 244 /* 152.5 ms (units of 0.625 ms) */

static void advertise(bool fast)
{
    static const ble_uuid16_t hid = BLE_UUID16_INIT(0x1812);
    static ble_uuid128_t svc = { .u.type = BLE_UUID_TYPE_128 };
    memcpy(svc.value, advp_adv_uuid128(), sizeof(svc.value));

    struct ble_hs_adv_fields f = { 0 };
    f.flags = BLE_HS_ADV_F_DISC_GEN | BLE_HS_ADV_F_BREDR_UNSUP;
    f.uuids16 = &hid;
    f.num_uuids16 = 1;
    f.uuids128 = &svc;
    f.num_uuids128 = 1;
    f.appearance = ADVP_APPEARANCE;
    f.appearance_is_present = 1;
    int rc = ble_gap_adv_set_fields(&f);

    struct ble_hs_adv_fields rsp = { 0 };
    const char *name = ble_svc_gap_device_name();
    rsp.name = (const uint8_t *)name;
    rsp.name_len = (uint8_t)strlen(name);
    rsp.name_is_complete = 1;
    if (rc == 0) rc = ble_gap_adv_rsp_set_fields(&rsp);

    struct ble_gap_adv_params params = {
        .conn_mode = BLE_GAP_CONN_MODE_UND,
        .disc_mode = BLE_GAP_DISC_MODE_GEN,
        .itvl_min = fast ? BLE_GAP_ADV_ITVL_MS(20) : ADV_SLOW_ITVL_MIN,
        .itvl_max = fast ? BLE_GAP_ADV_ITVL_MS(30) : ADV_SLOW_ITVL_MAX,
    };
    int32_t duration = fast ? ADV_FAST_DURATION_MS : BLE_HS_FOREVER;
    if (rc == 0) rc = ble_gap_adv_start(s_own_addr_type, NULL, duration, &params, gap_event, NULL);
    if (rc != 0 && rc != BLE_HS_EALREADY) ESP_LOGE(TAG, "advertising failed: %d", rc);
}

/* Setup advertisement on the public address (same identity as HID): flags + complete
 * 128-bit setup UUID + complete local name "MG-dive" = 30 B, empty scan response. */
bool advp_pair_adv_start(void)
{
    notify_pair_gatt_changed();
    if (ble_gap_adv_active()) {
        int stop_rc = ble_gap_adv_stop();
        ESP_LOGI(TAG, "pair adv pre-stop rc=%d", stop_rc);
    }

    static ble_uuid128_t svc = { .u.type = BLE_UUID_TYPE_128 };
    memcpy(svc.value, advp_pair_adv_uuid128(), sizeof(svc.value));

    struct ble_hs_adv_fields f = { 0 };
    f.flags = ADVP_PAIR_ADV_FLAGS;
    f.uuids128 = &svc;
    f.num_uuids128 = 1;
    f.uuids128_is_complete = 1;
    f.name = (const uint8_t *)ADVP_PAIR_ADV_NAME;
    f.name_len = (uint8_t)strlen(ADVP_PAIR_ADV_NAME);
    f.name_is_complete = 1;

    uint8_t expected[ADVP_PAIR_ADV_MAX_LEN];
    uint8_t encoded[BLE_HS_ADV_MAX_SZ];
    uint8_t encoded_len = 0;
    int exp_len = advp_pair_build_adv_payload(expected, sizeof(expected));
    int enc_rc = ble_hs_adv_set_fields(&f, encoded, &encoded_len, sizeof(encoded));
    if (exp_len < 0 || enc_rc != 0 || encoded_len != (uint8_t)exp_len ||
        memcmp(encoded, expected, (size_t)exp_len) != 0) {
        ESP_LOGW(TAG, "pair adv payload mismatch: exp=%d enc_rc=%d enc_len=%u", exp_len, enc_rc, encoded_len);
    }

    int rc = ble_gap_adv_set_fields(&f);
    if (rc == 0) {
        struct ble_hs_adv_fields rsp = { 0 };
        rc = ble_gap_adv_rsp_set_fields(&rsp);
    }
    struct ble_gap_adv_params params = {
        .conn_mode = BLE_GAP_CONN_MODE_UND,
        .disc_mode = BLE_GAP_DISC_MODE_GEN,
        .itvl_min = BLE_GAP_ADV_ITVL_MS(30),
        .itvl_max = BLE_GAP_ADV_ITVL_MS(60),
    };
    if (rc == 0) rc = ble_gap_adv_start(s_own_addr_type, NULL, BLE_HS_FOREVER, &params, gap_event, NULL);
    if (rc != 0 && rc != BLE_HS_EALREADY) {
        ESP_LOGE(TAG, "pair advertising failed: rc=%d", rc);
        return false;
    }
    ESP_LOGI(TAG, "pair advertising started: name=%s own_addr_type=%u payload=%uB rc=%d",
             ADVP_PAIR_ADV_NAME, s_own_addr_type, encoded_len, rc);
    return true;
}

void advp_pair_adv_stop(void)
{
    bool was_active = ble_gap_adv_active();
    int stop_rc = was_active ? ble_gap_adv_stop() : 0;
    advp_link_t link;
    advp_link(&link);
    ESP_LOGI(TAG, "pair advertising stopped: was_active=%d stop_rc=%d hid_connected=%d",
             was_active, stop_rc, link.connected);
    if (!link.connected) advertise(true);
}

static int gap_event(struct ble_gap_event *ev, void *arg)
{
    (void)arg;
    /* Avoid serial-logging every HID/reply NOTIFY_TX in the host task, which stalls ACL pacing. */
    if (ev->type != BLE_GAP_EVENT_NOTIFY_TX) ESP_LOGI(TAG, "GAP ev: type=%d", ev->type);
    if (ev->type == BLE_GAP_EVENT_REPEAT_PAIRING) {
        if (advp_is_pair_conn(ev->repeat_pairing.conn_handle)) return BLE_GAP_REPEAT_PAIRING_IGNORE;
        if (!advp_trust_enrolment_possible()) {
            ESP_LOGW(TAG, "repeat pairing rejected: enrolment window closed");
            return BLE_GAP_REPEAT_PAIRING_IGNORE;
        }
        /* The phone forgot the board ("Forget This Device") and pairs again: drop the old bond, take the new. */
        struct ble_gap_conn_desc d;
        if (ble_gap_conn_find(ev->repeat_pairing.conn_handle, &d) == 0) ble_store_util_delete_peer(&d.peer_id_addr);
        return BLE_GAP_REPEAT_PAIRING_RETRY;
    }
    int rc = advp_gap_event(ev);
    if (ev->type == BLE_GAP_EVENT_CONNECT && ev->connect.status == 0 && s_last_disconnect_us > 0) {
        int64_t ms = (esp_timer_get_time() - s_last_disconnect_us) / 1000;
        s_last_disconnect_us = 0;
        ESP_LOGI(TAG, "BLE reconnected in %lld ms", (long long)ms);
    }
    if (ev->type == BLE_GAP_EVENT_DISCONNECT || (ev->type == BLE_GAP_EVENT_CONNECT && ev->connect.status != 0)) {
        if (ev->type == BLE_GAP_EVENT_DISCONNECT) s_last_disconnect_us = esp_timer_get_time();
        advp_link_t link;
        advp_link(&link);
        if (!link.connected) advertise(true);
    } else if (ev->type == BLE_GAP_EVENT_ADV_COMPLETE) {
        advp_link_t link;
        advp_link(&link);
        if (!link.connected && !advp_pair_is_active()) advertise(false);
    }
    return rc;
}

static void on_sync(void)
{
    int rc = ble_hs_util_ensure_addr(0);
    if (rc == 0) {
        if (ble_hs_id_copy_addr(BLE_ADDR_PUBLIC, NULL, NULL) == 0) {
            s_own_addr_type = BLE_OWN_ADDR_PUBLIC;
        } else {
            rc = ble_hs_id_infer_auto(0, &s_own_addr_type);
        }
    }
    if (rc != 0) {
        ESP_LOGE(TAG, "no usable Bluetooth address: %d", rc);
        return;
    }
    ESP_LOGI(TAG, "BLE synced: own_addr_type=%u", s_own_addr_type);
    notify_pair_gatt_changed();
    advertise(true);
}

static void on_reset(int reason)
{
    ESP_LOGW(TAG, "host reset: %d", reason);
    advp_on_host_reset();
}

static void host_task(void *arg)
{
    (void)arg;
    nimble_port_run();
    nimble_port_freertos_deinit();
}

void musedive_host_start(void)
{
    ESP_ERROR_CHECK(nimble_port_init());
    ble_svc_gap_init();
    ble_svc_gatt_init();
    ble_svc_gap_device_appearance_set(ADVP_APPEARANCE);
    const struct ble_gatt_svc_def *svcs = advp_services();
    ESP_ERROR_CHECK(ble_gatts_count_cfg(svcs));
    ESP_ERROR_CHECK(ble_gatts_add_svcs(svcs));
    /* Just Works: the board has no display or keypad, and a HID host only needs a bonded, encrypted link. */
    ble_hs_cfg.sm_io_cap = BLE_SM_IO_CAP_NO_IO;
    advp_configure_host();
    ble_hs_cfg.sync_cb = on_sync;
    ble_hs_cfg.reset_cb = on_reset;
    ble_hs_cfg.store_status_cb = advp_store_status;
    ble_store_config_init();
    nimble_port_freertos_init(host_task);
}
