/* SPDX-License-Identifier: Apache-2.0 */
#if !defined(BEKEN_PLATFORM) && !BK_OF_TARGET_ARMINO
#ifdef __APPLE__
#ifndef _DARWIN_C_SOURCE
#define _DARWIN_C_SOURCE 1
#endif
#endif
#ifndef _POSIX_C_SOURCE
#define _POSIX_C_SOURCE 200809L
#endif
#endif

#include "bk_core_event.h"
#include "bk_port_mem.h"
#include "bk_port_os.h"
#include "esp_check.h"
#include "esp_event.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "led_indicator.h"
#include "nvs_flash.h"

#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#if BK_OF_TARGET_ARMINO
#include <common/bk_include.h>
#include <os/os.h>
#else
#include <pthread.h>
#include <time.h>
#endif

/* ============================================================================
 * 0. Module-level synchronization helper (zero bk_port heap overhead)
 * ============================================================================ */

#if BK_OF_TARGET_ARMINO
typedef uint32_t bk_esp_lock_state_t;
static inline bk_esp_lock_state_t compat_lock(void)
{
    return rtos_enter_critical();
}
static inline void compat_unlock(bk_esp_lock_state_t st)
{
    rtos_exit_critical(st);
}
#else
typedef int bk_esp_lock_state_t;
static pthread_mutex_t s_compat_mutex = PTHREAD_MUTEX_INITIALIZER;
static inline bk_esp_lock_state_t compat_lock(void)
{
    (void)pthread_mutex_lock(&s_compat_mutex);
    return 0;
}
static inline void compat_unlock(bk_esp_lock_state_t st)
{
    (void)st;
    (void)pthread_mutex_unlock(&s_compat_mutex);
}
#endif

/* ============================================================================
 * 1. esp_log runtime level & buffer hex helpers
 * ============================================================================ */

static esp_log_level_t s_default_log_level = ESP_LOG_INFO;

void esp_log_level_set(const char *tag, esp_log_level_t level)
{
    if (tag == NULL || strcmp(tag, "*") == 0) {
        s_default_log_level = level;
    }
}

esp_log_level_t esp_log_level_get(const char *tag)
{
    (void)tag;
    return s_default_log_level;
}

uint32_t esp_log_timestamp(void)
{
    return (uint32_t)bk_port_get_time_ms();
}

void esp_log_buffer_hex_internal(const char *tag,
                                 const void *buffer,
                                 uint16_t buff_len,
                                 esp_log_level_t level)
{
    if (tag == NULL || buffer == NULL || buff_len == 0U || level > s_default_log_level) {
        return;
    }
    const uint8_t *bytes = (const uint8_t *)buffer;
    char line[64];
    for (uint16_t off = 0; off < buff_len; off = (uint16_t)(off + 16U)) {
        size_t pos = 0U;
        for (uint16_t i = 0; i < 16U && (uint32_t)off + i < buff_len; ++i) {
            int n = snprintf(line + pos, sizeof(line) - pos, "%02x ", bytes[off + i]);
            if (n > 0 && pos + (size_t)n < sizeof(line)) {
                pos += (size_t)n;
            }
        }
        if (pos > 0U && line[pos - 1U] == ' ') {
            line[pos - 1U] = '\0';
        }
        ESP_LOGI(tag, "%s", line);
    }
}

/* ============================================================================
 * 2. esp_heap_caps extensions
 *    ESP-IDF guarantees pointers from heap_caps_malloc/calloc can be passed
 *    directly to standard free(). Track aligned/DMA blocks in a lightweight
 *    table instead of prepending an inline header so plain malloc/free and
 *    heap_caps_* stay 100% interoperable under ASan/UBSan and on Armino.
 * ============================================================================ */

#define BK_ESP_TRACKED_ALLOC_MAX 256U

typedef struct {
    void *user_ptr;
    void *raw_ptr;
    size_t req_size;
    bool from_bk_port;
} bk_esp_tracked_alloc_t;

static bk_esp_tracked_alloc_t s_tracked_allocs[BK_ESP_TRACKED_ALLOC_MAX];

static bool tracked_alloc_put(void *user_ptr, void *raw_ptr, size_t req_size, bool from_bk_port)
{
    bool stored = false;
    bk_esp_lock_state_t st = compat_lock();
    for (size_t i = 0; i < BK_ESP_TRACKED_ALLOC_MAX; ++i) {
        if (s_tracked_allocs[i].user_ptr == NULL) {
            s_tracked_allocs[i].user_ptr = user_ptr;
            s_tracked_allocs[i].raw_ptr = raw_ptr;
            s_tracked_allocs[i].req_size = req_size;
            s_tracked_allocs[i].from_bk_port = from_bk_port;
            stored = true;
            break;
        }
    }
    compat_unlock(st);
    return stored;
}

static bool tracked_alloc_take(void *user_ptr, bk_esp_tracked_alloc_t *out)
{
    bool found = false;
    bk_esp_lock_state_t st = compat_lock();
    for (size_t i = 0; i < BK_ESP_TRACKED_ALLOC_MAX; ++i) {
        if (s_tracked_allocs[i].user_ptr == user_ptr) {
            if (out != NULL) {
                *out = s_tracked_allocs[i];
            }
            memset(&s_tracked_allocs[i], 0, sizeof(s_tracked_allocs[i]));
            found = true;
            break;
        }
    }
    compat_unlock(st);
    return found;
}

static bool tracked_alloc_find(void *user_ptr, bk_esp_tracked_alloc_t *out)
{
    bool found = false;
    bk_esp_lock_state_t st = compat_lock();
    for (size_t i = 0; i < BK_ESP_TRACKED_ALLOC_MAX; ++i) {
        if (s_tracked_allocs[i].user_ptr == user_ptr) {
            if (out != NULL) {
                *out = s_tracked_allocs[i];
            }
            found = true;
            break;
        }
    }
    compat_unlock(st);
    return found;
}

void *heap_caps_malloc(size_t size, uint32_t caps)
{
    if (size == 0U) {
        return NULL;
    }
    if ((caps & MALLOC_CAP_DMA) != 0U) {
        return heap_caps_aligned_alloc((size_t)BK_FRAME_QUEUE_ALIGN_BYTES, size, caps);
    }
#if BK_OF_TARGET_ARMINO
    if ((caps & MALLOC_CAP_SPIRAM) != 0U) {
        return heap_caps_aligned_alloc(sizeof(void *), size, caps);
    }
#endif
    return malloc(size);
}

void *heap_caps_calloc(size_t n, size_t size, uint32_t caps)
{
    if (n == 0U || size == 0U) {
        return NULL;
    }
    if ((caps & MALLOC_CAP_DMA) != 0U) {
        return heap_caps_aligned_calloc((size_t)BK_FRAME_QUEUE_ALIGN_BYTES, n, size, caps);
    }
#if BK_OF_TARGET_ARMINO
    if ((caps & MALLOC_CAP_SPIRAM) != 0U) {
        return heap_caps_aligned_calloc(sizeof(void *), n, size, caps);
    }
#endif
    return calloc(n, size);
}

void heap_caps_free(void *ptr)
{
    heap_caps_aligned_free(ptr);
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
    bk_esp_tracked_alloc_t prev;
    if (tracked_alloc_find(ptr, &prev)) {
        void *new_ptr = heap_caps_malloc(size, caps);
        if (new_ptr == NULL) {
            return NULL;
        }
        size_t copy_len = (prev.req_size < size) ? prev.req_size : size;
        if (copy_len > 0U) {
            memcpy(new_ptr, ptr, copy_len);
        }
        heap_caps_free(ptr);
        return new_ptr;
    }
    if ((caps & MALLOC_CAP_DMA) != 0U
#if BK_OF_TARGET_ARMINO
        || (caps & MALLOC_CAP_SPIRAM) != 0U
#endif
    ) {
        /* Avoid out-of-bounds read when migrating an untracked plain-malloc block
         * whose original allocation size is unknown. */
        return NULL;
    }
    return realloc(ptr, size);
}

void *heap_caps_aligned_alloc(size_t alignment, size_t size, uint32_t caps)
{
    if (alignment == 0U || (alignment & (alignment - 1U)) != 0U) {
        return NULL;
    }
    if (alignment < sizeof(void *)) {
        alignment = sizeof(void *);
    }
#if !BK_OF_TARGET_ARMINO
    (void)caps;
    void *ptr = NULL;
    size_t alloc_sz = (size > 0U) ? size : 1U;
    if (posix_memalign(&ptr, alignment, alloc_sz) != 0) {
        return NULL;
    }
    if (!tracked_alloc_put(ptr, ptr, size, false)) {
        free(ptr);
        return NULL;
    }
    return ptr;
#else
    if (size > SIZE_MAX - alignment) {
        return NULL;
    }
    void *raw = bk_port_malloc(size + alignment, bk_esp_map_heap_caps(caps), "esp_aligned");
    if (raw == NULL) {
        return NULL;
    }
    uintptr_t aligned = ((uintptr_t)raw + (alignment - 1U)) & ~(uintptr_t)(alignment - 1U);
    if (!tracked_alloc_put((void *)aligned, raw, size, true)) {
        bk_port_free(raw);
        return NULL;
    }
    return (void *)aligned;
#endif
}

void *heap_caps_aligned_calloc(size_t alignment, size_t n, size_t size, uint32_t caps)
{
    if (n != 0U && size > SIZE_MAX / n) {
        return NULL;
    }
    size_t total = n * size;
    void *p = heap_caps_aligned_alloc(alignment, total, caps);
    if (p != NULL && total > 0U) {
        memset(p, 0, total);
    }
    return p;
}

void heap_caps_aligned_free(void *ptr)
{
    if (ptr == NULL) {
        return;
    }
    bk_esp_tracked_alloc_t rec;
    if (tracked_alloc_take(ptr, &rec)) {
        if (rec.from_bk_port) {
            bk_port_free(rec.raw_ptr);
        } else {
            free(rec.raw_ptr);
        }
        return;
    }
    free(ptr);
}

void *heap_caps_malloc_prefer(size_t size, size_t num, ...)
{
    va_list ap;
    va_start(ap, num);
    void *ptr = NULL;
    for (size_t i = 0; i < num; ++i) {
        uint32_t caps = va_arg(ap, uint32_t);
        ptr = heap_caps_malloc(size, caps);
        if (ptr != NULL) {
            break;
        }
    }
    va_end(ap);
    return ptr;
}

void *heap_caps_calloc_prefer(size_t n, size_t size, size_t num, ...)
{
    va_list ap;
    va_start(ap, num);
    void *ptr = NULL;
    for (size_t i = 0; i < num; ++i) {
        uint32_t caps = va_arg(ap, uint32_t);
        ptr = heap_caps_calloc(n, size, caps);
        if (ptr != NULL) {
            break;
        }
    }
    va_end(ap);
    return ptr;
}

size_t heap_caps_get_free_size(uint32_t caps)
{
    bk_port_mem_stats_t st;
    bk_port_get_mem_stats(&st);
    size_t cap_budget = (caps & MALLOC_CAP_SPIRAM) ? (32U * 1024U * 1024U) : (512U * 1024U);
    return (st.current_allocated_bytes < cap_budget)
               ? (cap_budget - st.current_allocated_bytes)
               : 0U;
}

size_t heap_caps_get_largest_free_block(uint32_t caps)
{
    return heap_caps_get_free_size(caps);
}

size_t heap_caps_get_minimum_free_size(uint32_t caps)
{
    bk_port_mem_stats_t st;
    bk_port_get_mem_stats(&st);
    size_t cap_budget = (caps & MALLOC_CAP_SPIRAM) ? (32U * 1024U * 1024U) : (512U * 1024U);
    return (st.peak_allocated_bytes < cap_budget)
               ? (cap_budget - st.peak_allocated_bytes)
               : 0U;
}

/* ============================================================================
 * 3. esp_timer implementation (real background dispatcher + step helper)
 * ============================================================================ */

struct bk_esp_timer {
    esp_timer_cb_t cb;
    void *arg;
    bool active;
    bool periodic;
    bool skip_unhandled;
    uint64_t period_us;
    uint64_t next_deadline_us;
    struct bk_esp_timer *next;
};

static struct bk_esp_timer *s_timer_head = NULL;
static bool s_timer_auto_dispatch = true;
static bool s_timer_worker_running = false;
static bool s_timer_worker_stop = false;
static bool s_timer_in_worker = false;
static bk_port_thread_t s_timer_worker = NULL;

int64_t esp_timer_get_time(void)
{
#if BK_OF_TARGET_ARMINO
    return (int64_t)(bk_port_get_time_ms() * 1000ULL);
#else
    struct timespec ts;
    if (clock_gettime(CLOCK_MONOTONIC, &ts) == 0) {
        return (int64_t)ts.tv_sec * 1000000LL + (int64_t)(ts.tv_nsec / 1000L);
    }
    return (int64_t)(bk_port_get_time_ms() * 1000ULL);
#endif
}

static bool has_any_active_timer_locked(void)
{
    for (struct bk_esp_timer *cur = s_timer_head; cur != NULL; cur = cur->next) {
        if (cur->active) {
            return true;
        }
    }
    return false;
}

static void timer_dispatcher_thread(void *arg)
{
    (void)arg;
    for (;;) {
        bk_esp_lock_state_t lk = compat_lock();
        if (s_timer_worker_stop || s_timer_head == NULL) {
            s_timer_worker_running = false;
            compat_unlock(lk);
            break;
        }
        s_timer_in_worker = true;

        uint64_t now_us = (uint64_t)esp_timer_get_time();
        esp_timer_cb_t fire_cb = NULL;
        void *fire_arg = NULL;
        uint64_t next_wait_us = 5000ULL;

        for (struct bk_esp_timer *cur = s_timer_head; cur != NULL; cur = cur->next) {
            if (!cur->active) {
                continue;
            }
            if (now_us >= cur->next_deadline_us) {
                fire_cb = cur->cb;
                fire_arg = cur->arg;
                if (!cur->periodic) {
                    cur->active = false;
                } else {
                    if (cur->skip_unhandled) {
                        uint64_t elapsed = now_us - cur->next_deadline_us;
                        uint64_t skips = (elapsed / cur->period_us) + 1ULL;
                        cur->next_deadline_us += skips * cur->period_us;
                    } else {
                        cur->next_deadline_us += cur->period_us;
                    }
                }
                break;
            } else {
                uint64_t rem = cur->next_deadline_us - now_us;
                if (rem < next_wait_us) {
                    next_wait_us = rem;
                }
            }
        }

        compat_unlock(lk);

        if (fire_cb != NULL) {
            fire_cb(fire_arg);
            lk = compat_lock();
            s_timer_in_worker = false;
            compat_unlock(lk);
            continue;
        }

        lk = compat_lock();
        s_timer_in_worker = false;
        compat_unlock(lk);

        uint32_t sleep_ms = (uint32_t)(next_wait_us / 1000ULL);
        if (sleep_ms == 0U) {
            sleep_ms = 1U;
        } else if (sleep_ms > 5U) {
            sleep_ms = 5U;
        }
        bk_port_sleep_ms(sleep_ms);
    }
}

static void timer_ensure_worker_started(void)
{
    bk_port_thread_t stale_thread = NULL;

    bk_esp_lock_state_t lk = compat_lock();
    if (!s_timer_auto_dispatch) {
        compat_unlock(lk);
        return;
    }
    if (!s_timer_worker_running && s_timer_worker != NULL && !s_timer_in_worker) {
        stale_thread = s_timer_worker;
        s_timer_worker = NULL;
    }
    compat_unlock(lk);

    if (stale_thread != NULL) {
        (void)bk_port_thread_join(stale_thread);
    }

    lk = compat_lock();
    if (!s_timer_auto_dispatch || s_timer_worker_running) {
        compat_unlock(lk);
        return;
    }
    s_timer_worker_stop = false;
    s_timer_worker_running = true;
    compat_unlock(lk);

    bk_port_thread_t th = NULL;
    if (bk_port_thread_create("esp_timer", 4096U, timer_dispatcher_thread, NULL, &th) != BK_OK) {
        lk = compat_lock();
        s_timer_worker_running = false;
        compat_unlock(lk);
        return;
    }

    lk = compat_lock();
    s_timer_worker = th;
    compat_unlock(lk);
}

static void timer_stop_worker_if_idle(bool force)
{
    bk_port_thread_t th = NULL;

    bk_esp_lock_state_t lk = compat_lock();
    if (s_timer_in_worker) {
        if (force || s_timer_head == NULL) {
            s_timer_worker_stop = true;
        }
        compat_unlock(lk);
        return;
    }
    if (force || s_timer_head == NULL) {
        s_timer_worker_stop = true;
        th = s_timer_worker;
        s_timer_worker = NULL;
    }
    compat_unlock(lk);

    if (th != NULL) {
        (void)bk_port_thread_join(th);
    }
}

esp_err_t esp_timer_init(void)
{
    return ESP_OK;
}

esp_err_t esp_timer_deinit(void)
{
    timer_stop_worker_if_idle(true);
    return ESP_OK;
}

void bk_esp_timer_set_auto_dispatch(bool enable)
{
    bk_esp_lock_state_t lk = compat_lock();
    s_timer_auto_dispatch = enable;
    bool need_start = enable && has_any_active_timer_locked();
    compat_unlock(lk);

    if (!enable) {
        timer_stop_worker_if_idle(true);
    } else if (need_start) {
        timer_ensure_worker_started();
    }
}

int64_t esp_timer_get_next_alarm(void)
{
    bk_esp_lock_state_t lk = compat_lock();
    int64_t earliest = INT64_MAX;
    for (struct bk_esp_timer *cur = s_timer_head; cur != NULL; cur = cur->next) {
        if (cur->active && (int64_t)cur->next_deadline_us < earliest) {
            earliest = (int64_t)cur->next_deadline_us;
        }
    }
    compat_unlock(lk);
    return earliest;
}

esp_err_t esp_timer_create(const esp_timer_create_args_t *create_args,
                           esp_timer_handle_t *out_handle)
{
    if (create_args == NULL || create_args->callback == NULL || out_handle == NULL) {
        return ESP_ERR_INVALID_ARG;
    }
    struct bk_esp_timer *t = (struct bk_esp_timer *)bk_port_calloc(
        1, sizeof(*t), BK_MEM_CAP_DEFAULT, "esp_timer");
    if (t == NULL) {
        return ESP_ERR_NO_MEM;
    }
    t->cb = create_args->callback;
    t->arg = create_args->arg;
    t->skip_unhandled = create_args->skip_unhandled_events;

    bk_esp_lock_state_t lk = compat_lock();
    t->next = s_timer_head;
    s_timer_head = t;
    compat_unlock(lk);

    *out_handle = t;
    return ESP_OK;
}

esp_err_t esp_timer_start_once(esp_timer_handle_t timer, uint64_t timeout_us)
{
    if (timer == NULL || timeout_us == 0ULL) {
        return ESP_ERR_INVALID_ARG;
    }
    bk_esp_lock_state_t lk = compat_lock();
    if (timer->active) {
        compat_unlock(lk);
        return ESP_ERR_INVALID_STATE;
    }
    timer->active = true;
    timer->periodic = false;
    timer->period_us = timeout_us;
    timer->next_deadline_us = (uint64_t)esp_timer_get_time() + timeout_us;
    compat_unlock(lk);

    timer_ensure_worker_started();
    return ESP_OK;
}

esp_err_t esp_timer_start_periodic(esp_timer_handle_t timer, uint64_t period_us)
{
    if (timer == NULL || period_us == 0ULL) {
        return ESP_ERR_INVALID_ARG;
    }
    bk_esp_lock_state_t lk = compat_lock();
    if (timer->active) {
        compat_unlock(lk);
        return ESP_ERR_INVALID_STATE;
    }
    timer->active = true;
    timer->periodic = true;
    timer->period_us = period_us;
    timer->next_deadline_us = (uint64_t)esp_timer_get_time() + period_us;
    compat_unlock(lk);

    timer_ensure_worker_started();
    return ESP_OK;
}

esp_err_t esp_timer_restart(esp_timer_handle_t timer, uint64_t timeout_us)
{
    if (timer == NULL || timeout_us == 0ULL) {
        return ESP_ERR_INVALID_ARG;
    }
    bk_esp_lock_state_t lk = compat_lock();
    if (!timer->active) {
        compat_unlock(lk);
        return ESP_ERR_INVALID_STATE;
    }
    timer->period_us = timeout_us;
    timer->next_deadline_us = (uint64_t)esp_timer_get_time() + timeout_us;
    compat_unlock(lk);
    return ESP_OK;
}

esp_err_t esp_timer_stop(esp_timer_handle_t timer)
{
    if (timer == NULL) {
        return ESP_ERR_INVALID_ARG;
    }
    bk_esp_lock_state_t lk = compat_lock();
    if (!timer->active) {
        compat_unlock(lk);
        return ESP_ERR_INVALID_STATE;
    }
    timer->active = false;
    compat_unlock(lk);
    return ESP_OK;
}

esp_err_t esp_timer_delete(esp_timer_handle_t timer)
{
    if (timer == NULL) {
        return ESP_ERR_INVALID_ARG;
    }
    bk_esp_lock_state_t lk = compat_lock();
    if (timer->active) {
        compat_unlock(lk);
        return ESP_ERR_INVALID_STATE;
    }
    struct bk_esp_timer **pp = &s_timer_head;
    while (*pp != NULL) {
        if (*pp == timer) {
            *pp = timer->next;
            break;
        }
        pp = &(*pp)->next;
    }
    bool empty = (s_timer_head == NULL);
    compat_unlock(lk);

    if (empty) {
        timer_stop_worker_if_idle(false);
    }
    bk_port_free(timer);
    return ESP_OK;
}

bool esp_timer_is_active(esp_timer_handle_t timer)
{
    if (timer == NULL) {
        return false;
    }
    bk_esp_lock_state_t lk = compat_lock();
    bool act = timer->active;
    compat_unlock(lk);
    return act;
}

void bk_esp_timer_step_us(esp_timer_handle_t timer, uint64_t now_us)
{
    if (timer == NULL) {
        return;
    }
    for (;;) {
        bk_esp_lock_state_t lk = compat_lock();
        if (!timer->active || now_us < timer->next_deadline_us) {
            compat_unlock(lk);
            break;
        }
        esp_timer_cb_t cb = timer->cb;
        void *arg = timer->arg;
        bool periodic = timer->periodic;
        if (!periodic) {
            timer->active = false;
        } else {
            timer->next_deadline_us += timer->period_us;
        }
        compat_unlock(lk);

        cb(arg);
        if (!periodic) {
            break;
        }
    }
}

/* ============================================================================
 * 4. esp_event implementation (default + custom loops, unregister, instances)
 * ============================================================================ */

typedef struct bk_esp_evt_sub {
    esp_event_base_t base;
    int32_t event_id;
    esp_event_handler_t handler;
    void *arg;
    uint32_t bk_sub_id;
    struct bk_esp_evt_sub *next;
} bk_esp_evt_sub_t;

typedef struct {
    bk_event_loop_handle_t bk_loop;
    bk_port_mutex_t sub_lock;
    bk_esp_evt_sub_t *subs;
} bk_esp_evt_loop_t;

static esp_event_loop_handle_t s_default_event_loop = NULL;

static int32_t hash_event_base(esp_event_base_t base)
{
    if (base == NULL) {
        return BK_EVENT_ANY_ID;
    }
    uint32_t h = 2166136261U;
    for (const char *p = base; *p != '\0'; ++p) {
        h ^= (uint8_t)*p;
        h *= 16777619U;
    }
    return (int32_t)(h & 0x7FFFFFFFU);
}

static void esp_evt_bridge_cb(const bk_event_msg_t *event, void *user_ctx)
{
    bk_esp_evt_sub_t *sub = (bk_esp_evt_sub_t *)user_ctx;
    if (sub != NULL && sub->handler != NULL) {
        sub->handler(sub->arg, sub->base, event->event_id, (void *)event->payload);
    }
}

esp_err_t esp_event_loop_create(const esp_event_loop_args_t *event_loop_args,
                                esp_event_loop_handle_t *event_loop)
{
    if (event_loop_args == NULL || event_loop == NULL) {
        return ESP_ERR_INVALID_ARG;
    }
    bk_esp_evt_loop_t *wrap = (bk_esp_evt_loop_t *)bk_port_calloc(
        1, sizeof(*wrap), BK_MEM_CAP_DEFAULT, "esp_evt_loop");
    if (wrap == NULL) {
        return ESP_ERR_NO_MEM;
    }
    bk_err_t err = bk_port_mutex_create(false, &wrap->sub_lock);
    if (err != BK_OK) {
        bk_port_free(wrap);
        return err;
    }
    bk_event_loop_config_t cfg = {
        .queue_depth = event_loop_args->queue_size > 0 ? (size_t)event_loop_args->queue_size : 16U,
        .worker_stack_size = event_loop_args->task_stack_size > 0 ? event_loop_args->task_stack_size : 4096U,
        .worker_name = event_loop_args->task_name != NULL ? event_loop_args->task_name : "esp_evt",
    };
    err = bk_event_loop_create(&cfg, &wrap->bk_loop);
    if (err != BK_OK) {
        bk_port_mutex_destroy(wrap->sub_lock);
        bk_port_free(wrap);
        return err;
    }
    *event_loop = wrap;
    return ESP_OK;
}

esp_err_t esp_event_loop_delete(esp_event_loop_handle_t event_loop)
{
    if (event_loop == NULL) {
        return ESP_ERR_INVALID_ARG;
    }
    bk_esp_evt_loop_t *wrap = (bk_esp_evt_loop_t *)event_loop;
    (void)bk_event_loop_deinit(wrap->bk_loop);
    bk_port_mutex_lock(wrap->sub_lock, UINT32_MAX);
    bk_esp_evt_sub_t *cur = wrap->subs;
    wrap->subs = NULL;
    bk_port_mutex_unlock(wrap->sub_lock);
    while (cur != NULL) {
        bk_esp_evt_sub_t *next = cur->next;
        bk_port_free(cur);
        cur = next;
    }
    bk_port_mutex_destroy(wrap->sub_lock);
    bk_port_free(wrap);
    return ESP_OK;
}

esp_err_t esp_event_loop_run(esp_event_loop_handle_t event_loop, uint32_t ticks_to_run)
{
    if (event_loop == NULL) {
        return ESP_ERR_INVALID_ARG;
    }
    bk_esp_evt_loop_t *wrap = (bk_esp_evt_loop_t *)event_loop;
    uint32_t timeout_ms = (ticks_to_run == 0U) ? 10U : ticks_to_run;
    bk_err_t err = bk_event_loop_flush(wrap->bk_loop, timeout_ms);
    return (err == BK_ERR_INVALID_STATE) ? ESP_OK : err;
}

esp_err_t esp_event_handler_instance_register_with(esp_event_loop_handle_t event_loop,
                                                   esp_event_base_t event_base,
                                                   int32_t event_id,
                                                   esp_event_handler_t event_handler,
                                                   void *event_handler_arg,
                                                   esp_event_handler_instance_t *instance)
{
    if (event_loop == NULL || event_handler == NULL) {
        return ESP_ERR_INVALID_ARG;
    }
    bk_esp_evt_loop_t *wrap = (bk_esp_evt_loop_t *)event_loop;
    bk_esp_evt_sub_t *sub = (bk_esp_evt_sub_t *)bk_port_calloc(
        1, sizeof(*sub), BK_MEM_CAP_DEFAULT, "esp_evt_sub");
    if (sub == NULL) {
        return ESP_ERR_NO_MEM;
    }
    sub->base = event_base;
    sub->event_id = event_id;
    sub->handler = event_handler;
    sub->arg = event_handler_arg;

    int32_t fam = hash_event_base(event_base);
    bk_err_t err = bk_event_subscribe(
        wrap->bk_loop, fam, event_id, esp_evt_bridge_cb, sub, &sub->bk_sub_id);
    if (err != BK_OK) {
        bk_port_free(sub);
        return err;
    }
    bk_port_mutex_lock(wrap->sub_lock, UINT32_MAX);
    sub->next = wrap->subs;
    wrap->subs = sub;
    bk_port_mutex_unlock(wrap->sub_lock);
    if (instance != NULL) {
        *instance = sub;
    }
    return ESP_OK;
}

esp_err_t esp_event_handler_register_with(esp_event_loop_handle_t event_loop,
                                          esp_event_base_t event_base,
                                          int32_t event_id,
                                          esp_event_handler_t event_handler,
                                          void *event_handler_arg)
{
    return esp_event_handler_instance_register_with(
        event_loop, event_base, event_id, event_handler, event_handler_arg, NULL);
}

esp_err_t esp_event_handler_instance_unregister_with(esp_event_loop_handle_t event_loop,
                                                     esp_event_base_t event_base,
                                                     int32_t event_id,
                                                     esp_event_handler_instance_t instance)
{
    (void)event_base;
    (void)event_id;
    if (event_loop == NULL || instance == NULL) {
        return ESP_ERR_INVALID_ARG;
    }
    bk_esp_evt_loop_t *wrap = (bk_esp_evt_loop_t *)event_loop;
    bk_esp_evt_sub_t *target = (bk_esp_evt_sub_t *)instance;
    bool found = false;

    bk_port_mutex_lock(wrap->sub_lock, UINT32_MAX);
    bk_esp_evt_sub_t **pp = &wrap->subs;
    while (*pp != NULL) {
        if (*pp == target) {
            *pp = target->next;
            found = true;
            break;
        }
        pp = &(*pp)->next;
    }
    bk_port_mutex_unlock(wrap->sub_lock);

    if (!found) {
        return ESP_ERR_NOT_FOUND;
    }
    (void)bk_event_unsubscribe(wrap->bk_loop, target->bk_sub_id);
    bk_port_free(target);
    return ESP_OK;
}

esp_err_t esp_event_handler_unregister_with(esp_event_loop_handle_t event_loop,
                                            esp_event_base_t event_base,
                                            int32_t event_id,
                                            esp_event_handler_t event_handler)
{
    if (event_loop == NULL || event_handler == NULL) {
        return ESP_ERR_INVALID_ARG;
    }
    bk_esp_evt_loop_t *wrap = (bk_esp_evt_loop_t *)event_loop;
    bk_esp_evt_sub_t *removed = NULL;

    bk_port_mutex_lock(wrap->sub_lock, UINT32_MAX);
    bk_esp_evt_sub_t **pp = &wrap->subs;
    while (*pp != NULL) {
        bk_esp_evt_sub_t *cur = *pp;
        bool base_match = (cur->base == event_base) ||
                          (cur->base != NULL && event_base != NULL &&
                           strcmp(cur->base, event_base) == 0);
        if (base_match && cur->event_id == event_id && cur->handler == event_handler) {
            *pp = cur->next;
            cur->next = removed;
            removed = cur;
        } else {
            pp = &cur->next;
        }
    }
    bk_port_mutex_unlock(wrap->sub_lock);

    while (removed != NULL) {
        bk_esp_evt_sub_t *next = removed->next;
        (void)bk_event_unsubscribe(wrap->bk_loop, removed->bk_sub_id);
        bk_port_free(removed);
        removed = next;
    }
    return ESP_OK;
}

esp_err_t esp_event_post_to(esp_event_loop_handle_t event_loop,
                            esp_event_base_t event_base,
                            int32_t event_id,
                            const void *event_data,
                            size_t event_data_size,
                            uint32_t ticks_to_wait)
{
    if (event_loop == NULL || event_base == NULL) {
        return ESP_ERR_INVALID_ARG;
    }
    bk_esp_evt_loop_t *wrap = (bk_esp_evt_loop_t *)event_loop;
    int32_t fam = hash_event_base(event_base);
    bk_err_t err = bk_of_event_post(
        wrap->bk_loop, fam, event_id, event_data, event_data_size, ticks_to_wait);
    if (err != BK_OK) {
        return err;
    }
    err = bk_event_loop_flush(wrap->bk_loop, 500U);
    return (err == BK_ERR_INVALID_STATE) ? ESP_OK : err;
}

esp_err_t esp_event_loop_create_default(void)
{
    if (s_default_event_loop != NULL) {
        return ESP_ERR_INVALID_STATE;
    }
    esp_event_loop_args_t args = {
        .queue_size = 32,
        .task_name = "sys_evt",
        .task_priority = 20,
        .task_stack_size = 4096,
        .task_core_id = 0,
    };
    return esp_event_loop_create(&args, &s_default_event_loop);
}

esp_err_t esp_event_loop_delete_default(void)
{
    if (s_default_event_loop == NULL) {
        return ESP_ERR_INVALID_STATE;
    }
    esp_event_loop_handle_t loop = s_default_event_loop;
    s_default_event_loop = NULL;
    return esp_event_loop_delete(loop);
}

esp_err_t esp_event_handler_register(esp_event_base_t event_base,
                                     int32_t event_id,
                                     esp_event_handler_t event_handler,
                                     void *event_handler_arg)
{
    if (s_default_event_loop == NULL) {
        return ESP_ERR_INVALID_STATE;
    }
    return esp_event_handler_register_with(
        s_default_event_loop, event_base, event_id, event_handler, event_handler_arg);
}

esp_err_t esp_event_handler_unregister(esp_event_base_t event_base,
                                       int32_t event_id,
                                       esp_event_handler_t event_handler)
{
    if (s_default_event_loop == NULL) {
        return ESP_ERR_INVALID_STATE;
    }
    return esp_event_handler_unregister_with(
        s_default_event_loop, event_base, event_id, event_handler);
}

esp_err_t esp_event_handler_instance_register(esp_event_base_t event_base,
                                              int32_t event_id,
                                              esp_event_handler_t event_handler,
                                              void *event_handler_arg,
                                              esp_event_handler_instance_t *instance)
{
    if (s_default_event_loop == NULL) {
        return ESP_ERR_INVALID_STATE;
    }
    return esp_event_handler_instance_register_with(
        s_default_event_loop, event_base, event_id, event_handler, event_handler_arg, instance);
}

esp_err_t esp_event_handler_instance_unregister(esp_event_base_t event_base,
                                                int32_t event_id,
                                                esp_event_handler_instance_t instance)
{
    if (s_default_event_loop == NULL) {
        return ESP_ERR_INVALID_STATE;
    }
    return esp_event_handler_instance_unregister_with(
        s_default_event_loop, event_base, event_id, instance);
}

esp_err_t esp_event_post(esp_event_base_t event_base,
                         int32_t event_id,
                         const void *event_data,
                         size_t event_data_size,
                         uint32_t ticks_to_wait)
{
    if (s_default_event_loop == NULL) {
        return ESP_ERR_INVALID_STATE;
    }
    return esp_event_post_to(
        s_default_event_loop, event_base, event_id, event_data, event_data_size, ticks_to_wait);
}

/* ============================================================================
 * 5. NVS implementation (full types + iterator + auto-init fallback storage)
 * ============================================================================ */

#define BK_ESP_NVS_DEFAULT_BUF_SIZE  8192U
#define BK_ESP_NVS_MAX_INDEX_ENTRIES 128U
#define BK_ESP_NVS_PERSIST_NS        "__nvs_idx__"
#define BK_ESP_NVS_PERSIST_MAX_KEYS  28U

typedef struct {
    char key[NVS_KEY_NAME_MAX_SIZE];
    uint8_t type;
} bk_esp_nvs_persist_entry_t;

typedef struct {
    uint8_t count;
    bk_esp_nvs_persist_entry_t entries[BK_ESP_NVS_PERSIST_MAX_KEYS];
} bk_esp_nvs_persist_ns_t;

typedef struct {
    bool used;
    char ns[BK_STORAGE_MAX_NS_LEN + 1U];
    char key[BK_STORAGE_MAX_KEY_LEN + 1U];
    nvs_type_t type;
} bk_esp_nvs_meta_t;

struct bk_esp_nvs_ctx {
    char ns[BK_STORAGE_MAX_NS_LEN + 1U];
    nvs_open_mode_t mode;
};

struct bk_esp_nvs_iter {
    char ns_filter[BK_STORAGE_MAX_NS_LEN + 1U];
    bool has_ns_filter;
    nvs_type_t type_filter;
    size_t idx;
};

static bk_storage_handle_t g_bound_nvs_storage = NULL;
static bk_storage_handle_t s_owned_nvs_storage = NULL;
static uint8_t s_owned_nvs_buf[BK_ESP_NVS_DEFAULT_BUF_SIZE];
static bk_esp_nvs_meta_t s_nvs_index[BK_ESP_NVS_MAX_INDEX_ENTRIES];

static void nvs_index_clear(void)
{
    bk_esp_lock_state_t st = compat_lock();
    memset(s_nvs_index, 0, sizeof(s_nvs_index));
    compat_unlock(st);
}

static void nvs_index_persist_ns(const char *ns)
{
    if (g_bound_nvs_storage == NULL || ns == NULL || strcmp(ns, BK_ESP_NVS_PERSIST_NS) == 0) {
        return;
    }
    bk_esp_nvs_persist_ns_t rec;
    memset(&rec, 0, sizeof(rec));
    bk_esp_lock_state_t st = compat_lock();
    for (size_t i = 0; i < BK_ESP_NVS_MAX_INDEX_ENTRIES && rec.count < BK_ESP_NVS_PERSIST_MAX_KEYS; ++i) {
        if (s_nvs_index[i].used && strcmp(s_nvs_index[i].ns, ns) == 0) {
            strncpy(rec.entries[rec.count].key, s_nvs_index[i].key, NVS_KEY_NAME_MAX_SIZE - 1U);
            rec.entries[rec.count].type = (uint8_t)s_nvs_index[i].type;
            rec.count++;
        }
    }
    compat_unlock(st);
    if (rec.count == 0U) {
        (void)bk_storage_delete_key(g_bound_nvs_storage, BK_ESP_NVS_PERSIST_NS, ns);
    } else {
        size_t rec_len = offsetof(bk_esp_nvs_persist_ns_t, entries) +
                         (size_t)rec.count * sizeof(bk_esp_nvs_persist_entry_t);
        (void)bk_storage_set_blob(
            g_bound_nvs_storage, BK_ESP_NVS_PERSIST_NS, ns, &rec, rec_len, BK_STORAGE_FLAG_NONE);
    }
}

static void nvs_index_load_ns_if_needed(const char *ns)
{
    if (g_bound_nvs_storage == NULL || ns == NULL || ns[0] == '\0' ||
        strcmp(ns, BK_ESP_NVS_PERSIST_NS) == 0) {
        return;
    }
    bool already_loaded = false;
    bk_esp_lock_state_t st = compat_lock();
    for (size_t i = 0; i < BK_ESP_NVS_MAX_INDEX_ENTRIES; ++i) {
        if (s_nvs_index[i].used && strcmp(s_nvs_index[i].ns, ns) == 0) {
            already_loaded = true;
            break;
        }
    }
    compat_unlock(st);
    if (already_loaded) {
        return;
    }
    bk_esp_nvs_persist_ns_t rec;
    memset(&rec, 0, sizeof(rec));
    size_t len = sizeof(rec);
    uint32_t flags = 0U;
    if (bk_storage_get_blob(g_bound_nvs_storage, BK_ESP_NVS_PERSIST_NS, ns, &rec, &len, &flags) != BK_OK) {
        return;
    }
    uint8_t cnt = rec.count <= BK_ESP_NVS_PERSIST_MAX_KEYS ? rec.count : (uint8_t)BK_ESP_NVS_PERSIST_MAX_KEYS;
    st = compat_lock();
    for (uint8_t k = 0; k < cnt; ++k) {
        rec.entries[k].key[NVS_KEY_NAME_MAX_SIZE - 1U] = '\0';
        bool dup = false;
        for (size_t slot = 0; slot < BK_ESP_NVS_MAX_INDEX_ENTRIES; ++slot) {
            if (s_nvs_index[slot].used && strcmp(s_nvs_index[slot].ns, ns) == 0 &&
                strcmp(s_nvs_index[slot].key, rec.entries[k].key) == 0) {
                dup = true;
                break;
            }
        }
        if (dup) {
            continue;
        }
        for (size_t slot = 0; slot < BK_ESP_NVS_MAX_INDEX_ENTRIES; ++slot) {
            if (!s_nvs_index[slot].used) {
                s_nvs_index[slot].used = true;
                strncpy(s_nvs_index[slot].ns, ns, BK_STORAGE_MAX_NS_LEN);
                s_nvs_index[slot].ns[BK_STORAGE_MAX_NS_LEN] = '\0';
                strncpy(s_nvs_index[slot].key, rec.entries[k].key, BK_STORAGE_MAX_KEY_LEN);
                s_nvs_index[slot].key[BK_STORAGE_MAX_KEY_LEN] = '\0';
                s_nvs_index[slot].type = (nvs_type_t)rec.entries[k].type;
                break;
            }
        }
    }
    compat_unlock(st);
}

static void nvs_index_record(const char *ns, const char *key, nvs_type_t type)
{
    nvs_index_load_ns_if_needed(ns);
    bool changed = false;
    bk_esp_lock_state_t st = compat_lock();
    int free_slot = -1;
    for (int i = 0; i < (int)BK_ESP_NVS_MAX_INDEX_ENTRIES; ++i) {
        if (s_nvs_index[i].used) {
            if (strcmp(s_nvs_index[i].ns, ns) == 0 && strcmp(s_nvs_index[i].key, key) == 0) {
                s_nvs_index[i].type = type;
                changed = true;
                free_slot = -2;
                break;
            }
        } else if (free_slot < 0) {
            free_slot = i;
        }
    }
    if (free_slot >= 0) {
        s_nvs_index[free_slot].used = true;
        strncpy(s_nvs_index[free_slot].ns, ns, BK_STORAGE_MAX_NS_LEN);
        s_nvs_index[free_slot].ns[BK_STORAGE_MAX_NS_LEN] = '\0';
        strncpy(s_nvs_index[free_slot].key, key, BK_STORAGE_MAX_KEY_LEN);
        s_nvs_index[free_slot].key[BK_STORAGE_MAX_KEY_LEN] = '\0';
        s_nvs_index[free_slot].type = type;
        changed = true;
    }
    compat_unlock(st);
    if (changed) {
        nvs_index_persist_ns(ns);
    }
}

static void nvs_index_erase_key(const char *ns, const char *key)
{
    nvs_index_load_ns_if_needed(ns);
    bool erased = false;
    bk_esp_lock_state_t st = compat_lock();
    for (size_t i = 0; i < BK_ESP_NVS_MAX_INDEX_ENTRIES; ++i) {
        if (s_nvs_index[i].used && strcmp(s_nvs_index[i].ns, ns) == 0 &&
            strcmp(s_nvs_index[i].key, key) == 0) {
            s_nvs_index[i].used = false;
            erased = true;
            break;
        }
    }
    compat_unlock(st);
    if (erased) {
        nvs_index_persist_ns(ns);
    }
}

static void nvs_index_erase_ns(const char *ns)
{
    bk_esp_lock_state_t st = compat_lock();
    for (size_t i = 0; i < BK_ESP_NVS_MAX_INDEX_ENTRIES; ++i) {
        if (s_nvs_index[i].used && strcmp(s_nvs_index[i].ns, ns) == 0) {
            s_nvs_index[i].used = false;
        }
    }
    compat_unlock(st);
    nvs_index_persist_ns(ns);
}

void bk_esp_nvs_bind_storage(bk_storage_handle_t storage)
{
    if (s_owned_nvs_storage != NULL) {
        bk_storage_close(s_owned_nvs_storage);
        s_owned_nvs_storage = NULL;
    }
    g_bound_nvs_storage = storage;
    nvs_index_clear();
}

esp_err_t nvs_flash_init(void)
{
    if (g_bound_nvs_storage != NULL) {
        return ESP_OK;
    }
    memset(s_owned_nvs_buf, 0xFF, sizeof(s_owned_nvs_buf));
    bk_storage_config_t cfg = {
        .flash_sim_buf = s_owned_nvs_buf,
        .flash_sim_size = sizeof(s_owned_nvs_buf),
    };
    bk_err_t err = bk_storage_open(&cfg, &s_owned_nvs_storage);
    if (err != BK_OK) {
        return err;
    }
    g_bound_nvs_storage = s_owned_nvs_storage;
    nvs_index_clear();
    return ESP_OK;
}

esp_err_t nvs_flash_init_partition(const char *partition_label)
{
    if (partition_label == NULL || partition_label[0] == '\0') {
        return ESP_ERR_INVALID_ARG;
    }
    return nvs_flash_init();
}

esp_err_t nvs_flash_deinit(void)
{
    if (s_owned_nvs_storage != NULL) {
        if (g_bound_nvs_storage == s_owned_nvs_storage) {
            g_bound_nvs_storage = NULL;
        }
        bk_storage_close(s_owned_nvs_storage);
        s_owned_nvs_storage = NULL;
    }
    nvs_index_clear();
    return ESP_OK;
}

esp_err_t nvs_flash_deinit_partition(const char *partition_label)
{
    if (partition_label == NULL || partition_label[0] == '\0') {
        return ESP_ERR_INVALID_ARG;
    }
    return nvs_flash_deinit();
}

esp_err_t nvs_flash_erase(void)
{
    if (g_bound_nvs_storage != NULL) {
        (void)bk_storage_factory_reset(g_bound_nvs_storage);
    }
    nvs_index_clear();
    return ESP_OK;
}

esp_err_t nvs_flash_erase_partition(const char *part_name)
{
    if (part_name == NULL || part_name[0] == '\0') {
        return ESP_ERR_INVALID_ARG;
    }
    return nvs_flash_erase();
}

esp_err_t nvs_open(const char *namespace_name,
                   nvs_open_mode_t open_mode,
                   nvs_handle_t *out_handle)
{
    if (namespace_name == NULL || out_handle == NULL ||
        strlen(namespace_name) == 0U || strlen(namespace_name) >= BK_STORAGE_MAX_NS_LEN) {
        return ESP_ERR_INVALID_ARG;
    }
    if (g_bound_nvs_storage == NULL) {
        return ESP_ERR_INVALID_STATE;
    }
    struct bk_esp_nvs_ctx *ctx = (struct bk_esp_nvs_ctx *)bk_port_calloc(
        1, sizeof(*ctx), BK_MEM_CAP_DEFAULT, "esp_nvs");
    if (ctx == NULL) {
        return ESP_ERR_NO_MEM;
    }
    strncpy(ctx->ns, namespace_name, BK_STORAGE_MAX_NS_LEN);
    ctx->mode = open_mode;
    *out_handle = ctx;
    return ESP_OK;
}

esp_err_t nvs_open_from_partition(const char *part_name,
                                  const char *namespace_name,
                                  nvs_open_mode_t open_mode,
                                  nvs_handle_t *out_handle)
{
    if (part_name == NULL || part_name[0] == '\0') {
        return ESP_ERR_INVALID_ARG;
    }
    return nvs_open(namespace_name, open_mode, out_handle);
}

void nvs_close(nvs_handle_t handle)
{
    if (handle != NULL) {
        bk_port_free(handle);
    }
}

static esp_err_t nvs_set_typed_blob(nvs_handle_t handle,
                                    const char *key,
                                    const void *value,
                                    size_t length,
                                    nvs_type_t type)
{
    if (handle == NULL || key == NULL || value == NULL || g_bound_nvs_storage == NULL) {
        return ESP_ERR_INVALID_ARG;
    }
    if (handle->mode == NVS_READONLY) {
        return ESP_ERR_NOT_SUPPORTED;
    }
    bk_err_t err = bk_storage_set_blob(
        g_bound_nvs_storage, handle->ns, key, value, length, BK_STORAGE_FLAG_NONE);
    if (err == BK_OK) {
        nvs_index_record(handle->ns, key, type);
    }
    return err;
}

esp_err_t nvs_set_blob(nvs_handle_t handle, const char *key, const void *value, size_t length)
{
    return nvs_set_typed_blob(handle, key, value, length, NVS_TYPE_BLOB);
}

esp_err_t nvs_get_blob(nvs_handle_t handle, const char *key, void *out_value, size_t *length)
{
    if (handle == NULL || key == NULL || length == NULL || g_bound_nvs_storage == NULL) {
        return ESP_ERR_INVALID_ARG;
    }
    uint32_t flags = 0U;
    if (out_value == NULL) {
        size_t req_len = 0U;
        bk_err_t err = bk_storage_get_blob(
            g_bound_nvs_storage, handle->ns, key, NULL, &req_len, &flags);
        if (err == BK_OK || err == BK_ERR_PAYLOAD_TOO_LARGE) {
            *length = req_len;
            return ESP_OK;
        }
        return err;
    }
    return bk_storage_get_blob(
        g_bound_nvs_storage, handle->ns, key, out_value, length, &flags);
}

#define DEFINE_NVS_SCALAR(suffix, ctype, nvs_enum)                                  \
    esp_err_t nvs_set_##suffix(nvs_handle_t handle, const char *key, ctype value)   \
    {                                                                               \
        return nvs_set_typed_blob(handle, key, &value, sizeof(value), (nvs_enum));  \
    }                                                                               \
    esp_err_t nvs_get_##suffix(nvs_handle_t handle, const char *key, ctype *out)    \
    {                                                                               \
        if (out == NULL) {                                                          \
            return ESP_ERR_INVALID_ARG;                                             \
        }                                                                           \
        size_t len = sizeof(*out);                                                  \
        esp_err_t err = nvs_get_blob(handle, key, out, &len);                       \
        if (err == ESP_OK && len != sizeof(*out)) {                                 \
            return ESP_ERR_INVALID_SIZE;                                            \
        }                                                                           \
        return err;                                                                 \
    }

DEFINE_NVS_SCALAR(i8,  int8_t,   NVS_TYPE_I8)
DEFINE_NVS_SCALAR(u8,  uint8_t,  NVS_TYPE_U8)
DEFINE_NVS_SCALAR(i16, int16_t,  NVS_TYPE_I16)
DEFINE_NVS_SCALAR(u16, uint16_t, NVS_TYPE_U16)
DEFINE_NVS_SCALAR(i32, int32_t,  NVS_TYPE_I32)
DEFINE_NVS_SCALAR(u32, uint32_t, NVS_TYPE_U32)
DEFINE_NVS_SCALAR(i64, int64_t,  NVS_TYPE_I64)
DEFINE_NVS_SCALAR(u64, uint64_t, NVS_TYPE_U64)

esp_err_t nvs_set_str(nvs_handle_t handle, const char *key, const char *value)
{
    if (value == NULL) {
        return ESP_ERR_INVALID_ARG;
    }
    return nvs_set_typed_blob(handle, key, value, strlen(value) + 1U, NVS_TYPE_STR);
}

esp_err_t nvs_get_str(nvs_handle_t handle, const char *key, char *out_value, size_t *length)
{
    return nvs_get_blob(handle, key, out_value, length);
}

esp_err_t nvs_erase_key(nvs_handle_t handle, const char *key)
{
    if (handle == NULL || key == NULL || g_bound_nvs_storage == NULL) {
        return ESP_ERR_INVALID_ARG;
    }
    if (handle->mode == NVS_READONLY) {
        return ESP_ERR_NOT_SUPPORTED;
    }
    bk_err_t err = bk_storage_delete_key(g_bound_nvs_storage, handle->ns, key);
    if (err == BK_OK) {
        nvs_index_erase_key(handle->ns, key);
    }
    return err;
}

esp_err_t nvs_erase_all(nvs_handle_t handle)
{
    if (handle == NULL || g_bound_nvs_storage == NULL) {
        return ESP_ERR_INVALID_ARG;
    }
    if (handle->mode == NVS_READONLY) {
        return ESP_ERR_NOT_SUPPORTED;
    }
    bk_err_t err = bk_storage_erase_ns(g_bound_nvs_storage, handle->ns);
    if (err == BK_OK) {
        nvs_index_erase_ns(handle->ns);
    }
    return err;
}

esp_err_t nvs_commit(nvs_handle_t handle)
{
    return handle != NULL ? ESP_OK : ESP_ERR_INVALID_ARG;
}

static bool nvs_iter_matches(const struct bk_esp_nvs_iter *it, const bk_esp_nvs_meta_t *m)
{
    if (!m->used) {
        return false;
    }
    if (it->has_ns_filter && strcmp(m->ns, it->ns_filter) != 0) {
        return false;
    }
    if (it->type_filter != NVS_TYPE_ANY && m->type != it->type_filter) {
        return false;
    }
    return true;
}

static bool nvs_iter_advance_from(struct bk_esp_nvs_iter *it, size_t start_idx)
{
    bool found = false;
    bk_esp_lock_state_t st = compat_lock();
    for (size_t i = start_idx; i < BK_ESP_NVS_MAX_INDEX_ENTRIES; ++i) {
        if (nvs_iter_matches(it, &s_nvs_index[i])) {
            it->idx = i;
            found = true;
            break;
        }
    }
    compat_unlock(st);
    return found;
}

esp_err_t nvs_entry_find(const char *part_name,
                         const char *namespace_name,
                         nvs_type_t type,
                         nvs_iterator_t *output_iterator)
{
    (void)part_name;
    if (output_iterator == NULL) {
        return ESP_ERR_INVALID_ARG;
    }
    *output_iterator = NULL;
    struct bk_esp_nvs_iter *it = (struct bk_esp_nvs_iter *)bk_port_calloc(
        1, sizeof(*it), BK_MEM_CAP_DEFAULT, "esp_nvs_it");
    if (it == NULL) {
        return ESP_ERR_NO_MEM;
    }
    if (namespace_name != NULL && namespace_name[0] != '\0') {
        nvs_index_load_ns_if_needed(namespace_name);
        it->has_ns_filter = true;
        strncpy(it->ns_filter, namespace_name, BK_STORAGE_MAX_NS_LEN);
    }
    it->type_filter = type;
    if (!nvs_iter_advance_from(it, 0U)) {
        bk_port_free(it);
        return ESP_ERR_NVS_NOT_FOUND;
    }
    *output_iterator = it;
    return ESP_OK;
}

esp_err_t nvs_entry_find_in_handle(nvs_handle_t handle,
                                   nvs_type_t type,
                                   nvs_iterator_t *output_iterator)
{
    if (handle == NULL) {
        return ESP_ERR_INVALID_ARG;
    }
    return nvs_entry_find(NVS_DEFAULT_PART_NAME, handle->ns, type, output_iterator);
}

esp_err_t nvs_entry_next(nvs_iterator_t *iterator)
{
    if (iterator == NULL || *iterator == NULL) {
        return ESP_ERR_INVALID_ARG;
    }
    struct bk_esp_nvs_iter *it = *iterator;
    if (!nvs_iter_advance_from(it, it->idx + 1U)) {
        bk_port_free(it);
        *iterator = NULL;
        return ESP_ERR_NVS_NOT_FOUND;
    }
    return ESP_OK;
}

esp_err_t nvs_entry_info(const nvs_iterator_t iterator, nvs_entry_info_t *out_info)
{
    if (iterator == NULL || out_info == NULL || iterator->idx >= BK_ESP_NVS_MAX_INDEX_ENTRIES) {
        return ESP_ERR_INVALID_ARG;
    }
    bk_esp_lock_state_t st = compat_lock();
    if (!s_nvs_index[iterator->idx].used) {
        compat_unlock(st);
        return ESP_ERR_INVALID_ARG;
    }
    memset(out_info, 0, sizeof(*out_info));
    strncpy(out_info->namespace_name, s_nvs_index[iterator->idx].ns, NVS_KEY_NAME_MAX_SIZE - 1U);
    strncpy(out_info->key, s_nvs_index[iterator->idx].key, NVS_KEY_NAME_MAX_SIZE - 1U);
    out_info->type = s_nvs_index[iterator->idx].type;
    compat_unlock(st);
    return ESP_OK;
}

void nvs_release_iterator(nvs_iterator_t iterator)
{
    if (iterator != NULL) {
        bk_port_free(iterator);
    }
}

/* ============================================================================
 * 6. espressif/led_indicator v2.x adapter (backed by bk_led_effect)
 * ============================================================================ */

struct bk_led_indicator_ctx {
    bk_led_handle_t bk_led;
    int32_t gpio_num;
    bool active_high;
    uint8_t brightness;
    bool preempt_active;
    int preempt_type;
    uint16_t blink_list_num;
};

static void map_blink_type_to_bk(int blink_type,
                                 bk_led_priority_t *out_prio,
                                 bk_led_pattern_t *out_pat)
{
    switch (blink_type) {
    case BLINK_FACTORY_RESET:
    case BLINK_DOUBLE_RED:
        *out_prio = BK_LED_PRIO_CRITICAL;
        *out_pat = BK_LED_PATTERN_FAST_BLINK;
        break;
    case BLINK_UPDATING:
    case BLINK_FAST:
        *out_prio = BK_LED_PRIO_HIGH;
        *out_pat = BK_LED_PATTERN_FAST_BLINK;
        break;
    case BLINK_CONNECTING:
    case BLINK_RECONNECTING:
    case BLINK_PROVISIONING:
    case BLINK_SLOW:
        *out_prio = BK_LED_PRIO_NORMAL;
        *out_pat = BK_LED_PATTERN_SLOW_BLINK;
        break;
    case BLINK_BREATHE:
        *out_prio = BK_LED_PRIO_LOW;
        *out_pat = BK_LED_PATTERN_BREATHE;
        break;
    case BLINK_CONNECTED:
    case BLINK_PROVISIONED:
    default:
        *out_prio = BK_LED_PRIO_LOW;
        *out_pat = BK_LED_PATTERN_SOLID;
        break;
    }
}

esp_err_t led_indicator_new_gpio_device(const led_indicator_config_t *led_config,
                                        const led_indicator_gpio_config_t *gpio_cfg,
                                        led_indicator_handle_t *handle)
{
    if (led_config == NULL || gpio_cfg == NULL || handle == NULL) {
        return ESP_ERR_INVALID_ARG;
    }
    struct bk_led_indicator_ctx *ctx = (struct bk_led_indicator_ctx *)bk_port_calloc(
        1, sizeof(*ctx), BK_MEM_CAP_DEFAULT, "led_ind");
    if (ctx == NULL) {
        return ESP_ERR_NO_MEM;
    }
    if (bk_led_create(&ctx->bk_led) != BK_OK) {
        bk_port_free(ctx);
        return ESP_ERR_NO_MEM;
    }
    ctx->gpio_num = gpio_cfg->gpio_num;
    ctx->active_high = gpio_cfg->is_active_level_high;
    ctx->blink_list_num = led_config->blink_list_num > 0U ? led_config->blink_list_num : (uint16_t)BLINK_MAX;
    ctx->brightness = 0U;
    *handle = ctx;
    return ESP_OK;
}

led_indicator_handle_t led_indicator_create(const led_indicator_config_t *config)
{
    if (config == NULL) {
        return NULL;
    }
    led_indicator_gpio_config_t gcfg = {
        .is_active_level_high = true,
        .gpio_num = config->gpio_num,
    };
    led_indicator_handle_t h = NULL;
    if (led_indicator_new_gpio_device(config, &gcfg, &h) != ESP_OK) {
        return NULL;
    }
    return h;
}

esp_err_t led_indicator_delete(led_indicator_handle_t handle)
{
    if (handle == NULL) {
        return ESP_ERR_INVALID_ARG;
    }
    bk_led_destroy(handle->bk_led);
    bk_port_free(handle);
    return ESP_OK;
}

esp_err_t led_indicator_start(led_indicator_handle_t handle, int blink_type)
{
    if (handle == NULL || blink_type < 0 || blink_type >= (int)handle->blink_list_num) {
        return ESP_ERR_INVALID_ARG;
    }
    bk_led_priority_t prio;
    bk_led_pattern_t pat;
    map_blink_type_to_bk(blink_type, &prio, &pat);
    return bk_led_set_effect(handle->bk_led, prio, pat);
}

esp_err_t led_indicator_stop(led_indicator_handle_t handle, int blink_type)
{
    if (handle == NULL || blink_type < 0 || blink_type >= (int)handle->blink_list_num) {
        return ESP_ERR_INVALID_ARG;
    }
    bk_led_priority_t prio;
    bk_led_pattern_t pat;
    map_blink_type_to_bk(blink_type, &prio, &pat);
    return bk_led_clear_effect(handle->bk_led, prio);
}

esp_err_t led_indicator_preempt_start(led_indicator_handle_t handle, int blink_type)
{
    if (handle == NULL || blink_type < 0 || blink_type >= (int)handle->blink_list_num) {
        return ESP_ERR_INVALID_ARG;
    }
    bk_led_priority_t prio;
    bk_led_pattern_t pat;
    map_blink_type_to_bk(blink_type, &prio, &pat);
    handle->preempt_active = true;
    handle->preempt_type = blink_type;
    return bk_led_set_effect(handle->bk_led, BK_LED_PRIO_CRITICAL, pat);
}

esp_err_t led_indicator_preempt_stop(led_indicator_handle_t handle, int blink_type)
{
    if (handle == NULL || blink_type < 0 || blink_type >= (int)handle->blink_list_num) {
        return ESP_ERR_INVALID_ARG;
    }
    if (handle->preempt_active && handle->preempt_type == blink_type) {
        handle->preempt_active = false;
        return bk_led_clear_effect(handle->bk_led, BK_LED_PRIO_CRITICAL);
    }
    return ESP_OK;
}

esp_err_t led_indicator_set_on_off(led_indicator_handle_t handle, bool on_off)
{
    if (handle == NULL) {
        return ESP_ERR_INVALID_ARG;
    }
    handle->brightness = on_off ? 255U : 0U;
    return on_off
               ? bk_led_set_effect(handle->bk_led, BK_LED_PRIO_LOW, BK_LED_PATTERN_SOLID)
               : bk_led_clear_effect(handle->bk_led, BK_LED_PRIO_LOW);
}

esp_err_t led_indicator_set_brightness(led_indicator_handle_t handle, uint32_t brightness)
{
    if (handle == NULL) {
        return ESP_ERR_INVALID_ARG;
    }
    handle->brightness = (brightness > 255U) ? 255U : (uint8_t)brightness;
    return ESP_OK;
}

uint8_t led_indicator_get_brightness(led_indicator_handle_t handle)
{
    return handle != NULL ? handle->brightness : 0U;
}

bk_led_pattern_t bk_led_indicator_get_active_pattern(led_indicator_handle_t handle)
{
    return handle != NULL ? bk_led_get_active_pattern(handle->bk_led) : BK_LED_PATTERN_OFF;
}

void esp_rom_delay_us(uint32_t us)
{
    if (us == 0U) {
        return;
    }
    uint32_t ms = (us + 999U) / 1000U;
    bk_port_sleep_ms(ms);
}
