/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "bk_carplay_pcm.h"

#include <string.h>

bool bk_cp_pcm_ring_init(bk_cp_pcm_ring_t *ring, uint8_t *storage, size_t capacity)
{
    if (ring == NULL || storage == NULL || capacity == 0U) {
        return false;
    }
    memset(ring, 0, sizeof(*ring));
    ring->buf = storage;
    ring->capacity = capacity;
    return true;
}

void bk_cp_pcm_ring_reset(bk_cp_pcm_ring_t *ring)
{
    if (ring == NULL) {
        return;
    }
    ring->head = 0;
    ring->tail = 0;
    ring->used = 0;
}

size_t bk_cp_pcm_ring_write(bk_cp_pcm_ring_t *ring, const uint8_t *src, size_t len)
{
    if (ring == NULL || ring->buf == NULL || src == NULL || len == 0U) {
        return 0;
    }
    size_t free_space = ring->capacity - ring->used;
    size_t to_write = (len <= free_space) ? len : free_space;
    if (to_write < len) {
        ring->overflows++;
    }

    size_t first = ring->capacity - ring->tail;
    if (first > to_write) {
        first = to_write;
    }
    if (first > 0U) {
        memcpy(ring->buf + ring->tail, src, first);
    }
    size_t second = to_write - first;
    if (second > 0U) {
        memcpy(ring->buf, src + first, second);
    }
    ring->tail = (ring->tail + to_write) % ring->capacity;
    ring->used += to_write;
    return to_write;
}

size_t bk_cp_pcm_ring_read_or_silence(bk_cp_pcm_ring_t *ring, uint8_t *dst, size_t len)
{
    if (dst == NULL || len == 0U) {
        return 0;
    }
    if (ring == NULL || ring->buf == NULL) {
        memset(dst, 0, len);
        return 0;
    }

    size_t to_read = (len <= ring->used) ? len : ring->used;
    size_t first = ring->capacity - ring->head;
    if (first > to_read) {
        first = to_read;
    }
    if (first > 0U) {
        memcpy(dst, ring->buf + ring->head, first);
    }
    size_t second = to_read - first;
    if (second > 0U) {
        memcpy(dst + first, ring->buf, second);
    }
    ring->head = (ring->head + to_read) % ring->capacity;
    ring->used -= to_read;

    if (to_read < len) {
        memset(dst + to_read, 0, len - to_read);
        ring->underruns++;
    }
    return to_read;
}

size_t bk_cp_pcm_ring_available(const bk_cp_pcm_ring_t *ring)
{
    return (ring != NULL) ? ring->used : 0U;
}

void bk_cp_pcm_mix_s16(int16_t *out,
                       const int16_t *music,
                       const int16_t *nav,
                       size_t sample_count,
                       uint16_t music_gain_q8)
{
    if (out == NULL) {
        return;
    }
    for (size_t i = 0; i < sample_count; ++i) {
        int32_t m = (music != NULL) ? (((int32_t)music[i] * (int32_t)music_gain_q8) >> 8) : 0;
        int32_t n = (nav != NULL) ? (int32_t)nav[i] : 0;
        int32_t sum = m + n;
        if (sum > 32767) {
            sum = 32767;
        } else if (sum < -32768) {
            sum = -32768;
        }
        out[i] = (int16_t)sum;
    }
}
