/* SPDX-License-Identifier: GPL-3.0-or-later */
/*
 * BK7259 platform shims & live video/auth/net bridges for the vendored
 * CarPlay-Tab5 AirPlay stack (RTSP, Pair-Setup/Verify, Event, Timing, Screen).
 */
#if defined(CONFIG_USBH_APPLE_CARPLAY) && CONFIG_USBH_APPLE_CARPLAY

#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <components/log.h>
#include <os/mem.h>
#include <os/os.h>
#if defined(CONFIG_EASY_FLASH) && CONFIG_EASY_FLASH
#include "easyflash.h"
#endif

#include "lwip/inet.h"
#include "lwip/ip6_addr.h"
#include "lwip/netif.h"
#include "lwip/sockets.h"

#include "bk_carplay.h"
#include "bk_carplay_airplay.h"
#include "bk_carplay_video_hw.h"
#include "bk_carplay_video_queue.h"
#include "bk_port_mem.h"
#include "bk_port_os.h"

#include "esp_err.h"
#include "esp_heap_caps.h"
#include "esp_mac.h"
#include "esp_netif.h"
#include "esp_random.h"
#include "esp_rom_crc.h"
#include "esp_timer.h"
#include "nvs.h"

#include "airplay_identity_port.h"
#include "airplay_rtsp_server.h"
#include "airplay_software_provider.h"
#include "auth_port.h"
#include "carplay_video_profile.h"
#include "media_bridge.h"
#include "net_port.h"
#include "time_port.h"

extern struct netif g_cdc_ncm_netif;

#define SHIM_TAG "cp_ap_shim"
#define SHIM_LOGI(...) BK_LOGI(SHIM_TAG, ##__VA_ARGS__)
#define SHIM_LOGW(...) BK_LOGW(SHIM_TAG, ##__VA_ARGS__)
#define SHIM_LOGE(...) BK_LOGE(SHIM_TAG, ##__VA_ARGS__)

/* ---- heap_caps_* (with 16-byte aligned size header for safe realloc) ---- */

#define HEAP_CAPS_HDR_MAGIC 0x48434150U /* "HCAP" */

typedef struct {
    uint32_t magic;
    uint32_t caps;
    size_t size;
    size_t reserved;
} heap_caps_hdr_t;

void *heap_caps_malloc(size_t size, uint32_t caps)
{
    if (size > (SIZE_MAX - sizeof(heap_caps_hdr_t))) {
        return NULL;
    }
    /* Route large AirPlay buffers (screen rx_body up to 512KB, rtsp_connection,
     * etc.) to the 12.6 MiB PSRAM CODED slab so they never exhaust 512 KiB
     * AP_PSRAM_HEAP (bk_port_malloc falls back to psram_malloc if slab not up). */
    uint32_t c = (caps & MALLOC_CAP_SPIRAM)
                     ? ((size >= 4096U) ? BK_MEM_CAP_PSRAM_SLAB_CODED : BK_MEM_CAP_PSRAM)
                     : BK_MEM_CAP_DEFAULT;
    heap_caps_hdr_t *hdr = (heap_caps_hdr_t *)bk_port_malloc(sizeof(heap_caps_hdr_t) + size, c, "cp_ap");
    if (hdr == NULL) {
        return NULL;
    }
    hdr->magic = HEAP_CAPS_HDR_MAGIC;
    hdr->caps = caps;
    hdr->size = size;
    hdr->reserved = 0U;
    return (void *)(hdr + 1);
}

void *heap_caps_calloc(size_t n, size_t size, uint32_t caps)
{
    if (n != 0U && size > (SIZE_MAX / n)) {
        return NULL;
    }
    size_t total = n * size;
    void *p = heap_caps_malloc(total, caps);
    if (p != NULL && total > 0U) {
        memset(p, 0, total);
    }
    return p;
}

void heap_caps_free(void *ptr)
{
    if (ptr == NULL) {
        return;
    }
    heap_caps_hdr_t *hdr = ((heap_caps_hdr_t *)ptr) - 1;
    if (hdr->magic == HEAP_CAPS_HDR_MAGIC) {
        hdr->magic = 0U;
        bk_port_free(hdr);
    } else {
        bk_port_free(ptr);
    }
}

void *heap_caps_realloc(void *ptr, size_t size, uint32_t caps)
{
    if (ptr == NULL) {
        return heap_caps_malloc(size, caps);
    }
    if (size == 0U) {
        heap_caps_free(ptr);
        return NULL;
    }
    heap_caps_hdr_t *old_hdr = ((heap_caps_hdr_t *)ptr) - 1;
    if (old_hdr->magic != HEAP_CAPS_HDR_MAGIC) {
        /* Refuse to copy unknown-size buffer (avoids heap buffer over-read). */
        return NULL;
    }
    size_t copy_len = (old_hdr->size < size) ? old_hdr->size : size;
    void *nb = heap_caps_malloc(size, caps);
    if (nb != NULL) {
        if (copy_len > 0U) {
            memcpy(nb, ptr, copy_len);
        }
        heap_caps_free(ptr);
    }
    return nb;
}

size_t heap_caps_get_free_size(uint32_t caps)
{
    if (caps & MALLOC_CAP_SPIRAM) {
        return rtos_get_psram_free_heap_size();
    }
    return rtos_get_free_heap_size();
}

size_t heap_caps_get_largest_free_block(uint32_t caps)
{
    return heap_caps_get_free_size(caps);
}

size_t heap_caps_get_total_size(uint32_t caps)
{
    return (caps & MALLOC_CAP_SPIRAM) ? (32U * 1024U * 1024U) : (384U * 1024U);
}

/* ---- esp_random / esp_timer / esp_mac / crc32 ---- */

void esp_fill_random(void *buf, size_t len)
{
    (void)bk_port_get_random(buf, len);
}

int64_t time_port_monotonic_us(void)
{
    return (int64_t)(bk_port_get_time_ms() * 1000ULL);
}

int64_t time_port_monotonic_ms(void)
{
    return (int64_t)bk_port_get_time_ms();
}

esp_err_t esp_efuse_mac_get_default(uint8_t mac[6])
{
    if (mac == NULL) {
        return ESP_ERR_INVALID_ARG;
    }
    if (g_cdc_ncm_netif.hwaddr_len == 6U &&
        (g_cdc_ncm_netif.hwaddr[0] | g_cdc_ncm_netif.hwaddr[1] | g_cdc_ncm_netif.hwaddr[2]) != 0U) {
        memcpy(mac, g_cdc_ncm_netif.hwaddr, 6U);
    } else {
        static const uint8_t k_mac[6] = { 0x16, 0xE6, 0x80, 0xD3, 0x3F, 0xFA };
        memcpy(mac, k_mac, 6U);
    }
    return ESP_OK;
}

uint32_t esp_rom_crc32_le(uint32_t crc, const uint8_t *buf, uint32_t len)
{
    crc = ~crc;
    for (uint32_t i = 0U; i < len; ++i) {
        crc ^= buf[i];
        for (int b = 0; b < 8; ++b) {
            crc = (crc >> 1) ^ (0xEDB88320U & (uint32_t)(-(int32_t)(crc & 1U)));
        }
    }
    return ~crc;
}

/* ---- Lightweight in-RAM NVS shim (16 slots x 1024B, PSRAM) ---- */

#define SHIM_NVS_SLOTS 16U
#define SHIM_NVS_MAX_V 1024U /* pairing store blob = 6 + 8 * 97 = 782B */
#define SHIM_NVS_HANDLES 4U

typedef struct {
    bool used;
    char ns[16];
    char key[24];
    uint8_t val[SHIM_NVS_MAX_V];
    size_t len;
} nvs_entry_t;

static nvs_entry_t *s_nvs;
static char s_nvs_open_ns[SHIM_NVS_HANDLES][16];
static beken_mutex_t s_nvs_lock;
static bool s_nvs_lock_ready;

static bool nvs_lock(void)
{
    if (!s_nvs_lock_ready) {
        if (rtos_init_mutex(&s_nvs_lock) != BK_OK) {
            return false;
        }
        s_nvs_lock_ready = true;
    }
    return rtos_lock_mutex(&s_nvs_lock) == BK_OK;
}

static void nvs_unlock(void)
{
    if (s_nvs_lock_ready) {
        (void)rtos_unlock_mutex(&s_nvs_lock);
    }
}

#if defined(CONFIG_EASY_FLASH) && CONFIG_EASY_FLASH
static bool s_ef_inited = false;
static void nvs_ensure_easyflash(void)
{
    if (!s_ef_inited) {
        if (easyflash_init() == EF_NO_ERR) {
            s_ef_inited = true;
        } else {
            SHIM_LOGW("easyflash_init failed (NVS stays in RAM)\r\n");
        }
    }
}
#endif

static nvs_entry_t *nvs_ensure(void)
{
#if defined(CONFIG_EASY_FLASH) && CONFIG_EASY_FLASH
    nvs_ensure_easyflash();
#endif
    if (s_nvs == NULL) {
        s_nvs = (nvs_entry_t *)heap_caps_calloc(SHIM_NVS_SLOTS, sizeof(nvs_entry_t), MALLOC_CAP_SPIRAM);
        if (s_nvs == NULL) {
            SHIM_LOGE("nvs_ensure calloc failed (%u slots)\r\n", (unsigned)SHIM_NVS_SLOTS);
        }
    }
    return s_nvs;
}

esp_err_t nvs_flash_init(void)
{
#if defined(CONFIG_EASY_FLASH) && CONFIG_EASY_FLASH
    nvs_ensure_easyflash();
#endif
    return ESP_OK;
}

esp_err_t nvs_open(const char *ns, nvs_open_mode_t mode, nvs_handle_t *out)
{
    (void)mode;
    if (ns == NULL || out == NULL || ns[0] == '\0') {
        return ESP_ERR_INVALID_ARG;
    }
    if (!nvs_lock()) {
        return ESP_ERR_NO_MEM;
    }
    esp_err_t err = ESP_ERR_NO_MEM;
    for (uint32_t i = 0U; i < SHIM_NVS_HANDLES; ++i) {
        if (s_nvs_open_ns[i][0] == '\0' || strcmp(s_nvs_open_ns[i], ns) == 0) {
            snprintf(s_nvs_open_ns[i], sizeof(s_nvs_open_ns[i]), "%s", ns);
            *out = i + 1U;
            err = ESP_OK;
            break;
        }
    }
    nvs_unlock();
    if (err != ESP_OK) {
        SHIM_LOGW("nvs_open(%s) no free handle\r\n", ns);
    }
    return err;
}

void nvs_close(nvs_handle_t h)
{
    /* Namespace slots are sticky so concurrent open(same ns) keeps a stable
     * handle index. We only have a few fixed namespaces (id/pair/video). */
    (void)h;
}

esp_err_t nvs_commit(nvs_handle_t h)
{
    (void)h;
    return ESP_OK;
}

static const char *nvs_ns_for_locked(nvs_handle_t h)
{
    if (h == 0U || h > SHIM_NVS_HANDLES) {
        return NULL;
    }
    if (s_nvs_open_ns[h - 1U][0] == '\0') {
        return NULL;
    }
    return s_nvs_open_ns[h - 1U];
}

#if defined(CONFIG_EASY_FLASH) && CONFIG_EASY_FLASH
static void nvs_ef_key(const char *ns, const char *key, char out[48])
{
    snprintf(out, 48U, "cp_%s_%s", ns, key);
}
#endif

esp_err_t nvs_get_blob(nvs_handle_t h, const char *key, void *out, size_t *len)
{
    if (key == NULL || len == NULL) {
        return ESP_ERR_INVALID_ARG;
    }
    if (!nvs_lock()) {
        return ESP_ERR_NO_MEM;
    }
    const char *ns = nvs_ns_for_locked(h);
    nvs_entry_t *tbl = nvs_ensure();
    esp_err_t err = ESP_ERR_INVALID_ARG;
    if (ns != NULL && tbl != NULL) {
        err = ESP_ERR_NVS_NOT_FOUND;
        nvs_entry_t *found = NULL;
        nvs_entry_t *free_slot = NULL;
        for (size_t i = 0U; i < SHIM_NVS_SLOTS; ++i) {
            if (tbl[i].used && strcmp(tbl[i].ns, ns) == 0 && strcmp(tbl[i].key, key) == 0) {
                found = &tbl[i];
                break;
            }
            if (!tbl[i].used && free_slot == NULL) {
                free_slot = &tbl[i];
            }
        }
#if defined(CONFIG_EASY_FLASH) && CONFIG_EASY_FLASH
        if (found == NULL && free_slot != NULL) {
            char efk[48];
            nvs_ef_key(ns, key, efk);
            size_t saved_len = 0U;
            size_t got = ef_get_env_blob(efk, free_slot->val, SHIM_NVS_MAX_V, &saved_len);
            if (got > 0U && saved_len <= SHIM_NVS_MAX_V) {
                free_slot->used = true;
                snprintf(free_slot->ns, sizeof(free_slot->ns), "%s", ns);
                snprintf(free_slot->key, sizeof(free_slot->key), "%s", key);
                free_slot->len = saved_len;
                found = free_slot;
            }
        }
#endif
        if (found != NULL) {
            if (out == NULL) {
                *len = found->len;
                err = ESP_OK;
            } else if (*len < found->len) {
                *len = found->len;
                err = ESP_ERR_NO_MEM;
            } else {
                memcpy(out, found->val, found->len);
                *len = found->len;
                err = ESP_OK;
            }
        }
    }
    nvs_unlock();
    return err;
}

esp_err_t nvs_set_blob(nvs_handle_t h, const char *key, const void *val, size_t len)
{
    if (key == NULL || (val == NULL && len > 0U) || len > SHIM_NVS_MAX_V) {
        return ESP_ERR_INVALID_ARG;
    }
    if (!nvs_lock()) {
        return ESP_ERR_NO_MEM;
    }
    const char *ns = nvs_ns_for_locked(h);
    nvs_entry_t *tbl = nvs_ensure();
    esp_err_t err = ESP_ERR_INVALID_ARG;
    if (ns != NULL && tbl != NULL) {
        nvs_entry_t *slot = NULL;
        for (size_t i = 0U; i < SHIM_NVS_SLOTS; ++i) {
            if (tbl[i].used && strcmp(tbl[i].ns, ns) == 0 && strcmp(tbl[i].key, key) == 0) {
                slot = &tbl[i];
                break;
            }
            if (!tbl[i].used && slot == NULL) {
                slot = &tbl[i];
            }
        }
        if (slot == NULL) {
            err = ESP_ERR_NO_MEM;
            SHIM_LOGE("nvs_set_blob(%s/%s) full\r\n", ns, key);
        } else {
            slot->used = true;
            snprintf(slot->ns, sizeof(slot->ns), "%s", ns);
            snprintf(slot->key, sizeof(slot->key), "%s", key);
            if (len > 0U) {
                memcpy(slot->val, val, len);
            }
            slot->len = len;
#if defined(CONFIG_EASY_FLASH) && CONFIG_EASY_FLASH
            char efk[48];
            nvs_ef_key(ns, key, efk);
            if (ef_set_env_blob(efk, val, len) != EF_NO_ERR) {
                SHIM_LOGW("nvs_set_blob(%s) EasyFlash persist failed (kept in RAM)\r\n", efk);
            }
#endif
            err = ESP_OK;
        }
    }
    nvs_unlock();
    return err;
}

esp_err_t nvs_get_u8(nvs_handle_t h, const char *key, uint8_t *out)
{
    size_t len = 1U;
    return nvs_get_blob(h, key, out, &len);
}

esp_err_t nvs_set_u8(nvs_handle_t h, const char *key, uint8_t val)
{
    return nvs_set_blob(h, key, &val, 1U);
}

esp_err_t nvs_get_u16(nvs_handle_t h, const char *key, uint16_t *out)
{
    size_t len = 2U;
    return nvs_get_blob(h, key, out, &len);
}

esp_err_t nvs_set_u16(nvs_handle_t h, const char *key, uint16_t val)
{
    return nvs_set_blob(h, key, &val, 2U);
}

/* ---- net_port (bind AirPlay sockets to CDC-NCM IPv6 Link-Local) ---- */

esp_netif_t *net_port_get_ap_netif(void)
{
    return &g_cdc_ncm_netif;
}

bool net_port_local_address(struct sockaddr_in6 *address, uint16_t port)
{
    if (address == NULL) {
        return false;
    }
#if LWIP_IPV6
    if (!netif_is_up(&g_cdc_ncm_netif) || !ip6_addr_ispreferred(netif_ip6_addr_state(&g_cdc_ncm_netif, 0))) {
        return false;
    }
    memset(address, 0, sizeof(*address));
    address->sin6_family = AF_INET6;
    address->sin6_port = htons(port);
    address->sin6_scope_id = netif_get_index(&g_cdc_ncm_netif);
    memcpy(&address->sin6_addr, netif_ip6_addr(&g_cdc_ncm_netif, 0)->addr, 16U);
    return true;
#else
    (void)port;
    return false;
#endif
}

/* ---- auth_port bridge to registered bk_cp_auth_provider_t ---- */

static const bk_cp_auth_provider_t *s_airplay_auth = NULL;

void bk_cp_airplay_set_auth_provider(const void *auth_provider)
{
    s_airplay_auth = (const bk_cp_auth_provider_t *)auth_provider;
}

static const bk_cp_auth_provider_t *resolve_auth_provider(void)
{
    return s_airplay_auth;
}

static esp_err_t bridge_read_cert(uint8_t *out, size_t *inout_len, void *ctx)
{
    (void)ctx;
    const bk_cp_auth_provider_t *ap = resolve_auth_provider();
    if (ap == NULL || ap->get_certificate == NULL) {
        return ESP_ERR_INVALID_STATE;
    }
    size_t got = 0U;
    bk_err_t err = ap->get_certificate(ap->ctx, out, *inout_len, &got);
    if (err != BK_OK) {
        return ESP_FAIL;
    }
    *inout_len = got;
    return ESP_OK;
}

static esp_err_t bridge_sign_challenge(const uint8_t *challenge,
                                       size_t challenge_len,
                                       uint8_t *signature,
                                       size_t *inout_signature_len,
                                       void *ctx)
{
    (void)ctx;
    const bk_cp_auth_provider_t *ap = resolve_auth_provider();
    if (ap == NULL || ap->sign_challenge == NULL) {
        return ESP_ERR_INVALID_STATE;
    }
    size_t got = 0U;
    bk_err_t err = ap->sign_challenge(ap->ctx, challenge, challenge_len,
                                      signature, *inout_signature_len, &got);
    if (err != BK_OK) {
        return ESP_FAIL;
    }
    *inout_signature_len = got;
    return ESP_OK;
}

/* ---- media_bridge -> async bk_cp_video_queue -> BK7259 VPU H.264 + VG-Lite strip + DPU ---- */

#define SHIM_VQ_MAX_FRAMES      64U
#define SHIM_VQ_MAX_BYTES       BK_CP_VIDEO_QUEUE_MAX_BYTES
#define SHIM_VQ_POP_CAP_BYTES   BK_CP_VIDEO_POP_CAP_BYTES
/* BK inverted priority 3 => native FreeRTOS prio 6 (above airplay_screen=5, below tcpip=7, ncm_rx=8). */
#define SHIM_VIDEO_DEC_PRIO     3U
#define SHIM_VIDEO_DEC_STACK    8192U

static uint8_t s_sps_pps[512];
static size_t s_sps_pps_len = 0U;
static void *s_dpu_handle = NULL;
static uint16_t s_panel_w = 1080U;
static uint16_t s_panel_h = 1920U;
static bool s_video_inited = false;
static uint32_t s_live_frames = 0U;

static bk_cp_video_queue_t *s_video_queue = NULL;
static beken_semaphore_t s_video_sem = NULL;
static bool s_video_sem_ready = false;
static beken_semaphore_t s_video_space_sem = NULL;
static bool s_video_space_sem_ready = false;
static beken_thread_t s_video_thread = NULL;
static volatile bool s_video_worker_running = false;
static volatile bool s_video_worker_stop = false;
static bk_cp_airplay_boot_ready_cb_t s_first_frame_cb = NULL;
static void *s_first_frame_ctx = NULL;
static bool s_first_frame_notified = false;

void bk_cp_airplay_set_first_frame_cb(bk_cp_airplay_boot_ready_cb_t cb, void *ctx)
{
    s_first_frame_cb = cb;
    s_first_frame_ctx = ctx;
}

static void video_decode_worker_task(void *arg)
{
    (void)arg;
    uint32_t popped_frames = 0U;
    while (!s_video_worker_stop) {
        uint8_t *au_buf = NULL;
        size_t au_len = 0U;
        uint64_t pts_us = 0U;
        bool is_idr = false;
        if (s_video_queue != NULL &&
            bk_cp_video_queue_pop_owned(s_video_queue, &au_buf, &au_len, &pts_us, &is_idr)) {
            if (s_video_space_sem_ready) {
                (void)rtos_set_semaphore(&s_video_space_sem);
            }
            (void)pts_us;
            bk_err_t err = bk_cp_video_hw_decode_and_render(au_buf, au_len);
            bk_cp_video_queue_free_owned(au_buf);
            if (err == BK_OK && !s_first_frame_notified) {
                s_first_frame_notified = true;
                if (s_first_frame_cb != NULL) {
                    s_first_frame_cb(s_first_frame_ctx);
                }
            }
            popped_frames++;
            if (popped_frames == 1U || (popped_frames % 30U) == 0U) {
                bk_cp_video_hw_stats_t vst;
                bk_cp_video_queue_stats_t qst;
                bk_cp_video_hw_get_stats(&vst);
                bk_cp_video_queue_get_stats(s_video_queue, &qst);
                SHIM_LOGI("CARPLAY_LIVE_FRAME #%u size=%u idr=%d err=%d dec_ms=%u gpu_ms=%u fb_wait=%u blit=%u dma=%u flush=%u rendered=%u decoded=%u b=%u q=%u drop_ovf=%u drop_idr=%u dec_err=%u gpu_err=%u\r\n",
                          (unsigned)popped_frames, (unsigned)au_len, is_idr ? 1 : 0, (int)err,
                          (unsigned)vst.last_decode_ms, (unsigned)vst.last_gpu_ms,
                          (unsigned)vst.last_fb_wait_ms, (unsigned)vst.last_blit_ms,
                          (unsigned)vst.last_dma_ms, (unsigned)vst.last_flush_ms,
                          (unsigned)vst.frames_rendered, (unsigned)vst.frames_decoded,
                          (unsigned)vst.b_frames,
                          (unsigned)qst.queued_frames, (unsigned)qst.dropped_overflow,
                          (unsigned)qst.dropped_wait_idr,
                          (unsigned)vst.decode_errors, (unsigned)vst.gpu_errors);
            }
            continue;
        }
        if (s_video_sem_ready) {
            (void)rtos_get_semaphore(&s_video_sem, 100U);
        } else {
            rtos_delay_milliseconds(5U);
        }
    }

    s_video_worker_running = false;
    s_video_thread = NULL;
    rtos_delete_thread(NULL);
}

static bool video_worker_stop_and_cleanup(void)
{
    if (s_video_worker_running) {
        s_video_worker_stop = true;
        if (s_video_sem_ready) {
            (void)rtos_set_semaphore(&s_video_sem);
        }
        for (uint32_t i = 0U; i < 150U && s_video_worker_running; ++i) {
            rtos_delay_milliseconds(20U);
        }
        if (s_video_worker_running) {
            SHIM_LOGE("cp_video_dec did not exit within 3s; retaining queue/HW to avoid UAF\r\n");
            return false;
        }
    }
    if (s_video_queue != NULL) {
        bk_cp_video_queue_destroy(s_video_queue);
        s_video_queue = NULL;
    }
    if (s_video_sem_ready) {
        (void)rtos_deinit_semaphore(&s_video_sem);
        s_video_sem_ready = false;
    }
    if (s_video_space_sem_ready) {
        (void)rtos_deinit_semaphore(&s_video_space_sem);
        s_video_space_sem_ready = false;
    }
    return true;
}

void bk_cp_airplay_set_display(void *dpu_handle, uint16_t panel_w, uint16_t panel_h)
{
    s_dpu_handle = dpu_handle;
    s_panel_w = panel_w;
    s_panel_h = panel_h;
}

void media_bridge_reset(void)
{
    bool stopped = video_worker_stop_and_cleanup();
    s_sps_pps_len = 0U;
    s_live_frames = 0U;
    s_first_frame_notified = false;
    if (stopped && s_video_inited) {
        bk_cp_video_hw_deinit();
        s_video_inited = false;
    }
    SHIM_LOGI("media_bridge_reset (stopped=%d)\r\n", stopped ? 1 : 0);
}

esp_err_t media_bridge_set_h264_config(const uint8_t *data, size_t size)
{
    if (data == NULL || size == 0U || size > sizeof(s_sps_pps)) {
        return ESP_ERR_INVALID_ARG;
    }
    memcpy(s_sps_pps, data, size);
    s_sps_pps_len = size;
    {
        char hex[97];
        size_t n = (size < 48U) ? size : 48U;
        for (size_t i = 0U; i < n; ++i) {
            static const char k_hex[] = "0123456789abcdef";
            hex[i * 2U] = k_hex[data[i] >> 4];
            hex[i * 2U + 1U] = k_hex[data[i] & 0x0FU];
        }
        hex[n * 2U] = '\0';
        SHIM_LOGI("H264 SPS/PPS received (%u bytes): %s\r\n", (unsigned)size, hex);
    }

    if (s_dpu_handle != NULL && !s_video_inited) {
        const carplay_video_profile_t *prof = carplay_video_profile_current();
        uint16_t src_w = (prof != NULL && prof->width > 0U) ? (uint16_t)prof->width : 1024U;
        uint16_t src_h = (prof != NULL && prof->height > 0U) ? (uint16_t)prof->height : 576U;

        bk_cp_video_hw_cfg_t cfg = {
            .src_w = src_w,
            .src_h = src_h,
            .dst_w = s_panel_w,
            .dst_h = s_panel_h,
            .rotate_deg = (src_w < src_h) ? 0U : 90U,
            .dpu_handle = s_dpu_handle,
        };
        bk_err_t verr = bk_cp_video_hw_init(&cfg);
        if (verr == BK_OK) {
            s_video_inited = true;
            s_video_queue = bk_cp_video_queue_create(SHIM_VQ_MAX_FRAMES, SHIM_VQ_MAX_BYTES);
            if (s_video_queue != NULL &&
                rtos_init_semaphore(&s_video_sem, SHIM_VQ_MAX_FRAMES) == BK_OK) {
                s_video_sem_ready = true;
                if (rtos_init_semaphore(&s_video_space_sem, 1) == BK_OK) {
                    s_video_space_sem_ready = true;
                }
                s_video_worker_stop = false;
                s_video_worker_running = true;
                if (rtos_create_thread(&s_video_thread, SHIM_VIDEO_DEC_PRIO, "cp_video_dec",
                                       (beken_thread_function_t)video_decode_worker_task,
                                       SHIM_VIDEO_DEC_STACK, NULL) != BK_OK) {
                    SHIM_LOGE("create cp_video_dec thread failed; falling back to sync decode\r\n");
                    s_video_worker_running = false;
                    video_worker_stop_and_cleanup();
                } else {
                    SHIM_LOGI("async video pipeline started (%ux%u, q=%u/%uKB)\r\n",
                              (unsigned)src_w, (unsigned)src_h,
                              (unsigned)SHIM_VQ_MAX_FRAMES,
                              (unsigned)(SHIM_VQ_MAX_BYTES / 1024U));
                }
            } else {
                SHIM_LOGE("video queue/sem alloc failed; tearing down HW\r\n");
                video_worker_stop_and_cleanup();
                bk_cp_video_hw_deinit();
                s_video_inited = false;
            }
        } else {
            SHIM_LOGE("bk_cp_video_hw_init(%ux%u->%ux%u) failed err=%d — frames will drop\r\n",
                      (unsigned)src_w, (unsigned)src_h,
                      (unsigned)s_panel_w, (unsigned)s_panel_h, (int)verr);
        }
    }
    return ESP_OK;
}

esp_err_t media_bridge_send_h264_borrowed(uint8_t *data,
                                          size_t prefix_capacity,
                                          size_t size,
                                          uint64_t sender_ns,
                                          uint64_t arrival_us)
{
    (void)sender_ns;
    if (data == NULL || size == 0U) {
        return ESP_OK;
    }
    if (!s_video_inited) {
        static uint32_t s_drop_logged = 0U;
        if ((s_drop_logged++ % 30U) == 0U) {
            SHIM_LOGW("H264 frame dropped: video_hw not inited yet (size=%u)\r\n",
                      (unsigned)size);
        }
        return ESP_OK;
    }

    /* Check if this AU is an IDR slice (NAL type 5) and prepend SPS/PPS in-place if headroom permits. */
    bool is_idr = false;
    for (size_t i = 0U; i + 4U < size && i < 64U; ++i) {
        if (data[i] == 0x00U && data[i + 1U] == 0x00U &&
            ((data[i + 2U] == 0x01U && (data[i + 3U] & 0x1FU) == 5U) ||
             (data[i + 2U] == 0x00U && data[i + 3U] == 0x01U && i + 4U < size && (data[i + 4U] & 0x1FU) == 5U))) {
            is_idr = true;
            break;
        }
    }

    const uint8_t *payload = data;
    size_t payload_len = size;
    if (is_idr && s_sps_pps_len > 0U && prefix_capacity >= s_sps_pps_len) {
        uint8_t *prefixed = data - s_sps_pps_len;
        memcpy(prefixed, s_sps_pps, s_sps_pps_len);
        payload = prefixed;
        payload_len = size + s_sps_pps_len;
    }

    s_live_frames++;

    if (s_video_worker_running && s_video_queue != NULL) {
        /* Pace non-IDR frames at 1-frame high-water (~35-40ms) to minimize
         * touch-to-glass lag while letting IDR keyframes enqueue immediately. */
        if (!is_idr) {
            for (uint32_t w = 0U; w < 6U && s_video_worker_running; ++w) {
                bk_cp_video_queue_stats_t qst;
                bk_cp_video_queue_get_stats(s_video_queue, &qst);
                if (qst.queued_frames < 1U && qst.queued_bytes + payload_len <= SHIM_VQ_MAX_BYTES) {
                    break;
                }
                if (s_video_space_sem_ready) {
                    (void)rtos_get_semaphore(&s_video_space_sem, 35U);
                } else {
                    rtos_delay_milliseconds(10U);
                }
            }
        }
        if (bk_cp_video_queue_push(s_video_queue, payload, payload_len, arrival_us, is_idr)) {
            if (s_video_sem_ready) {
                (void)rtos_set_semaphore(&s_video_sem);
            }
        }
        return ESP_OK;
    }

    /* Synchronous fallback if async worker failed to spawn */
    bk_err_t err;
    if (is_idr && s_sps_pps_len > 0U && payload == data) {
        err = bk_cp_video_hw_decode_and_render_with_prefix(s_sps_pps, s_sps_pps_len, data, size);
    } else {
        err = bk_cp_video_hw_decode_and_render(payload, payload_len);
    }
    return (err == BK_OK) ? ESP_OK : ESP_FAIL;
}

/* ---- Full AirPlay RTSP Server lifecycle ---- */

static airplay_rtsp_server_t *s_rtsp_server = NULL;
static beken_mutex_t s_full_lock = NULL;
static bool s_full_lock_ready = false;
static beken_thread_t s_full_boot_thread = NULL;
static uint32_t s_full_boot_running = 0U;
static volatile bool s_full_boot_stop = false;

static void full_lock_ensure(void)
{
    if (s_full_lock_ready) {
        return;
    }
    if (rtos_init_mutex(&s_full_lock) == BK_OK) {
        s_full_lock_ready = true;
    }
}

#if defined(BK_CP_DEBUG_NCM_TAP) && BK_CP_DEBUG_NCM_TAP
static netif_input_fn s_orig_ncm_input = NULL;
static netif_linkoutput_fn s_orig_ncm_tx = NULL;
static uint32_t s_ncm_rx_cnt = 0U;
static uint32_t s_ncm_tx_cnt = 0U;

static void dump_rx_ascii(const uint8_t *b, size_t len)
{
    if (len <= 62U) return;
    char s[128];
    size_t pos = 0U;
    for (size_t i = 62U; i < len && pos + 1U < sizeof(s); ++i) {
        uint8_t c = b[i];
        s[pos++] = (c >= 32U && c <= 126U) ? (char)c : '.';
    }
    s[pos] = '\0';
    SHIM_LOGI("NCM_RX_ASC: %s\r\n", s);
}

static err_t ncm_tap_input(struct pbuf *p, struct netif *inp)
{
    s_ncm_rx_cnt++;
    if (s_ncm_rx_cnt <= 24U && p != NULL && p->len >= 14U) {
        const uint8_t *b = (const uint8_t *)p->payload;
        uint16_t etype = (uint16_t)(((uint16_t)b[12] << 8) | b[13]);
        uint8_t nxt = (p->len >= 21U) ? b[20] : 0U;
        uint8_t sub = (p->len >= 55U) ? b[54] : 0U;
        uint16_t dport = (p->len >= 58U) ? (uint16_t)(((uint16_t)b[56] << 8) | b[57]) : 0U;
        SHIM_LOGI("NCM_RX #%u len=%u eth=0x%04x src=%02x:%02x:%02x:%02x:%02x:%02x nxt=%u sub=%u dport=%u\r\n",
                  (unsigned)s_ncm_rx_cnt, (unsigned)p->tot_len,
                  (unsigned)etype,
                  b[6], b[7], b[8], b[9], b[10], b[11],
                  (unsigned)nxt, (unsigned)sub, (unsigned)dport);
        if (s_ncm_rx_cnt <= 2U) {
            dump_rx_ascii(b, p->len);
        }
    }
    if (s_orig_ncm_input == NULL) {
        return ERR_OK;
    }
    return s_orig_ncm_input(p, inp);
}

static err_t ncm_tap_tx(struct netif *netif, struct pbuf *p)
{
    if (s_orig_ncm_tx == NULL) {
        return ERR_OK;
    }
    err_t r = s_orig_ncm_tx(netif, p);
    s_ncm_tx_cnt++;
    if (s_ncm_tx_cnt <= 24U && p != NULL && p->len >= 14U) {
        const uint8_t *b = (const uint8_t *)p->payload;
        uint16_t etype = (uint16_t)(((uint16_t)b[12] << 8) | b[13]);
        uint8_t nxt = (p->len >= 21U) ? b[20] : 0U;
        uint8_t sub = (p->len >= 55U) ? b[54] : 0U;
        SHIM_LOGI("NCM_TX #%u len=%u eth=0x%04x nxt=%u sub=%u ret=%d\r\n",
                  (unsigned)s_ncm_tx_cnt, (unsigned)p->tot_len,
                  (unsigned)etype, (unsigned)nxt, (unsigned)sub, (int)r);
    }
    return r;
}
#endif /* BK_CP_DEBUG_NCM_TAP */

bool bk_cp_airplay_full_is_running(uint16_t *out_port)
{
    if (s_rtsp_server == NULL) {
        if (out_port != NULL) {
            *out_port = 0U;
        }
        return false;
    }
    if (out_port != NULL) {
        *out_port = airplay_rtsp_server_get_port(s_rtsp_server);
    }
    return true;
}

bk_err_t bk_cp_airplay_full_start(char *out_dev_id, size_t dev_cap,
                                  char *out_pubkey, size_t pk_cap,
                                  char *out_srcver, size_t sv_cap,
                                  uint16_t *out_port)
{
    full_lock_ensure();
    if (s_full_lock_ready) {
        rtos_lock_mutex(&s_full_lock);
    }

    bk_err_t rc = BK_ERR_IO;
    airplay_rtsp_server_t *started = NULL;
#if defined(BK_CP_DEBUG_NCM_TAP) && BK_CP_DEBUG_NCM_TAP
    if (g_cdc_ncm_netif.input != NULL && g_cdc_ncm_netif.input != ncm_tap_input) {
        s_orig_ncm_input = g_cdc_ncm_netif.input;
        g_cdc_ncm_netif.input = ncm_tap_input;
        s_ncm_rx_cnt = 0U;
    }
    if (g_cdc_ncm_netif.linkoutput != NULL && g_cdc_ncm_netif.linkoutput != ncm_tap_tx) {
        s_orig_ncm_tx = g_cdc_ncm_netif.linkoutput;
        g_cdc_ncm_netif.linkoutput = ncm_tap_tx;
        s_ncm_tx_cnt = 0U;
    }
#endif
    if (!auth_port_is_configured()) {
        const auth_port_provider_t ap = {
            .read_certificate = bridge_read_cert,
            .sign_challenge = bridge_sign_challenge,
            .protocol_major = 3U,
            .context = NULL,
        };
        (void)auth_port_register_provider(&ap);
    }

    /* Fast path: server already up — fill identity without re-binding. */
    if (s_rtsp_server != NULL) {
        airplay_identity_config_t id_cfg;
        memset(&id_cfg, 0, sizeof(id_cfg));
        if (airplay_software_provider_init() == ESP_OK &&
            airplay_identity_port_get_config(&id_cfg) == ESP_OK) {
            uint16_t port = airplay_rtsp_server_get_port(s_rtsp_server);
            if (out_dev_id && dev_cap) snprintf(out_dev_id, dev_cap, "%s", id_cfg.device_identifier);
            if (out_pubkey && pk_cap) snprintf(out_pubkey, pk_cap, "%s", id_cfg.public_key);
            if (out_srcver && sv_cap) snprintf(out_srcver, sv_cap, "%s", id_cfg.source_version);
            if (out_port) *out_port = port;
            rc = BK_OK;
        }
        goto out_unlock;
    }

    SHIM_LOGI("FULL AirPlay start: provider_init...\r\n");
    if (airplay_software_provider_init() != ESP_OK) {
        SHIM_LOGE("airplay_software_provider_init failed\r\n");
        goto out_unlock;
    }

    airplay_identity_config_t id_cfg;
    memset(&id_cfg, 0, sizeof(id_cfg));
    SHIM_LOGI("FULL AirPlay start: get_config...\r\n");
    if (airplay_identity_port_get_config(&id_cfg) != ESP_OK) {
        SHIM_LOGE("airplay_identity_port_get_config failed\r\n");
        goto out_unlock;
    }

    /* Drop lock across socket/bind — holding it while lwIP blocks deadlocks. */
    if (s_full_lock_ready) {
        rtos_unlock_mutex(&s_full_lock);
    }
    SHIM_LOGI("FULL AirPlay start: rtsp_server_start...\r\n");
    esp_err_t sret = airplay_rtsp_server_start(&id_cfg.rtsp_server, &started);
    if (s_full_lock_ready) {
        rtos_lock_mutex(&s_full_lock);
    }
    if (sret != ESP_OK || started == NULL) {
        SHIM_LOGE("airplay_rtsp_server_start failed err=0x%x\r\n", (unsigned)sret);
        goto out_unlock;
    }
    if (s_rtsp_server == NULL) {
        s_rtsp_server = started;
    } else if (s_rtsp_server != started) {
        /* Lost race — keep the first winner. */
        airplay_rtsp_server_stop(started);
    }

    uint16_t port = airplay_rtsp_server_get_port(s_rtsp_server);
    if (out_dev_id && dev_cap) snprintf(out_dev_id, dev_cap, "%s", id_cfg.device_identifier);
    if (out_pubkey && pk_cap) snprintf(out_pubkey, pk_cap, "%s", id_cfg.public_key);
    if (out_srcver && sv_cap) snprintf(out_srcver, sv_cap, "%s", id_cfg.source_version);
    if (out_port) *out_port = port;

    SHIM_LOGI("FULL AirPlay RTSP server ready port=%u dev_id=%s srcvers=%s\r\n",
              (unsigned)port, id_cfg.device_identifier, id_cfg.source_version);
    rc = BK_OK;

out_unlock:
    if (s_full_lock_ready) {
        rtos_unlock_mutex(&s_full_lock);
    }
    return rc;
}

static bk_cp_airplay_boot_ready_cb_t s_boot_ready_cb = NULL;
static void *s_boot_ready_ctx = NULL;

void bk_cp_airplay_full_set_boot_ready_cb(bk_cp_airplay_boot_ready_cb_t cb, void *ctx)
{
    s_boot_ready_cb = cb;
    s_boot_ready_ctx = ctx;
}

static void full_boot_task(void *arg)
{
    (void)arg;
    SHIM_LOGI("FULL AirPlay boot task started\r\n");
    char dev_id[48];
    char pubkey[96];
    char srcver[32];
    uint16_t port = 0U;
    bool ready = false;
    for (int attempt = 0; !s_full_boot_stop && attempt < 80; ++attempt) {
        if (bk_cp_airplay_full_is_running(&port) && port > 0U) {
            SHIM_LOGI("FULL AirPlay boot: already running port=%u\r\n", (unsigned)port);
            ready = true;
            break;
        }
        /* Wait for NCM LL, rebind listen socket to it, THEN start RTSP — all
         * before Lockdown TLS (new lwip sockets during/after TLS hang). */
        bk_cp_airplay_status_t ast;
        bk_cp_airplay_get_status(&ast);
        if (ast.ipv6_addr[0] == '\0' ||
            (ast.ipv6_addr[0] == ':' && ast.ipv6_addr[1] == ':' &&
             ast.ipv6_addr[2] == '\0')) {
            if ((attempt % 10) == 0) {
                SHIM_LOGW("FULL AirPlay boot: waiting for NCM IPv6 (try %d)\r\n",
                          attempt);
            }
            rtos_delay_milliseconds(100);
            continue;
        }

        if (airplay_rtsp_prebind_ncm(AIRPLAY_RTSP_DEFAULT_PORT) != ESP_OK) {
            if ((attempt % 10) == 0) {
                SHIM_LOGW("FULL AirPlay boot: NCM LL prebind failed (try %d)\r\n",
                          attempt);
            }
            rtos_delay_milliseconds(100);
            continue;
        }

        memset(dev_id, 0, sizeof(dev_id));
        memset(pubkey, 0, sizeof(pubkey));
        memset(srcver, 0, sizeof(srcver));
        port = 0U;
        bk_err_t err = bk_cp_airplay_full_start(dev_id, sizeof(dev_id),
                                                pubkey, sizeof(pubkey),
                                                srcver, sizeof(srcver),
                                                &port);
        if (err == BK_OK && port > 0U) {
            SHIM_LOGI("FULL AirPlay boot: ready port=%u\r\n", (unsigned)port);
            ready = true;
            break;
        }
        if ((attempt % 10) == 0) {
            SHIM_LOGW("FULL AirPlay boot: retry %d err=%d\r\n", attempt, (int)err);
        }
        rtos_delay_milliseconds(100);
    }
    if (ready && s_boot_ready_cb != NULL) {
        s_boot_ready_cb(s_boot_ready_ctx);
    }
    bk_cp_boot_release(&s_full_boot_running);
    s_full_boot_thread = NULL;
    rtos_delete_thread(NULL);
}

bk_err_t bk_cp_airplay_full_prebind(void)
{
    esp_err_t err = airplay_rtsp_prebind(AIRPLAY_RTSP_DEFAULT_PORT);
    return (err == ESP_OK) ? BK_OK : BK_ERR_IO;
}

bk_err_t bk_cp_airplay_full_prebind_ncm(void)
{
    esp_err_t err = airplay_rtsp_prebind_ncm(AIRPLAY_RTSP_DEFAULT_PORT);
    return (err == ESP_OK) ? BK_OK : BK_ERR_IO;
}

bk_err_t bk_cp_airplay_full_start_accept(void)
{
    if (s_rtsp_server == NULL) {
        return BK_ERR_INVALID_STATE;
    }
    esp_err_t err = airplay_rtsp_server_start_accept(s_rtsp_server);
    return (err == ESP_OK) ? BK_OK : BK_ERR_IO;
}

void bk_cp_airplay_full_request_start(void)
{
    full_lock_ensure();
    if (!s_full_lock_ready) {
        SHIM_LOGE("cp_ap_boot lock unavailable\r\n");
        return;
    }
    rtos_lock_mutex(&s_full_lock);
    if (bk_cp_airplay_full_is_running(NULL) || !bk_cp_boot_claim(&s_full_boot_running)) {
        rtos_unlock_mutex(&s_full_lock);
        return;
    }
    s_full_boot_stop = false;
    rtos_unlock_mutex(&s_full_lock);
    if (rtos_create_thread(&s_full_boot_thread, BEKEN_DEFAULT_WORKER_PRIORITY,
                           "cp_ap_boot",
                           (beken_thread_function_t)full_boot_task,
                           12288, NULL) != BK_OK) {
        bk_cp_boot_release(&s_full_boot_running);
        s_full_boot_thread = NULL;
        SHIM_LOGE("create cp_ap_boot thread failed\r\n");
    } else {
        SHIM_LOGI("FULL AirPlay boot requested\r\n");
    }
}

bk_err_t bk_cp_airplay_full_stop(void)
{
    s_full_boot_stop = true;
    for (int i = 0; i < 50 && s_full_boot_running; ++i) {
        rtos_delay_milliseconds(20);
    }
    if (!bk_cp_boot_stop_allowed(__atomic_load_n(&s_full_boot_running, __ATOMIC_ACQUIRE))) {
        SHIM_LOGW("cp_ap_boot still running; leaving RTSP up\r\n");
        return BK_ERR_TIMEOUT;
    }

    full_lock_ensure();
    if (s_full_lock_ready) {
        rtos_lock_mutex(&s_full_lock);
    }
    if (s_rtsp_server != NULL) {
        airplay_rtsp_server_stop(s_rtsp_server);
        s_rtsp_server = NULL;
    }
    if (s_full_lock_ready) {
        rtos_unlock_mutex(&s_full_lock);
    }
    /* Re-arm after detach — safe once USB/TLS is gone. */
    (void)airplay_rtsp_prebind(AIRPLAY_RTSP_DEFAULT_PORT);
#if defined(BK_CP_DEBUG_NCM_TAP) && BK_CP_DEBUG_NCM_TAP
    if (s_orig_ncm_input != NULL && g_cdc_ncm_netif.input == ncm_tap_input) {
        g_cdc_ncm_netif.input = s_orig_ncm_input;
        s_orig_ncm_input = NULL;
    }
    if (s_orig_ncm_tx != NULL && g_cdc_ncm_netif.linkoutput == ncm_tap_tx) {
        g_cdc_ncm_netif.linkoutput = s_orig_ncm_tx;
        s_orig_ncm_tx = NULL;
    }
#endif
    media_bridge_reset();
    /* Keep touch service alive across session restarts; it no-ops without HID epoch. */
    return BK_OK;
}

#endif /* CONFIG_USBH_APPLE_CARPLAY */
