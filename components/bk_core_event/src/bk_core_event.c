/* SPDX-License-Identifier: Apache-2.0 */
#include "bk_core_event.h"
#include "bk_port_mem.h"
#include "bk_port_os.h"

#include <limits.h>
#include <string.h>
#if BK_OF_TARGET_ARMINO
#include <FreeRTOS.h>
#include <task.h>
#else
#include <pthread.h>
#endif

typedef struct {
    int32_t family_id;
    int32_t event_id;
    uint8_t payload[BK_EVENT_MAX_PAYLOAD_SIZE];
    size_t payload_len;
    uint64_t timestamp_ms;
} bk_event_slot_t;

typedef struct bk_event_sub_node {
    uint32_t sub_id;
    int32_t family_id;
    int32_t event_id;
    bk_event_handler_t handler;
    void *user_ctx;
    struct bk_event_sub_node *next;
} bk_event_sub_node_t;

struct bk_event_loop {
    bk_port_mutex_t lock;
    bk_port_sem_t work_sem;
    bk_port_sem_t space_sem;
    bk_port_sem_t idle_sem;
    bk_port_sem_t unsub_sem;
    bk_port_thread_t worker;
    bk_event_slot_t *ring;
    size_t capacity;
    size_t head;
    size_t tail;
    size_t count;
    bool stopping;
    bool busy_dispatching;
    bool worker_tid_valid;
#if BK_OF_TARGET_ARMINO
    TaskHandle_t worker_tid;
#else
    pthread_t worker_tid;
#endif
    uint32_t next_sub_id;
    uint32_t dispatching_sub_id;
    uint32_t unsub_waiters;
    uint32_t active_waiters;
    bk_event_sub_node_t *subs;
};

static bool is_worker_thread(const struct bk_event_loop *loop)
{
    if (!loop->worker_tid_valid) {
        return false;
    }
#if BK_OF_TARGET_ARMINO
    return xTaskGetCurrentTaskHandle() == loop->worker_tid;
#else
    return pthread_equal(pthread_self(), loop->worker_tid) != 0;
#endif
}

static void event_worker_fn(void *arg)
{
    struct bk_event_loop *loop = (struct bk_event_loop *)arg;

    bk_port_mutex_lock(loop->lock, UINT32_MAX);
#if BK_OF_TARGET_ARMINO
    loop->worker_tid = xTaskGetCurrentTaskHandle();
#else
    loop->worker_tid = pthread_self();
#endif
    loop->worker_tid_valid = true;
    bk_port_mutex_unlock(loop->lock);

    for (;;) {
        bk_event_slot_t item;
        bool has_item = false;

        bk_port_mutex_lock(loop->lock, UINT32_MAX);
        if (loop->count > 0) {
            item = loop->ring[loop->head];
            loop->head = (loop->head + 1U) % loop->capacity;
            loop->count -= 1U;
            loop->busy_dispatching = true;
            has_item = true;
        } else if (loop->stopping) {
            loop->busy_dispatching = false;
            bk_port_mutex_unlock(loop->lock);
            (void)bk_port_sem_give(loop->idle_sem);
            break;
        } else {
            loop->busy_dispatching = false;
        }
        bk_port_mutex_unlock(loop->lock);

        if (!has_item) {
            (void)bk_port_sem_take(loop->work_sem, UINT32_MAX);
            continue;
        }
        (void)bk_port_sem_give(loop->space_sem);

        /* Snapshot matching subscribers under lock to allow safe unsubscribe during callback */
        bk_port_mutex_lock(loop->lock, UINT32_MAX);
        size_t match_cap = 0;
        for (bk_event_sub_node_t *cur = loop->subs; cur != NULL; cur = cur->next) {
            if ((cur->family_id == BK_EVENT_ANY_ID || cur->family_id == item.family_id) &&
                (cur->event_id == BK_EVENT_ANY_ID || cur->event_id == item.event_id)) {
                match_cap++;
            }
        }

        bk_event_handler_t stack_handlers[16];
        void *stack_ctxs[16];
        uint32_t stack_ids[16];
        bk_event_handler_t *handlers = stack_handlers;
        void **ctxs = stack_ctxs;
        uint32_t *sub_ids = stack_ids;
        size_t cap = 16U;
        bool heap_snapshot = false;
        if (match_cap > 16U) {
            bk_event_handler_t *h = (bk_event_handler_t *)bk_port_malloc(
                match_cap * sizeof(*h), BK_MEM_CAP_DEFAULT, "evt_sub_h");
            void **c = (void **)bk_port_malloc(
                match_cap * sizeof(*c), BK_MEM_CAP_DEFAULT, "evt_sub_c");
            uint32_t *ids = (uint32_t *)bk_port_malloc(
                match_cap * sizeof(*ids), BK_MEM_CAP_DEFAULT, "evt_sub_id");
            if (h != NULL && c != NULL && ids != NULL) {
                handlers = h;
                ctxs = c;
                sub_ids = ids;
                cap = match_cap;
                heap_snapshot = true;
            } else {
                if (h != NULL) {
                    bk_port_free(h);
                }
                if (c != NULL) {
                    bk_port_free(c);
                }
                if (ids != NULL) {
                    bk_port_free(ids);
                }
            }
        }
        size_t match_count = 0;
        for (bk_event_sub_node_t *cur = loop->subs;
             cur != NULL && match_count < cap && match_count < match_cap;
             cur = cur->next) {
            if ((cur->family_id == BK_EVENT_ANY_ID || cur->family_id == item.family_id) &&
                (cur->event_id == BK_EVENT_ANY_ID || cur->event_id == item.event_id)) {
                handlers[match_count] = cur->handler;
                ctxs[match_count] = cur->user_ctx;
                sub_ids[match_count] = cur->sub_id;
                match_count++;
            }
        }
        bk_port_mutex_unlock(loop->lock);

        bk_event_msg_t msg = {
            .family_id = item.family_id,
            .event_id = item.event_id,
            .payload = item.payload_len > 0 ? item.payload : NULL,
            .payload_len = item.payload_len,
            .timestamp_ms = item.timestamp_ms,
        };
        for (size_t i = 0; i < match_count; ++i) {
            bk_port_mutex_lock(loop->lock, UINT32_MAX);
            bool still_subscribed = false;
            for (bk_event_sub_node_t *cur = loop->subs; cur != NULL; cur = cur->next) {
                if (cur->sub_id == sub_ids[i]) {
                    still_subscribed = true;
                    break;
                }
            }
            if (still_subscribed) {
                loop->dispatching_sub_id = sub_ids[i];
            }
            bk_port_mutex_unlock(loop->lock);
            if (!still_subscribed) {
                continue;
            }

            handlers[i](&msg, ctxs[i]);

            bk_port_mutex_lock(loop->lock, UINT32_MAX);
            loop->dispatching_sub_id = 0U;
            uint32_t waiters = loop->unsub_waiters;
            bk_port_mutex_unlock(loop->lock);
            if (waiters > 0U) {
                (void)bk_port_sem_give(loop->unsub_sem);
            }
        }
        if (heap_snapshot) {
            bk_port_free(handlers);
            bk_port_free(ctxs);
            bk_port_free(sub_ids);
        }

        bk_port_mutex_lock(loop->lock, UINT32_MAX);
        loop->busy_dispatching = false;
        bool now_idle = (loop->count == 0U);
        bk_port_mutex_unlock(loop->lock);
        if (now_idle) {
            (void)bk_port_sem_give(loop->idle_sem);
        }
    }
}

bk_err_t bk_event_loop_create(const bk_event_loop_config_t *cfg,
                              bk_event_loop_handle_t *out_loop)
{
    if (cfg == NULL || out_loop == NULL || cfg->queue_depth == 0) {
        return BK_ERR_INVALID_ARG;
    }
    struct bk_event_loop *loop = (struct bk_event_loop *)bk_port_calloc(
        1, sizeof(*loop), BK_MEM_CAP_DEFAULT, "bk_core_event");
    if (loop == NULL) {
        return BK_ERR_NO_MEM;
    }

    loop->ring = (bk_event_slot_t *)bk_port_calloc(
        cfg->queue_depth, sizeof(bk_event_slot_t), BK_MEM_CAP_DEFAULT, "bk_core_event_q");
    if (loop->ring == NULL) {
        bk_port_free(loop);
        return BK_ERR_NO_MEM;
    }
    loop->capacity = cfg->queue_depth;
    loop->next_sub_id = 1U;

    bk_err_t err = bk_port_mutex_create(true, &loop->lock);
    if (err != BK_OK) {
        bk_port_free(loop->ring);
        bk_port_free(loop);
        return err;
    }

    uint32_t space_max = (cfg->queue_depth > (size_t)INT_MAX)
                             ? (uint32_t)INT_MAX
                             : (uint32_t)cfg->queue_depth;
    if (bk_port_sem_create(1U, 0U, &loop->work_sem) != BK_OK ||
        bk_port_sem_create(space_max, 0U, &loop->space_sem) != BK_OK ||
        bk_port_sem_create(1U, 0U, &loop->idle_sem) != BK_OK ||
        bk_port_sem_create(1U, 0U, &loop->unsub_sem) != BK_OK) {
        bk_port_sem_destroy(loop->unsub_sem);
        bk_port_sem_destroy(loop->idle_sem);
        bk_port_sem_destroy(loop->space_sem);
        bk_port_sem_destroy(loop->work_sem);
        bk_port_mutex_destroy(loop->lock);
        bk_port_free(loop->ring);
        bk_port_free(loop);
        return BK_ERR_NO_MEM;
    }

    size_t stack_sz = cfg->worker_stack_size > 0 ? cfg->worker_stack_size : 4096U;
    const char *name = cfg->worker_name != NULL ? cfg->worker_name : "bk_evt_loop";
    err = bk_port_thread_create(name, stack_sz, event_worker_fn, loop, &loop->worker);
    if (err != BK_OK) {
        bk_port_sem_destroy(loop->unsub_sem);
        bk_port_sem_destroy(loop->idle_sem);
        bk_port_sem_destroy(loop->space_sem);
        bk_port_sem_destroy(loop->work_sem);
        bk_port_mutex_destroy(loop->lock);
        bk_port_free(loop->ring);
        bk_port_free(loop);
        return err;
    }

    *out_loop = loop;
    return BK_OK;
}

bk_err_t bk_event_loop_deinit(bk_event_loop_handle_t loop)
{
    if (loop == NULL) {
        return BK_ERR_INVALID_ARG;
    }

    bk_port_mutex_lock(loop->lock, UINT32_MAX);
    if (is_worker_thread(loop)) {
        bk_port_mutex_unlock(loop->lock);
        return BK_ERR_INVALID_STATE;
    }
    loop->stopping = true;
    bk_port_mutex_unlock(loop->lock);

    (void)bk_port_sem_give(loop->work_sem);
    (void)bk_port_sem_give(loop->space_sem);
    (void)bk_port_sem_give(loop->idle_sem);
    (void)bk_port_sem_give(loop->unsub_sem);

    bk_port_thread_join(loop->worker);

    /* Drain any concurrent callers waking up from blocking post/flush/unsubscribe */
    uint64_t wait_deadline = bk_port_get_time_ms() + 1000U;
    for (;;) {
        bk_port_mutex_lock(loop->lock, UINT32_MAX);
        uint32_t w = loop->active_waiters + loop->unsub_waiters;
        bk_port_mutex_unlock(loop->lock);
        if (w == 0U || bk_port_get_time_ms() >= wait_deadline) {
            break;
        }
        (void)bk_port_sem_give(loop->space_sem);
        (void)bk_port_sem_give(loop->idle_sem);
        (void)bk_port_sem_give(loop->unsub_sem);
        bk_port_sleep_ms(1U);
    }

    bk_port_mutex_lock(loop->lock, UINT32_MAX);
    bk_event_sub_node_t *cur = loop->subs;
    loop->subs = NULL;
    bk_port_mutex_unlock(loop->lock);

    while (cur != NULL) {
        bk_event_sub_node_t *next = cur->next;
        bk_port_free(cur);
        cur = next;
    }

    bk_port_sem_destroy(loop->unsub_sem);
    bk_port_sem_destroy(loop->idle_sem);
    bk_port_sem_destroy(loop->space_sem);
    bk_port_sem_destroy(loop->work_sem);
    bk_port_mutex_destroy(loop->lock);
    bk_port_free(loop->ring);
    bk_port_free(loop);
    return BK_OK;
}

bk_err_t bk_event_subscribe(bk_event_loop_handle_t loop,
                            int32_t family_id,
                            int32_t event_id,
                            bk_event_handler_t handler,
                            void *user_ctx,
                            uint32_t *out_sub_id)
{
    if (loop == NULL || handler == NULL) {
        return BK_ERR_INVALID_ARG;
    }

    bk_event_sub_node_t *node = (bk_event_sub_node_t *)bk_port_calloc(
        1, sizeof(*node), BK_MEM_CAP_DEFAULT, "bk_evt_sub");
    if (node == NULL) {
        return BK_ERR_NO_MEM;
    }

    bk_port_mutex_lock(loop->lock, UINT32_MAX);
    if (loop->stopping) {
        bk_port_mutex_unlock(loop->lock);
        bk_port_free(node);
        return BK_ERR_INVALID_STATE;
    }
    node->sub_id = loop->next_sub_id++;
    node->family_id = family_id;
    node->event_id = event_id;
    node->handler = handler;
    node->user_ctx = user_ctx;
    node->next = NULL;

    if (loop->subs == NULL) {
        loop->subs = node;
    } else {
        bk_event_sub_node_t *tail = loop->subs;
        while (tail->next != NULL) {
            tail = tail->next;
        }
        tail->next = node;
    }
    if (out_sub_id != NULL) {
        *out_sub_id = node->sub_id;
    }
    bk_port_mutex_unlock(loop->lock);
    return BK_OK;
}

bk_err_t bk_event_unsubscribe(bk_event_loop_handle_t loop, uint32_t sub_id)
{
    if (loop == NULL || sub_id == 0) {
        return BK_ERR_INVALID_ARG;
    }

    bk_port_mutex_lock(loop->lock, UINT32_MAX);
    bk_event_sub_node_t *prev = NULL;
    bk_event_sub_node_t *cur = loop->subs;
    bk_event_sub_node_t *removed = NULL;
    while (cur != NULL) {
        if (cur->sub_id == sub_id) {
            if (prev == NULL) {
                loop->subs = cur->next;
            } else {
                prev->next = cur->next;
            }
            removed = cur;
            break;
        }
        prev = cur;
        cur = cur->next;
    }
    if (removed == NULL) {
        bk_port_mutex_unlock(loop->lock);
        return BK_ERR_NOT_FOUND;
    }

    /* If an external thread unsubscribes while this exact handler is in flight,
     * wait until the callback completes so the caller can safely free user_ctx. */
    if (!is_worker_thread(loop) && loop->dispatching_sub_id == sub_id) {
        loop->unsub_waiters++;
        while (loop->dispatching_sub_id == sub_id && !loop->stopping) {
            bk_port_mutex_unlock(loop->lock);
            (void)bk_port_sem_take(loop->unsub_sem, 10U);
            bk_port_mutex_lock(loop->lock, UINT32_MAX);
        }
        loop->unsub_waiters--;
    }
    bk_port_mutex_unlock(loop->lock);
    bk_port_free(removed);
    return BK_OK;
}

bk_err_t bk_of_event_post(bk_event_loop_handle_t loop,
                       int32_t family_id,
                       int32_t event_id,
                       const void *payload,
                       size_t payload_len,
                       uint32_t timeout_ms)
{
    if (loop == NULL) {
        return BK_ERR_INVALID_ARG;
    }
    if (payload_len > 0 && payload == NULL) {
        return BK_ERR_INVALID_ARG;
    }
    if (payload_len > BK_EVENT_MAX_PAYLOAD_SIZE) {
        return BK_ERR_PAYLOAD_TOO_LARGE;
    }

    uint64_t deadline = bk_port_get_time_ms() + timeout_ms;
    bool waited = false;
    for (;;) {
        bk_port_mutex_lock(loop->lock, UINT32_MAX);
        if (loop->stopping) {
            bk_port_mutex_unlock(loop->lock);
            if (waited) {
                (void)bk_port_sem_give(loop->space_sem);
            }
            return BK_ERR_INVALID_STATE;
        }
        if (loop->count < loop->capacity) {
            bk_event_slot_t *slot = &loop->ring[loop->tail];
            slot->family_id = family_id;
            slot->event_id = event_id;
            slot->payload_len = payload_len;
            slot->timestamp_ms = bk_port_get_time_ms();
            if (payload_len > 0) {
                memcpy(slot->payload, payload, payload_len);
            }
            loop->tail = (loop->tail + 1U) % loop->capacity;
            loop->count += 1U;
            bool more_space = (loop->count < loop->capacity);
            bk_port_mutex_unlock(loop->lock);
            if (waited && more_space) {
                (void)bk_port_sem_give(loop->space_sem);
            }
            (void)bk_port_sem_give(loop->work_sem);
            return BK_OK;
        }
        bk_port_mutex_unlock(loop->lock);

        uint64_t now = bk_port_get_time_ms();
        if (timeout_ms == 0U || now >= deadline) {
            return BK_ERR_QUEUE_FULL;
        }
        bk_port_mutex_lock(loop->lock, UINT32_MAX);
        if (loop->stopping) {
            bk_port_mutex_unlock(loop->lock);
            return BK_ERR_INVALID_STATE;
        }
        loop->active_waiters++;
        bk_port_mutex_unlock(loop->lock);

        uint64_t rem = deadline - now;
        (void)bk_port_sem_take(loop->space_sem, rem > (uint64_t)UINT32_MAX ? UINT32_MAX : (uint32_t)rem);

        bk_port_mutex_lock(loop->lock, UINT32_MAX);
        loop->active_waiters--;
        bk_port_mutex_unlock(loop->lock);
        waited = true;
    }
}

bk_err_t bk_event_loop_flush(bk_event_loop_handle_t loop, uint32_t timeout_ms)
{
    if (loop == NULL) {
        return BK_ERR_INVALID_ARG;
    }
    uint64_t deadline = bk_port_get_time_ms() + timeout_ms;
    bool waited = false;
    for (;;) {
        bk_port_mutex_lock(loop->lock, UINT32_MAX);
        if (loop->stopping) {
            bk_port_mutex_unlock(loop->lock);
            if (waited) {
                (void)bk_port_sem_give(loop->idle_sem);
            }
            return BK_ERR_INVALID_STATE;
        }
        if (loop->busy_dispatching && is_worker_thread(loop)) {
            bk_port_mutex_unlock(loop->lock);
            return BK_ERR_INVALID_STATE;
        }
        bool empty = (loop->count == 0 && !loop->busy_dispatching);
        if (empty) {
            bk_port_mutex_unlock(loop->lock);
            if (waited) {
                (void)bk_port_sem_give(loop->idle_sem);
            }
            return BK_OK;
        }
        uint64_t now = bk_port_get_time_ms();
        if (now >= deadline) {
            bk_port_mutex_unlock(loop->lock);
            return BK_ERR_TIMEOUT;
        }
        loop->active_waiters++;
        bk_port_mutex_unlock(loop->lock);

        uint64_t rem = deadline - now;
        uint32_t wait_ms = rem > (uint64_t)UINT32_MAX ? UINT32_MAX : (uint32_t)rem;
        (void)bk_port_sem_take(loop->idle_sem, wait_ms);

        bk_port_mutex_lock(loop->lock, UINT32_MAX);
        loop->active_waiters--;
        bk_port_mutex_unlock(loop->lock);
        waited = true;
    }
}
