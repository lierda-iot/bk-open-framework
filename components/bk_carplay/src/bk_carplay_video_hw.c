/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "bk_carplay_video_hw.h"
#include "bk_port_os.h"

#include <string.h>

#if defined(CONFIG_BK_DECODER) && CONFIG_BK_DECODER && defined(CONFIG_VG_LITE_GPU) && CONFIG_VG_LITE_GPU

#include <components/bk_decode/bk_h264_decode_ctlr.h>
#include <components/bk_display.h>
#include <components/bk_frame_buffer.h>
#include <components/bk_hardware_ram.h>
#include <components/log.h>
#include <driver/hpdma.h>
#include <driver/int.h>
#include <driver/int_types.h>
#include <driver/sys_pm.h>
#include <modules/pm.h>
#include <modules/vcdec/vcdec_common.h>
#include <modules/vcdec/vcdec_fb_if.h>
#include <modules/vcdec/vcdec_h264_api.h>
#include <modules/vg_lite_gpu/vg_lite.h>
#include <os/mem.h>
#include <os/os.h>
#include "gpu_core.h"
#include "sys_driver.h"
#include "soc/reg_base.h"

#if CONFIG_L2_CACHE_ENABLE || CONFIG_DCACHE
#include "cache.h"
#endif

#define VHW_TAG "cp_vhw"
#define VHW_LOGI(...) BK_LOGI(VHW_TAG, ##__VA_ARGS__)
#define VHW_LOGE(...) BK_LOGE(VHW_TAG, ##__VA_ARGS__)

/* Zero-copy H.264 frame pool with immediate display publish for CarPlay's
 * max_num_reorder_frames=0 (b=0) stream: retains full reconstructed vcdec DPB
 * (High Profile / 4-ref / MMCO, zero output copy) while bypassing libvcdec's
 * 5-frame POC reorder delay (~180-200ms). */
#define VHW_POOL_MAX_SLOTS       21U
#define VHW_POOL_DISP_DEPTH      2U
#define VHW_POOL_ALIGN           64U
#define VHW_POOL_SYNC_BYTES      32U
#define VHW_POOL_ACQ_TMO_MS      200U
#define VHW_PEEK_MAX_SCAN        2048U
/* DEC_HV_SAMPLE compressed BGRA8888 is 2.08MB for 1088x1920; 3 buffers (6.26MB) fit in 12.6MB CODED PSRAM. */
#define VHW_FB_COUNT             3U
#define VHW_FLEXA_LINES          16U
#define VHW_FLEXA_LINES_PORTRAIT 64U
/* BK inverted prio 1 => native FreeRTOS prio 8 (matches SDK bk_gpu_ctlr worker).
 * cp_video_ren sleeps on VG-Lite IRQ >95% of the time; keeping it above airplay_screen(5)
 * and tcpip(7) avoids strip/frame launch jitter. */
#define VHW_REN_THREAD_PRIO      1U
#define VHW_REN_THREAD_STACK     4096U
#define VHW_STRIP_ALIGN          64U
#define VHW_PIXEL_BYTES          4U
#define VHW_HPDMA_TMO_MS         3000U
#define VHW_BS_INIT_CAP          (128U * 1024U)

typedef struct {
    uintptr_t pingpong_raw;
    uintptr_t buffers[2];
    uint32_t strip_bytes;
    uint8_t dst_idx;
    hpdma_id_t gdma;
    bool gdma_valid;
    void *link_table;
    beken_semaphore_t transfer_sem;
    bool ready;
} vhw_strip_dma_t;

typedef struct {
    uint16_t count;
    uint32_t yuv_size;
    uint32_t mv_size;
    vcdec_fb_t slots[VHW_POOL_MAX_SLOTS];
    void *raw[VHW_POOL_MAX_SLOTS];
    uint8_t free_idx[VHW_POOL_MAX_SLOTS];
    uint16_t free_top;
    uint8_t disp_q[VHW_POOL_MAX_SLOTS];
    uint16_t disp_head;
    uint16_t disp_tail;
    uint16_t disp_cnt;
    uint32_t disp_dec_ms[VHW_POOL_MAX_SLOTS];
    uint32_t slot_gen[VHW_POOL_MAX_SLOTS];
    uint32_t imm_pub_gen[VHW_POOL_MAX_SLOTS];
    uint8_t pending_imm_hold[VHW_POOL_MAX_SLOTS];
    int last_acq_slot;
    uint32_t last_acq_gen;
    beken_mutex_t lock;
    beken_semaphore_t wake_sem; /* binary wake signal for acquire (free or disp_cnt==0) */
    beken_semaphore_t disp_sem;
    bool sync_ready;
    vcdec_fb_if_t ifc;
} vhw_fbpool_t;

static struct {
    bk_port_mutex_t lock;
    beken_semaphore_t fb_sem;
    bool fb_sem_ready;
    bool inited;
    bk_cp_video_hw_cfg_t cfg;
    vcdec_handle vdec;
    bool vdec_hw_on;
    bool skip_until_idr;
    vhw_fbpool_t *pool;
    uint8_t *bs_buf;
    size_t bs_cap;
    uint8_t *vg_mem;
    bool vg_inited;
    bool direct_blit;
    vhw_strip_dma_t strip_dma;
    uint16_t strip_lines;
    uint16_t disp_w;
    uint16_t disp_h;
    uint8_t *fb[VHW_FB_COUNT];
    volatile uint8_t fb_busy[VHW_FB_COUNT];
    uint8_t fb_count;
    uint32_t fb_bytes;
    bool dpu_compressed;
    uint16_t content_w;
    uint16_t content_h;
    beken_thread_t ren_thread;
    volatile bool ren_running;
    volatile bool ren_stop;
    volatile uint32_t last_dec_ms;
    bk_cp_video_hw_stats_t stats;
} s_vhw;

static bk_err_t vhw_drain_latest(uint32_t first_tmo_ms, uint32_t dec_ms);

static bool vhw_lock(uint32_t timeout_ms)
{
    if (s_vhw.lock == NULL && bk_port_mutex_create(false, &s_vhw.lock) != BK_OK) {
        return false;
    }
    return bk_port_mutex_lock(s_vhw.lock, timeout_ms) == BK_OK;
}

static void vhw_unlock(void)
{
    if (s_vhw.lock != NULL) {
        (void)bk_port_mutex_unlock(s_vhw.lock);
    }
}

static int vhw_dpu_free_cb(void *frame)
{
    if (frame == NULL) {
        return 0;
    }
    for (uint8_t i = 0U; i < s_vhw.fb_count; ++i) {
        if (s_vhw.fb[i] == (uint8_t *)frame) {
            s_vhw.fb_busy[i] = 0U;
            if (s_vhw.fb_sem_ready) {
                (void)rtos_set_semaphore(&s_vhw.fb_sem);
            }
            return 0;
        }
    }
    /* Non-pooled / post-deinit orphan frame: only free in task context (never in DPU ISR). */
    if (!rtos_is_in_interrupt_context()) {
        bk_frame_buffer_free(frame);
    }
    return 0;
}

static inline uintptr_t vhw_align64(uintptr_t addr)
{
    return (addr + (VHW_STRIP_ALIGN - 1U)) & ~((uintptr_t)VHW_STRIP_ALIGN - 1U);
}

static void vhw_strip_dma_finish_cb(hpdma_id_t hpdma_id, void *user_data)
{
    (void)hpdma_id;
    if (user_data != NULL) {
        (void)rtos_set_semaphore((beken_semaphore_t *)user_data);
    }
}

static void vhw_strip_dma_deinit(void)
{
    if (s_vhw.strip_dma.gdma_valid && s_vhw.strip_dma.gdma < HPDMA_ID_MAX) {
        (void)bk_hpdma_disable_finish_interrupt(s_vhw.strip_dma.gdma);
        (void)bk_hpdma_register_isr(s_vhw.strip_dma.gdma, NULL, NULL, NULL, NULL);
        (void)bk_hpdma_free(HPDMA_DEV_DTCM, s_vhw.strip_dma.gdma);
        s_vhw.strip_dma.gdma = HPDMA_ID_MAX;
        s_vhw.strip_dma.gdma_valid = false;
    }
    if (s_vhw.strip_dma.link_table != NULL) {
        bk_hpdma_link_deinit(s_vhw.strip_dma.link_table);
        s_vhw.strip_dma.link_table = NULL;
    }
    if (s_vhw.strip_dma.transfer_sem != NULL) {
        (void)rtos_deinit_semaphore(&s_vhw.strip_dma.transfer_sem);
        s_vhw.strip_dma.transfer_sem = NULL;
    }
    if (s_vhw.strip_dma.pingpong_raw != 0U) {
        hsram_free((void *)s_vhw.strip_dma.pingpong_raw);
        s_vhw.strip_dma.pingpong_raw = 0U;
    }
    s_vhw.strip_dma.buffers[0] = 0U;
    s_vhw.strip_dma.buffers[1] = 0U;
    s_vhw.strip_dma.strip_bytes = 0U;
    s_vhw.strip_dma.dst_idx = 0U;
    s_vhw.strip_dma.ready = false;
}

static bool vhw_strip_dma_init(uint16_t output_width, uint16_t strip_lines)
{
    vhw_strip_dma_deinit();
    s_vhw.strip_dma.gdma = HPDMA_ID_MAX;
    s_vhw.strip_dma.gdma_valid = false;

    uint32_t strip_bytes = (uint32_t)output_width * (uint32_t)strip_lines;
    uint32_t pingpong_size = strip_bytes * 2U + VHW_STRIP_ALIGN * 2U;
    uintptr_t base = (uintptr_t)hsram_malloc(pingpong_size);
    if (base == 0U) {
        VHW_LOGE("alloc HSRAM strip ping-pong failed (%uB)\r\n", (unsigned)pingpong_size);
        return false;
    }
    s_vhw.strip_dma.pingpong_raw = base;
    s_vhw.strip_dma.strip_bytes = strip_bytes;
    os_memset((void *)base, 0, pingpong_size);
    s_vhw.strip_dma.buffers[0] = vhw_align64(base);
    s_vhw.strip_dma.buffers[1] = vhw_align64(s_vhw.strip_dma.buffers[0] + strip_bytes);

    s_vhw.strip_dma.link_table = bk_hpdma_link_init(1);
    if (s_vhw.strip_dma.link_table == NULL) {
        VHW_LOGE("bk_hpdma_link_init failed\r\n");
        vhw_strip_dma_deinit();
        return false;
    }
    s_vhw.strip_dma.gdma = bk_hpdma_alloc(HPDMA_DEV_DTCM);
    if (s_vhw.strip_dma.gdma >= HPDMA_ID_MAX) {
        VHW_LOGE("bk_hpdma_alloc failed\r\n");
        vhw_strip_dma_deinit();
        return false;
    }
    s_vhw.strip_dma.gdma_valid = true;
    (void)bk_hpdma_set_dest_burst_len(s_vhw.strip_dma.gdma, HPDMA_BURST_LEN_INC16);
    (void)bk_hpdma_set_src_burst_len(s_vhw.strip_dma.gdma, HPDMA_BURST_LEN_INC16);

    if (rtos_init_semaphore(&s_vhw.strip_dma.transfer_sem, 1) != BK_OK) {
        VHW_LOGE("init HPDMA transfer_sem failed\r\n");
        vhw_strip_dma_deinit();
        return false;
    }
    (void)rtos_set_semaphore(&s_vhw.strip_dma.transfer_sem);
    (void)bk_hpdma_register_isr(s_vhw.strip_dma.gdma, NULL, NULL,
                                vhw_strip_dma_finish_cb, &s_vhw.strip_dma.transfer_sem);
    (void)bk_hpdma_enable_finish_interrupt(s_vhw.strip_dma.gdma);

    s_vhw.strip_dma.ready = true;
    VHW_LOGI("SRAM strip HPDMA ready: strip=%uB gdma=%d\r\n",
             (unsigned)strip_bytes, (int)s_vhw.strip_dma.gdma);
    return true;
}

static void vhw_strip_dma_transfer(uint32_t src_addr, void *frame, uint32_t offset,
                                   uint32_t xsize, uint32_t ysize, uint32_t dst_step)
{
    hpdma_link_config_t cfg;
    os_memset(&cfg, 0, sizeof(cfg));
    cfg.src_addr = src_addr;
    cfg.dst_addr = (uint32_t)((uintptr_t)frame + offset);
    cfg.src_xsize = (uint16_t)xsize;
    cfg.dst_xsize = (uint16_t)xsize;
    cfg.src_ysize = (uint16_t)ysize;
    cfg.dst_ysize = (uint16_t)ysize;
    cfg.src_step = 0;
    cfg.dst_step = (uint16_t)dst_step;
    cfg.finish_int_en = 1;
    cfg.half_finish_int_en = 0;
    (void)bk_hpdma_link_set_descs(s_vhw.strip_dma.link_table, &cfg, 1);
    (void)bk_hpdma_link_transfer(s_vhw.strip_dma.gdma, s_vhw.strip_dma.link_table);
}

static bool vhw_strip_dma_sync(void)
{
    bool ok = true;
    if (s_vhw.strip_dma.transfer_sem != NULL) {
        if (rtos_get_semaphore(&s_vhw.strip_dma.transfer_sem, VHW_HPDMA_TMO_MS) != BK_OK) {
            VHW_LOGE("HPDMA final strip sync timeout (%u ms)\r\n", (unsigned)VHW_HPDMA_TMO_MS);
            if (s_vhw.strip_dma.gdma < HPDMA_ID_MAX) {
                (void)bk_hpdma_stop(s_vhw.strip_dma.gdma);
            }
            ok = false;
        }
        while (rtos_get_semaphore(&s_vhw.strip_dma.transfer_sem, BEKEN_NO_WAIT) == BK_OK) {
        }
        (void)rtos_set_semaphore(&s_vhw.strip_dma.transfer_sem);
    }
    return ok;
}

static bool vhw_fb_pool_init(uint32_t dst_bytes)
{
    s_vhw.fb_bytes = dst_bytes;
    s_vhw.fb_count = 0U;
    for (uint8_t i = 0U; i < VHW_FB_COUNT; ++i) {
        s_vhw.fb[i] = NULL;
        s_vhw.fb_busy[i] = 0U;
    }
    for (uint8_t i = 0U; i < VHW_FB_COUNT; ++i) {
        /* CODED PSRAM1: away from H.264 DPB in UNCODED PSRAM0. */
        uint8_t *p = (uint8_t *)bk_frame_buffer_malloc(MEM_SLAB_HEAP_CODED, dst_bytes);
        if (p == NULL) {
            break;
        }
        s_vhw.fb[i] = p;
        s_vhw.fb_count++;
    }
    if (s_vhw.fb_count == 0U) {
        VHW_LOGE("Compressed FB pool alloc %uB x%u from CODED failed\r\n",
                 (unsigned)dst_bytes, (unsigned)VHW_FB_COUNT);
        return false;
    }
    VHW_LOGI("Compressed BGRA8888 FB pool: %u x %uB from CODED\r\n",
             (unsigned)s_vhw.fb_count, (unsigned)dst_bytes);
    return true;
}

static void vhw_fb_pool_deinit(void)
{
    for (uint8_t i = 0U; i < VHW_FB_COUNT; ++i) {
        if (s_vhw.fb[i] != NULL) {
            if (s_vhw.fb_busy[i] == 0U) {
                bk_frame_buffer_free(s_vhw.fb[i]);
            }
            s_vhw.fb[i] = NULL;
            s_vhw.fb_busy[i] = 0U;
        }
    }
    s_vhw.fb_count = 0U;
    s_vhw.fb_bytes = 0U;
}

static uint8_t *vhw_fb_acquire(void)
{
    static uint8_t s_rr = 0U;
    uint64_t deadline = bk_port_get_time_ms() + 200U;
    for (;;) {
        for (uint8_t step = 0U; step < s_vhw.fb_count; ++step) {
            uint8_t i = (uint8_t)((s_rr + step) % s_vhw.fb_count);
            if (s_vhw.fb[i] != NULL && s_vhw.fb_busy[i] == 0U) {
                s_vhw.fb_busy[i] = 1U;
                s_rr = (uint8_t)((i + 1U) % s_vhw.fb_count);
                return s_vhw.fb[i];
            }
        }
        uint64_t now = bk_port_get_time_ms();
        if (now >= deadline) {
            break;
        }
        uint32_t rem = (uint32_t)(deadline - now);
        if (s_vhw.fb_sem_ready) {
            (void)rtos_get_semaphore(&s_vhw.fb_sem, rem);
        } else {
            rtos_delay_milliseconds(rem < 5U ? rem : 5U);
        }
    }
    return NULL;
}

static uint8_t *vhw_ensure_bs_buf(size_t need)
{
    size_t padded = need + 128U;
    if (s_vhw.bs_buf != NULL && s_vhw.bs_cap >= padded) {
        return s_vhw.bs_buf;
    }
    size_t alloc_sz = (padded < VHW_BS_INIT_CAP) ? VHW_BS_INIT_CAP : ((padded + 4095U) & ~((size_t)4095U));
    uint8_t *nb = (uint8_t *)bk_frame_buffer_malloc(MEM_SLAB_HEAP_CODED, (uint32_t)alloc_sz);
    if (nb == NULL) {
        return NULL;
    }
    if (s_vhw.bs_buf != NULL) {
        bk_frame_buffer_free(s_vhw.bs_buf);
    }
    s_vhw.bs_buf = nb;
    s_vhw.bs_cap = alloc_sz;
    return s_vhw.bs_buf;
}

static bool vhw_ensure_gpu(void)
{
    if (s_vhw.vg_inited) {
        return true;
    }
    bk_gpu_driver_init();
    /* Layered PSRAM QoS: keep DPU at max (3) on PSRAM1 and raise GPU datapath
     * (videopost/cbus=3) so VPU DPB (0) on PSRAM0 cannot starve VG-Lite reads. */
    sys_drv_set_psram_qos_value(0U);
    sys_drv_set_psram_dpu_qos(3U);
    sys_drv_set_psram_videopost_qos(3U);
    sys_drv_set_psram_cbus_qos(3U);
    sys_drv_set_psram_dma1_qos(1U);
    uint32_t vg_sz = bk_gpu_vg_lite_apply_mem_config(0U, 0U);
    if (vg_sz == 0U) {
        VHW_LOGE("bk_gpu_vg_lite_apply_mem_config(0,0) failed\r\n");
        bk_gpu_driver_deinit();
        return false;
    }
    s_vhw.vg_mem = (uint8_t *)bk_get_gpu_flexa_buffer(vg_sz);
    if (s_vhw.vg_mem == NULL) {
        VHW_LOGE("bk_get_gpu_flexa_buffer(%u) failed\r\n", (unsigned)vg_sz);
        bk_gpu_driver_deinit();
        return false;
    }
    vg_lite_set_buffer(s_vhw.vg_mem);
    vg_lite_error_t verr = vg_lite_init(0, 0);
    if (verr != VG_LITE_SUCCESS) {
        VHW_LOGE("vg_lite_init(0,0) failed err=%d\r\n", (int)verr);
        vg_lite_set_buffer(NULL);
        os_free(s_vhw.vg_mem);
        s_vhw.vg_mem = NULL;
        bk_gpu_driver_deinit();
        return false;
    }
    s_vhw.vg_inited = true;
    VHW_LOGI("VG-Lite GPU initialized (blit-only tess=0x0 mem=%uB)\r\n", (unsigned)vg_sz);
    return true;
}

static void *vhw_vcdec_malloc(uint32_t size)
{
    void *ptr = bk_frame_buffer_malloc(MEM_SLAB_HEAP_UNCODED, size);
#if CONFIG_L2_CACHE_ENABLE || CONFIG_DCACHE
    if (ptr != NULL && size > 0U) {
        flush_dcache(ptr, (long)size);
    }
#endif
    return ptr;
}

static void vhw_vcdec_free(void *ptr)
{
    bk_frame_buffer_free(ptr);
}

static void vhw_vdec_hw_power_on(void)
{
    if (s_vhw.vdec_hw_on) {
        return;
    }
    bk_int_isr_register(INT_SRC_H264D, (int_group_isr_t)&vcdec_isr, NULL);
#if CONFIG_SOC_SMP
    sys_drv_set_int_en(CPU2_CORE_ID, INT_SRC_H264D, 1);
#else
    sys_drv_set_int_en(rtos_get_core_id(), INT_SRC_H264D, 1);
#endif
    bk_int_isr_register(INT_SRC_H264D_PP, (int_group_isr_t)&vcdec_pp_isr, NULL);
#if CONFIG_SOC_SMP
    sys_drv_set_int_en(CPU2_CORE_ID, INT_SRC_H264D_PP, 1);
#else
    sys_drv_set_int_en(rtos_get_core_id(), INT_SRC_H264D_PP, 1);
#endif
    bk_pm_module_vote_power_ctrl(PM_POWER_SUB_DOMAIN_H26D, PM_POWER_MODULE_STATE_ON);
    bk_pm_module_vote_cpu_freq(PM_DEV_ID_VPU_DEC, PM_CPU_FRQ_480M);
    s_vhw.vdec_hw_on = true;
}

static void vhw_vdec_hw_power_off(void)
{
    if (!s_vhw.vdec_hw_on) {
        return;
    }
#if CONFIG_SOC_SMP
    sys_drv_set_int_en(CPU2_CORE_ID, INT_SRC_H264D, 0);
#else
    sys_drv_set_int_en(rtos_get_core_id(), INT_SRC_H264D, 0);
#endif
    bk_int_isr_unregister(INT_SRC_H264D);
#if CONFIG_SOC_SMP
    sys_drv_set_int_en(CPU2_CORE_ID, INT_SRC_H264D_PP, 0);
#else
    sys_drv_set_int_en(rtos_get_core_id(), INT_SRC_H264D_PP, 0);
#endif
    bk_int_isr_unregister(INT_SRC_H264D_PP);
    bk_pm_module_vote_cpu_freq(PM_DEV_ID_VPU_DEC, PM_CPU_FRQ_DEFAULT);
    bk_pm_module_vote_power_ctrl(PM_POWER_SUB_DOMAIN_H26D, PM_POWER_MODULE_STATE_OFF);
    s_vhw.vdec_hw_on = false;
}

static void vhw_fbpool_release_buffers(vhw_fbpool_t *pool)
{
    for (uint32_t i = 0U; i < VHW_POOL_MAX_SLOTS; ++i) {
        if (pool->raw[i] != NULL) {
            bk_frame_buffer_free(pool->raw[i]);
            pool->raw[i] = NULL;
        }
        memset(&pool->slots[i], 0, sizeof(pool->slots[i]));
        pool->slot_gen[i] = 0U;
        pool->imm_pub_gen[i] = 0U;
        pool->pending_imm_hold[i] = 0U;
    }
    pool->count = 0U;
    pool->yuv_size = 0U;
    pool->mv_size = 0U;
    pool->free_top = 0U;
    pool->disp_head = 0U;
    pool->disp_tail = 0U;
    pool->disp_cnt = 0U;
    pool->last_acq_slot = -1;
    pool->last_acq_gen = 0U;
}

static vcdec_ret_e vhw_fbpool_reconfigure(void *ctx, uint16_t dpb_count,
                                          uint32_t yuv_size, uint32_t mv_size)
{
    vhw_fbpool_t *pool = (vhw_fbpool_t *)ctx;
    if (pool == NULL || yuv_size == 0U) {
        return VCDEC_INVALID_ARGUMENT;
    }
    uint32_t count = (uint32_t)dpb_count + VHW_POOL_DISP_DEPTH;
    if (count == 0U || count > VHW_POOL_MAX_SLOTS) {
        VHW_LOGE("fbpool reconfigure bad count=%u (dpb=%u)\r\n",
                 (unsigned)count, (unsigned)dpb_count);
        return VCDEC_INVALID_ARGUMENT;
    }

    rtos_lock_mutex(&pool->lock);
    if (pool->count == count && pool->yuv_size == yuv_size && pool->mv_size == mv_size) {
        rtos_unlock_mutex(&pool->lock);
        return VCDEC_OK;
    }

    vhw_fbpool_release_buffers(pool);
    uint32_t aligned_yuv = (yuv_size + VHW_POOL_ALIGN - 1U) & ~(VHW_POOL_ALIGN - 1U);
    uint32_t slot_bytes = aligned_yuv + mv_size + VHW_POOL_SYNC_BYTES;

    for (uint32_t i = 0U; i < count; ++i) {
        uint8_t *raw = (uint8_t *)bk_frame_buffer_malloc(MEM_SLAB_HEAP_UNCODED,
                                                         slot_bytes + VHW_POOL_ALIGN);
        if (raw == NULL) {
            VHW_LOGE("fbpool alloc slot %u failed (size=%u)\r\n",
                     (unsigned)i, (unsigned)slot_bytes);
            vhw_fbpool_release_buffers(pool);
            rtos_unlock_mutex(&pool->lock);
            return VCDEC_MEMORY_ERROR;
        }
#if CONFIG_L2_CACHE_ENABLE || CONFIG_DCACHE
        flush_dcache(raw, (long)(slot_bytes + VHW_POOL_ALIGN));
#endif
        pool->raw[i] = raw;
        uintptr_t base = ((uintptr_t)raw + (VHW_POOL_ALIGN - 1U)) & ~(uintptr_t)(VHW_POOL_ALIGN - 1U);
        memset(&pool->slots[i], 0, sizeof(pool->slots[i]));
        pool->slots[i].y_ptr = (uint8_t *)base;
        pool->slots[i].y_bus = (uint32_t)base;
        pool->slots[i].capacity = aligned_yuv;
        if (mv_size != 0U) {
            pool->slots[i].mv_ptr = (uint8_t *)(base + yuv_size);
            pool->slots[i].mv_bus = (uint32_t)(base + yuv_size);
            pool->slots[i].mv_size = mv_size;
            memset(pool->slots[i].mv_ptr, 0, mv_size + VHW_POOL_SYNC_BYTES);
#if CONFIG_L2_CACHE_ENABLE || CONFIG_DCACHE
            flush_dcache(pool->slots[i].mv_ptr, (long)(mv_size + VHW_POOL_SYNC_BYTES));
#endif
        }
        pool->slots[i].index = (uint8_t)i;
        pool->slots[i].state = VCDEC_FB_FREE;
        pool->free_idx[pool->free_top++] = (uint8_t)i;
    }

    pool->count = (uint16_t)count;
    pool->yuv_size = yuv_size;
    pool->mv_size = mv_size;
    rtos_unlock_mutex(&pool->lock);
    VHW_LOGI("zero-reorder fbpool ready: slots=%u (dpb=%u+disp=%u) yuv=%u mv=%u\r\n",
             (unsigned)count, (unsigned)dpb_count, (unsigned)VHW_POOL_DISP_DEPTH,
             (unsigned)yuv_size, (unsigned)mv_size);
    return VCDEC_OK;
}

static void vhw_fbpool_unref_locked(vhw_fbpool_t *pool, vcdec_fb_t *fb, bool *freed_out)
{
    /* Guard against double-free / pushing an already-FREE slot onto free_idx[]. */
    if (fb->state == VCDEC_FB_FREE || fb->refcount <= 0) {
        return;
    }
    fb->refcount--;
    if (fb->refcount <= 0) {
        fb->refcount = 0;
        fb->state = VCDEC_FB_FREE;
        fb->is_reference = 0U;
        fb->in_disp_q = 0U;
        pool->imm_pub_gen[fb->index] = 0U;
        pool->pending_imm_hold[fb->index] = 0U;
        if (pool->free_top < VHW_POOL_MAX_SLOTS) {
            pool->free_idx[pool->free_top++] = fb->index;
        }
        *freed_out = true;
    }
}

static vcdec_fb_t *vhw_fbpool_acquire(void *ctx)
{
    vhw_fbpool_t *pool = (vhw_fbpool_t *)ctx;
    if (pool == NULL) {
        return NULL;
    }
    uint32_t start = rtos_get_time();
    for (;;) {
        vcdec_fb_t *fb = NULL;
        bool freed_prev = false;
        rtos_lock_mutex(&pool->lock);
        if (pool->last_acq_slot >= 0 && pool->last_acq_slot < (int)pool->count) {
            /* If vcdec acquires a second slot inside one AU, release only our
             * explicitly tracked immediate-display hold on the previous generation. */
            uint8_t prev = (uint8_t)pool->last_acq_slot;
            if (pool->slot_gen[prev] == pool->last_acq_gen && pool->pending_imm_hold[prev] != 0U) {
                pool->pending_imm_hold[prev] = 0U;
                vhw_fbpool_unref_locked(pool, &pool->slots[prev], &freed_prev);
            }
            pool->last_acq_slot = -1;
            pool->last_acq_gen = 0U;
        }
        if (pool->free_top > 0U && pool->disp_cnt < 1U) {
            uint8_t idx = pool->free_idx[--pool->free_top];
            fb = &pool->slots[idx];
            uint32_t next_gen = pool->slot_gen[idx] + 1U;
            if (next_gen == 0U) {
                next_gen = 1U;
            }
            pool->slot_gen[idx] = next_gen;
            pool->imm_pub_gen[idx] = 0U;
            pool->pending_imm_hold[idx] = 1U;
            /* refcount=2: 1 for vcdec decode target + 1 for our tracked immediate display hold. */
            fb->refcount = 2;
            fb->state = VCDEC_FB_DECODING;
            fb->in_disp_q = 0U;
            fb->is_reference = 0U;
            fb->is_long_term = 0U;
            pool->last_acq_slot = (int)idx;
            pool->last_acq_gen = next_gen;
        }
        rtos_unlock_mutex(&pool->lock);
        if (freed_prev) {
            (void)rtos_set_semaphore(&pool->wake_sem);
        }
        if (fb != NULL) {
            return fb;
        }
        uint32_t elapsed = rtos_get_time() - start;
        if (elapsed >= VHW_POOL_ACQ_TMO_MS) {
            VHW_LOGE("fbpool acquire timeout (%ums)\r\n", (unsigned)VHW_POOL_ACQ_TMO_MS);
            return NULL;
        }
        (void)rtos_get_semaphore(&pool->wake_sem, VHW_POOL_ACQ_TMO_MS - elapsed);
    }
}

static void vhw_fbpool_ref(void *ctx, vcdec_fb_t *fb)
{
    vhw_fbpool_t *pool = (vhw_fbpool_t *)ctx;
    if (pool == NULL || fb == NULL) {
        return;
    }
    rtos_lock_mutex(&pool->lock);
    if (fb->state != VCDEC_FB_FREE && fb->refcount > 0) {
        fb->refcount++;
    }
    rtos_unlock_mutex(&pool->lock);
}

static void vhw_fbpool_unref(void *ctx, vcdec_fb_t *fb)
{
    vhw_fbpool_t *pool = (vhw_fbpool_t *)ctx;
    if (pool == NULL || fb == NULL) {
        return;
    }
    bool freed = false;
    rtos_lock_mutex(&pool->lock);
    vhw_fbpool_unref_locked(pool, fb, &freed);
    rtos_unlock_mutex(&pool->lock);
    if (freed) {
        (void)rtos_set_semaphore(&pool->wake_sem);
    }
}

static void vhw_fbpool_publish(void *ctx, vcdec_fb_t *fb)
{
    vhw_fbpool_t *pool = (vhw_fbpool_t *)ctx;
    if (pool == NULL || fb == NULL || fb->index >= pool->count) {
        return;
    }
    bool posted = false;
    rtos_lock_mutex(&pool->lock);
    uint8_t idx = fb->index;
    /* Never resurrect a FREE slot or publish a slot currently decoding a newer generation;
     * skip delayed DPB reorder publish when this exact generation was already published. */
    if (fb->state != VCDEC_FB_FREE && fb->refcount > 0 &&
        pool->pending_imm_hold[idx] == 0U &&
        pool->imm_pub_gen[idx] != pool->slot_gen[idx] &&
        !fb->in_disp_q) {
        fb->in_disp_q = 1U;
        fb->refcount++;
        fb->state = VCDEC_FB_READY;
        pool->disp_dec_ms[idx] = s_vhw.last_dec_ms;
        pool->disp_q[pool->disp_tail] = idx;
        pool->disp_tail = (uint16_t)((pool->disp_tail + 1U) % VHW_POOL_MAX_SLOTS);
        pool->disp_cnt++;
        posted = true;
    }
    rtos_unlock_mutex(&pool->lock);
    if (posted) {
        (void)rtos_set_semaphore(&pool->disp_sem);
    }
}

static void vhw_fbpool_flush(void *ctx)
{
    vhw_fbpool_t *pool = (vhw_fbpool_t *)ctx;
    if (pool == NULL) {
        return;
    }
    bool wake = false;
    rtos_lock_mutex(&pool->lock);
    while (pool->disp_cnt > 0U) {
        uint8_t idx = pool->disp_q[pool->disp_head];
        pool->disp_head = (uint16_t)((pool->disp_head + 1U) % VHW_POOL_MAX_SLOTS);
        pool->disp_cnt--;
        vcdec_fb_t *fb = &pool->slots[idx];
        fb->in_disp_q = 0U;
        bool freed = false;
        vhw_fbpool_unref_locked(pool, fb, &freed);
        if (freed) {
            wake = true;
        }
    }
    if (pool->disp_cnt == 0U) {
        wake = true;
    }
    rtos_unlock_mutex(&pool->lock);
    while (rtos_get_semaphore(&pool->disp_sem, 0) == BK_OK) {
        ;
    }
    if (wake) {
        (void)rtos_set_semaphore(&pool->wake_sem);
    }
}

static bool vhw_fbpool_init(void)
{
    vhw_fbpool_t *pool = (vhw_fbpool_t *)psram_malloc(sizeof(vhw_fbpool_t));
    if (pool == NULL) {
        VHW_LOGE("fbpool struct alloc failed\r\n");
        return false;
    }
    memset(pool, 0, sizeof(*pool));
    pool->last_acq_slot = -1;
    if (rtos_init_mutex(&pool->lock) != BK_OK ||
        rtos_init_semaphore(&pool->disp_sem, VHW_POOL_MAX_SLOTS) != BK_OK ||
        rtos_init_semaphore_ex(&pool->wake_sem, 1, 0) != BK_OK) {
        VHW_LOGE("fbpool sync init failed\r\n");
        psram_free(pool);
        return false;
    }
    pool->sync_ready = true;
    pool->ifc.ctx = pool;
    pool->ifc.reconfigure = vhw_fbpool_reconfigure;
    pool->ifc.acquire = vhw_fbpool_acquire;
    pool->ifc.ref = vhw_fbpool_ref;
    pool->ifc.unref = vhw_fbpool_unref;
    pool->ifc.publish = vhw_fbpool_publish;
    pool->ifc.flush = vhw_fbpool_flush;
    s_vhw.pool = pool;
    return true;
}

static void vhw_fbpool_deinit(void)
{
    vhw_fbpool_t *pool = s_vhw.pool;
    if (pool == NULL) {
        return;
    }
    if (pool->sync_ready) {
        rtos_lock_mutex(&pool->lock);
        vhw_fbpool_release_buffers(pool);
        rtos_unlock_mutex(&pool->lock);
        (void)rtos_deinit_semaphore(&pool->disp_sem);
        (void)rtos_deinit_semaphore(&pool->wake_sem);
        (void)rtos_deinit_mutex(&pool->lock);
        pool->sync_ready = false;
    } else {
        vhw_fbpool_release_buffers(pool);
    }
    psram_free(pool);
    s_vhw.pool = NULL;
}

static void vhw_nv12_release(int slot)
{
    vhw_fbpool_t *pool = s_vhw.pool;
    if (pool == NULL || slot < 0 || slot >= (int)pool->count || !pool->sync_ready) {
        return;
    }
    vhw_fbpool_unref(pool, &pool->slots[slot]);
}

static void vhw_fbpool_drop_imm_hold(int slot, uint32_t gen)
{
    vhw_fbpool_t *pool = s_vhw.pool;
    if (pool == NULL || slot < 0 || slot >= (int)pool->count || !pool->sync_ready) {
        return;
    }
    bool freed = false;
    rtos_lock_mutex(&pool->lock);
    if (pool->slot_gen[slot] == gen && pool->pending_imm_hold[slot] != 0U) {
        pool->pending_imm_hold[slot] = 0U;
        vhw_fbpool_unref_locked(pool, &pool->slots[slot], &freed);
    }
    rtos_unlock_mutex(&pool->lock);
    if (freed) {
        (void)rtos_set_semaphore(&pool->wake_sem);
    }
}

static void vhw_fbpool_publish_immediate(int slot, uint32_t gen, uint32_t dec_ms)
{
    vhw_fbpool_t *pool = s_vhw.pool;
    if (pool == NULL || slot < 0 || slot >= (int)pool->count || !pool->sync_ready) {
        return;
    }
    bool posted = false;
    bool freed = false;
    rtos_lock_mutex(&pool->lock);
    if (pool->slot_gen[slot] == gen && pool->pending_imm_hold[slot] != 0U) {
        vcdec_fb_t *fb = &pool->slots[slot];
        pool->pending_imm_hold[slot] = 0U;
        pool->imm_pub_gen[slot] = gen;
        if (fb->state != VCDEC_FB_FREE && fb->refcount > 0 && !fb->in_disp_q) {
            /* Transfers the 1 tracked immediate-display hold to disp_q. */
            fb->in_disp_q = 1U;
            fb->state = VCDEC_FB_READY;
            pool->disp_dec_ms[slot] = dec_ms;
            pool->disp_q[pool->disp_tail] = (uint8_t)slot;
            pool->disp_tail = (uint16_t)((pool->disp_tail + 1U) % VHW_POOL_MAX_SLOTS);
            pool->disp_cnt++;
            posted = true;
        } else {
            vhw_fbpool_unref_locked(pool, fb, &freed);
        }
    }
    rtos_unlock_mutex(&pool->lock);
    if (freed) {
        (void)rtos_set_semaphore(&pool->wake_sem);
    }
    if (posted) {
        (void)rtos_set_semaphore(&pool->disp_sem);
    }
}

static int vhw_nv12_dequeue(uint32_t timeout_ms, uint16_t *out_w, uint16_t *out_h, uint32_t *out_dec_ms)
{
    vhw_fbpool_t *pool = s_vhw.pool;
    if (pool == NULL || !pool->sync_ready) {
        return -1;
    }
    if (rtos_get_semaphore(&pool->disp_sem, timeout_ms) != BK_OK) {
        return -1;
    }
    int slot = -1;
    bool wake = false;
    rtos_lock_mutex(&pool->lock);
    if (pool->disp_cnt > 0U) {
        uint8_t idx = pool->disp_q[pool->disp_head];
        pool->disp_head = (uint16_t)((pool->disp_head + 1U) % VHW_POOL_MAX_SLOTS);
        pool->disp_cnt--;
        if (pool->disp_cnt == 0U) {
            wake = true;
        }
        vcdec_fb_t *fb = &pool->slots[idx];
        fb->in_disp_q = 0U;
        fb->state = VCDEC_FB_INUSE;
        if (out_w != NULL) *out_w = fb->width ? fb->width : s_vhw.cfg.src_w;
        if (out_h != NULL) *out_h = fb->height ? fb->height : s_vhw.cfg.src_h;
        if (out_dec_ms != NULL) *out_dec_ms = pool->disp_dec_ms[idx];
        slot = (int)idx;
    }
    rtos_unlock_mutex(&pool->lock);
    if (wake) {
        /* Wake VPU acquire() pacing only when disp_cnt transitions to 0. */
        (void)rtos_set_semaphore(&pool->wake_sem);
    }
    return slot;
}

static void vhw_render_worker_task(void *arg)
{
    (void)arg;
    VHW_LOGI("GPU render worker started (prio=%u mode=%s)\r\n",
             (unsigned)VHW_REN_THREAD_PRIO,
             s_vhw.direct_blit ? "direct-1shot" : "strip-hpdma");
    while (!s_vhw.ren_stop) {
        (void)vhw_drain_latest(50U, s_vhw.last_dec_ms);
    }
    /* Release any queued slots before exit. */
    for (;;) {
        int slot = vhw_nv12_dequeue(0U, NULL, NULL, NULL);
        if (slot < 0) {
            break;
        }
        vhw_nv12_release(slot);
    }
    s_vhw.ren_running = false;
    s_vhw.ren_thread = NULL;
    rtos_delete_thread(NULL);
}

static void vhw_deinit_locked(void)
{
    if (s_vhw.ren_running) {
        s_vhw.ren_stop = true;
        if (s_vhw.pool != NULL && s_vhw.pool->sync_ready) {
            (void)rtos_set_semaphore(&s_vhw.pool->disp_sem);
        }
        for (uint32_t i = 0U; i < 150U && s_vhw.ren_running; ++i) {
            rtos_delay_milliseconds(20U);
        }
        if (s_vhw.ren_running) {
            VHW_LOGE("GPU render worker did not exit within 3s; retaining pool/vdec to avoid UAF\r\n");
            s_vhw.inited = false;
            s_vhw.stats.initialized = false;
            return;
        }
    }
    if (s_vhw.vdec != NULL) {
        (void)vcdec_h264_close(s_vhw.vdec);
        (void)vcdec_h264_deinit(s_vhw.vdec);
        s_vhw.vdec = NULL;
    }
    vhw_vdec_hw_power_off();
    vhw_fbpool_deinit();
    s_vhw.skip_until_idr = false;
    if (s_vhw.bs_buf != NULL) {
        bk_frame_buffer_free(s_vhw.bs_buf);
        s_vhw.bs_buf = NULL;
        s_vhw.bs_cap = 0U;
    }
    vhw_strip_dma_deinit();
    if (s_vhw.dpu_compressed && s_vhw.cfg.dpu_handle != NULL) {
        bk_display_pixel_format_config_t restore_fmt = {
            .format = BK_PIXEL_FORMAT_RGB565,
            .decompress = false,
        };
        (void)bk_display_pixel_format_set((bk_display_ctlr_handle_t)s_vhw.cfg.dpu_handle, &restore_fmt);
        s_vhw.dpu_compressed = false;
    }
    vhw_fb_pool_deinit();
    if (s_vhw.fb_sem_ready) {
        (void)rtos_deinit_semaphore(&s_vhw.fb_sem);
        s_vhw.fb_sem_ready = false;
    }
    s_vhw.direct_blit = false;
    s_vhw.inited = false;
    s_vhw.stats.initialized = false;
}

bk_err_t bk_cp_video_hw_init(const bk_cp_video_hw_cfg_t *cfg)
{
    if (cfg == NULL || cfg->src_w == 0U || cfg->src_h == 0U ||
        cfg->dst_w == 0U || cfg->dst_h == 0U || cfg->dpu_handle == NULL) {
        return BK_ERR_INVALID_ARG;
    }
    if (!vhw_lock(5000U)) {
        return BK_ERR_TIMEOUT;
    }
    if (s_vhw.inited) {
        vhw_deinit_locked();
    }

    s_vhw.cfg = *cfg;
    memset(&s_vhw.stats, 0, sizeof(s_vhw.stats));
    s_vhw.content_w = 0U;
    s_vhw.content_h = 0U;
    s_vhw.disp_w = (uint16_t)((cfg->dst_w + 15U) & ~15U);
    s_vhw.disp_h = cfg->dst_h;
    s_vhw.dpu_compressed = false;
    /* Portrait 0-deg linear raster order: direct 1-shot VG-Lite DEC_HV_SAMPLE
     * to CODED PSRAM1 beats 64L strip+HPDMA by ~9 ms/frame under live VPU
     * contention (no strip pipeline flushes or HPDMA bus traffic) and frees
     * 136-272 KiB of HSRAM for cached airplay_screen rx_body. Keep 16L SRAM
     * strip+HPDMA for 90/270-deg rotation where tile rotation thrashes PSRAM. */
    s_vhw.direct_blit = (cfg->rotate_deg == 0U);

    if (!s_vhw.fb_sem_ready && rtos_init_semaphore(&s_vhw.fb_sem, VHW_FB_COUNT) == BK_OK) {
        s_vhw.fb_sem_ready = true;
    }

    if (!vhw_ensure_gpu()) {
        vhw_deinit_locked();
        vhw_unlock();
        return BK_ERR_IO;
    }

    uint32_t dst_bytes = 4U * ((uint32_t)s_vhw.disp_w / 4U) * (uint32_t)s_vhw.disp_h;
    if (!vhw_fb_pool_init(dst_bytes)) {
        vhw_deinit_locked();
        vhw_unlock();
        return BK_ERR_NO_MEM;
    }

    if (!s_vhw.direct_blit) {
        uint16_t pre_rot_w = (cfg->rotate_deg == 90U || cfg->rotate_deg == 270U)
                                 ? s_vhw.disp_h : s_vhw.disp_w;
        uint16_t output_h = (cfg->rotate_deg == 90U || cfg->rotate_deg == 270U)
                                ? s_vhw.disp_w : s_vhw.disp_h;
        s_vhw.strip_lines = (cfg->rotate_deg == 0U && (output_h % VHW_FLEXA_LINES_PORTRAIT) == 0U)
                                ? VHW_FLEXA_LINES_PORTRAIT : VHW_FLEXA_LINES;
        if (!vhw_strip_dma_init(pre_rot_w, s_vhw.strip_lines)) {
            vhw_deinit_locked();
            vhw_unlock();
            return BK_ERR_NO_MEM;
        }
    } else {
        s_vhw.strip_lines = 0U;
    }

    bk_display_pixel_format_config_t dpu_fmt = {
        .format = BK_PIXEL_FORMAT_ARGB8888,
        .decompress = true,
    };
    if (bk_display_pixel_format_set((bk_display_ctlr_handle_t)cfg->dpu_handle, &dpu_fmt) != AVDK_ERR_OK) {
        VHW_LOGE("bk_display_pixel_format_set(ARGB8888, decompress=true) failed\r\n");
        vhw_deinit_locked();
        vhw_unlock();
        return BK_ERR_IO;
    }
    s_vhw.dpu_compressed = true;

    if (!vhw_fbpool_init()) {
        vhw_deinit_locked();
        vhw_unlock();
        return BK_ERR_NO_MEM;
    }

    vhw_vdec_hw_power_on();
    vcdec_config_t vcfg;
    memset(&vcfg, 0, sizeof(vcfg));
    vcfg.mode = VCDEC_FLEXA_MODE_NONE;
    vcfg.timeout_ms = 1000U;

    /* Register our zero-copy fb_if pool on the reconstructed vcdec H.264 driver:
     * keeps full High-Profile/4-ref/MMCO DPB correctness and zero output copy,
     * while immediate post-decode publish bypasses libvcdec's 5-frame POC reorder delay. */
    if (vcdec_h264_init(&s_vhw.vdec, &vcfg) != VCDEC_OK ||
        vcdec_register_memalloc(s_vhw.vdec, vhw_vcdec_malloc, vhw_vcdec_free) != VCDEC_OK ||
        vcdec_h264_open(s_vhw.vdec) != VCDEC_OK ||
        vcdec_h264_register_fb_if(s_vhw.vdec, &s_vhw.pool->ifc) != VCDEC_OK) {
        VHW_LOGE("vcdec_h264 zero-reorder pool init/open failed (%ux%u)\r\n",
                 (unsigned)cfg->src_w, (unsigned)cfg->src_h);
        vhw_deinit_locked();
        vhw_unlock();
        return BK_ERR_IO;
    }

    s_vhw.inited = true;
    s_vhw.stats.initialized = true;
    s_vhw.last_dec_ms = 0U;
    s_vhw.ren_stop = false;
    s_vhw.ren_running = true;
    if (rtos_create_psram_thread(&s_vhw.ren_thread, VHW_REN_THREAD_PRIO, "cp_video_ren",
                                 (beken_thread_function_t)vhw_render_worker_task,
                                 VHW_REN_THREAD_STACK, NULL) != BK_OK) {
        VHW_LOGE("create cp_video_ren thread failed; falling back to sync GPU\r\n");
        s_vhw.ren_running = false;
        s_vhw.ren_thread = NULL;
    }
    vhw_unlock();
    VHW_LOGI("HW video pipeline ready: VPU frame(0-reorder) %ux%u NV12 -> VG-Lite %s compressed rot=%u (%s) -> DPU %ux%u (aligned %ux%u, fb=%u)\r\n",
             (unsigned)cfg->src_w, (unsigned)cfg->src_h,
             s_vhw.direct_blit ? "direct-1shot" : "strip16+HPDMA",
             (unsigned)cfg->rotate_deg,
             s_vhw.ren_running ? "async-gpu" : "sync-gpu",
             (unsigned)cfg->dst_w, (unsigned)cfg->dst_h,
             (unsigned)s_vhw.disp_w, (unsigned)s_vhw.disp_h,
             (unsigned)s_vhw.fb_count);
    return BK_OK;
}

static bk_err_t vhw_render_nv12_frame(bk_h264_decode_out_frame_t *frame, uint32_t dec_ms, int nv12_slot)
{
    uint16_t fw = frame->width ? frame->width : s_vhw.cfg.src_w;
    uint16_t fh = frame->height ? frame->height : s_vhw.cfg.src_h;
    const uint16_t rotate = s_vhw.cfg.rotate_deg;

    uint64_t tfb0 = bk_port_get_time_ms();
    uint8_t *dst_fb = vhw_fb_acquire();
    uint32_t fb_wait_ms = (uint32_t)(bk_port_get_time_ms() - tfb0);
    if (dst_fb == NULL) {
        vhw_nv12_release(nv12_slot);
        s_vhw.stats.gpu_errors++;
        s_vhw.stats.last_fb_wait_ms = fb_wait_ms;
        VHW_LOGE("Compressed FB pool busy (count=%u) wait=%ums\r\n",
                 (unsigned)s_vhw.fb_count, (unsigned)fb_wait_ms);
        return BK_ERR_NO_MEM;
    }

    vg_lite_buffer_t src_buf;
    vg_lite_buffer_t dst_buf;
    memset(&src_buf, 0, sizeof(src_buf));
    memset(&dst_buf, 0, sizeof(dst_buf));

    uint32_t y_plane_height = ((uint32_t)fh + 1U) & ~1U;
    void *uv_plane = (void *)(frame->data + (size_t)fw * (size_t)y_plane_height);
    src_buf.width = fw;
    src_buf.height = fh;
    src_buf.format = VG_LITE_NV12;
    src_buf.stride = (vg_lite_int32_t)fw;
    src_buf.compress_mode = VG_LITE_DEC_DISABLE;
    src_buf.tiled = VG_LITE_LINEAR;
    src_buf.image_mode = VG_LITE_NORMAL_IMAGE_MODE;
    src_buf.yuv.swizzle = VG_LITE_SWIZZLE_UV;
    src_buf.yuv.yuv2rgb = VG_LITE_YUV709;
    src_buf.yuv.uv_stride = (vg_lite_uint32_t)fw;
    src_buf.yuv.uv_height = (vg_lite_uint32_t)(y_plane_height / 2U);

    vg_lite_error_t vret = vg_lite_allocate_with_data(&src_buf, (void *)frame->data, uv_plane, NULL, NULL);
    if (vret != VG_LITE_SUCCESS) {
        vhw_nv12_release(nv12_slot);
        s_vhw.stats.gpu_errors++;
        VHW_LOGE("VG-Lite wrap NV12 source failed ret=%d\r\n", (int)vret);
        vhw_dpu_free_cb(dst_fb);
        return BK_ERR_IO;
    }

    const uint16_t output_width = (rotate == 90U || rotate == 270U) ? s_vhw.disp_h : s_vhw.disp_w;
    const uint16_t output_height = (rotate == 90U || rotate == 270U) ? s_vhw.disp_w : s_vhw.disp_h;
    uint32_t strip_count = 1U;
    uint32_t blit_ms = 0U;
    uint32_t dma_ms = 0U;
    bool frame_failed = false;

    uint64_t tg0 = bk_port_get_time_ms();

    if (s_vhw.direct_blit) {
        dst_buf.width = output_width;
        dst_buf.height = output_height;
        dst_buf.format = VG_LITE_BGRA8888;
        dst_buf.compress_mode = VG_LITE_DEC_HV_SAMPLE;
        dst_buf.tiled = VG_LITE_TILED;
        dst_buf.screen_copy = 1U;

        vret = vg_lite_allocate_with_data(&dst_buf, (void *)dst_fb, NULL, NULL, NULL);
        if (vret != VG_LITE_SUCCESS) {
            (void)vg_lite_free_without_free_data(&src_buf);
            vhw_nv12_release(nv12_slot);
            s_vhw.stats.gpu_errors++;
            VHW_LOGE("VG-Lite wrap direct compressed dst failed ret=%d\r\n", (int)vret);
            vhw_dpu_free_cb(dst_fb);
            return BK_ERR_IO;
        }

        vg_lite_matrix_t matrix;
        vg_lite_identity(&matrix);
        vg_lite_scale((float)output_width / (float)fw,
                      (float)output_height / (float)fh, &matrix);

        bk_gpu_global_lock();
        uint64_t tb0 = bk_port_get_time_ms();
        vret = vg_lite_blit(&dst_buf, &src_buf, &matrix,
                            VG_LITE_BLEND_NONE, 0, VG_LITE_FILTER_BI_LINEAR);
        if (vret == VG_LITE_SUCCESS) {
            vret = vg_lite_finish();
        }
        blit_ms = (uint32_t)(bk_port_get_time_ms() - tb0);
        bk_gpu_global_unlock();
        if (vret != VG_LITE_SUCCESS) {
            VHW_LOGE("VG-Lite direct compressed blit failed ret=%d\r\n", (int)vret);
            frame_failed = true;
        }
    } else {
        const uint16_t flexa_lines = s_vhw.strip_lines ? s_vhw.strip_lines : VHW_FLEXA_LINES;
        strip_count = (uint32_t)output_height / (uint32_t)flexa_lines;

        if (rotate == 90U || rotate == 270U) {
            dst_buf.width = flexa_lines;
            dst_buf.height = output_width;
        } else {
            dst_buf.width = output_width;
            dst_buf.height = flexa_lines;
        }
        dst_buf.format = VG_LITE_BGRA8888;
        dst_buf.compress_mode = VG_LITE_DEC_HV_SAMPLE;
        dst_buf.tiled = VG_LITE_TILED;
        dst_buf.screen_copy = 1U;

        s_vhw.strip_dma.dst_idx = 0U;
        vret = vg_lite_allocate_with_data(&dst_buf,
                                          (void *)(uintptr_t)s_vhw.strip_dma.buffers[0],
                                          NULL, NULL, NULL);
        if (vret != VG_LITE_SUCCESS) {
            (void)vg_lite_free_without_free_data(&src_buf);
            vhw_nv12_release(nv12_slot);
            s_vhw.stats.gpu_errors++;
            VHW_LOGE("VG-Lite wrap compressed strip dst failed ret=%d\r\n", (int)vret);
            vhw_dpu_free_cb(dst_fb);
            return BK_ERR_IO;
        }

        vg_lite_matrix_t matrix;
        vg_lite_identity(&matrix);
        if (rotate != 0U) {
            vg_lite_rotate((float)rotate, &matrix);
        }
        vg_lite_scale((float)output_width / (float)fw,
                      (float)output_height / (float)fh, &matrix);

        bk_gpu_global_lock();
        for (uint32_t strip_index = 1U; strip_index <= strip_count; ++strip_index) {
            if (rotate == 0U) {
                matrix.m[1][2] = -((float)(strip_index - 1U) * (float)flexa_lines);
            } else if (rotate == 90U) {
                matrix.m[0][2] = ((float)strip_index * (float)flexa_lines);
            } else {
                matrix.m[0][2] = -((float)(strip_index - 1U) * (float)flexa_lines);
                matrix.m[1][2] = (float)output_width;
            }

            uint64_t tb0 = bk_port_get_time_ms();
            vret = vg_lite_blit(&dst_buf, &src_buf, &matrix,
                                VG_LITE_BLEND_NONE, 0, VG_LITE_FILTER_BI_LINEAR);
            if (vret == VG_LITE_SUCCESS) {
                vret = vg_lite_finish();
            }
            blit_ms += (uint32_t)(bk_port_get_time_ms() - tb0);
            if (vret != VG_LITE_SUCCESS) {
                VHW_LOGE("VG-Lite compressed strip blit failed strip=%u ret=%d\r\n",
                         (unsigned)strip_index, (int)vret);
                frame_failed = true;
                break;
            }

            uint64_t td0 = bk_port_get_time_ms();
            if (rtos_get_semaphore(&s_vhw.strip_dma.transfer_sem, VHW_HPDMA_TMO_MS) != BK_OK) {
                dma_ms += (uint32_t)(bk_port_get_time_ms() - td0);
                VHW_LOGE("HPDMA strip wait timeout strip=%u\r\n", (unsigned)strip_index);
                frame_failed = true;
                break;
            }
            dma_ms += (uint32_t)(bk_port_get_time_ms() - td0);

            uint32_t src_addr = (uint32_t)(uintptr_t)dst_buf.memory;
            if (rotate == 90U || rotate == 270U) {
                uint32_t stride = (uint32_t)(output_height - flexa_lines) * VHW_PIXEL_BYTES;
                uint32_t ysize = (uint32_t)output_width / 4U;
                uint32_t xsize = (uint32_t)flexa_lines * VHW_PIXEL_BYTES;
                uint32_t offset = (rotate == 90U)
                    ? ((uint32_t)(output_height - strip_index * flexa_lines) * VHW_PIXEL_BYTES)
                    : ((strip_index - 1U) * (uint32_t)flexa_lines * VHW_PIXEL_BYTES);
                vhw_strip_dma_transfer(src_addr, dst_fb, offset, xsize, ysize, stride);
            } else {
                uint32_t offset = (strip_index - 1U) * s_vhw.strip_dma.strip_bytes;
                uint32_t xsize = (uint32_t)output_width * VHW_PIXEL_BYTES;
                uint32_t ysize = (uint32_t)flexa_lines / 4U;
                vhw_strip_dma_transfer(src_addr, dst_fb, offset, xsize, ysize, 0U);
            }

            s_vhw.strip_dma.dst_idx = 1U - s_vhw.strip_dma.dst_idx;
            dst_buf.memory = (vg_lite_pointer)(uintptr_t)s_vhw.strip_dma.buffers[s_vhw.strip_dma.dst_idx];
            dst_buf.address = (uint32_t)SOC_SRAM_PERI_ADDR(s_vhw.strip_dma.buffers[s_vhw.strip_dma.dst_idx]);
        }
        {
            uint64_t ts0 = bk_port_get_time_ms();
            if (!vhw_strip_dma_sync()) {
                frame_failed = true;
            }
            dma_ms += (uint32_t)(bk_port_get_time_ms() - ts0);
        }
        bk_gpu_global_unlock();
    }

    uint32_t gpu_ms = (uint32_t)(bk_port_get_time_ms() - tg0);

    (void)vg_lite_free_without_free_data(&dst_buf);
    (void)vg_lite_free_without_free_data(&src_buf);

    vhw_nv12_release(nv12_slot);

    if (frame_failed) {
        s_vhw.stats.gpu_errors++;
        s_vhw.stats.last_fb_wait_ms = fb_wait_ms;
        s_vhw.stats.last_blit_ms = blit_ms;
        s_vhw.stats.last_dma_ms = dma_ms;
        s_vhw.stats.last_gpu_ms = gpu_ms;
        s_vhw.stats.last_flush_ms = 0U;
        vhw_dpu_free_cb(dst_fb);
        return BK_ERR_IO;
    }

    uint64_t tf0 = bk_port_get_time_ms();
    avdk_err_t ferr = bk_display_flush((bk_display_ctlr_handle_t)s_vhw.cfg.dpu_handle,
                                       dst_fb, vhw_dpu_free_cb);
    uint32_t flush_ms = (uint32_t)(bk_port_get_time_ms() - tf0);
    if (ferr != AVDK_ERR_OK) {
        VHW_LOGE("bk_display_flush failed err=%d\r\n", (int)ferr);
        vhw_dpu_free_cb(dst_fb);
        return BK_ERR_IO;
    }

    if (!s_vhw.ren_running) {
        s_vhw.stats.frames_decoded++;
        s_vhw.stats.last_decode_ms = dec_ms;
    }
    s_vhw.stats.frames_rendered++;
    s_vhw.stats.last_gpu_ms = gpu_ms;
    s_vhw.stats.last_fb_wait_ms = fb_wait_ms;
    s_vhw.stats.last_blit_ms = blit_ms;
    s_vhw.stats.last_dma_ms = dma_ms;
    s_vhw.stats.last_flush_ms = flush_ms;

    if (gpu_ms >= 55U || fb_wait_ms >= 5U || flush_ms >= 30U) {
        VHW_LOGI("GPU_SPIKE gpu=%u fb_wait=%u blit=%u dma=%u flush=%u strips=%u size=%ux%u\r\n",
                 (unsigned)gpu_ms, (unsigned)fb_wait_ms, (unsigned)blit_ms,
                 (unsigned)dma_ms, (unsigned)flush_ms, (unsigned)strip_count,
                 (unsigned)output_width, (unsigned)output_height);
    }
    return BK_OK;
}

static bk_err_t vhw_drain_latest(uint32_t first_tmo_ms, uint32_t dec_ms)
{
    uint16_t fw = 0U;
    uint16_t fh = 0U;
    uint32_t slot_dec_ms = dec_ms;
    int slot = vhw_nv12_dequeue(first_tmo_ms, &fw, &fh, &slot_dec_ms);
    if (slot < 0) {
        return BK_OK;
    }
    bk_h264_decode_out_frame_t frame;
    memset(&frame, 0, sizeof(frame));
    frame.data = s_vhw.pool->slots[slot].y_ptr;
    frame.data_len = s_vhw.pool->slots[slot].data_len ? s_vhw.pool->slots[slot].data_len : s_vhw.pool->yuv_size;
    frame.width = fw;
    frame.height = fh;
    return vhw_render_nv12_frame(&frame, slot_dec_ms, slot);
}

static bool vhw_is_dma_psram_buf(const void *ptr, size_t len)
{
    uintptr_t addr = (uintptr_t)ptr;
    if ((addr & 0x3FU) != 0U || len == 0U || addr > UINTPTR_MAX - len) {
        return false;
    }
#if defined(CONFIG_PSRAM_MEM_SLAB_CODED_ADDR) && defined(CONFIG_PSRAM_MEM_SLAB_CODED_SIZE)
    if (addr >= (uintptr_t)CONFIG_PSRAM_MEM_SLAB_CODED_ADDR &&
        (addr + len) <= (uintptr_t)CONFIG_PSRAM_MEM_SLAB_CODED_ADDR + (uintptr_t)CONFIG_PSRAM_MEM_SLAB_CODED_SIZE) {
        return true;
    }
#endif
#if defined(CONFIG_PSRAM_MEM_SLAB_UNCODED_ADDR) && defined(CONFIG_PSRAM_MEM_SLAB_UNCODED_SIZE)
    if (addr >= (uintptr_t)CONFIG_PSRAM_MEM_SLAB_UNCODED_ADDR &&
        (addr + len) <= (uintptr_t)CONFIG_PSRAM_MEM_SLAB_UNCODED_ADDR + (uintptr_t)CONFIG_PSRAM_MEM_SLAB_UNCODED_SIZE) {
        return true;
    }
#endif
    return false;
}

static bool vhw_peek_vcl_frame_type(const uint8_t *buf, size_t len, bool *is_idr, bool *is_ref)
{
    *is_idr = false;
    *is_ref = false;
    if (buf == NULL || len < 4U) {
        return false;
    }
    size_t scan = (len < VHW_PEEK_MAX_SCAN) ? len : VHW_PEEK_MAX_SCAN;
    size_t i = 0U;
    while (i + 3U < scan) {
        if (buf[i] == 0U && buf[i + 1U] == 0U && buf[i + 2U] == 1U) {
            uint8_t nal_hdr = buf[i + 3U];
            uint8_t type = nal_hdr & 0x1FU;
            if (type >= 1U && type <= 5U) {
                *is_idr = (type == 5U);
                *is_ref = (((nal_hdr >> 5U) & 0x3U) != 0U);
                return true;
            }
            i += 3U;
        } else {
            i++;
        }
    }
    return false;
}

bk_err_t bk_cp_video_hw_decode_and_render_with_prefix(const uint8_t *prefix,
                                                      size_t prefix_len,
                                                      const uint8_t *annexb,
                                                      size_t len)
{
    if (annexb == NULL || len == 0U || (prefix == NULL && prefix_len > 0U)) {
        return BK_ERR_INVALID_ARG;
    }
    if (!vhw_lock(500U)) {
        return BK_ERR_TIMEOUT;
    }
    if (!s_vhw.inited || s_vhw.vdec == NULL || s_vhw.pool == NULL) {
        vhw_unlock();
        return BK_ERR_INVALID_STATE;
    }

    if (!s_vhw.ren_running) {
        (void)vhw_drain_latest(0U, 0U);
    }

    bool is_idr = false;
    bool is_ref = false;
    if (!vhw_peek_vcl_frame_type(annexb, len, &is_idr, &is_ref)) {
        (void)vcdec_h264_recycle(s_vhw.vdec);
        s_vhw.skip_until_idr = true;
        s_vhw.stats.decode_errors++;
        vhw_unlock();
        return BK_ERR_IO;
    }
    if (s_vhw.skip_until_idr) {
        if (!is_idr) {
            vhw_unlock();
            return BK_OK;
        }
        s_vhw.skip_until_idr = false;
    }

    if (prefix_len > SIZE_MAX - len || (prefix_len + len) > SIZE_MAX - 128U) {
        s_vhw.stats.decode_errors++;
        vhw_unlock();
        return BK_ERR_INVALID_ARG;
    }
    size_t total_len = prefix_len + len;
    size_t flush_len = total_len;
    uint8_t *stream_ptr = NULL;
    if (prefix_len == 0U && vhw_is_dma_psram_buf(annexb, len)) {
        stream_ptr = (uint8_t *)annexb;
    } else {
        uint8_t *bs_buf = vhw_ensure_bs_buf(total_len);
        if (bs_buf == NULL) {
            s_vhw.stats.decode_errors++;
            vhw_unlock();
            return BK_ERR_NO_MEM;
        }
        if (prefix_len > 0U) {
            memcpy(bs_buf, prefix, prefix_len);
        }
        memcpy(bs_buf + prefix_len, annexb, len);
        memset(bs_buf + total_len, 0, 128U);
        flush_len = total_len + 128U;
        stream_ptr = bs_buf;
    }

#if CONFIG_L2_CACHE_ENABLE || CONFIG_DCACHE
    flush_dcache(stream_ptr, (long)flush_len);
#endif

    vcdec_h264_decode_config_t dcfg;
    memset(&dcfg, 0, sizeof(dcfg));
    dcfg.input_stream = stream_ptr;
    dcfg.input_stream_len = (uint32_t)total_len;
    dcfg.out_width = s_vhw.cfg.src_w;
    dcfg.out_height = s_vhw.cfg.src_h;
    dcfg.out_format = VCDEC_PP_OUT_NV12;
    /* Align with official SDK zerocopy pool mode (no segmented PP ring). */
    dcfg.segment_height = 0U;
    dcfg.segment_number = 0U;

    rtos_lock_mutex(&s_vhw.pool->lock);
    s_vhw.pool->last_acq_slot = -1;
    s_vhw.pool->last_acq_gen = 0U;
    rtos_unlock_mutex(&s_vhw.pool->lock);

    uint64_t t0 = bk_port_get_time_ms();
    vcdec_ret_e derr = vcdec_h264_decode_frame(s_vhw.vdec, &dcfg);
    uint32_t dec_ms = (uint32_t)(bk_port_get_time_ms() - t0);

    rtos_lock_mutex(&s_vhw.pool->lock);
    int slot = s_vhw.pool->last_acq_slot;
    uint32_t gen = s_vhw.pool->last_acq_gen;
    s_vhw.pool->last_acq_slot = -1;
    s_vhw.pool->last_acq_gen = 0U;
    rtos_unlock_mutex(&s_vhw.pool->lock);

    if (derr == VCDEC_HW_TIMEOUT) {
        if (slot >= 0) {
            vhw_fbpool_drop_imm_hold(slot, gen);
        }
        if (is_ref || is_idr) {
            (void)vcdec_h264_recycle(s_vhw.vdec);
            s_vhw.skip_until_idr = true;
            VHW_LOGE("frame drop: ref/IDR acquire timeout, recycle & skip until IDR\r\n");
        }
        vhw_unlock();
        return BK_OK;
    }

    if (derr != VCDEC_FRAME_READY && derr != VCDEC_OK) {
        if (slot >= 0) {
            vhw_fbpool_drop_imm_hold(slot, gen);
        }
        if (is_ref || is_idr) {
            (void)vcdec_h264_recycle(s_vhw.vdec);
            s_vhw.skip_until_idr = true;
        }
        s_vhw.stats.decode_errors++;
        VHW_LOGE("vcdec_h264_decode_frame failed err=%d len=%u\r\n", (int)derr, (unsigned)total_len);
        vhw_unlock();
        return BK_ERR_IO;
    }

    if (slot >= 0) {
        if (s_vhw.pool->slots[slot].frame_type == (uint8_t)VCDEC_H264_FRAME_B) {
            /* Unexpected B-frame: drop immediate hold and let vcdec publish in POC order. */
            s_vhw.stats.b_frames++;
            vhw_fbpool_drop_imm_hold(slot, gen);
        } else {
            vhw_fbpool_publish_immediate(slot, gen, dec_ms);
        }
    }

    if (s_vhw.ren_running) {
        s_vhw.last_dec_ms = dec_ms;
        s_vhw.stats.last_decode_ms = dec_ms;
        if (slot >= 0) {
            s_vhw.stats.frames_decoded++;
        }
        vhw_unlock();
        return BK_OK;
    }

    bk_err_t ret = vhw_drain_latest(0U, dec_ms);
    vhw_unlock();
    return ret;
}

bk_err_t bk_cp_video_hw_decode_and_render(const uint8_t *annexb, size_t len)
{
    return bk_cp_video_hw_decode_and_render_with_prefix(NULL, 0U, annexb, len);
}

void bk_cp_video_hw_get_stats(bk_cp_video_hw_stats_t *out)
{
    if (out == NULL) {
        return;
    }
    if (vhw_lock(200U)) {
        *out = s_vhw.stats;
        vhw_unlock();
    } else {
        *out = s_vhw.stats;
    }
}

void bk_cp_video_hw_deinit(void)
{
    if (!vhw_lock(5000U)) {
        return;
    }
    vhw_deinit_locked();
    vhw_unlock();
}

/* Built-in 640x480 H.264 Annex-B IDR test stream from SDK CherryUSB demo for hardware self-test */
#if defined(__has_include)
#if __has_include("cherryusb_h264.h")
#include "cherryusb_h264.h"
#define VHW_HAS_TEST_H264 1
#endif
#endif

bk_err_t bk_cp_video_hw_run_selftest(void *dpu_handle, uint16_t dst_w, uint16_t dst_h)
{
    if (dpu_handle == NULL || dst_w == 0U || dst_h == 0U) {
        return BK_ERR_INVALID_ARG;
    }
    if (!vhw_lock(200U)) {
        VHW_LOGE("VPU selftest refused: video pipeline lock busy\r\n");
        return BK_ERR_BUSY;
    }
    bool busy = s_vhw.inited || s_vhw.vdec_hw_on;
    vhw_unlock();
    if (busy) {
        VHW_LOGE("VPU selftest refused while CarPlay video pipeline is active\r\n");
        return BK_ERR_BUSY;
    }

#ifdef VHW_HAS_TEST_H264
    {
        size_t first_au_len = sizeof(cherryusb_h264);
        for (size_t i = 8U; i + 4U < sizeof(cherryusb_h264); ++i) {
            if (cherryusb_h264[i] == 0x00U && cherryusb_h264[i + 1U] == 0x00U &&
                cherryusb_h264[i + 2U] == 0x00U && cherryusb_h264[i + 3U] == 0x01U &&
                (cherryusb_h264[i + 4U] & 0x1FU) == 1U) {
                first_au_len = i;
                break;
            }
        }
        bk_h264_decode_ctlr_handle_t zdec = NULL;
        bk_h264_decode_frame_zerocopy_config_t zcfg = DEFAULT_H264_DECODE_FRAME_ZEROCOPY_CONFIG;
        zcfg.out_width = 640U;
        zcfg.out_height = 480U;
        zcfg.out_format = BK_PIXEL_FORMAT_NV12;
        uint8_t *bs = (uint8_t *)bk_frame_buffer_malloc(MEM_SLAB_HEAP_CODED, (uint32_t)first_au_len);
        if (bs != NULL &&
            bk_h264_decode_frame_zerocopy_ctlr_new(&zdec, &zcfg) == AVDK_ERR_OK &&
            bk_h264_decode_init(zdec) == AVDK_ERR_OK &&
            bk_h264_decode_open(zdec) == AVDK_ERR_OK) {
            memcpy(bs, cherryusb_h264, first_au_len);
            bk_h264_decode_input_t in = { .stream = bs, .stream_len = (uint32_t)first_au_len };
            uint64_t t0 = bk_port_get_time_ms();
            avdk_err_t dr = bk_h264_decode_frame(zdec, &in);
            (void)bk_h264_decode_ioctl(zdec, BK_H264_DECODE_IOCTL_FLUSH, NULL);
            bk_h264_decode_dequeue_t dq;
            memset(&dq, 0, sizeof(dq));
            dq.timeout_ms = 500U;
            avdk_err_t qr = (dr == AVDK_ERR_OK) ? bk_h264_decode_ioctl(zdec, BK_H264_DECODE_IOCTL_DEQUEUE, &dq) : dr;
            uint32_t dec_ms = (uint32_t)(bk_port_get_time_ms() - t0);
            if (qr == AVDK_ERR_OK && dq.frame.data != NULL) {
                VHW_LOGI("VPU_H264_SELFTEST PASS: au=%uB -> %ux%u NV12 (%uB) in %u ms\r\n",
                         (unsigned)first_au_len, (unsigned)dq.frame.width, (unsigned)dq.frame.height,
                         (unsigned)dq.frame.data_len, (unsigned)dec_ms);
                (void)bk_h264_decode_ioctl(zdec, BK_H264_DECODE_IOCTL_RELEASE, &dq.frame);
            } else {
                VHW_LOGE("VPU_H264_SELFTEST failed dr=%d qr=%d\r\n", (int)dr, (int)qr);
            }
        }
        if (zdec != NULL) {
            (void)bk_h264_decode_close(zdec);
            (void)bk_h264_decode_deinit(zdec);
            (void)bk_h264_decode_delete(zdec);
        }
        if (bs != NULL) {
            bk_frame_buffer_free(bs);
        }
    }
#endif

    if (!vhw_ensure_gpu()) {
        return BK_ERR_IO;
    }
    const uint16_t sw = 1280U, sh = 720U;
    uint32_t src_bytes = (uint32_t)sw * (uint32_t)sh * 2U;
    uint32_t dst_bytes = (uint32_t)dst_w * (uint32_t)dst_h * 2U;
    uint16_t *src_fb = (uint16_t *)bk_frame_buffer_malloc(MEM_SLAB_HEAP_UNCODED, src_bytes);
    uint16_t *dst_fb = (uint16_t *)bk_frame_buffer_malloc(MEM_SLAB_HEAP_UNCODED, dst_bytes);
    if (src_fb == NULL || dst_fb == NULL) {
        if (src_fb) bk_frame_buffer_free(src_fb);
        if (dst_fb) bk_frame_buffer_free(dst_fb);
        return BK_ERR_NO_MEM;
    }
    for (uint16_t y = 0U; y < sh; ++y) {
        uint16_t *row = src_fb + (size_t)y * sw;
        for (uint16_t x = 0U; x < sw; ++x) {
            bool right = (x >= sw / 2U);
            bool bottom = (y >= sh / 2U);
            row[x] = (!bottom && !right) ? 0xF800U :
                     (!bottom && right)  ? 0x07E0U :
                     (bottom && !right)  ? 0x001FU : 0xFFE0U;
        }
    }
#if CONFIG_L2_CACHE_ENABLE || CONFIG_DCACHE
    flush_dcache(src_fb, (long)src_bytes);
#endif
    vg_lite_buffer_t sb, db;
    memset(&sb, 0, sizeof(sb));
    memset(&db, 0, sizeof(db));
    sb.width = sw; sb.height = sh; sb.format = VG_LITE_RGB565; sb.stride = sw * 2U;
    sb.memory = src_fb; sb.address = (uint32_t)(uintptr_t)src_fb; sb.tiled = VG_LITE_LINEAR;
    db.width = dst_w; db.height = dst_h; db.format = VG_LITE_RGB565; db.stride = dst_w * 2U;
    db.memory = dst_fb; db.address = (uint32_t)(uintptr_t)dst_fb; db.tiled = VG_LITE_LINEAR;

    vg_lite_matrix_t m;
    vg_lite_identity(&m);
    vg_lite_translate((vg_lite_float_t)dst_w, 0.0f, &m);
    vg_lite_rotate(90.0f, &m);
    vg_lite_scale((vg_lite_float_t)dst_h / (vg_lite_float_t)sw,
                  (vg_lite_float_t)dst_w / (vg_lite_float_t)sh, &m);

    uint64_t t0 = bk_port_get_time_ms();
    bk_gpu_global_lock();
    vg_lite_error_t vret = vg_lite_blit(&db, &sb, &m, VG_LITE_BLEND_NONE, 0, VG_LITE_FILTER_BI_LINEAR);
    vg_lite_error_t fret = (vret == VG_LITE_SUCCESS) ? vg_lite_finish() : vret;
    bk_gpu_global_unlock();
    uint32_t gpu_ms = (uint32_t)(bk_port_get_time_ms() - t0);
    bk_frame_buffer_free(src_fb);
    if (vret != VG_LITE_SUCCESS || fret != VG_LITE_SUCCESS) {
        VHW_LOGE("VGLITE_ROT90_SELFTEST failed vret=%d fret=%d\r\n", (int)vret, (int)fret);
        bk_frame_buffer_free(dst_fb);
        return BK_ERR_IO;
    }
#if CONFIG_L2_CACHE_ENABLE || CONFIG_DCACHE
    flush_dcache(dst_fb, (long)dst_bytes);
#endif
    avdk_err_t ferr = bk_display_flush((bk_display_ctlr_handle_t)dpu_handle, dst_fb, vhw_dpu_free_cb);
    if (ferr != AVDK_ERR_OK) {
        bk_frame_buffer_free(dst_fb);
        return BK_ERR_IO;
    }
    VHW_LOGI("VGLITE_ROT90_SELFTEST PASS: 1280x720 -> rot90 -> %ux%u in %u ms (DPU flushed)\r\n",
             (unsigned)dst_w, (unsigned)dst_h, (unsigned)gpu_ms);
    return BK_OK;
}

#else

bk_err_t bk_cp_video_hw_init(const bk_cp_video_hw_cfg_t *cfg)
{
    (void)cfg;
    return BK_ERR_NOT_SUPPORTED;
}

bk_err_t bk_cp_video_hw_decode_and_render_with_prefix(const uint8_t *prefix,
                                                      size_t prefix_len,
                                                      const uint8_t *annexb,
                                                      size_t len)
{
    (void)prefix;
    (void)prefix_len;
    (void)annexb;
    (void)len;
    return BK_ERR_NOT_SUPPORTED;
}

bk_err_t bk_cp_video_hw_decode_and_render(const uint8_t *annexb, size_t len)
{
    (void)annexb;
    (void)len;
    return BK_ERR_NOT_SUPPORTED;
}

void bk_cp_video_hw_get_stats(bk_cp_video_hw_stats_t *out)
{
    if (out != NULL) {
        memset(out, 0, sizeof(*out));
    }
}

void bk_cp_video_hw_deinit(void)
{
}

bk_err_t bk_cp_video_hw_run_selftest(void *dpu_handle, uint16_t dst_w, uint16_t dst_h)
{
    (void)dpu_handle;
    (void)dst_w;
    (void)dst_h;
    return BK_ERR_NOT_SUPPORTED;
}

#endif
