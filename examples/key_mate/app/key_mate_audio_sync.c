/* SPDX-License-Identifier: Apache-2.0 */
#include "key_mate_audio_sync.h"

#include <string.h>

/* 20-point 800 Hz sine LUT at 16 kHz (20 samples/cycle, ~-12 dBFS). */
static const int16_t k_sine_800hz_16k[20] = {
       0,  1854,  3526,  4854,  5706,  6000,  5706,  4854,  3526,  1854,
       0, -1854, -3526, -4854, -5706, -6000, -5706, -4854, -3526, -1854,
};

static inline uint32_t atomic_load_u32(const uint32_t *ptr)
{
    return __atomic_load_n(ptr, __ATOMIC_ACQUIRE);
}

static inline void atomic_store_u32(uint32_t *ptr, uint32_t val)
{
    __atomic_store_n(ptr, val, __ATOMIC_RELEASE);
}

void key_mate_audio_sync_init(key_mate_audio_sync_t *ctx)
{
    if (ctx == NULL) {
        return;
    }
    memset(ctx, 0, sizeof(*ctx));
    ctx->stats.level_min = KEY_MATE_RING_CAPACITY_SAMPLES;
}

void key_mate_audio_sync_reset(key_mate_audio_sync_t *ctx)
{
    if (ctx == NULL) {
        return;
    }
    atomic_store_u32(&ctx->write_idx, 0U);
    atomic_store_u32(&ctx->read_idx, 0U);
    ctx->primed = false;
    ctx->tone_phase = 0U;
    memset(&ctx->stats, 0, sizeof(ctx->stats));
    ctx->stats.level_min = KEY_MATE_RING_CAPACITY_SAMPLES;
}

void key_mate_audio_sync_flush_consumer(key_mate_audio_sync_t *ctx)
{
    if (ctx == NULL) {
        return;
    }
    uint32_t w = atomic_load_u32(&ctx->write_idx);
    atomic_store_u32(&ctx->read_idx, w);
    ctx->primed = false;
}

uint32_t key_mate_audio_sync_level(const key_mate_audio_sync_t *ctx)
{
    if (ctx == NULL) {
        return 0U;
    }
    uint32_t w = atomic_load_u32(&ctx->write_idx);
    uint32_t r = atomic_load_u32(&ctx->read_idx);
    return w - r;
}

size_t key_mate_audio_sync_push(key_mate_audio_sync_t *ctx,
                                const int16_t *pcm,
                                size_t sample_count)
{
    if (ctx == NULL || pcm == NULL || sample_count == 0U) {
        return 0U;
    }

    uint32_t w = atomic_load_u32(&ctx->write_idx);
    uint32_t r = atomic_load_u32(&ctx->read_idx);
    uint32_t used = w - r;
    uint32_t free_space = (used <= KEY_MATE_RING_CAPACITY_SAMPLES)
                              ? (KEY_MATE_RING_CAPACITY_SAMPLES - used)
                              : 0U;

    size_t to_write = sample_count;
    if (to_write > free_space) {
        ctx->stats.overruns++;
        to_write = free_space;
    }

    uint16_t peak = 0U;
    for (size_t i = 0; i < to_write; ++i) {
        int16_t s = pcm[i];
        ctx->samples[(w + (uint32_t)i) & KEY_MATE_RING_MASK] = s;
        uint32_t abs_s = (s < 0) ? (uint32_t)(-(int32_t)s) : (uint32_t)s;
        if (abs_s > peak) {
            peak = (uint16_t)abs_s;
        }
    }

    atomic_store_u32(&ctx->write_idx, w + (uint32_t)to_write);
    ctx->stats.last_peak_abs = peak;
    return to_write;
}

uint32_t key_mate_audio_sync_pop_iso_packet(key_mate_audio_sync_t *ctx,
                                            int16_t *out_pcm,
                                            bool muted)
{
    if (ctx == NULL || out_pcm == NULL) {
        return 0U;
    }

    uint32_t w = atomic_load_u32(&ctx->write_idx);
    uint32_t r = atomic_load_u32(&ctx->read_idx);
    uint32_t avail = w - r;

    if (!ctx->primed) {
        if (avail < KEY_MATE_WATERMARK_PRIME) {
            memset(out_pcm, 0, KEY_MATE_NOM_PKT_SAMPLES * sizeof(int16_t));
            ctx->stats.frames_tx++;
            ctx->stats.frames_16++;
            if (muted) {
                ctx->stats.muted_frames++;
            }
            return KEY_MATE_NOM_PKT_SAMPLES * (uint32_t)sizeof(int16_t);
        }
        ctx->primed = true;
    }

    if (avail < ctx->stats.level_min) {
        ctx->stats.level_min = avail;
    }
    if (avail > ctx->stats.level_max) {
        ctx->stats.level_max = avail;
    }

    uint32_t take = KEY_MATE_NOM_PKT_SAMPLES;
    if (avail < KEY_MATE_MIN_PKT_SAMPLES) {
        ctx->stats.underruns++;
        ctx->primed = false;
        memset(out_pcm, 0, KEY_MATE_NOM_PKT_SAMPLES * sizeof(int16_t));
        ctx->stats.frames_tx++;
        ctx->stats.frames_16++;
        if (muted) {
            ctx->stats.muted_frames++;
        }
        return KEY_MATE_NOM_PKT_SAMPLES * (uint32_t)sizeof(int16_t);
    } else if (avail < KEY_MATE_WATERMARK_LOW) {
        take = KEY_MATE_MIN_PKT_SAMPLES;
        ctx->stats.frames_15++;
    } else if (avail > KEY_MATE_WATERMARK_HIGH) {
        take = KEY_MATE_MAX_PKT_SAMPLES;
        ctx->stats.frames_17++;
    } else {
        take = KEY_MATE_NOM_PKT_SAMPLES;
        ctx->stats.frames_16++;
    }

    if (muted) {
        memset(out_pcm, 0, take * sizeof(int16_t));
        ctx->stats.muted_frames++;
    } else {
        for (uint32_t i = 0; i < take; ++i) {
            out_pcm[i] = ctx->samples[(r + i) & KEY_MATE_RING_MASK];
        }
    }

    atomic_store_u32(&ctx->read_idx, r + take);
    ctx->stats.frames_tx++;
    return take * (uint32_t)sizeof(int16_t);
}

uint32_t key_mate_audio_sync_fill_test_tone(key_mate_audio_sync_t *ctx,
                                            int16_t *out_pcm,
                                            bool muted)
{
    if (ctx == NULL || out_pcm == NULL) {
        return 0U;
    }

    uint32_t phase = ctx->tone_phase;
    if (muted) {
        memset(out_pcm, 0, KEY_MATE_NOM_PKT_SAMPLES * sizeof(int16_t));
        phase = (phase + KEY_MATE_NOM_PKT_SAMPLES) % 20U;
        ctx->stats.muted_frames++;
        ctx->stats.last_peak_abs = 0U;
    } else {
        for (uint32_t i = 0; i < KEY_MATE_NOM_PKT_SAMPLES; ++i) {
            out_pcm[i] = k_sine_800hz_16k[phase];
            phase++;
            if (phase >= 20U) {
                phase = 0U;
            }
        }
        ctx->stats.last_peak_abs = 6000U;
    }

    ctx->tone_phase = phase;
    ctx->stats.frames_tx++;
    ctx->stats.frames_16++;
    return KEY_MATE_NOM_PKT_SAMPLES * (uint32_t)sizeof(int16_t);
}

void key_mate_audio_sync_get_stats(const key_mate_audio_sync_t *ctx,
                                   key_mate_audio_stats_t *out_stats)
{
    if (ctx == NULL || out_stats == NULL) {
        return;
    }
    *out_stats = ctx->stats;
}
