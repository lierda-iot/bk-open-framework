/* SPDX-License-Identifier: Apache-2.0 */
#include "bk_http_vfs.h"
#include "bk_port_mem.h"
#include "bk_port_os.h"

#include <ctype.h>
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#if BK_OF_TARGET_BUILD
#include <components/log.h>
#include <os/os.h>
#include "bk_filesystem.h"
#include "bk_http_tiny.h"
#include "bk_vfs.h"
extern int bk_vfs_init(void);
#define HVFS_LOGI(fmt, ...) BK_LOGI("http_vfs", fmt "\r\n", ##__VA_ARGS__)
#define HVFS_LOGW(fmt, ...) BK_LOGW("http_vfs", fmt "\r\n", ##__VA_ARGS__)
#define HVFS_LOGE(fmt, ...) BK_LOGE("http_vfs", fmt "\r\n", ##__VA_ARGS__)
#else
#define HVFS_LOGI(fmt, ...) ((void)0)
#define HVFS_LOGW(fmt, ...) ((void)0)
#define HVFS_LOGE(fmt, ...) ((void)0)
#endif

/* shortcut: 目标板使用 SDK webclient 默认 TLS 策略（由 CONFIG_WEBCLIENT_TLS 控制），证书加固与过期刷新闭环在 P4 前补齐 */

#define HVFS_MAX_BLOCKS        32U
#define HVFS_PREFETCH_Q_CAP    8U
#define HVFS_MAX_INFLIGHT      4U
#define HVFS_RETRY_MAX         3U
#define HVFS_PREFETCH_STACK    12288U
#define HVFS_DEFAULT_UA        "Mozilla/5.0 (Windows NT 10.0; Win64; x64) AppleWebKit/537.36 (KHTML, like Gecko) Chrome/126.0.0.0 Safari/537.36"

typedef struct {
    bool valid;
    uint64_t blk_idx;
    size_t data_len;
    uint64_t last_use_seq;
    uint8_t *data;
} hvfs_blk_meta_t;

typedef struct {
    bool active;
    bool in_progress;
    bool done;
    uint64_t blk_idx;
    bk_err_t err;
    uint32_t waiters;
} hvfs_demand_t;

struct bk_http_range_cache {
    bk_port_mutex_t lock;
    bk_port_thread_t prefetch_thread;
    volatile bool prefetch_stop;
    hvfs_demand_t demands[HVFS_MAX_INFLIGHT];
    uint64_t prefetch_q[HVFS_PREFETCH_Q_CAP];
    uint8_t prefetch_head;
    uint8_t prefetch_count;
    uint64_t inflight_blks[HVFS_MAX_INFLIGHT];
    uint8_t inflight_count;

    char url[BK_HTTP_VFS_URL_MAX_LEN + 1U];
    char backup_url[BK_HTTP_VFS_URL_MAX_LEN + 1U];
    char referer[256];
    char user_agent[160];
    char cookie[512];
    char *ca_pem;
    bool use_backup;

    bk_http_range_fetch_fn_t fetch_fn;
    void *fetch_ctx;
#if BK_OF_TARGET_BUILD
    bk_port_mutex_t io_lock;
    bk_http_tiny_conn_t *http_conn;
    bk_http_tiny_resp_t *http_resp;
#endif

    size_t block_size;
    size_t block_count;
    uint32_t pool_cap;
    uint8_t *pool;
    uint8_t *staging_alloc;
    uint8_t *staging_buf;
    bool staging_in_use;
    hvfs_blk_meta_t meta[HVFS_MAX_BLOCKS];
    uint64_t use_seq;

    uint64_t total_size;
    bk_http_vfs_stats_t stats;
};

volatile bool g_bk_http_vfs_abort = false;

void bk_http_vfs_abort_active(void)
{
    g_bk_http_vfs_abort = true;
}

void bk_http_vfs_reset_abort(void)
{
    g_bk_http_vfs_abort = false;
}

#if BK_OF_TARGET_BUILD
static bk_err_t target_webclient_fetch_range(void *user_ctx,
                                             const char *url,
                                             const char *referer,
                                             const char *user_agent,
                                             const char *cookie,
                                             uint64_t offset,
                                             size_t len,
                                             uint8_t *out_buf,
                                             size_t *out_read,
                                             uint64_t *out_total_size)
{
    struct bk_http_range_cache *c = (struct bk_http_range_cache *)user_ctx;
    if (url == NULL || out_buf == NULL || len == 0U || out_read == NULL) {
        return BK_ERR_INVALID_ARG;
    }
    *out_read = 0U;
    if (g_bk_http_vfs_abort || (c != NULL && c->prefetch_stop)) {
        return BK_ERR_TIMEOUT;
    }

    bk_http_tiny_req_t req = {
        .url = url,
        .referer = referer,
        .user_agent = (user_agent != NULL && user_agent[0] != '\0') ? user_agent : HVFS_DEFAULT_UA,
        .cookie = cookie,
        .ca_pem = (c != NULL) ? c->ca_pem : NULL,
        .use_range = true,
        .range_start = offset,
        .range_end = offset + (uint64_t)len - 1ULL,
        .timeout_ms = 10000U,
        .abort_flag = &g_bk_http_vfs_abort,
        .abort_flag2 = (c != NULL) ? &c->prefetch_stop : NULL,
    };
    size_t got = 0U;
    bk_err_t err;
    int resp_status = 0;
    uint64_t resp_total = 0U;
    if (c != NULL && c->http_conn != NULL && c->http_resp != NULL && c->io_lock != NULL) {
        bool locked = false;
        for (int tries = 0; tries < 30; tries++) {
            if (g_bk_http_vfs_abort || c->prefetch_stop) {
                return BK_ERR_TIMEOUT;
            }
            if (bk_port_mutex_lock(c->io_lock, 500U) == BK_OK) {
                locked = true;
                break;
            }
        }
        if (!locked) {
            return BK_ERR_TIMEOUT;
        }
        err = (g_bk_http_vfs_abort || c->prefetch_stop)
                  ? BK_ERR_TIMEOUT
                  : bk_http_tiny_conn_get(c->http_conn, &req, out_buf, len, &got, c->http_resp);
        resp_status = c->http_resp->status_code;
        resp_total = c->http_resp->total_size;
        (void)bk_port_mutex_unlock(c->io_lock);
    } else {
        bk_http_tiny_resp_t *tmp_resp =
            (bk_http_tiny_resp_t *)bk_port_malloc(sizeof(*tmp_resp), BK_MEM_CAP_PSRAM, "hvfs_resp");
        if (tmp_resp == NULL) {
            return BK_ERR_NO_MEM;
        }
        err = bk_http_tiny_get(&req, out_buf, len, &got, tmp_resp);
        resp_status = tmp_resp->status_code;
        resp_total = tmp_resp->total_size;
        bk_port_free(tmp_resp);
    }
    if (err != BK_OK) {
        return err;
    }
    if (resp_status == 403 || resp_status == 410) {
        HVFS_LOGW("HTTP %d on Range offset=%llu", resp_status, (unsigned long long)offset);
        return BK_ERR_NOT_VERIFIED;
    }
    if (resp_status == 416) {
        if (resp_total > 0U && out_total_size != NULL) {
            *out_total_size = resp_total;
        }
        *out_read = 0U;
        return BK_OK;
    }
    if (resp_status != 206 && resp_status != 200) {
        HVFS_LOGE("HTTP status=%d offset=%llu", resp_status, (unsigned long long)offset);
        return BK_ERR_IO;
    }
    if (resp_status == 200 && offset > 0U) {
        HVFS_LOGE("Server ignored Range header (HTTP 200 at offset=%llu)",
                  (unsigned long long)offset);
        return BK_ERR_NOT_SUPPORTED;
    }
    if (resp_total > 0U && out_total_size != NULL) {
        *out_total_size = resp_total;
    }
    *out_read = got;
    return (got > 0U) ? BK_OK : BK_ERR_IO;
}
#endif

static int find_block_locked(const struct bk_http_range_cache *c, uint64_t blk_idx)
{
    for (size_t i = 0U; i < c->block_count; i++) {
        if (c->meta[i].valid && c->meta[i].blk_idx == blk_idx) {
            return (int)i;
        }
    }
    return -1;
}

static size_t pick_victim_slot_locked(const struct bk_http_range_cache *c)
{
    for (size_t i = 0U; i < c->block_count; i++) {
        if (!c->meta[i].valid) {
            return i;
        }
    }
    size_t victim = 0U;
    uint64_t oldest = c->meta[0].last_use_seq;
    for (size_t i = 1U; i < c->block_count; i++) {
        if (c->meta[i].last_use_seq < oldest) {
            oldest = c->meta[i].last_use_seq;
            victim = i;
        }
    }
    return victim;
}

static bool inflight_has_locked(const struct bk_http_range_cache *c, uint64_t blk_idx)
{
    for (uint8_t i = 0U; i < c->inflight_count; i++) {
        if (c->inflight_blks[i] == blk_idx) {
            return true;
        }
    }
    return false;
}

static bool inflight_add_locked(struct bk_http_range_cache *c, uint64_t blk_idx)
{
    if (c->inflight_count >= HVFS_MAX_INFLIGHT) {
        return false;
    }
    c->inflight_blks[c->inflight_count++] = blk_idx;
    return true;
}

static void inflight_remove_locked(struct bk_http_range_cache *c, uint64_t blk_idx)
{
    for (uint8_t i = 0U; i < c->inflight_count; i++) {
        if (c->inflight_blks[i] == blk_idx) {
            c->inflight_count--;
            c->inflight_blks[i] = c->inflight_blks[c->inflight_count];
            return;
        }
    }
}

static void prefetch_q_push_locked(struct bk_http_range_cache *c, uint64_t blk_idx)
{
    for (uint8_t i = 0U; i < c->prefetch_count; i++) {
        uint8_t pos = (uint8_t)((c->prefetch_head + i) % HVFS_PREFETCH_Q_CAP);
        if (c->prefetch_q[pos] == blk_idx) {
            return;
        }
    }
    if (c->prefetch_count >= HVFS_PREFETCH_Q_CAP) {
        c->prefetch_head = (uint8_t)((c->prefetch_head + 1U) % HVFS_PREFETCH_Q_CAP);
        c->prefetch_count--;
    }
    uint8_t tail = (uint8_t)((c->prefetch_head + c->prefetch_count) % HVFS_PREFETCH_Q_CAP);
    c->prefetch_q[tail] = blk_idx;
    c->prefetch_count++;
}

static bool prefetch_q_pop_locked(struct bk_http_range_cache *c, uint64_t *out_blk)
{
    if (c->prefetch_count == 0U) {
        return false;
    }
    *out_blk = c->prefetch_q[c->prefetch_head];
    c->prefetch_head = (uint8_t)((c->prefetch_head + 1U) % HVFS_PREFETCH_Q_CAP);
    c->prefetch_count--;
    return true;
}

static bk_err_t fetch_block_into_cache(struct bk_http_range_cache *c, uint64_t blk_idx, bool is_prefetch)
{
    if (c == NULL || c->fetch_fn == NULL) {
        return BK_ERR_INVALID_ARG;
    }

    if (bk_port_mutex_lock(c->lock, 5000U) != BK_OK) {
        return BK_ERR_TIMEOUT;
    }
    if (find_block_locked(c, blk_idx) >= 0) {
        (void)bk_port_mutex_unlock(c->lock);
        return BK_OK;
    }
    if (c->total_size > 0U && blk_idx * (uint64_t)c->block_size >= c->total_size) {
        (void)bk_port_mutex_unlock(c->lock);
        return BK_OK;
    }
    /* Wait if another thread is currently fetching this exact block (or inflight table full) */
    while ((inflight_has_locked(c, blk_idx) || (!is_prefetch && c->inflight_count >= HVFS_MAX_INFLIGHT)) &&
           !c->prefetch_stop && !g_bk_http_vfs_abort) {
        (void)bk_port_mutex_unlock(c->lock);
        bk_port_sleep_ms(5U);
        if (bk_port_mutex_lock(c->lock, 5000U) != BK_OK) {
            return BK_ERR_TIMEOUT;
        }
        if (find_block_locked(c, blk_idx) >= 0) {
            (void)bk_port_mutex_unlock(c->lock);
            return BK_OK;
        }
    }
    if (g_bk_http_vfs_abort || c->prefetch_stop) {
        (void)bk_port_mutex_unlock(c->lock);
        return BK_ERR_TIMEOUT;
    }
    if (is_prefetch && c->inflight_count > 0U) {
        (void)bk_port_mutex_unlock(c->lock);
        return BK_ERR_BUSY;
    }

    if (!inflight_add_locked(c, blk_idx)) {
        (void)bk_port_mutex_unlock(c->lock);
        return BK_ERR_BUSY;
    }

    uint8_t *rx_buf = NULL;
    bool uses_staging = false;
    bool tmp_owned = false;
    if (!c->staging_in_use && c->staging_buf != NULL) {
        c->staging_in_use = true;
        rx_buf = c->staging_buf;
        uses_staging = true;
    }

    /* c->url/backup_url/referer/user_agent/cookie are immutable after create();
     * reference them directly instead of allocating ~3 KB buffers on caller stack. */
    const char *req_url = (c->use_backup && c->backup_url[0] != '\0') ? c->backup_url : c->url;
    const char *referer = c->referer;
    const char *ua = c->user_agent;
    const char *cookie = c->cookie;
    uint64_t known_total = c->total_size;
    size_t req_len = c->block_size;
    uint32_t alloc_cap = c->pool_cap;
    uint64_t offset = blk_idx * (uint64_t)c->block_size;
    if (known_total > 0U && offset + req_len > known_total) {
        req_len = (size_t)(known_total - offset);
    }
    (void)bk_port_mutex_unlock(c->lock);

    if (rx_buf == NULL) {
        rx_buf = (uint8_t *)bk_port_malloc(c->block_size, alloc_cap, "http_vfs_tmp");
        tmp_owned = true;
    }
    if (rx_buf == NULL) {
        if (bk_port_mutex_lock(c->lock, 5000U) == BK_OK) {
            inflight_remove_locked(c, blk_idx);
            (void)bk_port_mutex_unlock(c->lock);
        }
        return BK_ERR_NO_MEM;
    }

    bk_err_t err = BK_ERR_IO;
    size_t got = 0U;
    uint64_t total_reported = 0U;

    for (uint32_t attempt = 0U; attempt < HVFS_RETRY_MAX; attempt++) {
        if (g_bk_http_vfs_abort || c->prefetch_stop) {
            err = BK_ERR_TIMEOUT;
            break;
        }
        if (attempt > 0U) {
            if (bk_port_mutex_lock(c->lock, 5000U) == BK_OK) {
                c->stats.net_retries++;
                (void)bk_port_mutex_unlock(c->lock);
            }
            bk_port_sleep_ms(attempt * 250U);
            if (g_bk_http_vfs_abort || c->prefetch_stop) {
                err = BK_ERR_TIMEOUT;
                break;
            }
        }

        if (bk_port_mutex_lock(c->lock, 5000U) == BK_OK) {
            c->stats.net_requests++;
            (void)bk_port_mutex_unlock(c->lock);
        }

        got = 0U;
        total_reported = 0U;
        err = c->fetch_fn(c->fetch_ctx, req_url, referer, ua, cookie,
                          offset, req_len, rx_buf, &got, &total_reported);
        if (g_bk_http_vfs_abort || c->prefetch_stop) {
            err = BK_ERR_TIMEOUT;
            break;
        }
        if (err == BK_OK) {
            uint64_t eff_total = (total_reported > 0U) ? total_reported : known_total;
            size_t expect = req_len;
            if (eff_total > 0U && offset + (uint64_t)expect > eff_total) {
                expect = (offset < eff_total) ? (size_t)(eff_total - offset) : 0U;
            }
            if (expect > 0U && got < expect) {
                HVFS_LOGW("Short Range read off=%llu got=%u/%u, retrying",
                          (unsigned long long)offset, (unsigned)got, (unsigned)expect);
                err = BK_ERR_IO;
            } else {
                break;
            }
        }
        if ((err == BK_ERR_NOT_VERIFIED || err == BK_ERR_IO || err == BK_ERR_TIMEOUT) &&
            c->backup_url[0] != '\0') {
            bool switched = false;
            if (bk_port_mutex_lock(c->lock, 5000U) == BK_OK) {
                if (!c->use_backup) {
                    c->use_backup = true;
                    c->stats.using_backup_url = true;
                    switched = true;
                }
                req_url = c->backup_url;
                (void)bk_port_mutex_unlock(c->lock);
            }
            if (switched) {
                HVFS_LOGW("Switched to backup CDN URL (err=%d)", (int)err);
            }
        }
    }

    while (bk_port_mutex_lock(c->lock, 5000U) != BK_OK) {
        bk_port_sleep_ms(5U);
    }
    if (err == BK_OK) {
        if (total_reported > 0U) {
            c->total_size = total_reported;
            c->stats.total_size = total_reported;
        }
        if (got > 0U) {
            int existing = find_block_locked(c, blk_idx);
            size_t slot = (existing >= 0) ? (size_t)existing : pick_victim_slot_locked(c);
            if (uses_staging) {
                /* Zero-copy O(1) slot swap: avoids 128 KB Non-Cacheable PSRAM memcpy under lock */
                uint8_t *old_slot_buf = c->meta[slot].data;
                c->meta[slot].data = rx_buf;
                c->staging_buf = old_slot_buf;
            } else {
                memcpy(c->meta[slot].data, rx_buf, got);
            }
            c->meta[slot].valid = true;
            c->meta[slot].blk_idx = blk_idx;
            c->meta[slot].data_len = got;
            c->meta[slot].last_use_seq = ++c->use_seq;
            c->stats.bytes_fetched += got;
        }
    }
    if (uses_staging) {
        c->staging_in_use = false;
    }
    inflight_remove_locked(c, blk_idx);
    (void)bk_port_mutex_unlock(c->lock);

    if (tmp_owned) {
        bk_port_free(rx_buf);
    }
    return err;
}

static bk_err_t request_block_via_io_thread(struct bk_http_range_cache *c, uint64_t blk_idx)
{
    int slot = -1;
    if (bk_port_mutex_lock(c->lock, 5000U) != BK_OK) {
        return BK_ERR_TIMEOUT;
    }
    while (!c->prefetch_stop && !g_bk_http_vfs_abort) {
        if (find_block_locked(c, blk_idx) >= 0) {
            (void)bk_port_mutex_unlock(c->lock);
            return BK_OK;
        }
        if (c->total_size > 0U && blk_idx * (uint64_t)c->block_size >= c->total_size) {
            (void)bk_port_mutex_unlock(c->lock);
            return BK_OK;
        }
        /* Join existing demand for the same block if present */
        for (uint8_t i = 0U; i < HVFS_MAX_INFLIGHT; i++) {
            if (c->demands[i].active && !c->demands[i].done && c->demands[i].blk_idx == blk_idx) {
                slot = (int)i;
                c->demands[slot].waiters++;
                break;
            }
        }
        if (slot >= 0) {
            break;
        }
        /* Allocate a free demand slot */
        for (uint8_t i = 0U; i < HVFS_MAX_INFLIGHT; i++) {
            if (!c->demands[i].active) {
                slot = (int)i;
                c->demands[slot].active = true;
                c->demands[slot].in_progress = false;
                c->demands[slot].done = false;
                c->demands[slot].blk_idx = blk_idx;
                c->demands[slot].err = BK_OK;
                c->demands[slot].waiters = 1U;
                break;
            }
        }
        if (slot >= 0) {
            break;
        }
        (void)bk_port_mutex_unlock(c->lock);
        bk_port_sleep_ms(5U);
        if (bk_port_mutex_lock(c->lock, 5000U) != BK_OK) {
            return BK_ERR_TIMEOUT;
        }
    }
    if (slot < 0) {
        (void)bk_port_mutex_unlock(c->lock);
        return BK_ERR_TIMEOUT;
    }

    while (!c->demands[slot].done && !c->prefetch_stop && !g_bk_http_vfs_abort) {
        (void)bk_port_mutex_unlock(c->lock);
        bk_port_sleep_ms(5U);
        while (bk_port_mutex_lock(c->lock, 5000U) != BK_OK) {
            bk_port_sleep_ms(5U);
        }
    }

    bk_err_t err = c->demands[slot].done ? c->demands[slot].err : BK_ERR_TIMEOUT;
    if (c->demands[slot].waiters > 0U) {
        c->demands[slot].waiters--;
    }
    if (c->demands[slot].waiters == 0U && !c->demands[slot].in_progress) {
        c->demands[slot].active = false;
    }
    (void)bk_port_mutex_unlock(c->lock);
    return err;
}

static void prefetch_thread_fn(void *arg)
{
    struct bk_http_range_cache *c = (struct bk_http_range_cache *)arg;
    while (!c->prefetch_stop) {
        int demand_slot = -1;
        bool do_prefetch = false;
        uint64_t target_blk = 0U;

        if (bk_port_mutex_lock(c->lock, 1000U) != BK_OK) {
            bk_port_sleep_ms(5U);
            continue;
        }
        /* 1) Highest priority: on-demand foreground misses offloaded from small-stack readers */
        for (uint8_t i = 0U; i < HVFS_MAX_INFLIGHT; i++) {
            if (c->demands[i].active && !c->demands[i].done && !c->demands[i].in_progress) {
                c->demands[i].in_progress = true;
                demand_slot = (int)i;
                target_blk = c->demands[i].blk_idx;
                break;
            }
        }
        /* 2) Background sequential window prefetch when no foreground demand is pending */
        if (demand_slot < 0 && c->inflight_count == 0U) {
            while (prefetch_q_pop_locked(c, &target_blk)) {
                if (find_block_locked(c, target_blk) < 0 &&
                    !inflight_has_locked(c, target_blk) &&
                    (c->total_size == 0U || target_blk * (uint64_t)c->block_size < c->total_size)) {
                    do_prefetch = true;
                    break;
                }
            }
        }
        (void)bk_port_mutex_unlock(c->lock);

        if (demand_slot >= 0) {
            bk_err_t err = fetch_block_into_cache(c, target_blk, false);
            while (bk_port_mutex_lock(c->lock, 5000U) != BK_OK) {
                bk_port_sleep_ms(5U);
            }
            c->demands[demand_slot].err = err;
            c->demands[demand_slot].done = true;
            c->demands[demand_slot].in_progress = false;
            if (c->demands[demand_slot].waiters == 0U) {
                c->demands[demand_slot].active = false;
            }
            (void)bk_port_mutex_unlock(c->lock);
        } else if (do_prefetch) {
            bk_err_t err = fetch_block_into_cache(c, target_blk, true);
            if (err == BK_ERR_BUSY && !c->prefetch_stop) {
                if (bk_port_mutex_lock(c->lock, 1000U) == BK_OK) {
                    prefetch_q_push_locked(c, target_blk);
                    (void)bk_port_mutex_unlock(c->lock);
                }
                bk_port_sleep_ms(5U);
            }
        } else {
            bk_port_sleep_ms(5U);
        }
    }
}

bk_err_t bk_http_range_cache_create(const bk_http_vfs_stream_cfg_t *cfg,
                                    bk_http_range_cache_handle_t *out_cache)
{
    if (cfg == NULL || cfg->url == NULL || cfg->url[0] == '\0' || out_cache == NULL) {
        return BK_ERR_INVALID_ARG;
    }
    *out_cache = NULL;

    size_t blk_size = (cfg->block_size > 0U) ? cfg->block_size : BK_HTTP_VFS_DEFAULT_BLK_SIZE;
    size_t blk_cnt = (cfg->block_count > 0U) ? cfg->block_count : BK_HTTP_VFS_DEFAULT_BLK_CNT;
    if (blk_cnt > HVFS_MAX_BLOCKS) {
        blk_cnt = HVFS_MAX_BLOCKS;
    }
    if (blk_size > (SIZE_MAX / blk_cnt)) {
        return BK_ERR_INVALID_ARG;
    }

    struct bk_http_range_cache *c =
        (struct bk_http_range_cache *)calloc(1U, sizeof(*c));
    if (c == NULL) {
        return BK_ERR_NO_MEM;
    }

#if BK_OF_TARGET_BUILD
    /* Use 10 MB PSRAM1 CODED slab so AP_PSRAM_HEAP stays free for long-video MP4 sample tables */
    uint32_t pool_cap = BK_MEM_CAP_PSRAM_SLAB_CODED;
#else
    uint32_t pool_cap = BK_MEM_CAP_PSRAM;
#endif
    c->pool_cap = pool_cap;
    c->pool = (uint8_t *)bk_port_malloc(blk_size * blk_cnt, pool_cap, "http_vfs_pool");
    c->staging_alloc = (uint8_t *)bk_port_malloc(blk_size, pool_cap, "http_vfs_tmp");
    if (c->pool == NULL || c->staging_alloc == NULL) {
        if (c->staging_alloc != NULL) bk_port_free(c->staging_alloc);
        if (c->pool != NULL) bk_port_free(c->pool);
        free(c);
        return BK_ERR_NO_MEM;
    }
    c->staging_buf = c->staging_alloc;
    for (size_t i = 0U; i < blk_cnt; i++) {
        c->meta[i].data = c->pool + i * blk_size;
    }

    if (bk_port_mutex_create(false, &c->lock) != BK_OK) {
        bk_port_free(c->staging_alloc);
        bk_port_free(c->pool);
        free(c);
        return BK_ERR_NO_MEM;
    }

    c->block_size = blk_size;
    c->block_count = blk_cnt;
    snprintf(c->url, sizeof(c->url), "%s", cfg->url);
    if (cfg->backup_url != NULL) {
        snprintf(c->backup_url, sizeof(c->backup_url), "%s", cfg->backup_url);
    }
    if (cfg->referer != NULL) {
        snprintf(c->referer, sizeof(c->referer), "%s", cfg->referer);
    }
    if (cfg->user_agent != NULL && cfg->user_agent[0] != '\0') {
        snprintf(c->user_agent, sizeof(c->user_agent), "%s", cfg->user_agent);
    } else {
        snprintf(c->user_agent, sizeof(c->user_agent), "%s", HVFS_DEFAULT_UA);
    }
    if (cfg->cookie != NULL) {
        snprintf(c->cookie, sizeof(c->cookie), "%s", cfg->cookie);
    }
    if (cfg->ca_pem != NULL && cfg->ca_pem[0] != '\0') {
        size_t ca_len = strlen(cfg->ca_pem) + 1U;
        c->ca_pem = (char *)bk_port_malloc(ca_len, BK_MEM_CAP_PSRAM, "hvfs_ca");
        if (c->ca_pem == NULL) {
            bk_port_mutex_destroy(c->lock);
            bk_port_free(c->staging_alloc);
            bk_port_free(c->pool);
            free(c);
            return BK_ERR_NO_MEM;
        }
        memcpy(c->ca_pem, cfg->ca_pem, ca_len);
    }

    if (cfg->fetch_fn != NULL) {
        c->fetch_fn = cfg->fetch_fn;
        c->fetch_ctx = cfg->fetch_ctx;
    } else {
#if BK_OF_TARGET_BUILD
        if (bk_port_mutex_create(false, &c->io_lock) != BK_OK) {
            if (c->ca_pem != NULL) bk_port_free(c->ca_pem);
            bk_port_mutex_destroy(c->lock);
            bk_port_free(c->staging_alloc);
            bk_port_free(c->pool);
            free(c);
            return BK_ERR_NO_MEM;
        }
        c->http_conn = bk_http_tiny_conn_create();
        c->http_resp = (bk_http_tiny_resp_t *)bk_port_malloc(
            sizeof(*c->http_resp), BK_MEM_CAP_PSRAM, "hvfs_resp");
        c->fetch_fn = target_webclient_fetch_range;
        c->fetch_ctx = c;
#else
        if (c->ca_pem != NULL) bk_port_free(c->ca_pem);
        bk_port_mutex_destroy(c->lock);
        bk_port_free(c->staging_alloc);
        bk_port_free(c->pool);
        free(c);
        return BK_ERR_INVALID_ARG;
#endif
    }

    /* Probe block 0 to learn total_size and warm ftyp/moov header */
    bk_err_t err = fetch_block_into_cache(c, 0U, false);
    if (err != BK_OK || c->total_size == 0U) {
#if BK_OF_TARGET_BUILD
        if (c->http_resp != NULL) bk_port_free(c->http_resp);
        if (c->http_conn != NULL) bk_http_tiny_conn_destroy(c->http_conn);
        if (c->io_lock != NULL) bk_port_mutex_destroy(c->io_lock);
#endif
        if (c->ca_pem != NULL) bk_port_free(c->ca_pem);
        bk_port_mutex_destroy(c->lock);
        bk_port_free(c->staging_alloc);
        bk_port_free(c->pool);
        free(c);
        return (err != BK_OK) ? err : BK_ERR_IO;
    }

    if (cfg->enable_prefetch) {
        c->prefetch_stop = false;
        if (bk_port_thread_create("hvfs_pref", HVFS_PREFETCH_STACK,
                                  prefetch_thread_fn, c, &c->prefetch_thread) != BK_OK) {
            HVFS_LOGW("prefetch thread create failed; falling back to sync fetch");
            c->prefetch_thread = NULL;
        }
    }

    HVFS_LOGI("cache ready: size=%llu blk=%u*%u",
              (unsigned long long)c->total_size, (unsigned)blk_cnt, (unsigned)blk_size);
    *out_cache = c;
    return BK_OK;
}

void bk_http_range_cache_destroy(bk_http_range_cache_handle_t cache)
{
    if (cache == NULL) {
        return;
    }
    cache->prefetch_stop = true;
    if (cache->prefetch_thread != NULL) {
        (void)bk_port_thread_join(cache->prefetch_thread);
        cache->prefetch_thread = NULL;
    }
#if BK_OF_TARGET_BUILD
    if (cache->http_resp != NULL) {
        bk_port_free(cache->http_resp);
        cache->http_resp = NULL;
    }
    if (cache->http_conn != NULL) {
        bk_http_tiny_conn_destroy(cache->http_conn);
        cache->http_conn = NULL;
    }
    if (cache->io_lock != NULL) {
        bk_port_mutex_destroy(cache->io_lock);
        cache->io_lock = NULL;
    }
#endif
    if (cache->lock != NULL) {
        bk_port_mutex_destroy(cache->lock);
    }
    if (cache->ca_pem != NULL) {
        bk_port_free(cache->ca_pem);
    }
    if (cache->pool != NULL) {
        bk_port_free(cache->pool);
    }
    if (cache->staging_alloc != NULL) {
        bk_port_free(cache->staging_alloc);
    }
    free(cache);
}

uint64_t bk_http_range_cache_size(bk_http_range_cache_handle_t cache)
{
    return (cache != NULL) ? cache->total_size : 0U;
}

bk_err_t bk_http_range_cache_read(bk_http_range_cache_handle_t cache,
                                  uint64_t offset,
                                  void *out_buf,
                                  size_t len,
                                  size_t *out_read)
{
    if (cache == NULL || out_buf == NULL || out_read == NULL) {
        return BK_ERR_INVALID_ARG;
    }
    *out_read = 0U;
    if (len == 0U || offset >= cache->total_size) {
        return BK_OK;
    }

    if (offset + (uint64_t)len > cache->total_size) {
        len = (size_t)(cache->total_size - offset);
    }

    uint8_t *dst = (uint8_t *)out_buf;
    size_t done = 0U;
    uint64_t last_miss_blk = UINT64_MAX;
    uint32_t same_blk_misses = 0U;

    while (done < len) {
        uint64_t cur_off = offset + (uint64_t)done;
        uint64_t blk_idx = cur_off / (uint64_t)cache->block_size;
        size_t in_blk = (size_t)(cur_off % (uint64_t)cache->block_size);

        if (bk_port_mutex_lock(cache->lock, 5000U) != BK_OK) {
            *out_read = done;
            return (done > 0U) ? BK_OK : BK_ERR_TIMEOUT;
        }
        /* Re-check EOF inside lock in case HTTP 416 / Content-Range shrunk total_size */
        if (cur_off >= cache->total_size) {
            (void)bk_port_mutex_unlock(cache->lock);
            break;
        }
        int slot = find_block_locked(cache, blk_idx);
        if (slot >= 0) {
            cache->stats.cache_hits++;
            cache->meta[slot].last_use_seq = ++cache->use_seq;
            size_t avail = (in_blk < cache->meta[slot].data_len)
                               ? (cache->meta[slot].data_len - in_blk)
                               : 0U;
            size_t chunk = len - done;
            if (chunk > avail) {
                chunk = avail;
            }
            if (chunk > 0U) {
                memcpy(dst + done, cache->meta[slot].data + in_blk, chunk);
                done += chunk;
            }
            /* Trigger async window prefetch of upcoming sequential blocks */
            if (cache->prefetch_thread != NULL) {
                size_t pref_win = cache->block_count / 4U;
                if (pref_win < 1U) {
                    pref_win = 1U;
                } else if (pref_win > 4U) {
                    pref_win = 4U;
                }
                for (size_t k = 1U; k <= pref_win; k++) {
                    uint64_t next_blk = blk_idx + (uint64_t)k;
                    if (next_blk * (uint64_t)cache->block_size >= cache->total_size) {
                        break;
                    }
                    if (find_block_locked(cache, next_blk) < 0 &&
                        !inflight_has_locked(cache, next_blk)) {
                        prefetch_q_push_locked(cache, next_blk);
                    }
                }
            }
            (void)bk_port_mutex_unlock(cache->lock);
            same_blk_misses = 0U;
            last_miss_blk = UINT64_MAX;
            if (chunk == 0U) {
                break;
            }
            continue;
        }
        cache->stats.cache_misses++;
        (void)bk_port_mutex_unlock(cache->lock);

        if (blk_idx == last_miss_blk) {
            if (++same_blk_misses > 8U) {
                *out_read = done;
                return (done > 0U) ? BK_OK : BK_ERR_IO;
            }
        } else {
            last_miss_blk = blk_idx;
            same_blk_misses = 1U;
        }

        if (g_bk_http_vfs_abort || cache->prefetch_stop) {
            *out_read = done;
            return (done > 0U) ? BK_OK : BK_ERR_TIMEOUT;
        }
        /* Offload network/TLS miss fetch to the 12 KB dedicated IO thread when active so
         * small-stack VFS readers (e.g. libmp4.a mp4_pref) never overflow their stacks. */
        bk_err_t err = (cache->prefetch_thread != NULL)
                           ? request_block_via_io_thread(cache, blk_idx)
                           : fetch_block_into_cache(cache, blk_idx, false);
        if (err != BK_OK) {
            *out_read = done;
            return (done > 0U) ? BK_OK : err;
        }
    }

    *out_read = done;
    return BK_OK;
}

void bk_http_range_cache_get_stats(bk_http_range_cache_handle_t cache,
                                   bk_http_vfs_stats_t *out_stats)
{
    if (cache == NULL || out_stats == NULL) {
        return;
    }
    if (bk_port_mutex_lock(cache->lock, 1000U) != BK_OK) {
        return;
    }
    *out_stats = cache->stats;
    (void)bk_port_mutex_unlock(cache->lock);
}

/* --------------------- Target bk_vfs ("httpfs") adapter --------------------- */

static bk_port_mutex_t s_vfs_lock = NULL;
static bk_http_range_cache_handle_t s_vfs_cache = NULL;
static uint32_t s_vfs_readers = 0U;
static bool s_vfs_mounted = false;

static void ensure_vfs_lock(void)
{
    if (s_vfs_lock == NULL) {
        (void)bk_port_mutex_create(false, &s_vfs_lock);
    }
}

#if BK_OF_TARGET_BUILD

typedef struct {
    uint64_t pos;
} httpfs_fd_t;

static bool httpfs_match_stream_path(const char *subpath)
{
    if (subpath == NULL) {
        return false;
    }
    while (*subpath == '/') {
        subpath++;
    }
    return (strcmp(subpath, "stream.mp4") == 0);
}

static int httpfs_mount_cb(struct bk_filesystem *fs, unsigned long mount_flags, const void *data)
{
    (void)fs;
    (void)mount_flags;
    (void)data;
    return 0;
}

static int httpfs_unmount_cb(struct bk_filesystem *fs)
{
    (void)fs;
    return 0;
}

static int httpfs_open_cb(struct bk_file *file, const char *path, int oflag)
{
    (void)oflag;
    if (file == NULL || !httpfs_match_stream_path(path)) {
        return -1;
    }
    ensure_vfs_lock();
    if (bk_port_mutex_lock(s_vfs_lock, 2000U) != BK_OK) {
        return -1;
    }
    if (s_vfs_cache == NULL) {
        (void)bk_port_mutex_unlock(s_vfs_lock);
        return -1;
    }
    uint64_t sz = bk_http_range_cache_size(s_vfs_cache);
    (void)bk_port_mutex_unlock(s_vfs_lock);

    httpfs_fd_t *fd = (httpfs_fd_t *)calloc(1U, sizeof(*fd));
    if (fd == NULL) {
        return -1;
    }
    fd->pos = 0U;
    file->f_data = fd;
    file->size = (size_t)sz;
    file->pos = 0;
    return 0;
}

static int httpfs_close_cb(struct bk_file *file)
{
    if (file != NULL && file->f_data != NULL) {
        free(file->f_data);
        file->f_data = NULL;
    }
    return 0;
}

static ssize_t httpfs_read_cb(struct bk_file *file, void *buf, size_t count)
{
    if (file == NULL || file->f_data == NULL || buf == NULL) {
        return -1;
    }
    httpfs_fd_t *fd = (httpfs_fd_t *)file->f_data;
    ensure_vfs_lock();
    if (bk_port_mutex_lock(s_vfs_lock, 5000U) != BK_OK) {
        return -1;
    }
    bk_http_range_cache_handle_t cache = s_vfs_cache;
    if (cache == NULL) {
        (void)bk_port_mutex_unlock(s_vfs_lock);
        return -1;
    }
    s_vfs_readers++;
    (void)bk_port_mutex_unlock(s_vfs_lock);

    size_t got = 0U;
    bk_err_t err = bk_http_range_cache_read(cache, fd->pos, buf, count, &got);

    while (bk_port_mutex_lock(s_vfs_lock, 5000U) != BK_OK) {
        bk_port_sleep_ms(5U);
    }
    if (s_vfs_readers > 0U) {
        s_vfs_readers--;
    }
    (void)bk_port_mutex_unlock(s_vfs_lock);
    if (err != BK_OK) {
        return -1;
    }
    fd->pos += got;
    file->pos = (off_t)fd->pos;
    return (ssize_t)got;
}

static off_t httpfs_lseek_cb(struct bk_file *file, off_t offset, int whence)
{
    if (file == NULL || file->f_data == NULL) {
        return (off_t)-1;
    }
    httpfs_fd_t *fd = (httpfs_fd_t *)file->f_data;

    ensure_vfs_lock();
    if (bk_port_mutex_lock(s_vfs_lock, 2000U) != BK_OK) {
        return (off_t)-1;
    }
    uint64_t total = (s_vfs_cache != NULL) ? bk_http_range_cache_size(s_vfs_cache) : 0U;
    (void)bk_port_mutex_unlock(s_vfs_lock);

    int64_t target = 0;
    if (whence == SEEK_SET) {
        target = (int64_t)offset;
    } else if (whence == SEEK_CUR) {
        target = (int64_t)fd->pos + (int64_t)offset;
    } else if (whence == SEEK_END) {
        target = (int64_t)total + (int64_t)offset;
    } else {
        return (off_t)-1;
    }
    if (target < 0) {
        target = 0;
    }
    if ((uint64_t)target > total) {
        target = (int64_t)total;
    }
    fd->pos = (uint64_t)target;
    file->pos = (off_t)fd->pos;
    return file->pos;
}

static int httpfs_stat_cb(struct bk_filesystem *fs, const char *pathname, struct stat *statbuf)
{
    (void)fs;
    if (statbuf == NULL || !httpfs_match_stream_path(pathname)) {
        return -1;
    }
    ensure_vfs_lock();
    if (bk_port_mutex_lock(s_vfs_lock, 2000U) != BK_OK) {
        return -1;
    }
    if (s_vfs_cache == NULL) {
        (void)bk_port_mutex_unlock(s_vfs_lock);
        return -1;
    }
    uint64_t sz = bk_http_range_cache_size(s_vfs_cache);
    (void)bk_port_mutex_unlock(s_vfs_lock);

    memset(statbuf, 0, sizeof(*statbuf));
    statbuf->st_mode = S_IFREG | 0444;
    statbuf->st_size = (off_t)sz;
    return 0;
}

static off_t httpfs_ftell_cb(struct bk_file *file)
{
    if (file == NULL || file->f_data == NULL) {
        return (off_t)-1;
    }
    return (off_t)((httpfs_fd_t *)file->f_data)->pos;
}

static int httpfs_feof_cb(struct bk_file *file)
{
    if (file == NULL || file->f_data == NULL) {
        return 1;
    }
    httpfs_fd_t *fd = (httpfs_fd_t *)file->f_data;
    return (fd->pos >= (uint64_t)file->size) ? 1 : 0;
}

static struct bk_filesystem_ops s_httpfs_fs_ops = {
    .mount = httpfs_mount_cb,
    .unmount = httpfs_unmount_cb,
};

static struct bk_file_ops s_httpfs_f_ops = {
    .open = httpfs_open_cb,
    .close = httpfs_close_cb,
    .read = httpfs_read_cb,
    .lseek = httpfs_lseek_cb,
    .stat = httpfs_stat_cb,
    .ftell = httpfs_ftell_cb,
    .feof = httpfs_feof_cb,
};

bk_err_t bk_http_vfs_mount(void)
{
    ensure_vfs_lock();
    if (s_vfs_mounted) {
        return BK_OK;
    }
    /* Must call bk_vfs_init() BEFORE bk_register_filesystem(), because the first
     * bk_vfs_init() inside bk_vfs_mount() resets g_filesystem_impls[]. */
    if (bk_vfs_init() != 0) {
        HVFS_LOGE("bk_vfs_init() failed");
        return BK_ERR_IO;
    }
    if (bk_register_filesystem("httpfs", &s_httpfs_fs_ops, &s_httpfs_f_ops) != 0) {
        HVFS_LOGE("bk_register_filesystem(httpfs) failed");
        return BK_ERR_IO;
    }
    if (bk_vfs_mount(NULL, BK_HTTP_VFS_MOUNT_POINT, "httpfs", 0, NULL) != 0) {
        HVFS_LOGE("bk_vfs_mount(%s) failed", BK_HTTP_VFS_MOUNT_POINT);
        return BK_ERR_IO;
    }
    s_vfs_mounted = true;
    HVFS_LOGI("mounted httpfs at %s", BK_HTTP_VFS_MOUNT_POINT);
    return BK_OK;
}
#else
bk_err_t bk_http_vfs_mount(void)
{
    ensure_vfs_lock();
    s_vfs_mounted = true;
    return BK_OK;
}
#endif

bk_err_t bk_http_vfs_set_stream(const bk_http_vfs_stream_cfg_t *cfg, uint64_t *out_file_size)
{
    if (cfg == NULL) {
        return BK_ERR_INVALID_ARG;
    }
    ensure_vfs_lock();
    bk_http_range_cache_handle_t next = NULL;
    bk_err_t err = bk_http_range_cache_create(cfg, &next);
    if (err != BK_OK) {
        return err;
    }

    if (bk_port_mutex_lock(s_vfs_lock, 5000U) != BK_OK) {
        bk_http_range_cache_destroy(next);
        return BK_ERR_TIMEOUT;
    }
    while (s_vfs_readers > 0U) {
        (void)bk_port_mutex_unlock(s_vfs_lock);
        bk_port_sleep_ms(10U);
        if (bk_port_mutex_lock(s_vfs_lock, 5000U) != BK_OK) {
            bk_http_range_cache_destroy(next);
            return BK_ERR_TIMEOUT;
        }
    }
    bk_http_range_cache_handle_t old = s_vfs_cache;
    s_vfs_cache = next;
    if (out_file_size != NULL) {
        *out_file_size = bk_http_range_cache_size(next);
    }
    (void)bk_port_mutex_unlock(s_vfs_lock);

    if (old != NULL) {
        bk_http_range_cache_destroy(old);
    }
    return BK_OK;
}

void bk_http_vfs_clear_stream(void)
{
    g_bk_http_vfs_abort = true;
    ensure_vfs_lock();
    while (bk_port_mutex_lock(s_vfs_lock, 5000U) != BK_OK) {
        bk_port_sleep_ms(10U);
    }
    bk_http_range_cache_handle_t old = s_vfs_cache;
    s_vfs_cache = NULL;
    while (s_vfs_readers > 0U) {
        (void)bk_port_mutex_unlock(s_vfs_lock);
        bk_port_sleep_ms(10U);
        while (bk_port_mutex_lock(s_vfs_lock, 5000U) != BK_OK) {
            bk_port_sleep_ms(10U);
        }
    }
    (void)bk_port_mutex_unlock(s_vfs_lock);

    if (old != NULL) {
        bk_http_range_cache_destroy(old);
    }
}

bk_err_t bk_http_vfs_get_stats(bk_http_vfs_stats_t *out_stats)
{
    if (out_stats == NULL) {
        return BK_ERR_INVALID_ARG;
    }
    ensure_vfs_lock();
    if (bk_port_mutex_lock(s_vfs_lock, 2000U) != BK_OK) {
        return BK_ERR_TIMEOUT;
    }
    if (s_vfs_cache == NULL) {
        (void)bk_port_mutex_unlock(s_vfs_lock);
        return BK_ERR_INVALID_STATE;
    }
    bk_http_range_cache_get_stats(s_vfs_cache, out_stats);
    (void)bk_port_mutex_unlock(s_vfs_lock);
    return BK_OK;
}
