/* GATT/HID service layout modeled on the Muse Gadget SDK (esp32/components/muse_gadget_ble/mg_hogp.c,
 * commit 6a1630e), Copyright (c) Meta Platforms, Inc. and affiliates. Licensed under the Apache License,
 * Version 2.0. Modified for AgentFlick. */

#include "advp.h"
#include "advp_internal.h"
#include "advp_pair.h"

#include <string.h>

#include "esp_log.h"
#include "host/ble_gatt.h"
#include "host/ble_hs.h"
#include "host/ble_uuid.h"

static const char *TAG = "advp.gatt";

/* 6e400001-a9e8-4b1b-9c39-6d6f8a3cXXXX, little-endian: the service the MuseDive app already looks for. */
#define ADVP_UUID(x) \
    BLE_UUID128_INIT(x, 0x00, 0x3c, 0x8a, 0x6f, 0x6d, 0x39, 0x9c, 0x1b, 0x4b, 0xe8, 0xa9, 0x01, 0x00, 0x40, 0x6e)
static const ble_uuid128_t SVC_UUID = ADVP_UUID(0x00);
static const ble_uuid128_t CMD_UUID = ADVP_UUID(0x01);
static const ble_uuid128_t REPLY_UUID = ADVP_UUID(0x02);
static const ble_uuid128_t STATUS_UUID = ADVP_UUID(0x03);
static const ble_uuid128_t NET_UUID = ADVP_UUID(0x05);

/* Community Pairing v5 setup service (7fdd3d1c-38ea-46cf-8b46-314ecf5f240c), little-endian. */
static const ble_uuid128_t PAIR_SVC_UUID =
    BLE_UUID128_INIT(ADVP_PAIR_SVC_UUID128_LE_INIT);
/* rx (write): 4d593029-28a2-4a6e-a1f0-3c2d5e8f9b01 */
static const ble_uuid128_t PAIR_RX_UUID =
    BLE_UUID128_INIT(0x01, 0x9b, 0x8f, 0x5e, 0x2d, 0x3c, 0xf0, 0xa1,
                     0x6e, 0x4a, 0xa2, 0x28, 0x29, 0x30, 0x59, 0x4d);
/* tx (notify + read): d75dc4ca-7b2b-4e9c-8f0a-1d2e3f4a5b6c */
static const ble_uuid128_t PAIR_TX_UUID =
    BLE_UUID128_INIT(0x6c, 0x5b, 0x4a, 0x3f, 0x2e, 0x1d, 0x0a, 0x8f,
                     0x9c, 0x4e, 0x2b, 0x7b, 0xca, 0xc4, 0x5d, 0xd7);

#define CMD_MAX 510   /* the app's lines are at most this long (one ATT long write) */

/* The descriptor the phone paired against under the earlier firmware (TinyUSB's mouse, keyboard and consumer
 * templates with report ids 1 to 3), byte for byte: iOS keeps the map it read at pairing. */
static const uint8_t REPORT_MAP[] = {
    0x05, 0x01, 0x09, 0x02, 0xA1, 0x01, 0x85, REPORT_MOUSE, 0x09, 0x01, 0xA1, 0x00,
    0x05, 0x09, 0x19, 0x01, 0x29, 0x05, 0x15, 0x00, 0x25, 0x01, 0x95, 0x05, 0x75, 0x01, 0x81, 0x02,
    0x95, 0x01, 0x75, 0x03, 0x81, 0x01,
    0x05, 0x01, 0x09, 0x30, 0x09, 0x31, 0x15, 0x81, 0x25, 0x7F, 0x95, 0x02, 0x75, 0x08, 0x81, 0x06,
    0x09, 0x38, 0x15, 0x81, 0x25, 0x7F, 0x95, 0x01, 0x75, 0x08, 0x81, 0x06,
    0x05, 0x0C, 0x0A, 0x38, 0x02, 0x15, 0x81, 0x25, 0x7F, 0x95, 0x01, 0x75, 0x08, 0x81, 0x06,
    0xC0, 0xC0,
    0x05, 0x01, 0x09, 0x06, 0xA1, 0x01, 0x85, REPORT_KEYBOARD,
    0x05, 0x07, 0x19, 0xE0, 0x29, 0xE7, 0x15, 0x00, 0x25, 0x01, 0x95, 0x08, 0x75, 0x01, 0x81, 0x02,
    0x95, 0x01, 0x75, 0x08, 0x81, 0x01,
    0x05, 0x08, 0x19, 0x01, 0x29, 0x05, 0x95, 0x05, 0x75, 0x01, 0x91, 0x02, 0x95, 0x01, 0x75, 0x03, 0x91, 0x01,
    0x05, 0x07, 0x19, 0x00, 0x2A, 0xFF, 0x00, 0x15, 0x00, 0x26, 0xFF, 0x00, 0x95, 0x06, 0x75, 0x08, 0x81, 0x00,
    0xC0,
    0x05, 0x0C, 0x09, 0x01, 0xA1, 0x01, 0x85, REPORT_CONSUMER,
    0x15, 0x00, 0x26, 0xFF, 0x03, 0x19, 0x00, 0x2A, 0xFF, 0x03, 0x95, 0x01, 0x75, 0x10, 0x81, 0x00,
    0xC0,
    /* Dive Yue: single-contact Touch Screen digitizer (Usage Page 0x0D), absolute 0..10000.
     * iOS-only layout (Accessibility > Zoom ON at 1x); In Range (0x32) and Contact Count Maximum (0x55)
     * are intentionally omitted so the descriptor stays byte-for-byte identical to existing iOS pairings
     * (Windows/Android hosts may require them). */
    0x05, 0x0D, 0x09, 0x04, 0xA1, 0x01, 0x85, REPORT_TOUCH,
    0x09, 0x22, 0xA1, 0x02,
    0x09, 0x42, 0x15, 0x00, 0x25, 0x01, 0x75, 0x01, 0x95, 0x01, 0x81, 0x02,
    0x75, 0x07, 0x95, 0x01, 0x81, 0x03,
    0x09, 0x51, 0x75, 0x08, 0x95, 0x01, 0x15, 0x00, 0x26, 0xFF, 0x00, 0x81, 0x02,
    0x05, 0x01, 0x09, 0x30, 0x15, 0x00, 0x26, 0x10, 0x27, 0x75, 0x10, 0x95, 0x01, 0x81, 0x02,
    0x09, 0x31, 0x81, 0x02,
    0xC0,
    0x05, 0x0D, 0x09, 0x54, 0x15, 0x00, 0x25, 0x01, 0x75, 0x08, 0x95, 0x01, 0x81, 0x02,
    0xC0,
    /* Dive Yue: Unicode (Usage Page 0x10) under a Generic Desktop Keyboard application collection, one
     * 16-bit array slot: each report is one UTF-16 code unit, 0 releases. The logical maximum is the
     * signed-safe 4-byte form (65535); a 2-byte 0xFFFF would read as -1. Surrogate halves are sent as
     * two successive reports, never side by side. Layout informed by ios-hid-unicode (GPL-3.0-or-later;
     * descriptor layout only, reimplemented). */
    0x05, 0x01, 0x09, 0x06, 0xA1, 0x01, 0x85, REPORT_UNICODE,
    0x05, 0x10, 0x15, 0x00, 0x27, 0xFF, 0xFF, 0x00, 0x00,
    0x19, 0x00, 0x2A, 0xFF, 0xFF, 0x75, 0x10, 0x95, 0x01, 0x81, 0x00,
    0xC0,
};

advp_handles_t advp_handles;
uint8_t advp_keyboard_leds;

const uint8_t *advp_adv_uuid128(void)
{
    return SVC_UUID.value;
}

const uint8_t *advp_pair_adv_uuid128(void)
{
    return PAIR_SVC_UUID.value;
}

uint16_t advp_pair_svc_start_handle(void)
{
    uint16_t handle = 0;
    return ble_gatts_find_svc(&PAIR_SVC_UUID.u, &handle) == 0 ? handle : 0;
}

static int append(struct os_mbuf *om, const void *data, size_t len)
{
    return os_mbuf_append(om, data, (uint16_t)len) == 0 ? 0 : BLE_ATT_ERR_INSUFFICIENT_RES;
}

static int app_access(uint16_t conn, uint16_t attr, struct ble_gatt_access_ctxt *ctxt, void *arg)
{
    (void)attr;
    const ble_uuid_t *uuid = ctxt->chr->uuid;
    (void)arg;
    if (ble_uuid_cmp(uuid, &CMD_UUID.u) == 0) {
        char line[CMD_MAX + 1];
        uint16_t len = 0;
        if (ble_hs_mbuf_to_flat(ctxt->om, line, CMD_MAX, &len) != 0) return BLE_ATT_ERR_INVALID_ATTR_VALUE_LEN;
        line[len] = '\0';
        /* A link that is not the enrolled phone gets no answer at all, as before: nothing to probe. */
        if (advp_trusted(conn) && len) {
            const char *id, *json;
            size_t id_len;
            if (advp_pair_split_line(line, &id, &id_len, &json)) {
                ESP_LOGI(TAG, "pair cmd write on AdvLink: conn=%u len=%u", conn, len);
                bool ok = advp_pair_handle_line(line);
                advp_pair_zero(line, sizeof(line));
                if (!ok) return BLE_ATT_ERR_WRITE_NOT_PERMITTED;
            } else {
                if (!advp_queue_app_command(line)) {
                    ESP_LOGW(TAG, "cmd queue full: dropping write (conn=%u len=%u)", conn, len);
                    return BLE_ATT_ERR_INSUFFICIENT_RES;
                }
            }
        }
        return 0;
    }
    if (ctxt->op == BLE_GATT_ACCESS_OP_WRITE_CHR) return advp_trusted(conn) ? 0 : BLE_ATT_ERR_WRITE_NOT_PERMITTED;   /* net: nothing to configure */
    if (!advp_trusted(conn)) return append(ctxt->om, "{}", 2);
    if (ble_uuid_cmp(uuid, &STATUS_UUID.u) == 0) {
        char json[200];
        int n = advp_status_now(json, sizeof(json));
        return append(ctxt->om, json, n > 0 && n < (int)sizeof(json) ? (size_t)n : 0);
    }
    static const char net[] = "{\"mode\":\"muse\"}";
    return append(ctxt->om, net, sizeof(net) - 1);
}

typedef struct {
    uint8_t id, type;   /* Report Reference: 1 input, 2 output */
} report_ref_t;
static const report_ref_t REF_MOUSE = { REPORT_MOUSE, 1 }, REF_KEYBOARD = { REPORT_KEYBOARD, 1 },
                          REF_CONSUMER = { REPORT_CONSUMER, 1 }, REF_TOUCH = { REPORT_TOUCH, 1 },
                          REF_UNICODE = { REPORT_UNICODE, 1 }, REF_LEDS = { REPORT_KEYBOARD, 2 };

static int ref_access(uint16_t conn, uint16_t attr, struct ble_gatt_access_ctxt *ctxt, void *arg)
{
    (void)conn;
    (void)attr;
    return append(ctxt->om, arg, sizeof(report_ref_t));
}

static int report_access(uint16_t conn, uint16_t attr, struct ble_gatt_access_ctxt *ctxt, void *arg)
{
    (void)conn;
    (void)attr;
    const report_ref_t *ref = arg;
    if (ctxt->op == BLE_GATT_ACCESS_OP_WRITE_CHR) {
        uint16_t len = 0;
        return ble_hs_mbuf_to_flat(ctxt->om, &advp_keyboard_leds, 1, &len) == 0 ? 0 : BLE_ATT_ERR_INVALID_ATTR_VALUE_LEN;
    }
    static const uint8_t zero[8];
    size_t len = ref->type == 2 ? 1 : ref->id == REPORT_MOUSE ? 5 : ref->id == REPORT_KEYBOARD ? 8 : ref->id == REPORT_TOUCH ? 7 : 2   /* consumer and unicode are both 2 */;
    return append(ctxt->om, ref->type == 2 ? &advp_keyboard_leds : zero, len);
}

static int pair_access(uint16_t conn, uint16_t attr, struct ble_gatt_access_ctxt *ctxt, void *arg)
{
    (void)attr;
    (void)arg;
    const ble_uuid_t *uuid = ctxt->chr->uuid;
    uint8_t buf[ADVP_PAIR_MAX_CHUNK];

    if (ble_uuid_cmp(uuid, &PAIR_RX_UUID.u) == 0 && ctxt->op == BLE_GATT_ACCESS_OP_WRITE_CHR) {
        uint16_t pkt_len = OS_MBUF_PKTLEN(ctxt->om);
        uint16_t len = 0;
        if (ble_hs_mbuf_to_flat(ctxt->om, buf, sizeof(buf), &len) != 0) {
            ESP_LOGW(TAG, "pair rx write too large: conn=%u len=%u max=%u", conn, pkt_len, (unsigned)sizeof(buf));
            advp_pair_zero(buf, sizeof(buf));
            return BLE_ATT_ERR_INVALID_ATTR_VALUE_LEN;
        }
        /* No per-chunk log here: serial logging in the host task during a
         * write-without-response burst stalls ACL RX processing. */
        bool ok = advp_pair_on_rx(conn, buf, len);
        advp_pair_zero(buf, sizeof(buf));
        return ok ? 0 : BLE_ATT_ERR_WRITE_NOT_PERMITTED;
    }
    if (ble_uuid_cmp(uuid, &PAIR_TX_UUID.u) == 0 && ctxt->op == BLE_GATT_ACCESS_OP_READ_CHR) {
        size_t len = 0;
        if (!advp_pair_on_tx_read(conn, buf, sizeof(buf), &len)) {
            ESP_LOGW(TAG, "pair tx read denied: conn=%u", conn);
            return BLE_ATT_ERR_READ_NOT_PERMITTED;
        }
        ESP_LOGI(TAG, "pair tx read: conn=%u len=%zu", conn, len);
        int rc = append(ctxt->om, buf, len);
        advp_pair_zero(buf, sizeof(buf));
        return rc;
    }
    ESP_LOGW(TAG, "pair access rejected: conn=%u op=%u", conn, ctxt->op);
    return BLE_ATT_ERR_UNLIKELY;
}

static int hid_access(uint16_t conn, uint16_t attr, struct ble_gatt_access_ctxt *ctxt, void *arg)
{
    (void)conn;
    (void)attr;
    (void)arg;
    if (ctxt->op == BLE_GATT_ACCESS_OP_WRITE_CHR) return 0;   /* suspend, protocol mode: report protocol only */
    switch (ble_uuid_u16(ctxt->chr->uuid)) {
    case 0x2A4A: {
        static const uint8_t info[4] = { 0x11, 0x01, 0x00, 0x03 };   /* HID 1.11, as the earlier firmware */
        return append(ctxt->om, info, sizeof(info));
    }
    case 0x2A4B:
        return append(ctxt->om, REPORT_MAP, sizeof(REPORT_MAP));
    case 0x2A4E: {
        static const uint8_t report_protocol = 1;
        return append(ctxt->om, &report_protocol, 1);
    }
    default:
        return BLE_ATT_ERR_UNLIKELY;
    }
}

static int battery_access(uint16_t conn, uint16_t attr, struct ble_gatt_access_ctxt *ctxt, void *arg)
{
    (void)conn;
    (void)attr;
    (void)arg;
    if (ctxt->op != BLE_GATT_ACCESS_OP_READ_CHR) return BLE_ATT_ERR_UNLIKELY;
    int pct = advp_battery_percent();
    if (pct < 0 || pct > 100) return BLE_ATT_ERR_READ_NOT_PERMITTED;
    uint8_t val = (uint8_t)pct;
    return append(ctxt->om, &val, 1);
}

#define REPORT_REF(r)                                                                           \
    (struct ble_gatt_dsc_def[])                                                                 \
    {                                                                                           \
        { .uuid = BLE_UUID16_DECLARE(0x2908), .att_flags = BLE_ATT_F_READ, .access_cb = ref_access, \
          .arg = (void *)&(r) },                                                                \
        { 0 },                                                                                  \
    }
#define F_INPUT (BLE_GATT_CHR_F_READ | BLE_GATT_CHR_F_READ_ENC | BLE_GATT_CHR_F_NOTIFY)

static const struct ble_gatt_svc_def SERVICES[] = {
    {
        .type = BLE_GATT_SVC_TYPE_PRIMARY,
        .uuid = &SVC_UUID.u,
        .characteristics = (struct ble_gatt_chr_def[]){
            { .uuid = &CMD_UUID.u, .access_cb = app_access,
              .flags = BLE_GATT_CHR_F_WRITE | BLE_GATT_CHR_F_WRITE_NO_RSP | BLE_GATT_CHR_F_WRITE_ENC },
            { .uuid = &REPLY_UUID.u, .access_cb = app_access, .val_handle = &advp_handles.reply,
              .flags = BLE_GATT_CHR_F_NOTIFY },
            { .uuid = &STATUS_UUID.u, .access_cb = app_access, .val_handle = &advp_handles.status,
              .flags = BLE_GATT_CHR_F_NOTIFY | BLE_GATT_CHR_F_READ | BLE_GATT_CHR_F_READ_ENC },
            { .uuid = &NET_UUID.u, .access_cb = app_access,
              .flags = BLE_GATT_CHR_F_READ | BLE_GATT_CHR_F_READ_ENC | BLE_GATT_CHR_F_WRITE | BLE_GATT_CHR_F_WRITE_ENC },
            { 0 },
        },
    },
    {
        .type = BLE_GATT_SVC_TYPE_PRIMARY,
        .uuid = BLE_UUID16_DECLARE(0x1812),
        .characteristics = (struct ble_gatt_chr_def[]){
            { .uuid = BLE_UUID16_DECLARE(0x2A4A), .access_cb = hid_access, .flags = BLE_GATT_CHR_F_READ },
            { .uuid = BLE_UUID16_DECLARE(0x2A4B), .access_cb = hid_access,
              .flags = BLE_GATT_CHR_F_READ | BLE_GATT_CHR_F_READ_ENC },
            { .uuid = BLE_UUID16_DECLARE(0x2A4C), .access_cb = hid_access,
              .flags = BLE_GATT_CHR_F_WRITE_NO_RSP | BLE_GATT_CHR_F_WRITE_ENC },
            { .uuid = BLE_UUID16_DECLARE(0x2A4E), .access_cb = hid_access,
              .flags = BLE_GATT_CHR_F_READ | BLE_GATT_CHR_F_READ_ENC |
                       BLE_GATT_CHR_F_WRITE_NO_RSP | BLE_GATT_CHR_F_WRITE_ENC },
            { .uuid = BLE_UUID16_DECLARE(0x2A4D), .access_cb = report_access, .arg = (void *)&REF_MOUSE,
              .flags = F_INPUT, .val_handle = &advp_handles.input[REPORT_MOUSE], .descriptors = REPORT_REF(REF_MOUSE) },
            { .uuid = BLE_UUID16_DECLARE(0x2A4D), .access_cb = report_access, .arg = (void *)&REF_KEYBOARD,
              .flags = F_INPUT, .val_handle = &advp_handles.input[REPORT_KEYBOARD], .descriptors = REPORT_REF(REF_KEYBOARD) },
            { .uuid = BLE_UUID16_DECLARE(0x2A4D), .access_cb = report_access, .arg = (void *)&REF_CONSUMER,
              .flags = F_INPUT, .val_handle = &advp_handles.input[REPORT_CONSUMER], .descriptors = REPORT_REF(REF_CONSUMER) },
            { .uuid = BLE_UUID16_DECLARE(0x2A4D), .access_cb = report_access, .arg = (void *)&REF_TOUCH,
              .flags = F_INPUT, .val_handle = &advp_handles.input[REPORT_TOUCH], .descriptors = REPORT_REF(REF_TOUCH) },
            { .uuid = BLE_UUID16_DECLARE(0x2A4D), .access_cb = report_access, .arg = (void *)&REF_UNICODE,
              .flags = F_INPUT, .val_handle = &advp_handles.input[REPORT_UNICODE], .descriptors = REPORT_REF(REF_UNICODE) },
            { .uuid = BLE_UUID16_DECLARE(0x2A4D), .access_cb = report_access, .arg = (void *)&REF_LEDS,
              .flags = BLE_GATT_CHR_F_READ | BLE_GATT_CHR_F_READ_ENC | BLE_GATT_CHR_F_WRITE |
                       BLE_GATT_CHR_F_WRITE_NO_RSP | BLE_GATT_CHR_F_WRITE_ENC,
              .descriptors = REPORT_REF(REF_LEDS) },
            { 0 },
        },
    },
    {
        .type = BLE_GATT_SVC_TYPE_PRIMARY,
        .uuid = &PAIR_SVC_UUID.u,
        .characteristics = (struct ble_gatt_chr_def[]){
            /* No _ENC flags: Community Pairing v5 encrypts at the app layer and does not bond. */
            { .uuid = &PAIR_RX_UUID.u, .access_cb = pair_access, .val_handle = &advp_handles.pair_rx,
              .flags = BLE_GATT_CHR_F_WRITE | BLE_GATT_CHR_F_WRITE_NO_RSP },
            { .uuid = &PAIR_TX_UUID.u, .access_cb = pair_access, .val_handle = &advp_handles.pair_tx,
              .flags = BLE_GATT_CHR_F_READ | BLE_GATT_CHR_F_NOTIFY },
            { 0 },
        },
    },
    /* Battery stays after Pair: inserting it earlier shifted pair_rx/pair_tx handles and
     * broke bonded iPhones' cached GATT tables (Service Changed only covered the new pair
     * range). New services must be appended at the end, never inserted. */
    {
        .type = BLE_GATT_SVC_TYPE_PRIMARY,
        .uuid = BLE_UUID16_DECLARE(0x180F),
        .characteristics = (struct ble_gatt_chr_def[]){
            { .uuid = BLE_UUID16_DECLARE(0x2A19), .access_cb = battery_access, .val_handle = &advp_handles.battery,
              .flags = BLE_GATT_CHR_F_READ | BLE_GATT_CHR_F_READ_ENC | BLE_GATT_CHR_F_NOTIFY },
            { 0 },
        },
    },
    { 0 },
};

const struct ble_gatt_svc_def *advp_services(void)
{
    return SERVICES;
}
