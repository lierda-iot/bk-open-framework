/* SPDX-License-Identifier: Apache-2.0 */
/*
 * Armino SMP porting backend (shared across BK7259 / BK7258; chip-specific
 * SRAM/D-Cache hooks are guarded by CONFIG_SOC_BK7259*).
 * Wraps verified Armino SDK APIs:
 * - rtos_init_mutex / rtos_init_recursive_mutex / rtos_create_thread /
 *   rtos_get_time / rtos_delay_milliseconds (ap/include/os/os.h)
 * - os_sram_malloc / psram_malloc (ap/include/os/mem.h)
 * - bk_dcache_clean_for_producer / bk_dcache_invalidate_for_consumer /
 *   bk_dcache_addr_is_cacheable (ap/middleware/arch/cortex-m/cache.c)
 */
#include "bk_port_cache.h"
#include "bk_port_mem.h"
#include "bk_port_os.h"

#include <components/system.h>
#include <os/mem.h>
#include <os/os.h>
#if CONFIG_FRAME_BUFFER
#include <components/bk_frame_buffer.h>
#endif
#include <limits.h>
#include <string.h>

#if defined(CONFIG_SOC_BK7239N) && CONFIG_SOC_BK7239N
#include "armstar.h"

/* bk_idk v2.2.1.21 implements this in freertos/v10/rtos_pub.c. */
extern bk_err_t rtos_lock_mutex_timeout(beken_mutex_t *mutex, uint32_t timeout_ms);
#endif

/* Provided by the Armino platform/PSA RNG implementation. */
extern int bk_fill_rand(void *buff, size_t len);

#if defined(CONFIG_SOC_BK7259) || defined(CONFIG_SOC_BK7259_AP) || \
    (defined(CONFIG_SOC_BK7239N) && CONFIG_SOC_BK7239N)
#define BK_PORT_HAS_DCACHE 1
#else
#define BK_PORT_HAS_DCACHE 0
#endif

#if defined(CONFIG_SOC_BK7239N) && CONFIG_SOC_BK7239N
static bool bk_dcache_addr_is_cacheable(const void *addr, size_t len)
{
    uintptr_t start = (uintptr_t)addr;
    if (!(SCB->CCR & SCB_CCR_DC_Msk) || len == 0U) {
        return false;
    }

    /* Data SRAM regions from middleware/soc/bk7239n/mpu_cfg.c. */
#if defined(CONFIG_SRAM_CACHE_ENABLE) && CONFIG_SRAM_CACHE_ENABLE
    return (start >= 0x28000000U && start < 0x28080000U && len <= 0x28080000U - start) ||
           (start >= 0x38000000U && start < 0x38080000U && len <= 0x38080000U - start);
#else
    (void)start;
    return false;
#endif
}

static void bk_dcache_clean_for_producer(void *addr, size_t size)
{
    if (!bk_dcache_addr_is_cacheable(addr, size)) {
        return;
    }
    uintptr_t raw_start = (uintptr_t)addr;
    uintptr_t start = raw_start & ~(uintptr_t)(BK_DCACHE_LINE_BYTES - 1U);
    uintptr_t end = (raw_start + size + (BK_DCACHE_LINE_BYTES - 1U)) &
                    ~(uintptr_t)(BK_DCACHE_LINE_BYTES - 1U);
    SCB_CleanDCache_by_Addr((void *)start, (int32_t)(end - start));
}

static void bk_dcache_invalidate_for_consumer(void *addr, size_t size)
{
    if (!bk_dcache_addr_is_cacheable(addr, size)) {
        return;
    }
    uintptr_t raw_start = (uintptr_t)addr;
    uintptr_t raw_end = raw_start + size;
    uintptr_t start = raw_start & ~(uintptr_t)(BK_DCACHE_LINE_BYTES - 1U);
    uintptr_t end = (raw_end + (BK_DCACHE_LINE_BYTES - 1U)) &
                    ~(uintptr_t)(BK_DCACHE_LINE_BYTES - 1U);
    if ((raw_start != start) || (raw_end != end)) {
        /* Unaligned head/tail cache lines may contain dirty sibling CPU data. */
        SCB_CleanInvalidateDCache_by_Addr((void *)start, (int32_t)(end - start));
    } else {
        SCB_InvalidateDCache_by_Addr((void *)start, (int32_t)(end - start));
    }
}
#else
extern bool bk_dcache_addr_is_cacheable(const void *addr, size_t len);
extern void bk_dcache_clean_for_producer(void *addr, size_t size);
extern void bk_dcache_invalidate_for_consumer(void *addr, size_t size);
#endif

struct bk_port_mutex {
    beken_mutex_t handle;
    bool recursive;
};

struct bk_port_sem {
    beken_semaphore_t handle;
};

struct bk_port_thread {
    beken_thread_t handle;
    beken_semaphore_t done_sem;
    bk_port_thread_fn_t fn;
    void *arg;
};

typedef struct {
    void *raw_base;
    size_t user_size;
    uint32_t caps;
    uint32_t magic;
} bk_alloc_hdr_t;

#define BK_ALLOC_MAGIC 0x424B4D45U

static bk_port_mem_stats_t g_mem_stats = {0};
static bk_port_cache_stats_t g_cache_stats = {0};
/* Lock-free 32-bit state for ISR/SMP-safe 64-bit monotonic tick extension:
 * [bit 31: inited | bits 30..16: 15-bit rollover epoch | bits 15..0: prev (tick32 >> 16)] */
static uint32_t g_time_state = 0U;

bk_err_t bk_port_mutex_create(bool recursive, bk_port_mutex_t *out_mutex)
{
    if (out_mutex == NULL) {
        return BK_ERR_INVALID_ARG;
    }
    struct bk_port_mutex *m = (struct bk_port_mutex *)os_zalloc(sizeof(*m));
    if (m == NULL) {
        return BK_ERR_NO_MEM;
    }
    m->recursive = recursive;
    bk_err_t rc = recursive ? rtos_init_recursive_mutex(&m->handle)
                            : rtos_init_mutex(&m->handle);
    if (rc != BK_OK) {
        os_free(m);
        return BK_ERR_NO_MEM;
    }
    *out_mutex = m;
    return BK_OK;
}

bk_err_t bk_port_mutex_lock(bk_port_mutex_t mutex, uint32_t timeout_ms)
{
    if (mutex == NULL) {
        return BK_ERR_INVALID_ARG;
    }
    if (mutex->recursive) {
        return rtos_lock_recursive_mutex(&mutex->handle) == BK_OK ? BK_OK : BK_ERR_TIMEOUT;
    }
    return rtos_lock_mutex_timeout(&mutex->handle, timeout_ms) == BK_OK ? BK_OK : BK_ERR_TIMEOUT;
}

bk_err_t bk_port_mutex_unlock(bk_port_mutex_t mutex)
{
    if (mutex == NULL) {
        return BK_ERR_INVALID_ARG;
    }
    if (mutex->recursive) {
        return rtos_unlock_recursive_mutex(&mutex->handle) == BK_OK ? BK_OK : BK_ERR_INVALID_STATE;
    }
    return rtos_unlock_mutex(&mutex->handle) == BK_OK ? BK_OK : BK_ERR_INVALID_STATE;
}

void bk_port_mutex_destroy(bk_port_mutex_t mutex)
{
    if (mutex == NULL) {
        return;
    }
    if (mutex->recursive) {
        rtos_deinit_recursive_mutex(&mutex->handle);
    } else {
        rtos_deinit_mutex(&mutex->handle);
    }
    os_free(mutex);
}

bk_err_t bk_port_sem_create(uint32_t max_count, uint32_t initial_count, bk_port_sem_t *out_sem)
{
    if (out_sem == NULL || max_count == 0U || max_count > (uint32_t)INT_MAX ||
        initial_count > max_count) {
        return BK_ERR_INVALID_ARG;
    }
    struct bk_port_sem *s = (struct bk_port_sem *)os_zalloc(sizeof(*s));
    if (s == NULL) {
        return BK_ERR_NO_MEM;
    }
    if (rtos_init_semaphore(&s->handle, (int)max_count) != BK_OK) {
        os_free(s);
        return BK_ERR_NO_MEM;
    }
    for (uint32_t i = 0U; i < initial_count; ++i) {
        (void)rtos_set_semaphore(&s->handle);
    }
    *out_sem = s;
    return BK_OK;
}

bk_err_t bk_port_sem_take(bk_port_sem_t sem, uint32_t timeout_ms)
{
    if (sem == NULL) {
        return BK_ERR_INVALID_ARG;
    }
    uint32_t wait_ms = (timeout_ms == UINT32_MAX) ? BEKEN_NEVER_TIMEOUT : timeout_ms;
    return rtos_get_semaphore(&sem->handle, wait_ms) == BK_OK ? BK_OK : BK_ERR_TIMEOUT;
}

bk_err_t bk_port_sem_give(bk_port_sem_t sem)
{
    if (sem == NULL) {
        return BK_ERR_INVALID_ARG;
    }
    (void)rtos_set_semaphore(&sem->handle);
    return BK_OK;
}

void bk_port_sem_destroy(bk_port_sem_t sem)
{
    if (sem == NULL) {
        return;
    }
    (void)rtos_deinit_semaphore(&sem->handle);
    os_free(sem);
}

static void armino_thread_entry(beken_thread_arg_t arg)
{
    struct bk_port_thread *t = (struct bk_port_thread *)arg;
    t->fn(t->arg);
    rtos_set_semaphore(&t->done_sem);
    rtos_delete_thread(NULL);
}

bk_err_t bk_port_thread_create(const char *name,
                               size_t stack_size,
                               bk_port_thread_fn_t fn,
                               void *arg,
                               bk_port_thread_t *out_thread)
{
    if (fn == NULL || out_thread == NULL) {
        return BK_ERR_INVALID_ARG;
    }
    struct bk_port_thread *t = (struct bk_port_thread *)os_zalloc(sizeof(*t));
    if (t == NULL) {
        return BK_ERR_NO_MEM;
    }
    t->fn = fn;
    t->arg = arg;
    if (rtos_init_semaphore(&t->done_sem, 1) != BK_OK) {
        os_free(t);
        return BK_ERR_NO_MEM;
    }
    if (rtos_create_thread(&t->handle,
                           BEKEN_DEFAULT_WORKER_PRIORITY,
                           name != NULL ? name : "bk_of_wrk",
                           armino_thread_entry,
                           (uint32_t)(stack_size > 0 ? stack_size : 4096U),
                           (beken_thread_arg_t)t) != BK_OK) {
        rtos_deinit_semaphore(&t->done_sem);
        os_free(t);
        return BK_ERR_NO_MEM;
    }
    *out_thread = t;
    return BK_OK;
}

bk_err_t bk_port_thread_join(bk_port_thread_t thread)
{
    if (thread == NULL) {
        return BK_ERR_INVALID_ARG;
    }
    rtos_get_semaphore(&thread->done_sem, BEKEN_NEVER_TIMEOUT);
    rtos_deinit_semaphore(&thread->done_sem);
    os_free(thread);
    return BK_OK;
}

/* Lock-free, ISR-safe, SMP-safe 64-bit monotonic millisecond clock.
 * Requires at least one call per ~24.85 days (half of a 32-bit tick period at 1 kHz) to track wraparound. */
uint64_t bk_port_get_time_ms(void)
{
#if BK_OF_TARGET_ARMINO
    uint32_t tps = bk_get_ticks_per_second();
    if (tps == 0U) {
        tps = 1000U;
    }
    uint32_t tick32 = (uint32_t)bk_get_tick();
#else
    const uint32_t tps = 1000U;
    uint32_t tick32 = rtos_get_time();
#endif
    uint32_t now_hi16 = (tick32 >> 16U) & 0xFFFFU;
    uint32_t state = __atomic_load_n(&g_time_state, __ATOMIC_ACQUIRE);

    for (;;) {
        if ((state & 0x80000000U) == 0U) {
            uint32_t init_state = 0x80000000U | now_hi16;
            if (__atomic_compare_exchange_n(&g_time_state,
                                            &state,
                                            init_state,
                                            false,
                                            __ATOMIC_ACQ_REL,
                                            __ATOMIC_ACQUIRE)) {
                return ((uint64_t)tick32 * 1000ULL) / (uint64_t)tps;
            }
            continue;
        }

        uint32_t epoch = (state >> 16U) & 0x7FFFU;
        uint32_t prev_hi16 = state & 0xFFFFU;
        uint16_t delta_hi16 = (uint16_t)(now_hi16 - prev_hi16);

        if (delta_hi16 == 0U) {
            uint64_t ticks64 = ((uint64_t)epoch << 32U) | (uint64_t)tick32;
            return (ticks64 * 1000ULL) / (uint64_t)tps;
        }
        if (delta_hi16 >= 0x8000U) {
            /* Preempted caller sampled tick32 slightly before a concurrent rollover update */
            uint32_t eff_epoch = (now_hi16 > prev_hi16 && epoch > 0U) ? (epoch - 1U) : epoch;
            uint64_t ticks64 = ((uint64_t)eff_epoch << 32U) | (uint64_t)tick32;
            return (ticks64 * 1000ULL) / (uint64_t)tps;
        }

        uint32_t new_epoch = (now_hi16 < prev_hi16) ? ((epoch + 1U) & 0x7FFFU) : epoch;
        uint32_t next_state = 0x80000000U | (new_epoch << 16U) | now_hi16;
        if (__atomic_compare_exchange_n(&g_time_state,
                                        &state,
                                        next_state,
                                        false,
                                        __ATOMIC_ACQ_REL,
                                        __ATOMIC_ACQUIRE)) {
            uint64_t ticks64 = ((uint64_t)new_epoch << 32U) | (uint64_t)tick32;
            return (ticks64 * 1000ULL) / (uint64_t)tps;
        }
    }
}

void bk_port_sleep_ms(uint32_t ms)
{
    rtos_delay_milliseconds(ms);
}

bk_err_t bk_port_get_random(void *buf, size_t len)
{
    if (buf == NULL && len > 0U) {
        return BK_ERR_INVALID_ARG;
    }
    if (len == 0U) {
        return BK_OK;
    }
    return bk_fill_rand(buf, len) == 0 ? BK_OK : BK_ERR_IO;
}

void *bk_port_malloc(size_t size, uint32_t caps, const char *tag)
{
    (void)tag;
    if (size == 0U) {
        return NULL;
    }
    size_t min_align = sizeof(void *) < 8U ? 8U : sizeof(void *);
    bool need_cache_isol = (caps & (BK_MEM_CAP_DMA_ALIGN64 |
                                    BK_MEM_CAP_PSRAM_SLAB_UNCODED |
                                    BK_MEM_CAP_PSRAM_SLAB_CODED |
                                    BK_MEM_CAP_PSRAM_CACHEABLE)) != 0U;
    size_t align = min_align;
    if (caps & (BK_MEM_CAP_DMA_ALIGN64 |
                BK_MEM_CAP_PSRAM_SLAB_UNCODED |
                BK_MEM_CAP_PSRAM_SLAB_CODED)) {
        align = BK_FRAME_QUEUE_ALIGN_BYTES;
    } else if (caps & BK_MEM_CAP_PSRAM_CACHEABLE) {
        align = BK_DCACHE_LINE_BYTES;
    }

    size_t padded_size = size;
    if (need_cache_isol) {
        /* Pad tail to a full D-Cache line so dcache invalidate never clobbers adjacent heap metadata */
        if (padded_size > (SIZE_MAX - (BK_DCACHE_LINE_BYTES - 1U))) {
            return NULL;
        }
        padded_size = (padded_size + (BK_DCACHE_LINE_BYTES - 1U)) &
                      ~(size_t)(BK_DCACHE_LINE_BYTES - 1U);
    }
    if (padded_size > (SIZE_MAX - align - sizeof(bk_alloc_hdr_t))) {
        return NULL;
    }
    size_t total = padded_size + align + sizeof(bk_alloc_hdr_t);
    uint8_t *raw = NULL;

    uint32_t actual_caps = caps;
#if CONFIG_FRAME_BUFFER
    if (total <= (size_t)UINT32_MAX) {
        if (caps & BK_MEM_CAP_PSRAM_SLAB_UNCODED) {
            raw = (uint8_t *)bk_frame_buffer_malloc(MEM_SLAB_HEAP_UNCODED, (uint32_t)total);
        } else if (caps & BK_MEM_CAP_PSRAM_SLAB_CODED) {
            raw = (uint8_t *)bk_frame_buffer_malloc(MEM_SLAB_HEAP_CODED, (uint32_t)total);
        }
    }
    if (raw == NULL && (caps & (BK_MEM_CAP_PSRAM_SLAB_UNCODED | BK_MEM_CAP_PSRAM_SLAB_CODED))) {
        actual_caps &= ~(BK_MEM_CAP_PSRAM_SLAB_UNCODED | BK_MEM_CAP_PSRAM_SLAB_CODED);
        raw = (uint8_t *)psram_malloc(total);
    }
#endif
    if (raw == NULL) {
        if (caps & BK_MEM_CAP_PSRAM_CACHEABLE) {
            actual_caps &= ~(BK_MEM_CAP_PSRAM_SLAB_UNCODED | BK_MEM_CAP_PSRAM_SLAB_CODED);
#if defined(psram_cache_malloc) || !BK_OF_TARGET_ARMINO
            raw = (uint8_t *)psram_cache_malloc(total);
#endif
            if (raw == NULL) {
                raw = (uint8_t *)psram_malloc(total);
            }
        } else if (caps & (BK_MEM_CAP_PSRAM |
                           BK_MEM_CAP_PSRAM_SLAB_UNCODED | BK_MEM_CAP_PSRAM_SLAB_CODED)) {
            actual_caps &= ~(BK_MEM_CAP_PSRAM_SLAB_UNCODED | BK_MEM_CAP_PSRAM_SLAB_CODED);
            raw = (uint8_t *)psram_malloc(total);
        } else if (caps & BK_MEM_CAP_SRAM) {
#if defined(CONFIG_SOC_BK7259) || defined(CONFIG_SOC_BK7259_AP)
            raw = (uint8_t *)os_sram_malloc(total);
#else
            raw = (uint8_t *)os_malloc(total);
#endif
        } else {
            raw = (uint8_t *)os_malloc(total);
        }
    }

    if (raw == NULL) {
        return NULL;
    }
    uintptr_t start = (uintptr_t)(raw + sizeof(bk_alloc_hdr_t));
    uintptr_t aligned = (start + (align - 1U)) & ~(uintptr_t)(align - 1U);
    bk_alloc_hdr_t *hdr = ((bk_alloc_hdr_t *)aligned) - 1;
    hdr->raw_base = raw;
    hdr->user_size = size;
    hdr->caps = actual_caps;
    hdr->magic = BK_ALLOC_MAGIC;
#if BK_PORT_HAS_DCACHE
    if (need_cache_isol && bk_dcache_addr_is_cacheable((const void *)aligned, padded_size)) {
        /* Discard any dirty cache lines left over from prior freed heap objects before RX DMA use */
        bk_dcache_invalidate_for_consumer((void *)aligned, padded_size);
    }
#else
    (void)need_cache_isol;
    (void)padded_size;
#endif

    size_t cur = __atomic_add_fetch(&g_mem_stats.current_allocated_bytes, size, __ATOMIC_RELAXED);
    size_t peak = __atomic_load_n(&g_mem_stats.peak_allocated_bytes, __ATOMIC_RELAXED);
    while (cur > peak) {
        if (__atomic_compare_exchange_n(&g_mem_stats.peak_allocated_bytes,
                                        &peak,
                                        cur,
                                        true,
                                        __ATOMIC_RELAXED,
                                        __ATOMIC_RELAXED)) {
            break;
        }
    }
    __atomic_add_fetch(&g_mem_stats.active_allocations, 1U, __ATOMIC_RELAXED);
    __atomic_add_fetch(&g_mem_stats.total_allocations, 1U, __ATOMIC_RELAXED);
    return (void *)aligned;
}

void *bk_port_calloc(size_t nmemb, size_t size, uint32_t caps, const char *tag)
{
    if (nmemb == 0U || size == 0U || nmemb > (SIZE_MAX / size)) {
        return NULL;
    }
    size_t total = nmemb * size;
    void *ptr = bk_port_malloc(total, caps, tag);
    if (ptr != NULL) {
        os_memset(ptr, 0, total);
    }
    return ptr;
}

void bk_port_free(void *ptr)
{
    if (ptr == NULL) {
        return;
    }
    bk_alloc_hdr_t *hdr = ((bk_alloc_hdr_t *)ptr) - 1;
    if (__atomic_exchange_n(&hdr->magic, 0U, __ATOMIC_ACQ_REL) != BK_ALLOC_MAGIC) {
        return;
    }
    size_t user_size = hdr->user_size;
    uint32_t hdr_caps = hdr->caps;
    void *raw_base = hdr->raw_base;

    size_t cur = __atomic_load_n(&g_mem_stats.current_allocated_bytes, __ATOMIC_RELAXED);
    while (cur >= user_size) {
        if (__atomic_compare_exchange_n(&g_mem_stats.current_allocated_bytes,
                                        &cur,
                                        cur - user_size,
                                        true,
                                        __ATOMIC_RELAXED,
                                        __ATOMIC_RELAXED)) {
            break;
        }
    }
    size_t act = __atomic_load_n(&g_mem_stats.active_allocations, __ATOMIC_RELAXED);
    while (act > 0U) {
        if (__atomic_compare_exchange_n(&g_mem_stats.active_allocations,
                                        &act,
                                        act - 1U,
                                        true,
                                        __ATOMIC_RELAXED,
                                        __ATOMIC_RELAXED)) {
            break;
        }
    }
#if CONFIG_FRAME_BUFFER
    if (hdr_caps & (BK_MEM_CAP_PSRAM_SLAB_UNCODED | BK_MEM_CAP_PSRAM_SLAB_CODED)) {
        bk_frame_buffer_free(raw_base);
        return;
    }
#else
    (void)hdr_caps;
#endif
    os_free(raw_base);
}

void bk_port_get_mem_stats(bk_port_mem_stats_t *out_stats)
{
    if (out_stats != NULL) {
        out_stats->current_allocated_bytes =
            __atomic_load_n(&g_mem_stats.current_allocated_bytes, __ATOMIC_RELAXED);
        out_stats->peak_allocated_bytes =
            __atomic_load_n(&g_mem_stats.peak_allocated_bytes, __ATOMIC_RELAXED);
        out_stats->active_allocations =
            __atomic_load_n(&g_mem_stats.active_allocations, __ATOMIC_RELAXED);
        out_stats->total_allocations =
            __atomic_load_n(&g_mem_stats.total_allocations, __ATOMIC_RELAXED);
    }
}

void bk_port_reset_mem_stats(void)
{
    __atomic_store_n(&g_mem_stats.current_allocated_bytes, 0U, __ATOMIC_RELAXED);
    __atomic_store_n(&g_mem_stats.peak_allocated_bytes, 0U, __ATOMIC_RELAXED);
    __atomic_store_n(&g_mem_stats.active_allocations, 0U, __ATOMIC_RELAXED);
    __atomic_store_n(&g_mem_stats.total_allocations, 0U, __ATOMIC_RELAXED);
}

bk_err_t bk_port_dcache_clean(void *addr, size_t size)
{
    if (addr == NULL || size == 0U) {
        return BK_ERR_INVALID_ARG;
    }
#if BK_PORT_HAS_DCACHE
    bk_dcache_clean_for_producer(addr, size);
#endif
    __atomic_add_fetch(&g_cache_stats.clean_count, 1U, __ATOMIC_RELAXED);
    __atomic_store_n(&g_cache_stats.last_clean_bytes, size, __ATOMIC_RELAXED);
    return BK_OK;
}

bk_err_t bk_port_dcache_invalidate(void *addr, size_t size)
{
    if (addr == NULL || size == 0U) {
        return BK_ERR_INVALID_ARG;
    }
#if BK_PORT_HAS_DCACHE
    bk_dcache_invalidate_for_consumer(addr, size);
#endif
    __atomic_add_fetch(&g_cache_stats.invalidate_count, 1U, __ATOMIC_RELAXED);
    __atomic_store_n(&g_cache_stats.last_invalidate_bytes, size, __ATOMIC_RELAXED);
    return BK_OK;
}

bool bk_port_addr_is_cacheable(const void *addr)
{
#if BK_PORT_HAS_DCACHE
    return addr != NULL && bk_dcache_addr_is_cacheable(addr, 1U);
#else
    (void)addr;
    return false;
#endif
}

void bk_port_get_cache_stats(bk_port_cache_stats_t *out_stats)
{
    if (out_stats != NULL) {
        out_stats->clean_count =
            __atomic_load_n(&g_cache_stats.clean_count, __ATOMIC_RELAXED);
        out_stats->invalidate_count =
            __atomic_load_n(&g_cache_stats.invalidate_count, __ATOMIC_RELAXED);
        out_stats->last_clean_bytes =
            __atomic_load_n(&g_cache_stats.last_clean_bytes, __ATOMIC_RELAXED);
        out_stats->last_invalidate_bytes =
            __atomic_load_n(&g_cache_stats.last_invalidate_bytes, __ATOMIC_RELAXED);
    }
}

void bk_port_reset_cache_stats(void)
{
    __atomic_store_n(&g_cache_stats.clean_count, 0U, __ATOMIC_RELAXED);
    __atomic_store_n(&g_cache_stats.invalidate_count, 0U, __ATOMIC_RELAXED);
    __atomic_store_n(&g_cache_stats.last_clean_bytes, 0U, __ATOMIC_RELAXED);
    __atomic_store_n(&g_cache_stats.last_invalidate_bytes, 0U, __ATOMIC_RELAXED);
}
