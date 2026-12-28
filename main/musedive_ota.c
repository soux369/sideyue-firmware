#include "musedive.h"

#include "advp.h"
#include "advp_ota.h"

#include <stdio.h>
#include <string.h>

#include "esp_log.h"
#include "esp_ota_ops.h"
#include "esp_partition.h"
#include "esp_system.h"
#include "esp_timer.h"
#include "psa/crypto.h"

static const char *TAG = "musedive.ota";

/* PLACEHOLDER PUBLIC KEY ONLY — NEVER COMMIT A PRIVATE KEY.
 * Replace with your board-distribution ECDSA P-256 (secp256r1) uncompressed public key
 * (65 bytes: 0x04 || X[32] || Y[32]) before shipping signed OTA releases.
 * While this remains a placeholder (all zeros), OTA updates fail closed with "key_unconfigured". */
static const uint8_t MUSEDIVE_OTA_PUBKEY[ADVP_OTA_PUBKEY_LEN] = { 0 };

static advp_ota_t s_ota;
static const esp_partition_t *s_update_part;
static esp_ota_handle_t s_ota_handle;
static bool s_handle_open;
static psa_hash_operation_t s_hash_op = PSA_HASH_OPERATION_INIT;
static bool s_hash_active;
static esp_timer_handle_t s_reboot_timer;
static bool s_crypto_ready;

static void emit_progress(int pct)
{
    char line[32];
    if (advp_ota_format_progress(pct, line, sizeof(line)) > 0) {
        advp_post_reply_line(line);
    }
}

static void emit_done(void)
{
    char line[16];
    if (advp_ota_format_done(line, sizeof(line)) > 0) {
        advp_post_reply_line(line);
    }
}

static void emit_err(advp_ota_err_t err)
{
    char line[48];
    if (advp_ota_format_err(err, line, sizeof(line)) > 0) {
        advp_post_reply_line(line);
    }
}

static void abort_resources(void)
{
    if (s_hash_active) {
        psa_hash_abort(&s_hash_op);
        s_hash_op = psa_hash_operation_init();
        s_hash_active = false;
    }
    if (s_handle_open) {
        esp_ota_abort(s_ota_handle);
        s_handle_open = false;
        s_ota_handle = 0;
    }
    s_update_part = NULL;
}

static void fail_ota(advp_ota_err_t err, char *reply, size_t cap)
{
    abort_resources();
    advp_ota_mark_error(&s_ota, err);
    emit_err(err);
    snprintf(reply, cap, "err ota %s", advp_ota_err_str(err));
}

static void reboot_cb(void *arg)
{
    (void)arg;
    ESP_LOGI(TAG, "rebooting into updated OTA partition");
    esp_restart();
}

static bool verify_ecdsa_p256(const uint8_t pubkey[ADVP_OTA_PUBKEY_LEN],
                              const uint8_t sha256[ADVP_OTA_SHA256_LEN],
                              const uint8_t *sig, size_t sig_len, void *ctx)
{
    (void)ctx;
    if (!s_crypto_ready || !pubkey || !sha256 || !sig || sig_len < ADVP_OTA_SIG_RAW_LEN) {
        return false;
    }
    /* Expect raw 64-byte r||s signature for PSA_ALG_ECDSA(PSA_ALG_SHA_256). */
    if (sig_len != ADVP_OTA_SIG_RAW_LEN) {
        ESP_LOGW(TAG, "unsupported signature length %zu (expected %d raw r||s)", sig_len, ADVP_OTA_SIG_RAW_LEN);
        return false;
    }

    psa_key_attributes_t attr = PSA_KEY_ATTRIBUTES_INIT;
    psa_set_key_type(&attr, PSA_KEY_TYPE_ECC_PUBLIC_KEY(PSA_ECC_FAMILY_SECP_R1));
    psa_set_key_bits(&attr, 256);
    psa_set_key_usage_flags(&attr, PSA_KEY_USAGE_VERIFY_HASH);
    psa_set_key_algorithm(&attr, PSA_ALG_ECDSA(PSA_ALG_SHA_256));

    psa_key_id_t key_id = 0;
    psa_status_t st = psa_import_key(&attr, pubkey, ADVP_OTA_PUBKEY_LEN, &key_id);
    psa_reset_key_attributes(&attr);
    if (st != PSA_SUCCESS) {
        ESP_LOGE(TAG, "psa_import_key failed: %d", (int)st);
        return false;
    }

    st = psa_verify_hash(key_id, PSA_ALG_ECDSA(PSA_ALG_SHA_256),
                         sha256, ADVP_OTA_SHA256_LEN,
                         sig, sig_len);
    psa_destroy_key(key_id);
    if (st != PSA_SUCCESS) {
        ESP_LOGW(TAG, "signature verification failed: %d", (int)st);
        return false;
    }
    return true;
}

const char *advp_ota_status_state(void)
{
    return advp_ota_state_status_str(s_ota.state);
}

void musedive_ota_init(void)
{
    const esp_partition_t *next = esp_ota_get_next_update_partition(NULL);
    uint32_t max_size = next ? (uint32_t)next->size : 0;
    advp_ota_init(&s_ota, max_size);

    if (psa_crypto_init() == PSA_SUCCESS) {
        s_crypto_ready = true;
    } else {
        ESP_LOGE(TAG, "psa_crypto_init failed; OTA verification disabled");
    }

    if (advp_ota_pubkey_is_placeholder(MUSEDIVE_OTA_PUBKEY)) {
        ESP_LOGW(TAG, "OTA public key is a placeholder; signed OTA updates will fail closed until configured");
    }

    const esp_partition_t *running = esp_ota_get_running_partition();
    if (running) {
        esp_ota_img_states_t state = ESP_OTA_IMG_UNDEFINED;
        if (esp_ota_get_state_partition(running, &state) == ESP_OK && state == ESP_OTA_IMG_PENDING_VERIFY) {
            ESP_LOGW(TAG, "running OTA partition %s is PENDING_VERIFY; waiting for health confirmation", running->label);
        } else {
            ESP_LOGI(TAG, "running partition %s (offset 0x%lx, size 0x%lx), next OTA slot max %lu bytes",
                     running->label, (unsigned long)running->address, (unsigned long)running->size,
                     (unsigned long)max_size);
        }
    }
}

void musedive_ota_mark_app_valid(void)
{
    const esp_partition_t *running = esp_ota_get_running_partition();
    if (!running) return;
    esp_ota_img_states_t state = ESP_OTA_IMG_UNDEFINED;
    if (esp_ota_get_state_partition(running, &state) == ESP_OK && state == ESP_OTA_IMG_PENDING_VERIFY) {
        esp_err_t err = esp_ota_mark_app_valid_cancel_rollback();
        if (err == ESP_OK) {
            ESP_LOGI(TAG, "OTA image %s marked valid (rollback cancelled)", running->label);
        } else {
            ESP_LOGE(TAG, "failed to mark OTA image valid: %s", esp_err_to_name(err));
        }
    }
}

bool advp_cmd_ext(const char *verb, const char *rest, char *reply, size_t cap)
{
    if (strcmp(verb, "ota") != 0) return false;

    const char *sp = strchr(rest, ' ');
    size_t sub_len = sp ? (size_t)(sp - rest) : strlen(rest);
    const char *args = sp ? sp + 1 : "";

    if (sub_len == 0 || (sub_len == 6 && strncmp(rest, "status", 6) == 0)) {
        const char *st = advp_ota_state_status_str(s_ota.state);
        snprintf(reply, cap, "ok %s %lu/%lu %d%%",
                 st ? st : "idle",
                 (unsigned long)s_ota.received,
                 (unsigned long)s_ota.expected_size,
                 advp_ota_progress_pct(&s_ota));
        return true;
    }

    if (sub_len == 5 && strncmp(rest, "abort", 5) == 0) {
        abort_resources();
        advp_ota_abort(&s_ota);
        snprintf(reply, cap, "ok aborted");
        return true;
    }

    if (sub_len == 5 && strncmp(rest, "begin", 5) == 0) {
        if (!s_ota.max_size) {
            const esp_partition_t *next = esp_ota_get_next_update_partition(NULL);
            s_ota.max_size = next ? (uint32_t)next->size : 0;
        }
        advp_ota_begin_t req;
        advp_ota_err_t err = advp_ota_parse_begin(args, s_ota.max_size, &req);
        if (err != ADVP_OTA_OK) {
            emit_err(err);
            snprintf(reply, cap, "err ota %s", advp_ota_err_str(err));
            return true;
        }
        bool key_ok = !advp_ota_pubkey_is_placeholder(MUSEDIVE_OTA_PUBKEY);
        err = advp_ota_begin(&s_ota, &req, key_ok);
        if (err != ADVP_OTA_OK) {
            emit_err(err);
            snprintf(reply, cap, "err ota %s", advp_ota_err_str(err));
            return true;
        }

        const esp_partition_t *next = esp_ota_get_next_update_partition(NULL);
        if (!next) {
            fail_ota(ADVP_OTA_ERR_END_FAILED, reply, cap);
            return true;
        }
        esp_err_t e = esp_ota_begin(next, req.size, &s_ota_handle);
        if (e != ESP_OK) {
            ESP_LOGE(TAG, "esp_ota_begin failed: %s", esp_err_to_name(e));
            fail_ota(ADVP_OTA_ERR_WRITE_FAILED, reply, cap);
            return true;
        }
        s_update_part = next;
        s_handle_open = true;

        s_hash_op = psa_hash_operation_init();
        if (!s_crypto_ready || psa_hash_setup(&s_hash_op, PSA_ALG_SHA_256) != PSA_SUCCESS) {
            fail_ota(ADVP_OTA_ERR_END_FAILED, reply, cap);
            return true;
        }
        s_hash_active = true;

        emit_progress(0);
        s_ota.last_progress_pct = 0;
        snprintf(reply, cap, "ok begin %lu", (unsigned long)req.size);
        return true;
    }

    if (sub_len == 5 && strncmp(rest, "chunk", 5) == 0) {
        advp_ota_chunk_t chunk;
        advp_ota_err_t err = advp_ota_parse_chunk(args, &chunk);
        if (err != ADVP_OTA_OK) {
            fail_ota(err, reply, cap);
            return true;
        }
        err = advp_ota_check_chunk(&s_ota, chunk.offset, chunk.data_len);
        if (err != ADVP_OTA_OK) {
            emit_err(err);
            snprintf(reply, cap, "err ota %s", advp_ota_err_str(err));
            return true;
        }
        if (!s_handle_open || !s_hash_active) {
            fail_ota(ADVP_OTA_ERR_NOT_STARTED, reply, cap);
            return true;
        }
        esp_err_t e = esp_ota_write(s_ota_handle, chunk.data, chunk.data_len);
        if (e != ESP_OK) {
            ESP_LOGE(TAG, "esp_ota_write failed at %lu: %s", (unsigned long)chunk.offset, esp_err_to_name(e));
            fail_ota(ADVP_OTA_ERR_WRITE_FAILED, reply, cap);
            return true;
        }
        if (psa_hash_update(&s_hash_op, chunk.data, chunk.data_len) != PSA_SUCCESS) {
            fail_ota(ADVP_OTA_ERR_WRITE_FAILED, reply, cap);
            return true;
        }
        int pct = 0;
        if (advp_ota_chunk_committed(&s_ota, chunk.data_len, &pct)) {
            emit_progress(pct);
        }
        snprintf(reply, cap, "ok chunk %lu", (unsigned long)s_ota.received);
        return true;
    }

    if (sub_len == 6 && strncmp(rest, "finish", 6) == 0) {
        advp_ota_err_t err = advp_ota_prepare_verify(&s_ota);
        if (err != ADVP_OTA_OK) {
            emit_err(err);
            snprintf(reply, cap, "err ota %s", advp_ota_err_str(err));
            return true;
        }
        if (!s_handle_open || !s_hash_active || !s_update_part) {
            fail_ota(ADVP_OTA_ERR_NOT_STARTED, reply, cap);
            return true;
        }

        uint8_t actual_hash[ADVP_OTA_SHA256_LEN];
        size_t hash_len = 0;
        psa_status_t pst = psa_hash_finish(&s_hash_op, actual_hash, sizeof(actual_hash), &hash_len);
        s_hash_op = psa_hash_operation_init();
        s_hash_active = false;
        if (pst != PSA_SUCCESS || hash_len != ADVP_OTA_SHA256_LEN) {
            fail_ota(ADVP_OTA_ERR_HASH_MISMATCH, reply, cap);
            return true;
        }

        err = advp_ota_verify(&s_ota, MUSEDIVE_OTA_PUBKEY, actual_hash, verify_ecdsa_p256, NULL);
        if (err != ADVP_OTA_OK) {
            fail_ota(err, reply, cap);
            return true;
        }

        esp_err_t e = esp_ota_end(s_ota_handle);
        s_handle_open = false;
        s_ota_handle = 0;
        if (e != ESP_OK) {
            ESP_LOGE(TAG, "esp_ota_end failed: %s", esp_err_to_name(e));
            fail_ota(ADVP_OTA_ERR_END_FAILED, reply, cap);
            return true;
        }
        e = esp_ota_set_boot_partition(s_update_part);
        s_update_part = NULL;
        if (e != ESP_OK) {
            ESP_LOGE(TAG, "esp_ota_set_boot_partition failed: %s", esp_err_to_name(e));
            fail_ota(ADVP_OTA_ERR_END_FAILED, reply, cap);
            return true;
        }

        advp_ota_mark_done(&s_ota);
        emit_done();
        snprintf(reply, cap, "ok done");

        if (!s_reboot_timer) {
            const esp_timer_create_args_t args_t = { .callback = reboot_cb, .name = "ota_reboot" };
            if (esp_timer_create(&args_t, &s_reboot_timer) != ESP_OK) {
                s_reboot_timer = NULL;
            }
        }
        if (s_reboot_timer) {
            esp_timer_stop(s_reboot_timer);
            esp_timer_start_once(s_reboot_timer, 500000); /* 500 ms so BLE reply flushes */
        }
        return true;
    }

    emit_err(ADVP_OTA_ERR_USAGE);
    snprintf(reply, cap, "err ota usage");
    return true;
}
