/* SPDX-License-Identifier: Apache-2.0 */
#include "bk_http_vfs.h"
#include "bk_port_mem.h"
#include "bk_port_os.h"

#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

typedef struct {
    uint8_t *data;
    size_t size;
    uint32_t fetch_calls;
    bool fail_once_403;
} mock_http_src_t;

static bk_err_t mock_fetch_range(void *user_ctx,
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
    (void)referer;
    (void)user_agent;
    (void)cookie;
    mock_http_src_t *src = (mock_http_src_t *)user_ctx;
    src->fetch_calls++;

    if (src->fail_once_403 && strstr(url, "primary") != NULL) {
        src->fail_once_403 = false;
        return BK_ERR_NOT_VERIFIED;
    }

    if (out_total_size != NULL) {
        *out_total_size = (uint64_t)src->size;
    }
    if (offset >= src->size) {
        *out_read = 0U;
        return BK_OK;
    }
    size_t avail = src->size - (size_t)offset;
    size_t copy = (len < avail) ? len : avail;
    memcpy(out_buf, src->data + offset, copy);
    *out_read = copy;
    return BK_OK;
}

static void test_range_cache(void)
{
    const size_t total = 512U * 1024U + 137U;
    uint8_t *golden = (uint8_t *)malloc(total);
    assert(golden != NULL);
    for (size_t i = 0U; i < total; i++) {
        golden[i] = (uint8_t)((i * 31U + 7U) & 0xFFU);
    }

    mock_http_src_t src = {
        .data = golden,
        .size = total,
        .fetch_calls = 0U,
        .fail_once_403 = true,
    };

    bk_http_vfs_stream_cfg_t cfg = {
        .url = "https://primary.cdn.example/demo.mp4",
        .backup_url = "https://backup.cdn.example/demo.mp4",
        .referer = "https://media.example.com/",
        .block_size = 32U * 1024U,
        .block_count = 4U,
        .enable_prefetch = true,
        .fetch_fn = mock_fetch_range,
        .fetch_ctx = &src,
    };

    bk_http_range_cache_handle_t cache = NULL;
    assert(bk_http_range_cache_create(&cfg, &cache) == BK_OK);
    assert(bk_http_range_cache_size(cache) == total);

    /* Simulate interleaved video + audio small reads across blocks */
    uint8_t buf[4096];
    size_t got = 0U;
    for (size_t off = 0U; off < 160U * 1024U; off += 1300U) {
        assert(bk_http_range_cache_read(cache, off, buf, 1300U, &got) == BK_OK);
        assert(got == 1300U);
        assert(memcmp(buf, golden + off, got) == 0);

        /* Interleaved audio read 24 KB behind */
        if (off >= 24U * 1024U) {
            size_t aoff = off - 24U * 1024U;
            assert(bk_http_range_cache_read(cache, aoff, buf, 300U, &got) == BK_OK);
            assert(got == 300U);
            assert(memcmp(buf, golden + aoff, got) == 0);
        }
    }

    /* Random seek to tail (moov-at-end simulation) and exact EOF */
    size_t tail_off = total - 200U;
    assert(bk_http_range_cache_read(cache, tail_off, buf, 500U, &got) == BK_OK);
    assert(got == 200U);
    assert(memcmp(buf, golden + tail_off, 200U) == 0);

    assert(bk_http_range_cache_read(cache, total, buf, 64U, &got) == BK_OK);
    assert(got == 0U);

    bk_http_vfs_stats_t stats;
    bk_http_range_cache_get_stats(cache, &stats);
    assert(stats.using_backup_url == true);
    assert(stats.cache_hits > 200U);
    assert(stats.net_requests < 16U);

    bk_http_range_cache_destroy(cache);
    free(golden);
}

typedef struct {
    bk_http_range_cache_handle_t cache;
    const uint8_t *golden;
    size_t start_off;
    size_t stride;
    size_t count;
    bool ok;
} concurrent_reader_arg_t;

static void concurrent_reader_fn(void *arg)
{
    concurrent_reader_arg_t *r = (concurrent_reader_arg_t *)arg;
    uint8_t buf[2048];
    r->ok = true;
    for (size_t i = 0U; i < r->count; i++) {
        size_t off = r->start_off + i * r->stride;
        size_t got = 0U;
        if (bk_http_range_cache_read(r->cache, off, buf, sizeof(buf), &got) != BK_OK ||
            got != sizeof(buf) ||
            memcmp(buf, r->golden + off, got) != 0) {
            r->ok = false;
            return;
        }
    }
}

static void test_window_prefetch_and_concurrent_reads(void)
{
    const size_t total = 1024U * 1024U;
    uint8_t *golden = (uint8_t *)malloc(total);
    assert(golden != NULL);
    for (size_t i = 0U; i < total; i++) {
        golden[i] = (uint8_t)(((i >> 8) ^ (i * 17U + 13U)) & 0xFFU);
    }

    mock_http_src_t src = {
        .data = golden,
        .size = total,
        .fetch_calls = 0U,
        .fail_once_403 = false,
    };

    bk_http_vfs_stream_cfg_t cfg = {
        .url = "https://cdn.example/large.mp4",
        .block_size = 32U * 1024U,
        .block_count = 16U, /* prefetch window = 4 blocks (128 KB) */
        .enable_prefetch = true,
        .fetch_fn = mock_fetch_range,
        .fetch_ctx = &src,
    };

    bk_http_range_cache_handle_t cache = NULL;
    assert(bk_http_range_cache_create(&cfg, &cache) == BK_OK);

    /* Trigger block 0 hit and allow background prefetch thread to warm blocks 1..4 */
    uint8_t probe[64];
    size_t got = 0U;
    assert(bk_http_range_cache_read(cache, 0U, probe, sizeof(probe), &got) == BK_OK);
    assert(got == sizeof(probe) && memcmp(probe, golden, got) == 0);
    bk_port_sleep_ms(80U);

    bk_http_vfs_stats_t stats;
    bk_http_range_cache_get_stats(cache, &stats);
    assert(stats.bytes_fetched >= 4U * 32U * 1024U);

    /* Concurrent video + audio readers triggering simultaneous misses and LRU evictions */
    concurrent_reader_arg_t r1 = {
        .cache = cache, .golden = golden,
        .start_off = 64U * 1024U, .stride = 8192U, .count = 80U, .ok = false,
    };
    concurrent_reader_arg_t r2 = {
        .cache = cache, .golden = golden,
        .start_off = 512U * 1024U, .stride = 6144U, .count = 70U, .ok = false,
    };
    bk_port_thread_t t1 = NULL;
    bk_port_thread_t t2 = NULL;
    assert(bk_port_thread_create("rd1", 8192U, concurrent_reader_fn, &r1, &t1) == BK_OK);
    assert(bk_port_thread_create("rd2", 8192U, concurrent_reader_fn, &r2, &t2) == BK_OK);
    assert(bk_port_thread_join(t1) == BK_OK);
    assert(bk_port_thread_join(t2) == BK_OK);
    assert(r1.ok && r2.ok);

    bk_http_range_cache_destroy(cache);
    free(golden);
}

typedef struct {
    size_t reported_size;
    size_t shrunk_size;
    bool shrink_on_non_zero;
    bool fail_slow;
    uint32_t calls;
} edge_http_src_t;

static bk_err_t edge_fetch_range(void *user_ctx,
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
    (void)url;
    (void)referer;
    (void)user_agent;
    (void)cookie;
    edge_http_src_t *src = (edge_http_src_t *)user_ctx;
    src->calls++;

    if (src->fail_slow && offset > 0U) {
        bk_port_sleep_ms(30U);
        return BK_ERR_IO;
    }

    if (src->shrink_on_non_zero && offset >= src->shrunk_size) {
        /* Simulate HTTP 416 reporting a smaller total_size mid-read */
        if (out_total_size != NULL) {
            *out_total_size = (uint64_t)src->shrunk_size;
        }
        *out_read = 0U;
        return BK_OK;
    }

    if (out_total_size != NULL) {
        *out_total_size = (uint64_t)src->reported_size;
    }
    size_t avail = (offset < src->reported_size) ? (src->reported_size - (size_t)offset) : 0U;
    size_t copy = (len < avail) ? len : avail;
    memset(out_buf, 0x5A, copy);
    *out_read = copy;
    return BK_OK;
}

typedef struct {
    bk_http_range_cache_handle_t cache;
    bk_err_t err;
} slow_read_arg_t;

static void slow_read_thread_fn(void *arg)
{
    slow_read_arg_t *a = (slow_read_arg_t *)arg;
    uint8_t buf[64];
    size_t got = 0U;
    a->err = bk_http_range_cache_read(a->cache, 32U * 1024U, buf, sizeof(buf), &got);
}

static void test_shrink_eof_and_destroy_abort(void)
{
    /* 1. Verify HTTP 416 shrinking total_size terminates cleanly instead of infinite-looping */
    edge_http_src_t shrink_src = {
        .reported_size = 128U * 1024U,
        .shrunk_size = 32U * 1024U,
        .shrink_on_non_zero = true,
        .fail_slow = false,
        .calls = 0U,
    };
    bk_http_vfs_stream_cfg_t cfg = {
        .url = "https://cdn.example/shrink.mp4",
        .block_size = 32U * 1024U,
        .block_count = 4U,
        .enable_prefetch = true,
        .fetch_fn = edge_fetch_range,
        .fetch_ctx = &shrink_src,
    };
    bk_http_range_cache_handle_t cache = NULL;
    assert(bk_http_range_cache_create(&cfg, &cache) == BK_OK);
    uint8_t buf[64];
    size_t got = 123U;
    assert(bk_http_range_cache_read(cache, 64U * 1024U, buf, sizeof(buf), &got) == BK_OK);
    assert(got == 0U);
    assert(bk_http_range_cache_size(cache) == 32U * 1024U);
    bk_http_range_cache_destroy(cache);

    /* 2a. Verify destroy() aborts retrying background prefetch promptly (without global abort) */
    edge_http_src_t slow_src = {
        .reported_size = 128U * 1024U,
        .shrunk_size = 128U * 1024U,
        .shrink_on_non_zero = false,
        .fail_slow = true,
        .calls = 0U,
    };
    cfg.url = "https://cdn.example/slow.mp4";
    cfg.fetch_ctx = &slow_src;
    cache = NULL;
    assert(bk_http_range_cache_create(&cfg, &cache) == BK_OK);
    /* Block 0 hit queues background prefetch of block 1, which fails slowly */
    assert(bk_http_range_cache_read(cache, 0U, buf, sizeof(buf), &got) == BK_OK);
    assert(got == sizeof(buf));
    bk_port_sleep_ms(15U);

    uint64_t t0 = bk_port_get_time_ms();
    bk_http_range_cache_destroy(cache);
    uint64_t dt = bk_port_get_time_ms() - t0;
    assert(dt < 500U); /* Must not wait full 250ms+500ms retry backoff */

    /* 2b. Verify global abort breaks an active foreground demand read promptly */
    slow_src.calls = 0U;
    cache = NULL;
    assert(bk_http_range_cache_create(&cfg, &cache) == BK_OK);
    slow_read_arg_t rarg = {.cache = cache, .err = BK_OK};
    bk_port_thread_t rt = NULL;
    assert(bk_port_thread_create("rd_slow", 8192U, slow_read_thread_fn, &rarg, &rt) == BK_OK);
    bk_port_sleep_ms(15U);
    t0 = bk_port_get_time_ms();
    bk_http_vfs_abort_active();
    assert(bk_port_thread_join(rt) == BK_OK);
    dt = bk_port_get_time_ms() - t0;
    assert(rarg.err == BK_ERR_TIMEOUT);
    assert(dt < 500U);
    bk_http_range_cache_destroy(cache);
    bk_http_vfs_reset_abort();

    /* 3. Verify ca_pem deep-copy ownership (caller buffer freed before destroy, zero leak) */
    bk_port_mem_stats_t mem_before = {0};
    bk_port_mem_stats_t mem_after = {0};
    bk_port_get_mem_stats(&mem_before);
    char *tmp_pem = (char *)malloc(64U);
    assert(tmp_pem != NULL);
    snprintf(tmp_pem, 64U, "-----BEGIN CERTIFICATE-----\nFAKE\n-----END CERTIFICATE-----\n");
    edge_http_src_t ca_src = {
        .reported_size = 32U * 1024U,
        .shrunk_size = 32U * 1024U,
        .shrink_on_non_zero = false,
        .fail_slow = false,
        .calls = 0U,
    };
    bk_http_vfs_stream_cfg_t ca_cfg = {
        .url = "https://cdn.example/ca.mp4",
        .ca_pem = tmp_pem,
        .block_size = 16U * 1024U,
        .block_count = 2U,
        .enable_prefetch = false,
        .fetch_fn = edge_fetch_range,
        .fetch_ctx = &ca_src,
    };
    cache = NULL;
    assert(bk_http_range_cache_create(&ca_cfg, &cache) == BK_OK);
    memset(tmp_pem, 'X', 63U);
    free(tmp_pem);
    assert(bk_http_range_cache_read(cache, 0U, buf, sizeof(buf), &got) == BK_OK);
    assert(got == sizeof(buf));
    bk_http_range_cache_destroy(cache);
    bk_port_get_mem_stats(&mem_after);
    assert(mem_after.current_allocated_bytes == mem_before.current_allocated_bytes);
}

int main(void)
{
    test_range_cache();
    test_window_prefetch_and_concurrent_reads();
    test_shrink_eof_and_destroy_abort();
    printf("PASS: test_http_vfs\n");
    return 0;
}
