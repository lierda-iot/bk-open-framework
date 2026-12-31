/* SPDX-License-Identifier: Apache-2.0 */
#include "video_push_player.h"

#include <common/bk_include.h>
#include <components/avdk_utils/avdk_error.h>
#include <components/bk_audio/audio_pipeline/audio_pipeline.h>
#include <components/bk_audio/audio_streams/onboard_speaker_stream_v2.h>
#include <components/bk_audio/audio_streams/raw_stream.h>
#include <components/bk_frame_buffer.h>
#include <components/bk_video_player/audio_decoder/bk_video_player_aac_decoder.h>
#include <components/bk_video_player/bk_video_player_engine.h>
#include <components/bk_video_player/bk_video_player_types.h>
#include <components/bk_video_player/container_parser/bk_video_player_mp4_parser.h>
#include <components/bk_video_player/video_decoder/bk_video_player_hw_h264_decoder.h>
#include <components/log.h>
#include <os/mem.h>
#include <os/os.h>

#include "bk_http_vfs.h"
#include "bk_port_os.h"

#include <stdio.h>
#include <string.h>

#if defined(__has_include)
#if __has_include("board_pins.h")
#include "board_pins.h"
#endif
#endif

#ifndef BOARD_AUDIO_PA_GPIO
#define BOARD_AUDIO_PA_GPIO        20
#endif
#ifndef BOARD_AUDIO_PA_ACTIVE_HIGH
#define BOARD_AUDIO_PA_ACTIVE_HIGH 1
#endif

#define TAG "vp_online"
#define LOGI(...) BK_LOGI(TAG, ##__VA_ARGS__)
#define LOGW(...) BK_LOGW(TAG, ##__VA_ARGS__)
#define LOGE(...) BK_LOGE(TAG, ##__VA_ARGS__)

#define VP_SLAB_ALIGN              64U
#define VP_PKT_PAD_BYTES           2048U
#define VP_FRAME_PAD_BYTES         128U
#define VP_DEFAULT_VOLUME          40U
#define VP_YUV_POOL_SLOTS          4U

/* shortcut: 绕过预编译 libvcdec.a (vcdec_hal_h264.c) 在 H.264 Stream Mode 下误写
 * HWIF_ALPHA_OFFSET/HWIF_BETA_OFFSET 到 swreg5[9:0] 导致踩坏 bit0 (HWIF_FIELDPIC_FLAG_E)
 * 的 Bug，待原厂更新 libvcdec.a 修复后移除该 --wrap 钩子。 */
extern void __real_vcdec_hal_update_regs(const uint32_t *regs);
static volatile uint32_t s_vcdec_swreg5_fix_cnt = 0U;

void __wrap_vcdec_hal_update_regs(const uint32_t *regs)
{
    if (regs != NULL) {
        uint32_t swreg3 = regs[3];
        /* H.264 Stream Mode: HWIF_DEC_MODE (bits 31:28) == 0 && HWIF_RLC_MODE_E (bit 27) == 0 */
        if ((swreg3 & 0xF8000000U) == 0U && (regs[5] & 0x03FFU) != 0U) {
            ((uint32_t *)regs)[5] &= ~0x03FFU;
            s_vcdec_swreg5_fix_cnt++;
        }
    }
    __real_vcdec_hal_update_regs(regs);
}

typedef struct {
    audio_pipeline_handle_t pipeline;
    audio_element_handle_t raw_stream;
    audio_element_handle_t spk_stream;
    uint32_t sample_rate;
    uint32_t channels;
    uint8_t volume;
    bool started;
    bool stopping;
    uint32_t active_writes;
} vp_audio_out_t;

typedef struct {
    void *ptr;
    uint32_t cap;
    bool in_use;
} vp_yuv_slot_t;

static struct {
    vp_player_cfg_t cfg;
    bk_port_mutex_t lock;
    bk_port_mutex_t audio_lock;
    bk_port_mutex_t yuv_lock;
    bk_video_player_engine_handle_t engine;
    vp_audio_out_t audio;
    vp_yuv_slot_t yuv_pool[VP_YUV_POOL_SLOTS];
    bk_push_status_t status;
    uint32_t video_frames;
    uint32_t audio_packets;
    bool engine_opened;
    bool playing;
    bool paused;
    volatile bool finished_flag;
} s_vp;

static inline uint32_t align_up_64(uint32_t n)
{
    return (n + VP_SLAB_ALIGN - 1U) & ~(VP_SLAB_ALIGN - 1U);
}

static float vol_to_dig_gain_db(uint8_t vol)
{
    if (vol == 0U) {
        return -60.0f;
    }
    if (vol > 100U) {
        vol = 100U;
    }
    /* Map 1..100% -> -42.0 dB .. -6.0 dB (default 40% -> -27.6 dB, gentle desk volume) */
    return -42.0f + ((float)vol * 36.0f) / 100.0f;
}

static void vp_notify_state_snap(const bk_push_status_t *snap)
{
    if (snap != NULL && s_vp.cfg.on_state != NULL) {
        s_vp.cfg.on_state(snap, s_vp.cfg.user_ctx);
    }
}

static void vp_yuv_pool_release_idle(void)
{
    if (s_vp.yuv_lock == NULL || bk_port_mutex_lock(s_vp.yuv_lock, 5000U) != BK_OK) {
        return;
    }
    for (uint32_t i = 0U; i < VP_YUV_POOL_SLOTS; i++) {
        if (s_vp.yuv_pool[i].ptr != NULL && !s_vp.yuv_pool[i].in_use) {
            psram_free(s_vp.yuv_pool[i].ptr);
            s_vp.yuv_pool[i].ptr = NULL;
            s_vp.yuv_pool[i].cap = 0U;
        }
    }
    (void)bk_port_mutex_unlock(s_vp.yuv_lock);
}

/* Caller holds s_vp.audio_lock on entry and exit; lock is temporarily released
 * while stopping the pipeline and draining in-flight raw_stream_write() callers
 * so audio_element_deinit() never frees raw_stream while audio_decode is using it. */
static void vp_audio_deinit_locked(void)
{
    s_vp.audio.stopping = true;
    bool was_started = s_vp.audio.started;
    s_vp.audio.started = false;
    audio_pipeline_handle_t pipe = s_vp.audio.pipeline;

    if (pipe != NULL) {
        if (s_vp.audio_lock != NULL) {
            (void)bk_port_mutex_unlock(s_vp.audio_lock);
        }
        if (was_started) {
            (void)audio_pipeline_stop(pipe);
            (void)audio_pipeline_wait_for_stop(pipe);
        }
        (void)audio_pipeline_terminate(pipe);
        if (s_vp.audio_lock != NULL) {
            while (bk_port_mutex_lock(s_vp.audio_lock, 5000U) != BK_OK) {
                bk_port_sleep_ms(2U);
            }
        }
        /* Wait for any in-flight cb_audio_decode_complete() to exit raw_stream_write() */
        uint32_t waited = 0U;
        while (s_vp.audio.active_writes > 0U && waited < 500U) {
            if (s_vp.audio_lock != NULL) {
                (void)bk_port_mutex_unlock(s_vp.audio_lock);
            }
            bk_port_sleep_ms(2U);
            waited += 2U;
            if (s_vp.audio_lock != NULL) {
                while (bk_port_mutex_lock(s_vp.audio_lock, 5000U) != BK_OK) {
                    bk_port_sleep_ms(2U);
                }
            }
        }
        if (s_vp.audio.active_writes > 0U) {
            LOGW("audio deinit: %u writer(s) still active after %ums\r\n",
                 (unsigned)s_vp.audio.active_writes, (unsigned)waited);
        }
        if (s_vp.audio.raw_stream != NULL) {
            (void)audio_pipeline_unregister(pipe, s_vp.audio.raw_stream);
            (void)audio_element_deinit(s_vp.audio.raw_stream);
            s_vp.audio.raw_stream = NULL;
        }
        if (s_vp.audio.spk_stream != NULL) {
            (void)audio_pipeline_unregister(pipe, s_vp.audio.spk_stream);
            (void)audio_element_deinit(s_vp.audio.spk_stream);
            s_vp.audio.spk_stream = NULL;
        }
        (void)audio_pipeline_deinit(pipe);
        s_vp.audio.pipeline = NULL;
    }
    s_vp.audio.stopping = false;
    s_vp.audio.sample_rate = 0U;
    s_vp.audio.channels = 0U;
}

static void vp_audio_deinit(void)
{
    if (s_vp.audio_lock != NULL) {
        if (bk_port_mutex_lock(s_vp.audio_lock, 5000U) != BK_OK) {
            LOGW("vp_audio_deinit: audio_lock timeout\r\n");
            return;
        }
        vp_audio_deinit_locked();
        (void)bk_port_mutex_unlock(s_vp.audio_lock);
    } else {
        vp_audio_deinit_locked();
    }
}

static avdk_err_t vp_audio_reconfigure(uint32_t sample_rate, uint32_t channels, uint32_t bits)
{
    if (sample_rate == 0U || channels == 0U || channels > 2U) {
        return AVDK_ERR_INVAL;
    }
    if (bits == 0U) {
        bits = 16U;
    }

    if (s_vp.audio_lock == NULL || bk_port_mutex_lock(s_vp.audio_lock, 5000U) != BK_OK) {
        return AVDK_ERR_TIMEOUT;
    }
    vp_audio_deinit_locked();

    uint32_t bps = (bits / 8U > 0U) ? (bits / 8U) : 2U;
    uint32_t samples_20ms = (sample_rate * 20U + 999U) / 1000U;
    uint32_t frame_size = samples_20ms * bps * channels;

    audio_pipeline_cfg_t pcfg = DEFAULT_AUDIO_PIPELINE_CONFIG();
    s_vp.audio.pipeline = audio_pipeline_init(&pcfg);
    if (s_vp.audio.pipeline == NULL) {
        (void)bk_port_mutex_unlock(s_vp.audio_lock);
        LOGE("audio_pipeline_init failed\r\n");
        return AVDK_ERR_HWERROR;
    }

    raw_stream_cfg_t rcfg = RAW_STREAM_CFG_DEFAULT();
    rcfg.type = AUDIO_STREAM_WRITER;
    rcfg.output_port_type = PORT_TYPE_RB;
    rcfg.out_block_size = frame_size;
    rcfg.out_block_num = 4;
    s_vp.audio.raw_stream = raw_stream_init(&rcfg);
    if (s_vp.audio.raw_stream == NULL) {
        vp_audio_deinit_locked();
        (void)bk_port_mutex_unlock(s_vp.audio_lock);
        return AVDK_ERR_HWERROR;
    }

    onboard_speaker_stream_cfg_t scfg = ONBOARD_SPEAKER_STREAM_CFG_DEFAULT();
    scfg.chl_num = channels;
    aud_dac_source_t main_src = (sample_rate <= 16000U) ? AUD_DAC_SOURCE_CALL : AUD_DAC_SOURCE_A2DP;
    for (int i = 0; i < AUD_DAC_SOURCE_MAX; i++) {
        scfg.sample_rate[i] = sample_rate;
        scfg.frame_size[i] = frame_size;
    }
    scfg.dac_source_bitmap = (1U << main_src);
    scfg.main_dac_source = main_src;
    scfg.bits = bits;
    scfg.dig_gain = vol_to_dig_gain_db(s_vp.audio.volume);
    scfg.ana_gain = 0;
    scfg.pa_ctrl_en = true;
    scfg.pa_ctrl_gpio = BOARD_AUDIO_PA_GPIO;
    scfg.pa_on_level = BOARD_AUDIO_PA_ACTIVE_HIGH;
    scfg.pa_on_delay = 2;
    scfg.pa_off_delay = 0;
    scfg.multi_in_port_num = 0;
    scfg.multi_out_port_num = 0;

    s_vp.audio.spk_stream = onboard_speaker_stream_init(&scfg);
    if (s_vp.audio.spk_stream == NULL) {
        vp_audio_deinit_locked();
        (void)bk_port_mutex_unlock(s_vp.audio_lock);
        return AVDK_ERR_HWERROR;
    }

    const char *tags[] = {"raw_stream", "onboard_speaker"};
    if (audio_pipeline_register(s_vp.audio.pipeline, s_vp.audio.raw_stream, "raw_stream") != BK_OK ||
        audio_pipeline_register(s_vp.audio.pipeline, s_vp.audio.spk_stream, "onboard_speaker") != BK_OK ||
        audio_pipeline_link(s_vp.audio.pipeline, tags, 2) != BK_OK ||
        audio_pipeline_run(s_vp.audio.pipeline) != BK_OK) {
        LOGE("audio pipeline run failed\r\n");
        vp_audio_deinit_locked();
        (void)bk_port_mutex_unlock(s_vp.audio_lock);
        return AVDK_ERR_HWERROR;
    }

    s_vp.audio.sample_rate = sample_rate;
    s_vp.audio.channels = channels;
    s_vp.audio.started = true;
    uint8_t cur_vol = s_vp.audio.volume;
    (void)bk_port_mutex_unlock(s_vp.audio_lock);
    LOGI("audio ready: %u Hz, %u ch, vol=%u, PA=GPIO%d\r\n",
         (unsigned)sample_rate, (unsigned)channels, (unsigned)cur_vol, BOARD_AUDIO_PA_GPIO);
    return AVDK_ERR_OK;
}

static avdk_err_t cb_audio_alloc(void *ud, video_player_buffer_t *buf)
{
    (void)ud;
    if (buf == NULL || buf->length == 0U) {
        return AVDK_ERR_INVAL;
    }
    buf->data = (uint8_t *)psram_malloc(buf->length + VP_PKT_PAD_BYTES);
    if (buf->data == NULL) {
        buf->length = 0U;
        return AVDK_ERR_NOMEM;
    }
    buf->frame_buffer = NULL;
    return AVDK_ERR_OK;
}

static void cb_audio_free(void *ud, video_player_buffer_t *buf)
{
    (void)ud;
    if (buf == NULL) {
        return;
    }
    if (buf->data != NULL) {
        psram_free(buf->data);
        buf->data = NULL;
    }
    buf->length = 0U;
}

static avdk_err_t cb_video_pkt_alloc(void *ud, video_player_buffer_t *buf)
{
    (void)ud;
    if (buf == NULL || buf->length == 0U) {
        return AVDK_ERR_INVAL;
    }
    uint32_t sz = align_up_64(buf->length + VP_PKT_PAD_BYTES);
    void *p = bk_frame_buffer_malloc(MEM_SLAB_HEAP_CODED, sz);
    if (p == NULL) {
        buf->data = NULL;
        buf->frame_buffer = NULL;
        return AVDK_ERR_NOMEM;
    }
    buf->data = (uint8_t *)p;
    buf->frame_buffer = p;
    return AVDK_ERR_OK;
}

static void cb_video_pkt_free(void *ud, video_player_buffer_t *buf)
{
    (void)ud;
    if (buf == NULL) {
        return;
    }
    if (buf->frame_buffer != NULL) {
        bk_frame_buffer_free(buf->frame_buffer);
        buf->frame_buffer = NULL;
    }
    buf->data = NULL;
    buf->length = 0U;
}

static avdk_err_t cb_video_yuv_alloc(void *ud, video_player_buffer_t *buf)
{
    (void)ud;
    if (buf == NULL || buf->length == 0U) {
        return AVDK_ERR_INVAL;
    }
    /* Zero-copy H264 decoder CPU-copies into out_buffer; keep a small fixed pool
     * in cacheable AP_PSRAM_HEAP to eliminate per-frame malloc/free fragmentation. */
    uint32_t sz = align_up_64(buf->length + VP_FRAME_PAD_BYTES);
    void *p = NULL;
    if (s_vp.yuv_lock != NULL && bk_port_mutex_lock(s_vp.yuv_lock, 1000U) == BK_OK) {
        int reuse_idx = -1;
        int empty_idx = -1;
        int grow_idx = -1;
        for (uint32_t i = 0U; i < VP_YUV_POOL_SLOTS; i++) {
            if (s_vp.yuv_pool[i].in_use) {
                continue;
            }
            if (s_vp.yuv_pool[i].ptr != NULL && s_vp.yuv_pool[i].cap >= sz) {
                reuse_idx = (int)i;
                break;
            }
            if (s_vp.yuv_pool[i].ptr == NULL && empty_idx < 0) {
                empty_idx = (int)i;
            } else if (s_vp.yuv_pool[i].ptr != NULL && grow_idx < 0) {
                grow_idx = (int)i;
            }
        }
        if (reuse_idx >= 0) {
            s_vp.yuv_pool[reuse_idx].in_use = true;
            p = s_vp.yuv_pool[reuse_idx].ptr;
        } else {
            int target = (empty_idx >= 0) ? empty_idx : grow_idx;
            if (target >= 0) {
                void *old_ptr = s_vp.yuv_pool[target].ptr;
                s_vp.yuv_pool[target].ptr = NULL;
                s_vp.yuv_pool[target].cap = 0U;
                s_vp.yuv_pool[target].in_use = true;
                (void)bk_port_mutex_unlock(s_vp.yuv_lock);
                if (old_ptr != NULL) {
                    psram_free(old_ptr);
                }
                p = psram_malloc(sz);
                while (bk_port_mutex_lock(s_vp.yuv_lock, 1000U) != BK_OK) {
                    bk_port_sleep_ms(2U);
                }
                if (p != NULL) {
                    s_vp.yuv_pool[target].ptr = p;
                    s_vp.yuv_pool[target].cap = sz;
                } else {
                    s_vp.yuv_pool[target].in_use = false;
                }
                (void)bk_port_mutex_unlock(s_vp.yuv_lock);
                goto done_alloc;
            }
        }
        (void)bk_port_mutex_unlock(s_vp.yuv_lock);
    }
    if (p == NULL) {
        p = psram_malloc(sz);
    }
done_alloc:
    if (p == NULL) {
        buf->data = NULL;
        buf->frame_buffer = NULL;
        return AVDK_ERR_NOMEM;
    }
    buf->data = (uint8_t *)p;
    buf->frame_buffer = p;
    return AVDK_ERR_OK;
}

static void cb_video_yuv_free(void *ud, video_player_buffer_t *buf)
{
    (void)ud;
    if (buf == NULL) {
        return;
    }
    void *p = (buf->frame_buffer != NULL) ? buf->frame_buffer : (void *)buf->data;
    if (p != NULL) {
        bool returned_to_pool = false;
        if (s_vp.yuv_lock != NULL && bk_port_mutex_lock(s_vp.yuv_lock, 1000U) == BK_OK) {
            for (uint32_t i = 0U; i < VP_YUV_POOL_SLOTS; i++) {
                if (s_vp.yuv_pool[i].ptr == p) {
                    s_vp.yuv_pool[i].in_use = false;
                    returned_to_pool = true;
                    break;
                }
            }
            (void)bk_port_mutex_unlock(s_vp.yuv_lock);
        }
        if (!returned_to_pool) {
            psram_free(p);
        }
    }
    buf->frame_buffer = NULL;
    buf->data = NULL;
    buf->length = 0U;
}

static avdk_err_t cb_audio_output_config(void *ud, const video_player_audio_params_t *params)
{
    (void)ud;
    if (params == NULL) {
        return AVDK_ERR_INVAL;
    }
    return vp_audio_reconfigure(params->sample_rate, params->channels, params->bits_per_sample);
}

static avdk_err_t cb_audio_set_volume(void *ud, uint8_t vol)
{
    (void)ud;
    if (s_vp.audio_lock == NULL || bk_port_mutex_lock(s_vp.audio_lock, 2000U) != BK_OK) {
        return AVDK_ERR_TIMEOUT;
    }
    s_vp.audio.volume = (vol > 100U) ? 100U : vol;
    if (s_vp.audio.spk_stream != NULL && !s_vp.audio.stopping) {
        (void)onboard_speaker_stream_set_digital_gain(s_vp.audio.spk_stream,
                                                      vol_to_dig_gain_db(s_vp.audio.volume));
    }
    (void)bk_port_mutex_unlock(s_vp.audio_lock);
    return AVDK_ERR_OK;
}

static void cb_audio_decode_complete(void *ud,
                                     const video_player_audio_packet_meta_t *meta,
                                     video_player_buffer_t *buf)
{
    (void)ud;
    (void)meta;
    if (buf == NULL || buf->data == NULL || buf->length == 0U) {
        return;
    }
    s_vp.audio_packets++;
    audio_element_handle_t raw = NULL;
    if (s_vp.audio_lock != NULL && bk_port_mutex_lock(s_vp.audio_lock, 200U) == BK_OK) {
        if (s_vp.audio.started && !s_vp.audio.stopping && s_vp.audio.raw_stream != NULL) {
            raw = s_vp.audio.raw_stream;
            s_vp.audio.active_writes++;
        }
        (void)bk_port_mutex_unlock(s_vp.audio_lock);
    }
    if (raw != NULL) {
        (void)raw_stream_write(raw, (char *)buf->data, (int)buf->length);
        while (bk_port_mutex_lock(s_vp.audio_lock, 1000U) != BK_OK) {
            bk_port_sleep_ms(2U);
        }
        if (s_vp.audio.active_writes > 0U) {
            s_vp.audio.active_writes--;
        }
        (void)bk_port_mutex_unlock(s_vp.audio_lock);
    }
    /* Engine hands ownership to decode_complete_cb; caller must free */
    cb_audio_free(ud, buf);
}

static void cb_video_decode_complete(void *ud,
                                     const video_player_video_frame_meta_t *meta,
                                     video_player_buffer_t *buf)
{
    (void)ud;
    if (buf == NULL || buf->data == NULL) {
        return;
    }
    s_vp.video_frames++;
    if (s_vp.video_frames == 1U && meta != NULL) {
        LOGI("FIRST VIDEO FRAME: %ux%u pts=%llums\r\n",
             (unsigned)meta->video.width, (unsigned)meta->video.height,
             (unsigned long long)meta->pts_ms);
    }
    if (s_vp.cfg.on_frame != NULL && meta != NULL &&
        meta->video.width > 0U && meta->video.height > 0U) {
        s_vp.cfg.on_frame(buf->data, meta->video.width, meta->video.height,
                          meta->pts_ms, s_vp.cfg.user_ctx);
    }
    /* Engine hands ownership to decode_complete_cb; caller must free */
    cb_video_yuv_free(ud, buf);
}

static void cb_playback_finished(void *ud, const char *file_path)
{
    (void)ud;
    LOGI("playback finished: %s (vframes=%u apkts=%u)\r\n",
         (file_path != NULL) ? file_path : "",
         (unsigned)s_vp.video_frames, (unsigned)s_vp.audio_packets);
    s_vp.finished_flag = true;
}

bk_err_t vp_player_init(const vp_player_cfg_t *cfg)
{
    if (cfg == NULL) {
        return BK_ERR_INVALID_ARG;
    }
    memset(&s_vp, 0, sizeof(s_vp));
    s_vp.cfg = *cfg;
    s_vp.audio.volume = VP_DEFAULT_VOLUME;

    if (bk_port_mutex_create(false, &s_vp.lock) != BK_OK ||
        bk_port_mutex_create(false, &s_vp.audio_lock) != BK_OK ||
        bk_port_mutex_create(false, &s_vp.yuv_lock) != BK_OK) {
        return BK_ERR_NO_MEM;
    }

    if (bk_http_vfs_mount() != BK_OK) {
        LOGE("bk_http_vfs_mount failed\r\n");
        return BK_ERR_IO;
    }

    bk_video_player_config_t pcfg;
    memset(&pcfg, 0, sizeof(pcfg));
    pcfg.video.parser_to_decode_buffer_count = 2;
    pcfg.video.decode_to_output_buffer_count = 2;
    pcfg.audio.parser_to_decode_buffer_count = 2;
    pcfg.audio.decode_to_output_buffer_count = 2;

    pcfg.audio.buffer_alloc_cb = cb_audio_alloc;
    pcfg.audio.buffer_free_cb = cb_audio_free;
    pcfg.audio.decode_complete_cb = cb_audio_decode_complete;
    pcfg.audio.audio_output_config_cb = cb_audio_output_config;
    pcfg.audio.audio_set_volume_cb = cb_audio_set_volume;

    pcfg.video.packet_buffer_alloc_cb = cb_video_pkt_alloc;
    pcfg.video.packet_buffer_free_cb = cb_video_pkt_free;
    pcfg.video.buffer_alloc_cb = cb_video_yuv_alloc;
    pcfg.video.buffer_free_cb = cb_video_yuv_free;
    pcfg.video.decode_complete_cb = cb_video_decode_complete;
    pcfg.video.output_format = PIXEL_FMT_NV12;

    pcfg.playback_finished_cb = cb_playback_finished;

    if (bk_video_player_engine_new(&s_vp.engine, &pcfg) != AVDK_ERR_OK || s_vp.engine == NULL) {
        LOGE("bk_video_player_engine_new failed\r\n");
        return BK_ERR_NO_MEM;
    }

    (void)bk_video_player_engine_register_container_parser(s_vp.engine, bk_video_player_get_mp4_parser_ops());
    (void)bk_video_player_engine_register_video_decoder(
        s_vp.engine, bk_video_player_get_hw_h264_decoder_frame_zerocopy_ops());
    (void)bk_video_player_engine_register_audio_decoder(s_vp.engine, bk_video_player_get_aac_decoder_ops());

    if (bk_video_player_engine_open(s_vp.engine) != AVDK_ERR_OK) {
        LOGE("bk_video_player_engine_open failed\r\n");
        return BK_ERR_IO;
    }
    (void)bk_video_player_engine_set_volume(s_vp.engine, VP_DEFAULT_VOLUME);
    s_vp.engine_opened = true;
    LOGI("video player engine ready (H264 zerocopy + AAC + httpfs)\r\n");
    return BK_OK;
}

static void vp_player_stop_internal(bool notify_ready)
{
    if (!s_vp.engine_opened) {
        return;
    }
    bk_http_vfs_abort_active();

    bool was_playing = false;
    if (bk_port_mutex_lock(s_vp.lock, 5000U) == BK_OK) {
        was_playing = s_vp.playing;
        s_vp.playing = false;
        s_vp.paused = false;
        (void)bk_port_mutex_unlock(s_vp.lock);
    }

    if (was_playing) {
        (void)bk_video_player_engine_stop(s_vp.engine);
    }
    vp_audio_deinit();
    vp_yuv_pool_release_idle();
    bk_http_vfs_clear_stream();
    s_vp.finished_flag = false;

    bk_push_status_t snap;
    bool have_snap = false;
    if (bk_port_mutex_lock(s_vp.lock, 5000U) == BK_OK) {
        s_vp.status.state = BK_PUSH_STATE_READY;
        s_vp.status.pos_ms = 0U;
        s_vp.status.dur_ms = 0U;
        s_vp.status.buf_pct = 0U;
        s_vp.status.err[0] = '\0';
        snap = s_vp.status;
        have_snap = true;
        (void)bk_port_mutex_unlock(s_vp.lock);
    }

    if (notify_ready && have_snap) {
        vp_notify_state_snap(&snap);
    }
}

void vp_player_stop(void)
{
    vp_player_stop_internal(true);
}

bk_err_t vp_player_start_url(uint32_t session, const char *url)
{
    if (!s_vp.engine_opened || url == NULL || url[0] == '\0') {
        return BK_ERR_INVALID_ARG;
    }

    vp_player_stop_internal(false);
    bk_http_vfs_reset_abort();
    uint64_t t_start = bk_port_get_time_ms();

    bk_push_status_t snap;
    if (bk_port_mutex_lock(s_vp.lock, 5000U) != BK_OK) {
        return BK_ERR_TIMEOUT;
    }
    memset(&s_vp.status, 0, sizeof(s_vp.status));
    s_vp.status.session = session;
    s_vp.status.state = BK_PUSH_STATE_RESOLVING;
    snprintf(s_vp.status.title, sizeof(s_vp.status.title), "Resolving...");
    snap = s_vp.status;
    (void)bk_port_mutex_unlock(s_vp.lock);
    vp_notify_state_snap(&snap);

    bk_http_vfs_stream_cfg_t scfg;
    memset(&scfg, 0, sizeof(scfg));
    scfg.block_size = 128U * 1024U;
    scfg.block_count = 24U; /* 3 MB in 10 MB SLAB_CODED: fits long-video moov with fast 128 KB blocks */
    scfg.enable_prefetch = true;

    scfg.url = url;
    if (bk_port_mutex_lock(s_vp.lock, 5000U) == BK_OK) {
        snprintf(s_vp.status.title, sizeof(s_vp.status.title), "%s", url);
        (void)bk_port_mutex_unlock(s_vp.lock);
    }

    if (bk_port_mutex_lock(s_vp.lock, 5000U) == BK_OK) {
        s_vp.status.state = BK_PUSH_STATE_BUFFERING;
        s_vp.status.buf_pct = 20U;
        snap = s_vp.status;
        (void)bk_port_mutex_unlock(s_vp.lock);
        vp_notify_state_snap(&snap);
    }

    uint64_t fsize = 0U;
    bk_err_t serr = bk_http_vfs_set_stream(&scfg, &fsize);
    if (serr != BK_OK) {
        LOGE("bk_http_vfs_set_stream failed err=%d\r\n", (int)serr);
        if (bk_port_mutex_lock(s_vp.lock, 5000U) == BK_OK) {
            s_vp.status.state = BK_PUSH_STATE_ERROR;
            snprintf(s_vp.status.err, sizeof(s_vp.status.err),
                     (serr == BK_ERR_NOT_VERIFIED) ? "LINK_EXPIRED" : "NET_WEAK");
            snap = s_vp.status;
            (void)bk_port_mutex_unlock(s_vp.lock);
            vp_notify_state_snap(&snap);
        }
        return serr;
    }
    LOGI("HTTP stream mounted: %s (%llu bytes, dt=%ums)\r\n", BK_HTTP_VFS_STREAM_PATH,
         (unsigned long long)fsize, (unsigned)(bk_port_get_time_ms() - t_start));

    if (bk_port_mutex_lock(s_vp.lock, 5000U) == BK_OK) {
        s_vp.status.buf_pct = 60U;
        snap = s_vp.status;
        (void)bk_port_mutex_unlock(s_vp.lock);
        vp_notify_state_snap(&snap);
    }

    if (bk_video_player_engine_set_file_path(s_vp.engine, BK_HTTP_VFS_STREAM_PATH) != AVDK_ERR_OK) {
        LOGE("engine set_file_path failed\r\n");
        bk_http_vfs_clear_stream();
        if (bk_port_mutex_lock(s_vp.lock, 5000U) == BK_OK) {
            s_vp.status.state = BK_PUSH_STATE_ERROR;
            snprintf(s_vp.status.err, sizeof(s_vp.status.err), "CODEC_UNSUPPORTED");
            snap = s_vp.status;
            (void)bk_port_mutex_unlock(s_vp.lock);
            vp_notify_state_snap(&snap);
        }
        return BK_ERR_IO;
    }

    /* Probe metadata BEFORE play() so streams above 720p are rejected before the HW
     * decoder allocates a >16 MB DPB and triggers OOM. */
    {
        video_player_media_info_t probe_info;
        memset(&probe_info, 0, sizeof(probe_info));
        if (bk_video_player_engine_get_media_info(s_vp.engine, BK_HTTP_VFS_STREAM_PATH, &probe_info) == AVDK_ERR_OK) {
            if (probe_info.duration_ms > 0U && bk_port_mutex_lock(s_vp.lock, 5000U) == BK_OK) {
                s_vp.status.dur_ms = (uint32_t)probe_info.duration_ms;
                (void)bk_port_mutex_unlock(s_vp.lock);
            }
            if ((uint64_t)probe_info.video.width * (uint64_t)probe_info.video.height > (1280ULL * 720ULL)) {
                LOGE("Unsupported resolution %ux%u (max 720p for 16MB UNCODED DPB)\r\n",
                     (unsigned)probe_info.video.width, (unsigned)probe_info.video.height);
                bk_http_vfs_clear_stream();
                if (bk_port_mutex_lock(s_vp.lock, 5000U) == BK_OK) {
                    s_vp.status.state = BK_PUSH_STATE_ERROR;
                    snprintf(s_vp.status.err, sizeof(s_vp.status.err), "MAX_720P");
                    snap = s_vp.status;
                    (void)bk_port_mutex_unlock(s_vp.lock);
                    vp_notify_state_snap(&snap);
                }
                return BK_ERR_NOT_SUPPORTED;
            }
        }
    }

    s_vp.video_frames = 0U;
    s_vp.audio_packets = 0U;
    s_vp.finished_flag = false;

    if (bk_port_mutex_lock(s_vp.lock, 5000U) != BK_OK) {
        bk_http_vfs_clear_stream();
        return BK_ERR_TIMEOUT;
    }
    s_vp.playing = true;
    s_vp.paused = false;
    (void)bk_port_mutex_unlock(s_vp.lock);

    if (bk_video_player_engine_play(s_vp.engine) != AVDK_ERR_OK) {
        LOGE("engine play failed\r\n");
        if (bk_port_mutex_lock(s_vp.lock, 5000U) == BK_OK) {
            s_vp.playing = false;
            s_vp.paused = false;
            (void)bk_port_mutex_unlock(s_vp.lock);
        } else {
            s_vp.playing = false;
            s_vp.paused = false;
        }
        vp_audio_deinit();
        vp_yuv_pool_release_idle();
        bk_http_vfs_clear_stream();
        if (bk_port_mutex_lock(s_vp.lock, 5000U) == BK_OK) {
            s_vp.status.state = BK_PUSH_STATE_ERROR;
            snprintf(s_vp.status.err, sizeof(s_vp.status.err), "CODEC_UNSUPPORTED");
            snap = s_vp.status;
            (void)bk_port_mutex_unlock(s_vp.lock);
            vp_notify_state_snap(&snap);
        }
        return BK_ERR_IO;
    }

    LOGI("engine play started (total_dt=%ums)\r\n", (unsigned)(bk_port_get_time_ms() - t_start));

    /* Query cached media info (0 I/O) as fallback to fill duration and guard >720p */
    video_player_media_info_t minfo;
    memset(&minfo, 0, sizeof(minfo));
    if (bk_video_player_engine_get_media_info(s_vp.engine, NULL, &minfo) == AVDK_ERR_OK) {
        if ((uint64_t)minfo.video.width * (uint64_t)minfo.video.height > (1280ULL * 720ULL)) {
            LOGE("Unsupported resolution %ux%u (max 720p for 16MB UNCODED DPB)\r\n",
                 (unsigned)minfo.video.width, (unsigned)minfo.video.height);
            (void)bk_video_player_engine_stop(s_vp.engine);
            if (bk_port_mutex_lock(s_vp.lock, 5000U) == BK_OK) {
                s_vp.playing = false;
                s_vp.paused = false;
                (void)bk_port_mutex_unlock(s_vp.lock);
            } else {
                s_vp.playing = false;
                s_vp.paused = false;
            }
            vp_audio_deinit();
            vp_yuv_pool_release_idle();
            bk_http_vfs_clear_stream();
            if (bk_port_mutex_lock(s_vp.lock, 5000U) == BK_OK) {
                s_vp.status.state = BK_PUSH_STATE_ERROR;
                snprintf(s_vp.status.err, sizeof(s_vp.status.err), "MAX_720P");
                snap = s_vp.status;
                (void)bk_port_mutex_unlock(s_vp.lock);
                vp_notify_state_snap(&snap);
            }
            return BK_ERR_NOT_SUPPORTED;
        }
        if (minfo.duration_ms > 0U && bk_port_mutex_lock(s_vp.lock, 5000U) == BK_OK) {
            if (s_vp.status.dur_ms == 0U) {
                s_vp.status.dur_ms = (uint32_t)minfo.duration_ms;
            }
            (void)bk_port_mutex_unlock(s_vp.lock);
        }
    }

    if (bk_port_mutex_lock(s_vp.lock, 5000U) != BK_OK) {
        (void)bk_video_player_engine_stop(s_vp.engine);
        s_vp.playing = false;
        s_vp.paused = false;
        vp_audio_deinit();
        vp_yuv_pool_release_idle();
        bk_http_vfs_clear_stream();
        return BK_ERR_TIMEOUT;
    }
    if (!s_vp.playing || s_vp.status.session != session) {
        (void)bk_port_mutex_unlock(s_vp.lock);
        return BK_ERR_INVALID_STATE;
    }
    s_vp.status.state = BK_PUSH_STATE_PLAYING;
    s_vp.status.buf_pct = 100U;
    s_vp.status.err[0] = '\0';
    snap = s_vp.status;
    (void)bk_port_mutex_unlock(s_vp.lock);
    vp_notify_state_snap(&snap);
    return BK_OK;
}

bk_err_t vp_player_handle_ctl(bk_push_ctl_act_t act, int32_t value)
{
    if (!s_vp.engine_opened) {
        return BK_ERR_INVALID_STATE;
    }
    switch (act) {
    case BK_PUSH_CTL_PAUSE: {
        bool do_pause = false;
        if (bk_port_mutex_lock(s_vp.lock, 2000U) != BK_OK) {
            return BK_ERR_TIMEOUT;
        }
        if (s_vp.playing && !s_vp.paused) {
            s_vp.paused = true;
            do_pause = true;
        }
        (void)bk_port_mutex_unlock(s_vp.lock);
        if (do_pause) {
            (void)bk_video_player_engine_set_pause(s_vp.engine, true);
        }
        return BK_OK;
    }
    case BK_PUSH_CTL_RESUME: {
        bool do_resume = false;
        if (bk_port_mutex_lock(s_vp.lock, 2000U) != BK_OK) {
            return BK_ERR_TIMEOUT;
        }
        if (s_vp.playing && s_vp.paused) {
            s_vp.paused = false;
            do_resume = true;
        }
        (void)bk_port_mutex_unlock(s_vp.lock);
        if (do_resume) {
            (void)bk_video_player_engine_set_pause(s_vp.engine, false);
        }
        return BK_OK;
    }
    case BK_PUSH_CTL_SEEK: {
        bool is_playing = false;
        if (bk_port_mutex_lock(s_vp.lock, 2000U) != BK_OK) {
            return BK_ERR_TIMEOUT;
        }
        is_playing = s_vp.playing;
        (void)bk_port_mutex_unlock(s_vp.lock);
        if (is_playing) {
            uint64_t cur = 0U;
            (void)bk_video_player_engine_get_current_time(s_vp.engine, &cur);
            int64_t target = (int64_t)cur + (int64_t)value;
            if (target < 0) {
                target = 0;
            }
            (void)bk_video_player_engine_seek(s_vp.engine, (uint64_t)target);
        }
        return BK_OK;
    }
    case BK_PUSH_CTL_VOL: {
        if (bk_port_mutex_lock(s_vp.audio_lock, 2000U) != BK_OK) {
            return BK_ERR_TIMEOUT;
        }
        int64_t nv = (int64_t)s_vp.audio.volume + (int64_t)value;
        (void)bk_port_mutex_unlock(s_vp.audio_lock);
        if (nv < 0) {
            nv = 0;
        } else if (nv > 100) {
            nv = 100;
        }
        (void)bk_video_player_engine_set_volume(s_vp.engine, (uint8_t)nv);
        return BK_OK;
    }
    case BK_PUSH_CTL_STOP:
        vp_player_stop();
        return BK_OK;
    default:
        return BK_ERR_INVALID_ARG;
    }
}

void vp_player_tick_status(void)
{
    if (!s_vp.engine_opened) {
        return;
    }
    if (s_vp.finished_flag) {
        bool zero_media = (s_vp.video_frames == 0U && s_vp.audio_packets == 0U);
        vp_player_stop_internal(!zero_media);
        if (zero_media) {
            bk_push_status_t snap;
            if (bk_port_mutex_lock(s_vp.lock, 5000U) == BK_OK) {
                s_vp.status.state = BK_PUSH_STATE_ERROR;
                snprintf(s_vp.status.err, sizeof(s_vp.status.err), "UNSUPPORTED_MP4");
                snap = s_vp.status;
                (void)bk_port_mutex_unlock(s_vp.lock);
                vp_notify_state_snap(&snap);
            }
        }
        return;
    }
    bool is_playing = false;
    if (bk_port_mutex_lock(s_vp.lock, 1000U) == BK_OK) {
        is_playing = s_vp.playing;
        (void)bk_port_mutex_unlock(s_vp.lock);
    }
    if (is_playing) {
        static uint32_t s_log_tick = 0U;
        uint64_t cur_ms = 0U;
        if (bk_video_player_engine_get_current_time(s_vp.engine, &cur_ms) == AVDK_ERR_OK) {
            bk_push_status_t snap;
            if (bk_port_mutex_lock(s_vp.lock, 1000U) == BK_OK) {
                s_vp.status.pos_ms = (uint32_t)cur_ms;
                snap = s_vp.status;
                (void)bk_port_mutex_unlock(s_vp.lock);
                vp_notify_state_snap(&snap);
            }
        }
        if ((++s_log_tick % 5U) == 0U) {
            LOGI("playing: pos=%ums vframes=%u apkts=%u sw5fix=%u sram=%u psram=%u\r\n",
                 (unsigned)s_vp.status.pos_ms, (unsigned)s_vp.video_frames,
                 (unsigned)s_vp.audio_packets,
                 (unsigned)s_vcdec_swreg5_fix_cnt,
                 (unsigned)rtos_get_free_heap_size(),
                 (unsigned)rtos_get_psram_free_heap_size());
        }
    }
}
