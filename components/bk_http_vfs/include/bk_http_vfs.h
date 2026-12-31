/* SPDX-License-Identifier: Apache-2.0 */
#ifndef BK_OPEN_FRAMEWORK_BK_HTTP_VFS_H
#define BK_OPEN_FRAMEWORK_BK_HTTP_VFS_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include "bk_err.h"

#ifdef __cplusplus
extern "C" {
#endif

#define BK_HTTP_VFS_MOUNT_POINT       "/http"
#define BK_HTTP_VFS_STREAM_PATH       "/http/stream.mp4"
#define BK_HTTP_VFS_URL_MAX_LEN       2048U
#define BK_HTTP_VFS_DEFAULT_BLK_SIZE  (128U * 1024U)
#define BK_HTTP_VFS_DEFAULT_BLK_CNT   8U /* 8 * 128 KB = 1 MB PSRAM sliding cache */

/* Custom Range fetch callback (for unit testing or custom transport).
 * Must fill up to `len` bytes starting at `offset` into `out_buf`.
 * On success returns BK_OK, sets `*out_read` to bytes fetched, and optionally
 * sets `*out_total_size` (>0) if known from Content-Range / Content-Length.
 * On HTTP 403/410 returns BK_ERR_NOT_VERIFIED so caller can switch to backup URL. */
typedef bk_err_t (*bk_http_range_fetch_fn_t)(void *user_ctx,
                                             const char *url,
                                             const char *referer,
                                             const char *user_agent,
                                             const char *cookie,
                                             uint64_t offset,
                                             size_t len,
                                             uint8_t *out_buf,
                                             size_t *out_read,
                                             uint64_t *out_total_size);

typedef struct {
    const char *url;
    const char *backup_url;  /* Optional fallback CDN URL */
    const char *referer;     /* Optional Referer header */
    const char *user_agent;  /* Optional User-Agent header */
    const char *cookie;      /* Optional Cookie header */
    const char *ca_pem;      /* Trusted PEM CA bundle for https:// streams (deep-copied if non-NULL) */
    size_t block_size;       /* 0 => BK_HTTP_VFS_DEFAULT_BLK_SIZE (128 KB) */
    size_t block_count;      /* 0 => BK_HTTP_VFS_DEFAULT_BLK_CNT (8) */
    bool enable_prefetch;    /* Enable async next-block prefetch thread */
    bk_http_range_fetch_fn_t fetch_fn; /* NULL => built-in SDK webclient transport */
    void *fetch_ctx;
} bk_http_vfs_stream_cfg_t;

typedef struct {
    uint64_t total_size;
    uint32_t cache_hits;
    uint32_t cache_misses;
    uint32_t net_requests;
    uint32_t net_retries;
    uint64_t bytes_fetched;
    bool using_backup_url;
} bk_http_vfs_stats_t;

typedef struct bk_http_range_cache *bk_http_range_cache_handle_t;

/* Core sliding block cache API (usable standalone on host & target) */
bk_err_t bk_http_range_cache_create(const bk_http_vfs_stream_cfg_t *cfg,
                                    bk_http_range_cache_handle_t *out_cache);
void bk_http_range_cache_destroy(bk_http_range_cache_handle_t cache);
uint64_t bk_http_range_cache_size(bk_http_range_cache_handle_t cache);
bk_err_t bk_http_range_cache_read(bk_http_range_cache_handle_t cache,
                                  uint64_t offset,
                                  void *out_buf,
                                  size_t len,
                                  size_t *out_read);
void bk_http_range_cache_get_stats(bk_http_range_cache_handle_t cache,
                                   bk_http_vfs_stats_t *out_stats);

/* Target VFS integration: mounts read-only /http/stream.mp4 backed by bk_http_range_cache */
bk_err_t bk_http_vfs_mount(void);
bk_err_t bk_http_vfs_set_stream(const bk_http_vfs_stream_cfg_t *cfg, uint64_t *out_file_size);
void bk_http_vfs_clear_stream(void);
void bk_http_vfs_abort_active(void);
void bk_http_vfs_reset_abort(void);
bk_err_t bk_http_vfs_get_stats(bk_http_vfs_stats_t *out_stats);

#ifdef __cplusplus
}
#endif

#endif /* BK_OPEN_FRAMEWORK_BK_HTTP_VFS_H */
