/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "bk_carplay_video_queue.h"

#include <string.h>

#include "bk_port_mem.h"
#include "bk_port_os.h"

#define CP_VQ_LOCK_TIMEOUT_MS 5000U

struct bk_cp_video_queue {
    bk_port_mutex_t lock;
    bk_cp_video_au_t *slots;
    uint16_t cap_frames;
    size_t cap_bytes;
    uint16_t head;
    uint16_t tail;
    uint16_t count;
    size_t queued_bytes;
    bool waiting_idr;
    uint32_t pushed;
    uint32_t popped;
    uint32_t dropped_overflow;
    uint32_t dropped_wait_idr;
};

static void reset_locked(bk_cp_video_queue_t *q, bool wait_for_idr)
{
    while (q->count > 0U) {
        bk_port_free(q->slots[q->head].data);
        memset(&q->slots[q->head], 0, sizeof(q->slots[q->head]));
        q->head = (uint16_t)((q->head + 1U) % q->cap_frames);
        q->count--;
    }
    q->head = 0;
    q->tail = 0;
    q->queued_bytes = 0;
    q->waiting_idr = wait_for_idr;
}

bk_cp_video_queue_t *bk_cp_video_queue_create(uint16_t max_frames, size_t max_bytes)
{
    if (max_frames == 0U || max_bytes == 0U) {
        return NULL;
    }
    bk_cp_video_queue_t *q = (bk_cp_video_queue_t *)bk_port_calloc(1U, sizeof(*q), BK_MEM_CAP_DEFAULT, "cp_vq");
    if (q == NULL) {
        return NULL;
    }
    q->slots = (bk_cp_video_au_t *)bk_port_calloc(max_frames, sizeof(bk_cp_video_au_t), BK_MEM_CAP_DEFAULT, "cp_vq_slots");
    if (q->slots == NULL) {
        bk_port_free(q);
        return NULL;
    }
    if (bk_port_mutex_create(false, &q->lock) != BK_OK) {
        bk_port_free(q->slots);
        bk_port_free(q);
        return NULL;
    }
    q->cap_frames = max_frames;
    q->cap_bytes = max_bytes;
    q->waiting_idr = true;
    return q;
}

void bk_cp_video_queue_reset(bk_cp_video_queue_t *q, bool wait_for_idr)
{
    if (q == NULL) {
        return;
    }
    if (bk_port_mutex_lock(q->lock, CP_VQ_LOCK_TIMEOUT_MS) != BK_OK) {
        return;
    }
    reset_locked(q, wait_for_idr);
    (void)bk_port_mutex_unlock(q->lock);
}

void bk_cp_video_queue_destroy(bk_cp_video_queue_t *q)
{
    if (q == NULL) {
        return;
    }
    if (bk_port_mutex_lock(q->lock, UINT32_MAX) == BK_OK) {
        reset_locked(q, false);
        (void)bk_port_mutex_unlock(q->lock);
    }
    bk_port_mutex_destroy(q->lock);
    bk_port_free(q->slots);
    bk_port_free(q);
}

bool bk_cp_video_queue_push(bk_cp_video_queue_t *q,
                            const uint8_t *data,
                            size_t len,
                            uint64_t pts_us,
                            bool is_idr)
{
    if (q == NULL || data == NULL || len == 0U) {
        return false;
    }

    if (bk_port_mutex_lock(q->lock, CP_VQ_LOCK_TIMEOUT_MS) != BK_OK) {
        return false;
    }

    if (q->waiting_idr) {
        if (!is_idr) {
            q->dropped_wait_idr++;
            (void)bk_port_mutex_unlock(q->lock);
            return false;
        }
        q->waiting_idr = false;
    }

    /* Full-AU drop policy on congestion (overflow-safe comparison). */
    if (q->count >= q->cap_frames || len > q->cap_bytes || q->queued_bytes > q->cap_bytes - len) {
        q->dropped_overflow++;
        if (is_idr && len <= q->cap_bytes) {
            reset_locked(q, false);
        } else {
            q->waiting_idr = true;
            (void)bk_port_mutex_unlock(q->lock);
            return false;
        }
    }

    /* Allocate AU payloads from PSRAM coded slab (+128B zeroed tail safety pad
     * for VPU bitstream DMA over-read; slot->len stays exact payload length). */
    uint8_t *copy = (uint8_t *)bk_port_malloc(len + 128U, BK_MEM_CAP_PSRAM_SLAB_CODED, "cp_au");
    if (copy == NULL) {
        q->dropped_overflow++;
        q->waiting_idr = true;
        (void)bk_port_mutex_unlock(q->lock);
        return false;
    }
    memcpy(copy, data, len);
    memset(copy + len, 0, 128U);

    q->slots[q->tail].data = copy;
    q->slots[q->tail].len = len;
    q->slots[q->tail].pts_us = pts_us;
    q->slots[q->tail].is_idr = is_idr;
    q->tail = (uint16_t)((q->tail + 1U) % q->cap_frames);
    q->count++;
    q->queued_bytes += len;
    q->pushed++;

    (void)bk_port_mutex_unlock(q->lock);
    return true;
}

bool bk_cp_video_queue_pop(bk_cp_video_queue_t *q,
                           uint8_t *out_buf,
                           size_t out_cap,
                           size_t *out_len,
                           uint64_t *out_pts_us,
                           bool *out_is_idr)
{
    if (q == NULL || out_buf == NULL || out_len == NULL) {
        return false;
    }

    if (bk_port_mutex_lock(q->lock, CP_VQ_LOCK_TIMEOUT_MS) != BK_OK) {
        return false;
    }
    if (q->count == 0U) {
        (void)bk_port_mutex_unlock(q->lock);
        return false;
    }

    bk_cp_video_au_t *slot = &q->slots[q->head];
    if (slot->len > out_cap) {
        /* Drop oversized head AU instead of permanently deadlocking the queue; resync on next IDR. */
        q->queued_bytes -= slot->len;
        bk_port_free(slot->data);
        memset(slot, 0, sizeof(*slot));
        q->head = (uint16_t)((q->head + 1U) % q->cap_frames);
        q->count--;
        q->dropped_overflow++;
        q->waiting_idr = true;
        (void)bk_port_mutex_unlock(q->lock);
        return false;
    }

    memcpy(out_buf, slot->data, slot->len);
    *out_len = slot->len;
    if (out_pts_us != NULL) {
        *out_pts_us = slot->pts_us;
    }
    if (out_is_idr != NULL) {
        *out_is_idr = slot->is_idr;
    }

    q->queued_bytes -= slot->len;
    bk_port_free(slot->data);
    memset(slot, 0, sizeof(*slot));
    q->head = (uint16_t)((q->head + 1U) % q->cap_frames);
    q->count--;
    q->popped++;

    (void)bk_port_mutex_unlock(q->lock);
    return true;
}

bool bk_cp_video_queue_pop_owned(bk_cp_video_queue_t *q,
                                 uint8_t **out_buf,
                                 size_t *out_len,
                                 uint64_t *out_pts_us,
                                 bool *out_is_idr)
{
    if (q == NULL || out_buf == NULL || out_len == NULL) {
        return false;
    }

    if (bk_port_mutex_lock(q->lock, CP_VQ_LOCK_TIMEOUT_MS) != BK_OK) {
        return false;
    }
    if (q->count == 0U) {
        (void)bk_port_mutex_unlock(q->lock);
        return false;
    }

    bk_cp_video_au_t *slot = &q->slots[q->head];
    *out_buf = slot->data;
    *out_len = slot->len;
    if (out_pts_us != NULL) {
        *out_pts_us = slot->pts_us;
    }
    if (out_is_idr != NULL) {
        *out_is_idr = slot->is_idr;
    }

    q->queued_bytes -= slot->len;
    memset(slot, 0, sizeof(*slot));
    q->head = (uint16_t)((q->head + 1U) % q->cap_frames);
    q->count--;
    q->popped++;

    (void)bk_port_mutex_unlock(q->lock);
    return true;
}

void bk_cp_video_queue_free_owned(uint8_t *buf)
{
    if (buf != NULL) {
        bk_port_free(buf);
    }
}

void bk_cp_video_queue_get_stats(const bk_cp_video_queue_t *q, bk_cp_video_queue_stats_t *out)
{
    if (out == NULL) {
        return;
    }
    memset(out, 0, sizeof(*out));
    if (q == NULL) {
        return;
    }
    if (bk_port_mutex_lock(q->lock, CP_VQ_LOCK_TIMEOUT_MS) != BK_OK) {
        return;
    }
    out->pushed = q->pushed;
    out->popped = q->popped;
    out->dropped_overflow = q->dropped_overflow;
    out->dropped_wait_idr = q->dropped_wait_idr;
    out->queued_bytes = q->queued_bytes;
    out->queued_frames = q->count;
    out->waiting_idr = q->waiting_idr;
    (void)bk_port_mutex_unlock(q->lock);
}
