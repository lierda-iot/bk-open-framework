/* SPDX-License-Identifier: Apache-2.0 */
#ifndef KEY_MATE_AUDIO_SYNC_H
#define KEY_MATE_AUDIO_SYNC_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define KEY_MATE_SAMPLE_RATE_HZ         16000U
#define KEY_MATE_SAMPLES_PER_MS         16U
#define KEY_MATE_MIN_PKT_SAMPLES        15U
#define KEY_MATE_NOM_PKT_SAMPLES        16U
#define KEY_MATE_MAX_PKT_SAMPLES        17U
#define KEY_MATE_MAX_PKT_BYTES          (KEY_MATE_MAX_PKT_SAMPLES * sizeof(int16_t))
/* Endpoint wMaxPacketSize >= 34 B (17 samples) and 4-byte aligned. */
#define KEY_MATE_UAC_ISO_EP_MPS         36U

/* 2048 samples = 128 ms @ 16 kHz (power-of-2 for lock-free SPSC masking). */
#define KEY_MATE_RING_CAPACITY_SAMPLES  2048U
#define KEY_MATE_RING_MASK              (KEY_MATE_RING_CAPACITY_SAMPLES - 1U)

/* Deadband wider than a 20 ms (320-sample) capture burst prevents chatter. */
#define KEY_MATE_WATERMARK_PRIME        320U
#define KEY_MATE_WATERMARK_LOW          256U
#define KEY_MATE_WATERMARK_HIGH         768U

typedef struct {
    uint32_t frames_tx;
    uint32_t frames_15;
    uint32_t frames_16;
    uint32_t frames_17;
    uint32_t underruns;
    uint32_t overruns;
    uint32_t muted_frames;
    uint32_t level_min;
    uint32_t level_max;
    uint16_t last_peak_abs;
} key_mate_audio_stats_t;

typedef struct {
    int16_t  samples[KEY_MATE_RING_CAPACITY_SAMPLES];
    uint32_t write_idx;
    uint32_t read_idx;
    bool     primed;
    uint32_t tone_phase;
    key_mate_audio_stats_t stats;
} key_mate_audio_sync_t;

void key_mate_audio_sync_init(key_mate_audio_sync_t *ctx);
void key_mate_audio_sync_reset(key_mate_audio_sync_t *ctx);

/* Consumer-safe flush (safe to call from USB ISR while producer thread is pushing):
 * discards stale backlog by advancing read_idx to current write_idx and re-arming prime. */
void key_mate_audio_sync_flush_consumer(key_mate_audio_sync_t *ctx);

/* Producer (audio capture thread): push mono 16-bit PCM samples.
 * Returns number of samples accepted; any overflow drops newest excess and increments stats.overruns. */
size_t key_mate_audio_sync_push(key_mate_audio_sync_t *ctx,
                                const int16_t *pcm,
                                size_t sample_count);

/* Current buffered sample count (safe to read from either side). */
uint32_t key_mate_audio_sync_level(const key_mate_audio_sync_t *ctx);

/* Consumer (1 ms USB ISO IN callback): pop 15/16/17 samples (30/32/34 bytes)
 * based on watermark feedback. When muted=true, still drains samples to keep
 * clock tracking stable while filling out_pcm with zeros.
 * Returns number of bytes written to out_pcm (30, 32, or 34). */
uint32_t key_mate_audio_sync_pop_iso_packet(key_mate_audio_sync_t *ctx,
                                            int16_t *out_pcm,
                                            bool muted);

/* Pure-C 800 Hz sine wave generator (phase-continuous across 1 ms packets) for Phase 1 bring-up.
 * When muted=true, advances phase and outputs silence. Returns bytes written (32). */
uint32_t key_mate_audio_sync_fill_test_tone(key_mate_audio_sync_t *ctx,
                                            int16_t *out_pcm,
                                            bool muted);

void key_mate_audio_sync_get_stats(const key_mate_audio_sync_t *ctx,
                                   key_mate_audio_stats_t *out_stats);

#ifdef __cplusplus
}
#endif

#endif /* KEY_MATE_AUDIO_SYNC_H */
