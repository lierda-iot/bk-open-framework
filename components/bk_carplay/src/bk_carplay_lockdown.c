/* SPDX-License-Identifier: GPL-3.0-or-later */
/*
 * Target BK7259 Apple Lockdown Pairing + TLS 1.2 + StartService(com.apple.carkit.service).
 * Adapted from CarPlay-Tab5 (main/lockdown_client.cpp) to pure C11 + bk_port + psa_mbedtls + EasyFlash.
 */
#include "bk_carplay_lockdown.h"
#include "bk_carplay_usbmux.h"
#include "bk_port_mem.h"
#include "bk_port_os.h"

#if defined(CONFIG_USBH_APPLE_CARPLAY) && CONFIG_USBH_APPLE_CARPLAY

#include <stdio.h>
#include <string.h>

#include <components/log.h>
#include <driver/flash_partition.h>
#include <os/os.h>

#include "mbedtls/base64.h"
#include "mbedtls/ctr_drbg.h"
#include "mbedtls/error.h"
#include "mbedtls/pk.h"
#include "mbedtls/platform.h"
#include "mbedtls/platform_util.h"
#include "mbedtls/rsa.h"
#include "mbedtls/sha256.h"
#include "mbedtls/ssl.h"
#include "mbedtls/x509_crt.h"

#define TAG "cp_lockdown"
#define LD_LOGI(...) BK_LOGI(TAG, ##__VA_ARGS__)
#define LD_LOGW(...) BK_LOGW(TAG, ##__VA_ARGS__)
#define LD_LOGE(...) BK_LOGE(TAG, ##__VA_ARGS__)

#define LD_PLIST_BUF_CAP 16384U
#define LD_LABEL_XML     "<key>Label</key><string>BK7259_CarPlay</string>"

static bk_cp_lockdown_cb_t s_ld_cb = NULL;
static void *s_ld_ctx = NULL;
static uint32_t s_ld_gate = 0U;
static uint32_t s_ld_emit_gen = 0U;
static int s_iap2_ncm_if = 3;
static const bk_cp_auth_provider_t *s_iap2_auth = NULL;
static void (*s_iap2_evt_cb)(bk_cp_iap2_evt_t evt, uint32_t generation, const char *detail, void *ctx) = NULL;
static void *s_iap2_evt_ctx = NULL;

void bk_carplay_lockdown_set_cb(bk_cp_lockdown_cb_t cb, void *ctx)
{
    s_ld_cb = cb;
    s_ld_ctx = ctx;
}

void bk_carplay_lockdown_set_iap2_cfg(int ncm_interface,
                                      const bk_cp_auth_provider_t *auth_provider,
                                      void (*on_iap2_event)(bk_cp_iap2_evt_t evt,
                                                            uint32_t generation,
                                                            const char *detail,
                                                            void *ctx),
                                      void *iap2_ctx)
{
    s_iap2_ncm_if = ncm_interface;
    s_iap2_auth = auth_provider;
    s_iap2_evt_cb = on_iap2_event;
    s_iap2_evt_ctx = iap2_ctx;
}

bool bk_carplay_lockdown_is_running(void)
{
    return bk_cp_ld_gate_busy(__atomic_load_n(&s_ld_gate, __ATOMIC_ACQUIRE));
}

static void emit_evt(bk_cp_lockdown_evt_t evt, uint16_t port, bool ssl, const char *detail)
{
    if (s_ld_cb != NULL) {
        s_ld_cb(evt, s_ld_emit_gen, port, ssl, detail, s_ld_ctx);
    }
}

static mbedtls_ctr_drbg_context s_drbg;
static bool s_drbg_ready = false;

static int entropy_seed_cb(void *ctx, unsigned char *out, size_t len)
{
    (void)ctx;
    return (bk_port_get_random(out, len) == BK_OK) ? 0 : -1;
}

static bool ensure_drbg_seeded(void)
{
    if (s_drbg_ready) {
        return true;
    }
    mbedtls_ctr_drbg_init(&s_drbg);
    static const unsigned char k_pers[] = "bk7259_carplay_lockdown";
    int rc = mbedtls_ctr_drbg_seed(&s_drbg, entropy_seed_cb, NULL, k_pers, sizeof(k_pers) - 1U);
    if (rc != 0) {
        LD_LOGE("ctr_drbg_seed failed rc=-0x%x\r\n", (unsigned)(-rc));
        return false;
    }
    s_drbg_ready = true;
    return true;
}

static int rng_cb(void *ctx, unsigned char *out, size_t len)
{
    (void)ctx;
    if (s_drbg_ready) {
        return mbedtls_ctr_drbg_random(&s_drbg, out, len);
    }
    return (bk_port_get_random(out, len) == BK_OK) ? 0 : -1;
}

static bool gen_uuid(char out[37])
{
    uint8_t r[16];
    if (bk_port_get_random(r, sizeof(r)) != BK_OK) {
        return false;
    }
    bk_cp_uuid_v4_from_bytes(r, out);
    return true;
}

static bool pubkey_sha256(mbedtls_pk_context *key, uint8_t out[32])
{
    uint8_t der[1024];
    int n = mbedtls_pk_write_pubkey_der(key, der, sizeof(der));
    if (n <= 0) {
        return false;
    }
    return mbedtls_sha256(der + sizeof(der) - (size_t)n, (size_t)n, out, 0) == 0;
}

#define LD_FLASH_PART        BK_PARTITION_USR_CONFIG
#define LD_FLASH_SLOT_SIZE   8192U /* 2 x 4KB sectors; holds sizeof(ld_flash_slot_t) (~6.8KB) */
#define LD_FLASH_SLOT_MAGIC  0x43505332U /* "CPS2" */

typedef struct {
    bk_cp_pair_record_t rec;
    uint32_t crc32;
} ld_flash_legacy_slot_t;

typedef struct {
    uint32_t slot_magic;
    uint32_t seq;
    bk_cp_pair_record_t rec;
    uint32_t crc32;
} ld_flash_slot_t;

static uint32_t s_flash_active_seq = 0U;
static int s_flash_active_slot = -1;

static uint32_t calc_crc32(const void *data, size_t len)
{
    const uint8_t *p = (const uint8_t *)data;
    uint32_t crc = 0xFFFFFFFFU;
    for (size_t i = 0U; i < len; ++i) {
        crc ^= p[i];
        for (int b = 0; b < 8; ++b) {
            crc = (crc >> 1) ^ (0xEDB88320U & (uint32_t)(-(int32_t)(crc & 1U)));
        }
    }
    return ~crc;
}

static uint32_t flash_slot_count(void)
{
    bk_logic_partition_t *pt = bk_flash_partition_get_info(LD_FLASH_PART);
    if (pt != NULL && pt->partition_length >= (LD_FLASH_SLOT_SIZE * 2U)) {
        return 2U;
    }
    return 1U;
}

static bool load_pair_record(const uint8_t phone_hash[32], bk_cp_pair_record_t *rec)
{
    ld_flash_slot_t *slot = (ld_flash_slot_t *)bk_port_calloc(1U, sizeof(*slot), BK_MEM_CAP_PSRAM, "cp_fl_r");
    if (slot == NULL) {
        return false;
    }
    uint32_t nslots = flash_slot_count();
    bool ok = false;
    uint32_t best_seq = 0U;
    int best_idx = -1;

    for (uint32_t idx = 0U; idx < nslots; ++idx) {
        uint32_t off = idx * LD_FLASH_SLOT_SIZE;
        if (bk_flash_partition_read(LD_FLASH_PART, (uint8_t *)slot, off, sizeof(*slot)) != BK_OK) {
            continue;
        }
        if (slot->slot_magic != LD_FLASH_SLOT_MAGIC) {
            continue;
        }
        uint32_t expect = calc_crc32(&slot->seq, sizeof(slot->seq) + sizeof(slot->rec));
        if (slot->crc32 == expect &&
            bk_cp_pair_record_valid(&slot->rec) &&
            memcmp(slot->rec.phone_key_hash, phone_hash, 32U) == 0) {
            if (!ok || slot->seq >= best_seq) {
                memcpy(rec, &slot->rec, sizeof(*rec));
                best_seq = slot->seq;
                best_idx = (int)idx;
                ok = true;
            }
        }
    }
    if (ok) {
        s_flash_active_seq = best_seq;
        s_flash_active_slot = best_idx;
    } else {
        /* Backward-compatible read of legacy single-slot format at offset 0. */
        ld_flash_legacy_slot_t *leg = (ld_flash_legacy_slot_t *)slot;
        if (bk_flash_partition_read(LD_FLASH_PART, (uint8_t *)leg, 0U, sizeof(*leg)) == BK_OK) {
            uint32_t expect = calc_crc32(&leg->rec, sizeof(leg->rec));
            if (leg->crc32 == expect &&
                bk_cp_pair_record_valid(&leg->rec) &&
                memcmp(leg->rec.phone_key_hash, phone_hash, 32U) == 0) {
                memcpy(rec, &leg->rec, sizeof(*rec));
                s_flash_active_seq = 0U;
                s_flash_active_slot = 0;
                ok = true;
                LD_LOGI("Flash loaded legacy PairRecord from USR_CONFIG slot=0\r\n");
            }
        }
        if (!ok) {
            memset(rec, 0, sizeof(*rec));
        }
    }
    mbedtls_platform_zeroize(slot, sizeof(*slot));
    bk_port_free(slot);
    return ok;
}

static bool flash_slot_image_valid(const ld_flash_slot_t *slot)
{
    if (slot->slot_magic == LD_FLASH_SLOT_MAGIC) {
        uint32_t expect = calc_crc32(&slot->seq, sizeof(slot->seq) + sizeof(slot->rec));
        return slot->crc32 == expect && bk_cp_pair_record_valid(&slot->rec);
    }
    const ld_flash_legacy_slot_t *leg = (const ld_flash_legacy_slot_t *)slot;
    uint32_t expect = calc_crc32(&leg->rec, sizeof(leg->rec));
    return leg->crc32 == expect && bk_cp_pair_record_valid(&leg->rec);
}

static bool save_pair_record(const bk_cp_pair_record_t *rec)
{
    ld_flash_slot_t *slot = (ld_flash_slot_t *)bk_port_calloc(1U, sizeof(*slot), BK_MEM_CAP_PSRAM, "cp_fl_w");
    if (slot == NULL) {
        return false;
    }
    uint32_t nslots = flash_slot_count();
    uint32_t target_idx = (nslots > 1U && s_flash_active_slot == 0) ? 1U : 0U;
    uint32_t next_seq = s_flash_active_seq + 1U;
    uint32_t off = target_idx * LD_FLASH_SLOT_SIZE;

    if (nslots < 2U) {
        /* A failed read is treated as "might be valid" so we do not erase blind. */
        bool only_valid = true;
        if (bk_flash_partition_read(LD_FLASH_PART, (uint8_t *)slot, off, sizeof(*slot)) == BK_OK) {
            only_valid = flash_slot_image_valid(slot);
        }
        if (!bk_cp_pair_save_may_erase(nslots, only_valid)) {
            LD_LOGW("Flash save refused: single slot already holds a PairRecord\r\n");
            mbedtls_platform_zeroize(slot, sizeof(*slot));
            bk_port_free(slot);
            return false;
        }
    }

    slot->slot_magic = LD_FLASH_SLOT_MAGIC;
    slot->seq = next_seq;
    memcpy(&slot->rec, rec, sizeof(*rec));
    slot->crc32 = calc_crc32(&slot->seq, sizeof(slot->seq) + sizeof(slot->rec));

    bk_err_t err = bk_flash_partition_erase(LD_FLASH_PART, off, LD_FLASH_SLOT_SIZE);
    if (err == BK_OK) {
        err = bk_flash_partition_write(LD_FLASH_PART, (const uint8_t *)slot, off, sizeof(*slot));
    }
    mbedtls_platform_zeroize(slot, sizeof(*slot));
    bk_port_free(slot);

    if (err != BK_OK) {
        LD_LOGW("Flash save PairRecord failed err=%d\r\n", (int)err);
        return false;
    }
    s_flash_active_seq = next_seq;
    s_flash_active_slot = (int)target_idx;
    LD_LOGI("Flash saved PairRecord (%uB -> USR_CONFIG slot=%u seq=%u)\r\n",
            (unsigned)sizeof(*slot), (unsigned)target_idx, (unsigned)next_seq);
    return true;
}

static bool build_cert_pem(mbedtls_pk_context *subject,
                           mbedtls_pk_context *issuer,
                           const char *subject_name,
                           bool is_ca,
                           bool with_ski,
                           char *out_pem,
                           size_t out_cap)
{
    mbedtls_x509write_cert crt;
    mbedtls_x509write_crt_init(&crt);
    mbedtls_x509write_crt_set_version(&crt, MBEDTLS_X509_CRT_VERSION_3);
    mbedtls_x509write_crt_set_md_alg(&crt, MBEDTLS_MD_SHA256);
    mbedtls_x509write_crt_set_subject_key(&crt, subject);
    mbedtls_x509write_crt_set_issuer_key(&crt, issuer);

    unsigned char serial = 1U;
    int rc = mbedtls_x509write_crt_set_issuer_name(&crt, "CN=BK7259_CarPlay Root");
    if (rc == 0) {
        rc = mbedtls_x509write_crt_set_subject_name(&crt, subject_name);
    }
    if (rc == 0) {
        rc = mbedtls_x509write_crt_set_serial_raw(&crt, &serial, 1U);
    }
    if (rc == 0) {
        rc = mbedtls_x509write_crt_set_validity(&crt, "20250101000000", "20360101000000");
    }
    if (rc == 0) {
        rc = mbedtls_x509write_crt_set_basic_constraints(&crt, is_ca ? 1 : 0, -1);
    }
    if (rc == 0 && !is_ca) {
        rc = mbedtls_x509write_crt_set_key_usage(
            &crt, MBEDTLS_X509_KU_DIGITAL_SIGNATURE | MBEDTLS_X509_KU_KEY_ENCIPHERMENT);
    }
    if (rc == 0 && with_ski) {
        rc = mbedtls_x509write_crt_set_subject_key_identifier(&crt);
    }
    if (rc == 0) {
        rc = mbedtls_x509write_crt_pem(&crt, (unsigned char *)out_pem, out_cap, rng_cb, NULL);
    }
    mbedtls_x509write_crt_free(&crt);
    if (rc != 0) {
        LD_LOGE("x509 cert gen failed rc=-0x%x\r\n", (unsigned)(-rc));
        return false;
    }
    return true;
}

static bool generate_pair_record(bk_cp_pair_record_t *rec, const char *phone_pub_pem, size_t phone_pub_len)
{
    mbedtls_pk_context root_k, host_k, dev_k;
    mbedtls_pk_init(&root_k);
    mbedtls_pk_init(&host_k);
    mbedtls_pk_init(&dev_k);

    bool ok = false;
    int rc = mbedtls_pk_parse_public_key(&dev_k, (const unsigned char *)phone_pub_pem, phone_pub_len + 1U);
    if (rc != 0 || !mbedtls_pk_can_do(&dev_k, MBEDTLS_PK_RSA) || mbedtls_pk_get_bitlen(&dev_k) != 2048U) {
        LD_LOGE("Unsupported phone public key rc=-0x%x\r\n", (unsigned)(-rc));
        goto cleanup;
    }

    uint8_t hash[32];
    if (!pubkey_sha256(&dev_k, hash)) {
        LD_LOGE("Failed to hash phone public key\r\n");
        goto cleanup;
    }

    memset(rec, 0, sizeof(*rec));
    rec->magic = BK_CP_PAIR_RECORD_MAGIC;
    memcpy(rec->phone_key_hash, hash, sizeof(hash));
    if (!gen_uuid(rec->host_id) || !gen_uuid(rec->buid)) {
        goto cleanup;
    }

    uint64_t t0 = bk_port_get_time_ms();
    LD_LOGI("Generating RSA-2048 pair identity (keep phone connected)...\r\n");
    rc = mbedtls_pk_setup(&root_k, mbedtls_pk_info_from_type(MBEDTLS_PK_RSA));
    if (rc == 0) {
        rc = mbedtls_rsa_gen_key(mbedtls_pk_rsa(root_k), rng_cb, NULL, 2048U, 65537);
    }
    LD_LOGI("RSA-2048 root_k done rc=%d (%u ms)\r\n", rc, (unsigned)(bk_port_get_time_ms() - t0));
    bk_port_sleep_ms(10U);
    uint64_t t1 = bk_port_get_time_ms();
    if (rc == 0) {
        rc = mbedtls_pk_setup(&host_k, mbedtls_pk_info_from_type(MBEDTLS_PK_RSA));
    }
    if (rc == 0) {
        rc = mbedtls_rsa_gen_key(mbedtls_pk_rsa(host_k), rng_cb, NULL, 2048U, 65537);
    }
    LD_LOGI("RSA-2048 host_k done rc=%d (%u ms)\r\n", rc, (unsigned)(bk_port_get_time_ms() - t1));
    if (rc == 0) {
        rc = mbedtls_pk_write_key_pem(&root_k, (unsigned char *)rec->root_key, sizeof(rec->root_key));
    }
    if (rc != 0) {
        LD_LOGE("RSA-2048 keygen failed rc=-0x%x\r\n", (unsigned)(-rc));
        goto cleanup;
    }

    if (!build_cert_pem(&root_k, &root_k, "CN=BK7259_CarPlay Root", true, false, rec->root_cert, sizeof(rec->root_cert)) ||
        !build_cert_pem(&host_k, &root_k, "CN=BK7259_CarPlay Host", false, false, rec->host_cert, sizeof(rec->host_cert)) ||
        !build_cert_pem(&dev_k, &root_k, "CN=BK7259_CarPlay Phone", false, true, rec->device_cert, sizeof(rec->device_cert))) {
        goto cleanup;
    }

    /* Self-check generated certificates */
    const char *certs[3] = { rec->root_cert, rec->host_cert, rec->device_cert };
    for (size_t i = 0; i < 3U; ++i) {
        mbedtls_x509_crt chk;
        mbedtls_x509_crt_init(&chk);
        rc = mbedtls_x509_crt_parse(&chk, (const unsigned char *)certs[i], strlen(certs[i]) + 1U);
        mbedtls_x509_crt_free(&chk);
        if (rc != 0) {
            LD_LOGE("Generated cert[%u] self-check failed rc=-0x%x\r\n", (unsigned)i, (unsigned)(-rc));
            goto cleanup;
        }
    }

    (void)save_pair_record(rec);
    LD_LOGI("RSA-2048 pair identity ready (no key material logged)\r\n");
    ok = true;

cleanup:
    mbedtls_pk_free(&root_k);
    mbedtls_pk_free(&host_k);
    mbedtls_pk_free(&dev_k);
    return ok;
}

/* ---- Plaintext & TLS Stream abstraction ---- */

typedef struct {
    uint32_t token;
    bool use_tls;
    mbedtls_ssl_context ssl;
    mbedtls_ssl_config conf;
    mbedtls_x509_crt cert;
    mbedtls_pk_context key;
    uint8_t expected_phone_hash[32];
} ld_stream_t;

static int tls_send_cb(void *ctx, const unsigned char *buf, size_t len)
{
    ld_stream_t *s = (ld_stream_t *)ctx;
    return bk_cp_mux_stream_write(s->token, buf, len) ? (int)len : MBEDTLS_ERR_SSL_INTERNAL_ERROR;
}

static int tls_recv_cb(void *ctx, unsigned char *buf, size_t len)
{
    ld_stream_t *s = (ld_stream_t *)ctx;
    int n = bk_cp_mux_stream_read(s->token, buf, len, 20U);
    if (n > 0) {
        return n;
    }
    return (n < 0) ? MBEDTLS_ERR_SSL_CONN_EOF : MBEDTLS_ERR_SSL_WANT_READ;
}

static int tls_verify_cb(void *ctx, mbedtls_x509_crt *crt, int depth, uint32_t *flags)
{
    ld_stream_t *s = (ld_stream_t *)ctx;
    if (depth == 0) {
        uint8_t hash[32];
        if (!pubkey_sha256(&crt->pk, hash) || memcmp(hash, s->expected_phone_hash, 32U) != 0) {
            return MBEDTLS_ERR_X509_CERT_VERIFY_FAILED;
        }
    }
    *flags = 0U;
    return 0;
}

static void ld_stream_init(ld_stream_t *s, uint32_t token)
{
    memset(s, 0, sizeof(*s));
    s->token = token;
    mbedtls_ssl_init(&s->ssl);
    mbedtls_ssl_config_init(&s->conf);
    mbedtls_x509_crt_init(&s->cert);
    mbedtls_pk_init(&s->key);
}

static void ld_stream_close(ld_stream_t *s)
{
    if (s->use_tls) {
        mbedtls_ssl_free(&s->ssl);
        mbedtls_ssl_config_free(&s->conf);
        mbedtls_x509_crt_free(&s->cert);
        mbedtls_pk_free(&s->key);
        s->use_tls = false;
    }
    if (s->token != 0U) {
        bk_cp_mux_stream_close(s->token);
        s->token = 0U;
    }
}

static bool ld_stream_upgrade_tls(ld_stream_t *s, const bk_cp_pair_record_t *rec, const char *name)
{
    memcpy(s->expected_phone_hash, rec->phone_key_hash, 32U);
    int rc = mbedtls_x509_crt_parse(&s->cert, (const unsigned char *)rec->root_cert, strlen(rec->root_cert) + 1U);
    if (rc == 0) {
        rc = mbedtls_pk_parse_key(&s->key,
                                  (const unsigned char *)rec->root_key,
                                  strlen(rec->root_key) + 1U,
                                  NULL, 0U, rng_cb, NULL);
    }
    if (rc == 0) {
        rc = mbedtls_ssl_config_defaults(&s->conf,
                                         MBEDTLS_SSL_IS_CLIENT,
                                         MBEDTLS_SSL_TRANSPORT_STREAM,
                                         MBEDTLS_SSL_PRESET_DEFAULT);
    }
    if (rc != 0) {
        LD_LOGE("TLS[%s] config failed rc=-0x%x\r\n", name, (unsigned)(-rc));
        return false;
    }

    mbedtls_ssl_conf_rng(&s->conf, rng_cb, NULL);
    mbedtls_ssl_conf_ca_chain(&s->conf, &s->cert, NULL);
    mbedtls_ssl_conf_authmode(&s->conf, MBEDTLS_SSL_VERIFY_REQUIRED);
    mbedtls_ssl_conf_verify(&s->conf, tls_verify_cb, s);
    mbedtls_ssl_conf_min_tls_version(&s->conf, MBEDTLS_SSL_VERSION_TLS1_2);
    mbedtls_ssl_conf_max_tls_version(&s->conf, MBEDTLS_SSL_VERSION_TLS1_2);

    rc = mbedtls_ssl_conf_own_cert(&s->conf, &s->cert, &s->key);
    if (rc == 0) {
        rc = mbedtls_ssl_setup(&s->ssl, &s->conf);
    }
    if (rc == 0) {
        rc = mbedtls_ssl_set_hostname(&s->ssl, "Device");
    }
    if (rc != 0) {
        LD_LOGE("TLS[%s] setup failed rc=-0x%x\r\n", name, (unsigned)(-rc));
        return false;
    }

    mbedtls_ssl_set_bio(&s->ssl, s, tls_send_cb, tls_recv_cb, NULL);
    s->use_tls = true;

    uint64_t t0 = bk_port_get_time_ms();
    uint64_t deadline = t0 + 20000U;
    while (!mbedtls_ssl_is_handshake_over(&s->ssl) && bk_port_get_time_ms() < deadline) {
        rc = mbedtls_ssl_handshake_step(&s->ssl);
        if (rc != 0 && rc != MBEDTLS_ERR_SSL_WANT_READ && rc != MBEDTLS_ERR_SSL_WANT_WRITE) {
            break;
        }
        bk_port_sleep_ms(2U);
    }

    if (rc == 0 && mbedtls_ssl_is_handshake_over(&s->ssl)) {
        LD_LOGI("TLS_READY[%s] ver=%s cipher=%s ms=%u\r\n",
                name,
                mbedtls_ssl_get_version(&s->ssl),
                mbedtls_ssl_get_ciphersuite(&s->ssl),
                (unsigned)(bk_port_get_time_ms() - t0));
        return true;
    }

    char errbuf[96];
    mbedtls_strerror(rc ? rc : MBEDTLS_ERR_SSL_TIMEOUT, errbuf, sizeof(errbuf));
    LD_LOGE("TLS[%s] handshake failed rc=-0x%x (%s)\r\n", name, (unsigned)(-rc), errbuf);
    return false;
}

static bool ld_stream_write(ld_stream_t *s, const uint8_t *data, size_t len)
{
    if (!s->use_tls) {
        return bk_cp_mux_stream_write(s->token, data, len);
    }
    size_t pos = 0U;
    uint64_t deadline = bk_port_get_time_ms() + 10000U;
    while (pos < len && bk_port_get_time_ms() < deadline) {
        size_t chunk = len - pos;
        if (chunk > 2048U) {
            chunk = 2048U;
        }
        int n = mbedtls_ssl_write(&s->ssl, data + pos, chunk);
        if (n > 0) {
            pos += (size_t)n;
        } else if (n == MBEDTLS_ERR_SSL_WANT_READ || n == MBEDTLS_ERR_SSL_WANT_WRITE) {
            bk_port_sleep_ms(2U);
        } else {
            return false;
        }
    }
    return pos == len;
}

static bool ld_stream_read_exact(ld_stream_t *s, uint8_t *out, size_t len, uint32_t timeout_ms)
{
    size_t pos = 0U;
    uint64_t deadline = bk_port_get_time_ms() + timeout_ms;
    while (pos < len && bk_port_get_time_ms() < deadline) {
        int n;
        if (!s->use_tls) {
            n = bk_cp_mux_stream_read(s->token, out + pos, len - pos, 100U);
        } else {
            n = mbedtls_ssl_read(&s->ssl, out + pos, len - pos);
            if (n == MBEDTLS_ERR_SSL_WANT_READ || n == MBEDTLS_ERR_SSL_WANT_WRITE) {
                bk_port_sleep_ms(2U);
                continue;
            }
        }
        if (n < 0) {
            return false;
        }
        pos += (size_t)n;
    }
    return pos == len;
}

static bool ld_plist_rpc(ld_stream_t *s,
                         const char *body_xml,
                         char *tx_buf,
                         size_t tx_cap,
                         char *rx_buf,
                         size_t rx_cap,
                         uint32_t timeout_ms)
{
    int wn = snprintf(tx_buf, tx_cap,
                      "<?xml version=\"1.0\" encoding=\"UTF-8\"?>"
                      "<plist version=\"1.0\"><dict>%s</dict></plist>",
                      body_xml);
    if (wn <= 0 || (size_t)wn >= tx_cap) {
        return false;
    }
    uint32_t sz = (uint32_t)wn;
    uint8_t hdr[4] = {
        (uint8_t)(sz >> 24), (uint8_t)(sz >> 16),
        (uint8_t)(sz >> 8), (uint8_t)sz,
    };
    if (!ld_stream_write(s, hdr, 4U) || !ld_stream_write(s, (const uint8_t *)tx_buf, sz)) {
        LD_LOGE("Plist TX failed\r\n");
        return false;
    }
    if (!ld_stream_read_exact(s, hdr, 4U, timeout_ms)) {
        LD_LOGE("Plist RX header timeout/EOF\r\n");
        return false;
    }
    uint32_t rlen = ((uint32_t)hdr[0] << 24) | ((uint32_t)hdr[1] << 16) |
                    ((uint32_t)hdr[2] << 8) | (uint32_t)hdr[3];
    if (rlen == 0U || rlen >= rx_cap) {
        LD_LOGE("Invalid plist reply len=%u\r\n", (unsigned)rlen);
        return false;
    }
    if (!ld_stream_read_exact(s, (uint8_t *)rx_buf, rlen, timeout_ms)) {
        LD_LOGE("Incomplete plist reply (%u bytes)\r\n", (unsigned)rlen);
        return false;
    }
    rx_buf[rlen] = '\0';
    return strstr(rx_buf, "</plist>") != NULL;
}

static bool ld_set_buid(ld_stream_t *s, const bk_cp_pair_record_t *rec,
                        char *tx, size_t tx_cap, char *rx, size_t rx_cap)
{
    char body[256];
    snprintf(body, sizeof(body),
             LD_LABEL_XML
             "<key>Request</key><string>SetValue</string>"
             "<key>Key</key><string>UntrustedHostBUID</string>"
             "<key>Value</key><string>%s</string>",
             rec->buid);
    char err[64];
    return ld_plist_rpc(s, body, tx, tx_cap, rx, rx_cap, 10000U) &&
           !bk_cp_plist_get_error(rx, err, sizeof(err));
}

static bool ld_get_device_pubkey(ld_stream_t *s, char *out_pem, size_t out_cap, size_t *out_len,
                                 char *tx, size_t tx_cap, char *rx, size_t rx_cap)
{
    static const char k_body[] =
        LD_LABEL_XML
        "<key>Request</key><string>GetValue</string>"
        "<key>Key</key><string>DevicePublicKey</string>";
    char err[64];
    if (!ld_plist_rpc(s, k_body, tx, tx_cap, rx, rx_cap, 10000U) ||
        bk_cp_plist_get_error(rx, err, sizeof(err))) {
        LD_LOGW("DevicePublicKey unavailable (unlock phone)\r\n");
        return false;
    }

    char *b64 = (char *)bk_port_malloc(2048U, BK_MEM_CAP_PSRAM, "cp_b64");
    if (b64 == NULL) {
        return false;
    }
    bool ok = false;
    if (bk_cp_plist_get_text(rx, "Value", "data", b64, 2048U)) {
        /* Strip whitespace in-place */
        size_t w = 0U;
        for (size_t i = 0U; b64[i] != '\0'; ++i) {
            char c = b64[i];
            if (c != ' ' && c != '\n' && c != '\r' && c != '\t') {
                b64[w++] = c;
            }
        }
        size_t decoded_len = 0U;
        if (mbedtls_base64_decode((unsigned char *)out_pem, out_cap - 1U, &decoded_len,
                                  (const unsigned char *)b64, w) == 0 && decoded_len > 0U) {
            out_pem[decoded_len] = '\0';
            *out_len = decoded_len;
            ok = true;
        }
    }
    bk_port_free(b64);
    return ok;
}

static bool append_b64_data_elem(char *dst, size_t cap, size_t *pos, const char *key, const char *pem)
{
    size_t pem_len = strlen(pem);
    size_t b64_need = ((pem_len + 2U) / 3U) * 4U + 1U;
    unsigned char *b64 = (unsigned char *)bk_port_malloc(b64_need, BK_MEM_CAP_PSRAM, "cp_b64e");
    if (b64 == NULL) {
        return false;
    }
    size_t written = 0U;
    int rc = mbedtls_base64_encode(b64, b64_need, &written, (const unsigned char *)pem, pem_len);
    bool ok = false;
    if (rc == 0) {
        b64[written] = '\0';
        int n = snprintf(dst + *pos, cap - *pos, "<key>%s</key><data>%s</data>", key, (const char *)b64);
        if (n > 0 && (size_t)n < cap - *pos) {
            *pos += (size_t)n;
            ok = true;
        }
    }
    bk_port_free(b64);
    return ok;
}

static bool run_pair_loop(bk_cp_pair_record_t *rec, uint32_t gen,
                          char *body, size_t body_cap,
                          char *tx, size_t tx_cap, char *rx, size_t rx_cap)
{
    size_t pos = 0U;
    int n = snprintf(body, body_cap,
                     LD_LABEL_XML
                     "<key>Request</key><string>Pair</string>"
                     "<key>ProtocolVersion</key><string>2</string>"
                     "<key>PairingOptions</key><dict><key>ExtendedPairingErrors</key><true/></dict>"
                     "<key>PairRecord</key><dict>");
    if (n <= 0 || (size_t)n >= body_cap) {
        return false;
    }
    pos = (size_t)n;
    if (!append_b64_data_elem(body, body_cap, &pos, "DeviceCertificate", rec->device_cert) ||
        !append_b64_data_elem(body, body_cap, &pos, "HostCertificate", rec->host_cert) ||
        !append_b64_data_elem(body, body_cap, &pos, "RootCertificate", rec->root_cert)) {
        return false;
    }
    n = snprintf(body + pos, body_cap - pos,
                 "<key>HostID</key><string>%s</string>"
                 "<key>SystemBUID</key><string>%s</string></dict>",
                 rec->host_id, rec->buid);
    if (n <= 0 || (size_t)n >= body_cap - pos) {
        return false;
    }

    uint64_t deadline = bk_port_get_time_ms() + 180000U;
    char last_err[64] = {0};

    while (bk_cp_mux_alive(gen) && bk_port_get_time_ms() < deadline) {
        uint32_t tok = bk_cp_mux_stream_open(BK_CP_USBMUX_LOCKDOWN_PORT, gen, 5000U);
        if (tok == 0U) {
            return false;
        }
        ld_stream_t s;
        ld_stream_init(&s, tok);
        bool rpc_ok = ld_set_buid(&s, rec, tx, tx_cap, rx, rx_cap) &&
                      ld_plist_rpc(&s, body, tx, tx_cap, rx, rx_cap, 15000U);
        ld_stream_close(&s);
        if (!rpc_ok) {
            return false;
        }

        char err[64];
        if (!bk_cp_plist_get_error(rx, err, sizeof(err))) {
            char op[32];
            if (!bk_cp_plist_get_text(rx, "Request", "string", op, sizeof(op)) || strcmp(op, "Pair") != 0) {
                LD_LOGE("Invalid Pair response\r\n");
                return false;
            }
            rec->trusted = 1U;
            (void)save_pair_record(rec);
            LD_LOGI("PAIR_OK identity saved for this iPhone!\r\n");
            emit_evt(BK_CP_LOCKDOWN_EVT_PAIRED, 0U, false, "PAIR_OK");
            return true;
        }

        if (strcmp(err, "PairingDialogResponsePending") != 0 &&
            strcmp(err, "PasswordProtected") != 0) {
            LD_LOGE("Pair rejected: %s\r\n", err);
            emit_evt(BK_CP_LOCKDOWN_EVT_ERROR, 0U, false, err);
            return false;
        }
        if (strcmp(last_err, err) != 0) {
            LD_LOGW("%s: unlock iPhone and tap Trust\r\n", err);
            snprintf(last_err, sizeof(last_err), "%s", err);
            emit_evt(BK_CP_LOCKDOWN_EVT_TRUST_PENDING, 0U, false, err);
        }
        bk_port_sleep_ms(1000U);
    }

    LD_LOGE("Pairing wait timed out\r\n");
    return false;
}

typedef struct {
    ld_stream_t *stream;
    uint32_t gen;
} carkit_tp_ctx_t;

static bool carkit_tp_write(void *ctx, const uint8_t *data, size_t len)
{
    carkit_tp_ctx_t *t = (carkit_tp_ctx_t *)ctx;
    return ld_stream_write(t->stream, data, len);
}

static int carkit_tp_read(void *ctx, uint8_t *out, size_t cap, uint32_t timeout_ms)
{
    carkit_tp_ctx_t *t = (carkit_tp_ctx_t *)ctx;
    if (!t->stream->use_tls) {
        return bk_cp_mux_stream_read(t->stream->token, out, cap, timeout_ms);
    }
    uint64_t deadline = bk_port_get_time_ms() + timeout_ms;
    do {
        int n = mbedtls_ssl_read(&t->stream->ssl, out, cap);
        if (n > 0) {
            return n;
        }
        if (n != MBEDTLS_ERR_SSL_WANT_READ && n != MBEDTLS_ERR_SSL_WANT_WRITE) {
            return -1;
        }
        bk_port_sleep_ms(2U);
    } while (bk_port_get_time_ms() < deadline);
    return 0;
}

static bool carkit_tp_alive(void *ctx)
{
    carkit_tp_ctx_t *t = (carkit_tp_ctx_t *)ctx;
    return bk_cp_mux_alive(t->gen);
}

static void run_lockdown_session(bk_cp_pair_record_t *rec, uint32_t gen,
                                 char *tx, size_t tx_cap, char *rx, size_t rx_cap)
{
    uint32_t tok = bk_cp_mux_stream_open(BK_CP_USBMUX_LOCKDOWN_PORT, gen, 5000U);
    if (tok == 0U) {
        LD_LOGE("StartSession TCP open failed\r\n");
        return;
    }

    ld_stream_t *ld = (ld_stream_t *)bk_port_calloc(1U, sizeof(ld_stream_t), BK_MEM_CAP_PSRAM, "cp_ld_tls");
    if (ld == NULL) {
        bk_cp_mux_stream_close(tok);
        return;
    }
    ld_stream_init(ld, tok);

    char body[320];
    snprintf(body, sizeof(body),
             LD_LABEL_XML
             "<key>Request</key><string>StartSession</string>"
             "<key>HostID</key><string>%s</string>"
             "<key>SystemBUID</key><string>%s</string>",
             rec->host_id, rec->buid);

    if (!ld_plist_rpc(ld, body, tx, tx_cap, rx, rx_cap, 10000U)) {
        goto done;
    }

    char err[64];
    if (bk_cp_plist_get_error(rx, err, sizeof(err))) {
        LD_LOGE("StartSession rejected: %s\r\n", err);
        if (strcmp(err, "InvalidHostID") == 0 || strcmp(err, "InvalidPairRecord") == 0) {
            rec->trusted = 0U;
            (void)save_pair_record(rec);
        }
        emit_evt(BK_CP_LOCKDOWN_EVT_ERROR, 0U, false, err);
        goto done;
    }

    bool enable_ssl = false;
    if (!bk_cp_plist_get_bool(rx, "EnableSessionSSL", &enable_ssl) || !enable_ssl) {
        LD_LOGE("StartSession did not enable TLS\r\n");
        goto done;
    }

    if (!ld_stream_upgrade_tls(ld, rec, "lockdown")) {
        emit_evt(BK_CP_LOCKDOWN_EVT_ERROR, 0U, false, "lockdown_tls_failed");
        goto done;
    }

    static const char k_qtype[] = LD_LABEL_XML "<key>Request</key><string>QueryType</string>";
    char svc_type[64];
    if (!ld_plist_rpc(ld, k_qtype, tx, tx_cap, rx, rx_cap, 10000U) ||
        bk_cp_plist_get_error(rx, err, sizeof(err)) ||
        !bk_cp_plist_get_text(rx, "Type", "string", svc_type, sizeof(svc_type)) ||
        strcmp(svc_type, "com.apple.mobile.lockdown") != 0) {
        LD_LOGE("Encrypted QueryType verification failed\r\n");
        goto done;
    }

    LD_LOGI("LOCKDOWN_TLS_QUERY_OK: encrypted Lockdown verified; starting CarKit\r\n");
    emit_evt(BK_CP_LOCKDOWN_EVT_TLS_READY, 0U, true, "LOCKDOWN_TLS_QUERY_OK");

    static const char k_start_carkit[] =
        "<key>Request</key><string>StartService</string>"
        "<key>Service</key><string>com.apple.carkit.service</string>";
    if (!ld_plist_rpc(ld, k_start_carkit, tx, tx_cap, rx, rx_cap, 10000U)) {
        goto done;
    }
    if (bk_cp_plist_get_error(rx, err, sizeof(err))) {
        LD_LOGE("StartService(carkit) rejected: %s\r\n", err);
        emit_evt(BK_CP_LOCKDOWN_EVT_ERROR, 0U, false, err);
        goto done;
    }

    uint16_t carkit_port = 0U;
    if (!bk_cp_plist_get_uint16(rx, "Port", &carkit_port)) {
        LD_LOGE("StartService(carkit) missing Port\r\n");
        goto done;
    }

    bool carkit_ssl = false;
    (void)bk_cp_plist_get_bool(rx, "EnableServiceSSL", &carkit_ssl);
    LD_LOGI("StartService(com.apple.carkit.service) OK: port=%u ssl=%d\r\n",
            (unsigned)carkit_port, carkit_ssl ? 1 : 0);

    uint32_t ck_tok = bk_cp_mux_stream_open(carkit_port, gen, 5000U);
    if (ck_tok == 0U) {
        LD_LOGE("CarKit TCP open port=%u failed\r\n", (unsigned)carkit_port);
        goto done;
    }

    ld_stream_t *ck = (ld_stream_t *)bk_port_calloc(1U, sizeof(ld_stream_t), BK_MEM_CAP_PSRAM, "cp_ck_tls");
    if (ck == NULL) {
        bk_cp_mux_stream_close(ck_tok);
        goto done;
    }
    ld_stream_init(ck, ck_tok);
    bool ck_ok = true;
    if (carkit_ssl) {
        ck_ok = ld_stream_upgrade_tls(ck, rec, "carkit");
    }
    if (ck_ok) {
        LD_LOGI("CARKIT_SERVICE_READY port=%u encrypted=%s; starting iAP2 control loop\r\n",
                (unsigned)carkit_port, carkit_ssl ? "yes" : "no");
        emit_evt(BK_CP_LOCKDOWN_EVT_CARKIT_READY, carkit_port, carkit_ssl, "CARKIT_SERVICE_READY");

        carkit_tp_ctx_t tp_ctx = { .stream = ck, .gen = gen };
        bk_cp_iap2_transport_t tp = {
            .ctx = &tp_ctx,
            .write = carkit_tp_write,
            .read = carkit_tp_read,
            .is_alive = carkit_tp_alive,
        };
        bk_cp_iap2_client_cfg_t iap2_cfg = {
            .ncm_interface = s_iap2_ncm_if,
            .serial_number = "BK7259EVBV1",
            .auth_provider = s_iap2_auth,
            .generation = gen,
            .on_event = s_iap2_evt_cb,
            .event_ctx = s_iap2_evt_ctx,
        };
        bk_cp_iap2_client_run(&tp, &iap2_cfg);
    } else {
        emit_evt(BK_CP_LOCKDOWN_EVT_ERROR, carkit_port, carkit_ssl, "carkit_tls_failed");
    }

    ld_stream_close(ck);
    bk_port_free(ck);

done:
    ld_stream_close(ld);
    bk_port_free(ld);
}

static void lockdown_worker_task(void *arg)
{
    uint32_t gen = (uint32_t)(uintptr_t)arg;

restart_gen:
    s_ld_emit_gen = gen;
    LD_LOGI("Lockdown worker started (gen=%u)\r\n", (unsigned)gen);
    if (!ensure_drbg_seeded()) {
        goto out_early;
    }

    bk_cp_pair_record_t *rec = (bk_cp_pair_record_t *)bk_port_calloc(1U, sizeof(*rec), BK_MEM_CAP_PSRAM, "cp_pair");
    char *tx_buf = (char *)bk_port_malloc(LD_PLIST_BUF_CAP, BK_MEM_CAP_PSRAM, "cp_ld_tx");
    char *rx_buf = (char *)bk_port_malloc(LD_PLIST_BUF_CAP, BK_MEM_CAP_PSRAM, "cp_ld_rx");
    char *body_buf = (char *)bk_port_malloc(LD_PLIST_BUF_CAP - 256U, BK_MEM_CAP_PSRAM, "cp_ld_body");
    char *pub_pem = (char *)bk_port_malloc(1024U, BK_MEM_CAP_PSRAM, "cp_pub");

    if (rec == NULL || tx_buf == NULL || rx_buf == NULL || body_buf == NULL || pub_pem == NULL) {
        LD_LOGE("PSRAM allocation failed for Lockdown worker\r\n");
        goto out;
    }

    (void)gen_uuid(rec->host_id);
    (void)gen_uuid(rec->buid);

    /* Retry GetValue(DevicePublicKey) while phone may still be locked */
    size_t pub_len = 0U;
    uint64_t unlock_deadline = bk_port_get_time_ms() + 60000U;
    while (bk_cp_mux_alive(gen) && pub_len == 0U && bk_port_get_time_ms() < unlock_deadline) {
        uint32_t tok = bk_cp_mux_stream_open(BK_CP_USBMUX_LOCKDOWN_PORT, gen, 5000U);
        if (tok == 0U) {
            LD_LOGW("Lockdown TCP open failed, retrying...\r\n");
            bk_port_sleep_ms(1000U);
            continue;
        }
        ld_stream_t s;
        ld_stream_init(&s, tok);
        if (ld_set_buid(&s, rec, tx_buf, LD_PLIST_BUF_CAP, rx_buf, LD_PLIST_BUF_CAP)) {
            (void)ld_get_device_pubkey(&s, pub_pem, 1024U, &pub_len,
                                       tx_buf, LD_PLIST_BUF_CAP, rx_buf, LD_PLIST_BUF_CAP);
        }
        ld_stream_close(&s);
        if (pub_len == 0U) {
            bk_port_sleep_ms(1500U);
        }
    }

    if (pub_len == 0U || !bk_cp_mux_alive(gen)) {
        LD_LOGE("Could not obtain DevicePublicKey\r\n");
        emit_evt(BK_CP_LOCKDOWN_EVT_ERROR, 0U, false, "no_device_pubkey");
        goto out;
    }

    /* Check if we already have a persisted PairRecord for this phone */
    mbedtls_pk_context dev_k;
    mbedtls_pk_init(&dev_k);
    uint8_t phone_hash[32];
    bool have_hash = (mbedtls_pk_parse_public_key(&dev_k, (const unsigned char *)pub_pem, pub_len + 1U) == 0) &&
                     pubkey_sha256(&dev_k, phone_hash);
    mbedtls_pk_free(&dev_k);

    bool have_record = false;
    if (have_hash && load_pair_record(phone_hash, rec)) {
        LD_LOGI("PAIR_RECORD_REUSED phone key matched (trusted=%u)\r\n", (unsigned)rec->trusted);
        have_record = true;
    } else {
        have_record = generate_pair_record(rec, pub_pem, pub_len);
    }

    if (have_record && bk_cp_mux_alive(gen)) {
        if (rec->trusted || run_pair_loop(rec, gen, body_buf, LD_PLIST_BUF_CAP - 256U,
                                          tx_buf, LD_PLIST_BUF_CAP, rx_buf, LD_PLIST_BUF_CAP)) {
            if (bk_cp_mux_alive(gen)) {
                run_lockdown_session(rec, gen, tx_buf, LD_PLIST_BUF_CAP, rx_buf, LD_PLIST_BUF_CAP);
            }
        }
    }

out:
    if (rec != NULL) {
        mbedtls_platform_zeroize(rec, sizeof(*rec));
        bk_port_free(rec);
    }
    if (tx_buf != NULL) {
        bk_port_free(tx_buf);
    }
    if (rx_buf != NULL) {
        bk_port_free(rx_buf);
    }
    if (body_buf != NULL) {
        bk_port_free(body_buf);
    }
    if (pub_pem != NULL) {
        bk_port_free(pub_pem);
    }
out_early:
    LD_LOGI("Lockdown worker exited (gen=%u)\r\n", (unsigned)gen);
    for (;;) {
        uint32_t next_gen = bk_cp_ld_gate_take(&s_ld_gate, gen);
        if (next_gen == 0U) {
            break;
        }
        if (bk_cp_mux_alive(next_gen)) {
            gen = next_gen;
            goto restart_gen;
        }
        gen = next_gen;
    }
    rtos_delete_thread(NULL);
}

bool bk_carplay_lockdown_start(uint32_t mux_generation)
{
    if (!bk_cp_mux_alive(mux_generation)) {
        return false;
    }
    if (!bk_cp_ld_gate_start(&s_ld_gate, mux_generation)) {
        LD_LOGI("Lockdown worker busy; queued restart for gen=%u\r\n", (unsigned)mux_generation);
        return true;
    }
    beken_thread_t th = NULL;
    if (rtos_create_thread(&th, BEKEN_DEFAULT_WORKER_PRIORITY, "cp_lockdown",
                           (beken_thread_function_t)lockdown_worker_task,
                           16384U, (beken_thread_arg_t)(uintptr_t)mux_generation) != BK_OK) {
        bk_cp_ld_gate_abandon(&s_ld_gate);
        LD_LOGE("Failed to create cp_lockdown worker thread\r\n");
        return false;
    }
    return true;
}

#else

void bk_carplay_lockdown_set_cb(bk_cp_lockdown_cb_t cb, void *ctx)
{
    (void)cb;
    (void)ctx;
}

void bk_carplay_lockdown_set_iap2_cfg(int ncm_interface,
                                      const bk_cp_auth_provider_t *auth_provider,
                                      void (*on_iap2_event)(bk_cp_iap2_evt_t evt,
                                                            uint32_t generation,
                                                            const char *detail,
                                                            void *ctx),
                                      void *iap2_ctx)
{
    (void)ncm_interface;
    (void)auth_provider;
    (void)on_iap2_event;
    (void)iap2_ctx;
}

bool bk_carplay_lockdown_start(uint32_t mux_generation)
{
    (void)mux_generation;
    return false;
}

bool bk_carplay_lockdown_is_running(void)
{
    return false;
}

#endif /* CONFIG_USBH_APPLE_CARPLAY */
