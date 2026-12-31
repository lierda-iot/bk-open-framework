/* SPDX-License-Identifier: Apache-2.0 */
#include "bk_private/bk_init.h"
#include <bk_private/bk_cli.h>
#include <components/log.h>
#include <components/netif.h>
#include <components/system.h>
#include <driver/gpio.h>
#include <modules/wifi.h>
#include <os/mem.h>
#include <os/os.h>
#include "gpio_driver.h"
#if CONFIG_EASY_FLASH
#include "bk_ef.h"
#endif

#include <components/bk_display.h>
#include <components/bk_display_bus.h>
#include <components/bk_frame_buffer.h>
#include <components/bk_lcd_panel.h>
#include "lv_vendor.h"
#include "lvgl.h"
#include "media_service.h"

#if CONFIG_TP
#include <driver/drv_tp.h>
#endif

#include "bk_board.h"
#include "bk_core_event.h"
#include "bk_http_vfs.h"
#include "bk_of_net.h"
#include "bk_port_cache.h"
#include "bk_port_mem.h"
#include "bk_port_os.h"
#include "bk_video_push.h"
#include "bk_softap_prov.h"
#include "bk_kv_storage.h"
#include "qrcode.h"
#include "video_push_player.h"

#include <stdio.h>
#include <string.h>
#if defined(__ARM_FEATURE_MVE) && (__ARM_FEATURE_MVE & 1)
#include <arm_mve.h>
#endif

#if defined(__has_include)
#if __has_include("board_pins.h")
#include "board_pins.h"
#endif
#endif

#ifndef BOARD_PIN_PERIPH_3V3
#define BOARD_PIN_PERIPH_3V3 (-1)
#endif
#ifndef BOARD_LCD_PIN_RESET
#define BOARD_LCD_PIN_RESET (-1)
#endif
#ifndef BOARD_LCD_PIN_BACKLIGHT
#define BOARD_LCD_PIN_BACKLIGHT (-1)
#endif
#ifndef BOARD_LCD_BACKLIGHT_ACTIVE_LOW
#define BOARD_LCD_BACKLIGHT_ACTIVE_LOW 1
#endif

extern const bk_display_dsi_panel_t lcd_device_jd9855_mipi_320x385;
extern int demo_sta_app_init(char *oob_ssid, char *connect_key);

#define TAG "video_push"
#define LOGI(...) BK_LOGI(TAG, ##__VA_ARGS__)
#define LOGW(...) BK_LOGW(TAG, ##__VA_ARGS__)
#define LOGE(...) BK_LOGE(TAG, ##__VA_ARGS__)

#define DISP_W          320
#define DISP_H          385
#define DISP_COMP_W     ((DISP_W + 15) & ~15)
#define DISP_COMP_H     ((DISP_H + 3) & ~3)
#define UI_W            385
#define UI_H            320
#define QR_CANVAS_SIZE  180
#define QR_QUIET_MODS   2
#define VID_CANVAS_W    320
#define VID_CANVAS_H    180
#define VID_BUF_COUNT   3
#define LV_DRAW_BUF_SZ  (128U * 1024U)

static bk_display_bus_handle_t s_dsi_bus = NULL;
static bk_avdk_lcd_panel_handle_t s_panel = NULL;
static bk_display_ctlr_handle_t s_dpu = NULL;
static bool s_display_ready = false;

static lv_obj_t *s_title_lbl = NULL;
static lv_obj_t *s_qr_canvas = NULL;
static lv_obj_t *s_vid_canvas = NULL;
static lv_obj_t *s_info_lbl = NULL;
static lv_obj_t *s_hint_lbl = NULL;
static lv_obj_t *s_btn_rewifi = NULL;
static lv_obj_t *s_btn_exit = NULL;
static uint16_t *s_qr_buf = NULL;
static uint16_t *s_vid_bufs[VID_BUF_COUNT] = {NULL, NULL, NULL};
static uint32_t s_vid_buf_clear_gen[VID_BUF_COUNT] = {0U, 0U, 0U};
static uint32_t s_vid_clear_gen = 0U;
static uint32_t s_vid_last_src_w = 0U;
static uint32_t s_vid_last_src_h = 0U;
static int8_t s_vid_disp_idx = 0;
static int8_t s_vid_ready_idx = -1;
static bool s_vid_visible = false;
static bool s_vid_accept_frames = false;

static bk_storage_handle_t s_storage = NULL;
static bk_event_loop_handle_t s_ev_loop = NULL;
static bk_net_handle_t s_net = NULL;
static bk_push_server_handle_t s_push = NULL;
static bk_port_mutex_t s_cmd_lock = NULL;

static char s_active_ip[32] = {0};
static char s_device_name[32] = "BK-Robot";
static volatile bool s_prov_cred_ready = false;
static char s_prov_ssid[BK_NET_MAX_SSID_LEN + 1U] = {0};
static char s_prov_psk[BK_NET_MAX_PSK_LEN + 1U] = {0};

static volatile bool s_cli_wifi_req = false;
static char s_cli_wifi_ssid[BK_NET_MAX_SSID_LEN + 1U] = {0};
static char s_cli_wifi_psk[BK_NET_MAX_PSK_LEN + 1U] = {0};
static volatile bool s_cli_play_req = false;
static char s_cli_play_url[BK_PUSH_URL_MAX_LEN + 1U] = {0};
static volatile bool s_cli_stop_req = false;
static volatile bool s_cli_reset_tok_req = false;
static volatile bool s_ui_rewifi_req = false;
static uint32_t s_cli_session = 1000U;

static void lvgl_flush_cb(void *args, void *frame_buffer, int (*cb)(void *args))
{
    bk_display_ctlr_handle_t dpu = (args != NULL) ? *(bk_display_ctlr_handle_t *)args : NULL;
    if (dpu == NULL) {
        if (cb != NULL) {
            cb(frame_buffer);
        }
        return;
    }
    bk_display_flush(dpu, frame_buffer, cb);
}

static void set_gpio_out(int gpio, bool high)
{
    if (gpio < 0) {
        return;
    }
    gpio_dev_unmap((gpio_id_t)gpio);
    bk_gpio_disable_pull((gpio_id_t)gpio);
    bk_gpio_enable_output((gpio_id_t)gpio);
    if (high) {
        bk_gpio_set_output_high((gpio_id_t)gpio);
    } else {
        bk_gpio_set_output_low((gpio_id_t)gpio);
    }
}

static void render_qr_to_buf(esp_qrcode_handle_t qrcode)
{
    if (qrcode == NULL || s_qr_buf == NULL) {
        return;
    }

    int qr_size = esp_qrcode_get_size(qrcode);
    int total_mods = qr_size + 2 * QR_QUIET_MODS;
    int scale = QR_CANVAS_SIZE / total_mods;
    if (scale < 1) {
        scale = 1;
    }
    int qr_px = total_mods * scale;
    int offset = (QR_CANVAS_SIZE - qr_px) / 2;

    for (int i = 0; i < QR_CANVAS_SIZE * QR_CANVAS_SIZE; i++) {
        s_qr_buf[i] = 0xFFFFU;
    }

    for (int y = 0; y < qr_size; y++) {
        for (int x = 0; x < qr_size; x++) {
            if (!esp_qrcode_get_module(qrcode, x, y)) {
                continue;
            }
            int px0 = offset + (x + QR_QUIET_MODS) * scale;
            int py0 = offset + (y + QR_QUIET_MODS) * scale;
            for (int dy = 0; dy < scale; dy++) {
                int py = py0 + dy;
                if (py < 0 || py >= QR_CANVAS_SIZE) {
                    continue;
                }
                uint16_t *row = &s_qr_buf[py * QR_CANVAS_SIZE];
                for (int dx = 0; dx < scale; dx++) {
                    int px = px0 + dx;
                    if (px >= 0 && px < QR_CANVAS_SIZE) {
                        row[px] = 0x0000U;
                    }
                }
            }
        }
    }
}

static void ui_set_exit_btn_visible_locked(bool show)
{
    if (s_btn_exit == NULL) {
        return;
    }
    if (show) {
        lv_obj_remove_flag(s_btn_exit, LV_OBJ_FLAG_HIDDEN);
    } else {
        lv_obj_add_flag(s_btn_exit, LV_OBJ_FLAG_HIDDEN);
    }
}

static uint32_t s_last_rewifi_ms = 0U;

static void on_btn_rewifi_cb(lv_event_t *e)
{
    (void)e;
    uint32_t now = (uint32_t)rtos_get_time();
    if ((now - s_last_rewifi_ms) < 1500U || bk_softap_prov_is_running()) {
        return;
    }
    s_last_rewifi_ms = now;
    LOGI("[UI] Re-WiFi button clicked\r\n");
    bk_http_vfs_abort_active();
    s_ui_rewifi_req = true;
}

static void on_btn_exit_cb(lv_event_t *e)
{
    (void)e;
    LOGI("[UI] Exit Video button clicked\r\n");
    bk_http_vfs_abort_active();
    s_cli_stop_req = true;
}

static void ui_show_screen(const char *title, const char *qr_text,
                           const char *info_text, const char *hint_text,
                           bool show_exit_btn)
{
    if (!s_display_ready) {
        return;
    }

    bool has_qr = (qr_text != NULL && qr_text[0] != '\0');

    /* Gate off video frame publishing and drop any pending decoded frame before hiding video canvas */
    uint32_t flags = rtos_enter_critical();
    s_vid_accept_frames = false;
    s_vid_ready_idx = -1;
    rtos_exit_critical(flags);

    lv_vendor_disp_lock();
    if (s_vid_canvas != NULL) {
        lv_obj_add_flag(s_vid_canvas, LV_OBJ_FLAG_HIDDEN);
        s_vid_visible = false;
    }
    if (s_qr_canvas != NULL) {
        /* Hide QR canvas while regenerating s_qr_buf outside the LVGL lock */
        lv_obj_add_flag(s_qr_canvas, LV_OBJ_FLAG_HIDDEN);
    }
    if (s_title_lbl != NULL && title != NULL) {
        lv_label_set_text(s_title_lbl, title);
    }
    if (s_info_lbl != NULL && info_text != NULL) {
        lv_label_set_text(s_info_lbl, info_text);
    }
    if (s_hint_lbl != NULL && hint_text != NULL) {
        lv_label_set_text(s_hint_lbl, hint_text);
    }
    ui_set_exit_btn_visible_locked(show_exit_btn);
    lv_vendor_disp_unlock();

    if (has_qr && s_qr_canvas != NULL && s_qr_buf != NULL) {
        esp_qrcode_config_t cfg = ESP_QRCODE_CONFIG_DEFAULT();
        cfg.display_func = render_qr_to_buf;
        cfg.qrcode_ecc_level = ESP_QRCODE_ECC_MED;
        (void)esp_qrcode_generate(&cfg, qr_text);

        lv_vendor_disp_lock();
        if (!s_vid_accept_frames) {
            lv_obj_remove_flag(s_qr_canvas, LV_OBJ_FLAG_HIDDEN);
            lv_obj_invalidate(s_qr_canvas);
        }
        lv_vendor_disp_unlock();
    }
}

static void vid_frame_timer_cb(lv_timer_t *t)
{
    (void)t;
    if (!s_display_ready || s_vid_canvas == NULL) {
        return;
    }
    int8_t next = -1;
    uint32_t flags = rtos_enter_critical();
    if (s_vid_accept_frames && s_vid_ready_idx >= 0) {
        next = s_vid_ready_idx;
        s_vid_ready_idx = -1;
        s_vid_disp_idx = next;
    }
    rtos_exit_critical(flags);

    if (next < 0 || s_vid_bufs[next] == NULL) {
        return;
    }
    if (s_qr_canvas != NULL) {
        lv_obj_add_flag(s_qr_canvas, LV_OBJ_FLAG_HIDDEN);
    }
    lv_canvas_set_buffer(s_vid_canvas, s_vid_bufs[next],
                         VID_CANVAS_W, VID_CANVAS_H, LV_COLOR_FORMAT_RGB565);
    if (!s_vid_visible) {
        lv_obj_remove_flag(s_vid_canvas, LV_OBJ_FLAG_HIDDEN);
        s_vid_visible = true;
    }
    lv_obj_invalidate(s_vid_canvas);
}

#define NV12_LUT_BIAS 320
static bool s_nv12_lut_ready = false;
static int16_t s_y_lut[256];
static int16_t s_rv_lut[256];
static int16_t s_gu_lut[256];
static int16_t s_gv_lut[256];
static int16_t s_bu_lut[256];
static uint8_t s_clip_u8[896];

static void init_nv12_luts(void)
{
    if (s_nv12_lut_ready) {
        return;
    }
    for (int i = 0; i < 256; i++) {
        s_y_lut[i] = (int16_t)(((298 * (i - 16) + 128) >> 8) + NV12_LUT_BIAS);
        s_rv_lut[i] = (int16_t)((409 * (i - 128)) >> 8);
        s_gu_lut[i] = (int16_t)((-100 * (i - 128)) >> 8);
        s_gv_lut[i] = (int16_t)((-208 * (i - 128)) >> 8);
        s_bu_lut[i] = (int16_t)((516 * (i - 128)) >> 8);
    }
    for (int i = 0; i < (int)sizeof(s_clip_u8); i++) {
        int v = i - NV12_LUT_BIAS;
        s_clip_u8[i] = (v < 0) ? 0U : (v > 255) ? 255U : (uint8_t)v;
    }
    s_nv12_lut_ready = true;
}

__attribute__((optimize("O3")))
static void fast_burst_copy_u32(void *dst_p, const void *src_p, uint32_t bytes)
{
    if ((((uintptr_t)dst_p | (uintptr_t)src_p | bytes) & 3U) == 0U) {
        uint32_t *d = (uint32_t *)dst_p;
        const uint32_t *s = (const uint32_t *)src_p;
        uint32_t w = bytes >> 2U;
        while (w >= 4U) {
            uint32_t a = s[0], b = s[1], c = s[2], e = s[3];
            d[0] = a; d[1] = b; d[2] = c; d[3] = e;
            s += 4;
            d += 4;
            w -= 4U;
        }
        while (w-- > 0U) {
            *d++ = *s++;
        }
        return;
    }
    memcpy(dst_p, src_p, bytes);
}

#if defined(__ARM_FEATURE_MVE) && (__ARM_FEATURE_MVE & 1)
/* BT.601 limited-range scaled by 32 (>>5): fits strictly within int16 with zero overflow */
__attribute__((always_inline))
static inline uint16x8_t mve_yuv_to_rgb565_x8(int16x8_t y16, int16x8_t u16, int16x8_t v16)
{
    const int16x8_t vzero = vdupq_n_s16(0);
    const int16x8_t v255 = vdupq_n_s16(255);
    const uint16x8_t vf8 = vdupq_n_u16(0xF8U);
    const uint16x8_t vfc = vdupq_n_u16(0xFCU);

    int16x8_t c = vaddq_n_s16(vmulq_n_s16(vsubq_n_s16(y16, 16), 37), 16);
    int16x8_t r = vshrq_n_s16(vaddq_s16(c, vmulq_n_s16(v16, 51)), 5);
    int16x8_t g = vshrq_n_s16(vsubq_s16(vsubq_s16(c, vmulq_n_s16(u16, 13)),
                                        vmulq_n_s16(v16, 26)), 5);
    int16x8_t b = vshrq_n_s16(vaddq_s16(c, vmulq_n_s16(u16, 65)), 5);

    uint16x8_t ru = vreinterpretq_u16_s16(vminq_s16(vmaxq_s16(r, vzero), v255));
    uint16x8_t gu = vreinterpretq_u16_s16(vminq_s16(vmaxq_s16(g, vzero), v255));
    uint16x8_t bu = vreinterpretq_u16_s16(vminq_s16(vmaxq_s16(b, vzero), v255));

    return vorrq_u16(
        vorrq_u16(vshlq_n_u16(vandq_u16(ru, vf8), 8),
                  vshlq_n_u16(vandq_u16(gu, vfc), 3)),
        vshrq_n_u16(bu, 3));
}
#endif

/* Fast NV12 -> RGB565 aspect-preserving scaler into 320x180 triple-buffered mailbox.
 * Never blocks on lv_vendor_disp_lock(); LVGL consumes the latest ready slot on its own timer.
 * Uses MVE box-filtered fast paths for 2x (360P) and 4x (720P), and 1280B SRAM line buffers
 * for arbitrary resolutions (including 480P 854x480) to avoid byte-wise PSRAM traffic. */
__attribute__((optimize("O3")))
static void on_video_frame_nv12(const uint8_t *nv12, uint32_t src_w, uint32_t src_h,
                                uint64_t pts_ms, void *user_ctx)
{
    (void)pts_ms;
    (void)user_ctx;
    if (!s_display_ready || nv12 == NULL || src_w == 0U || src_h == 0U ||
        s_vid_bufs[0] == NULL || s_vid_bufs[1] == NULL || s_vid_bufs[2] == NULL ||
        s_vid_canvas == NULL) {
        return;
    }
    uint32_t flags = rtos_enter_critical();
    bool accept = s_vid_accept_frames;
    rtos_exit_critical(flags);
    if (!accept) {
        return;
    }
    uint32_t t0_ms = (uint32_t)rtos_get_time();
    if (!s_nv12_lut_ready) {
        init_nv12_luts();
    }

    uint32_t dst_w = VID_CANVAS_W;
    uint32_t dst_h = (src_h * dst_w) / src_w;
    if (dst_h > VID_CANVAS_H) {
        dst_h = VID_CANVAS_H;
        dst_w = (src_w * dst_h) / src_h;
    }
    if (dst_w == 0U || dst_h == 0U) {
        return;
    }
    uint32_t off_x = (VID_CANVAS_W - dst_w) / 2U;
    uint32_t off_y = (VID_CANVAS_H - dst_h) / 2U;

    /* Pick a slot guaranteed neither displayed by LVGL nor pending in mailbox */
    int8_t write_idx = 0;
    flags = rtos_enter_critical();
    for (int8_t i = 0; i < VID_BUF_COUNT; i++) {
        if (i != s_vid_disp_idx && i != s_vid_ready_idx) {
            write_idx = i;
            break;
        }
    }
    rtos_exit_critical(flags);

    uint16_t *dst = s_vid_bufs[write_idx];
    if (src_w != s_vid_last_src_w || src_h != s_vid_last_src_h) {
        s_vid_last_src_w = src_w;
        s_vid_last_src_h = src_h;
        s_vid_clear_gen++;
    }
    if ((off_y > 0U || off_x > 0U) && s_vid_buf_clear_gen[write_idx] != s_vid_clear_gen) {
        memset(dst, 0, (size_t)VID_CANVAS_W * (size_t)VID_CANVAS_H * sizeof(uint16_t));
        s_vid_buf_clear_gen[write_idx] = s_vid_clear_gen;
    }

    const uint8_t *y_plane = nv12;
    const uint8_t *uv_plane = nv12 + (size_t)src_w * (size_t)src_h;
    uint32_t step_x = (src_w << 16U) / dst_w;
    uint32_t step_y = (src_h << 16U) / dst_h;
    /* 1280-byte SRAM line buffers cover 480P (854px) and 720P (1280px); single-threaded decoder callback */
    static uint32_t y_line_u32[320];
    static uint32_t uv_line_u32[320];
    static uint32_t out_line_u32[VID_CANVAS_W / 2U];
    uint8_t *y_line = (uint8_t *)y_line_u32;
    uint8_t *uv_line = (uint8_t *)uv_line_u32;
    uint16_t *out_line = (uint16_t *)out_line_u32;
    bool use_line_buf = (src_w <= sizeof(y_line_u32));
    bool fast_2x = (src_w == dst_w * 2U && src_h == dst_h * 2U);
    bool fast_4x = (src_w == dst_w * 4U && src_h == dst_h * 4U);
    uint32_t last_uv_row = 0xFFFFFFFFU;

    for (uint32_t dy = 0U; dy < dst_h; dy++) {
        uint32_t sy = fast_2x ? (dy << 1U) : fast_4x ? (dy << 2U) : ((dy * step_y) >> 16U);
        uint32_t uv_y = sy >> 1U;
        const uint8_t *y_row = y_plane + (size_t)sy * (size_t)src_w;
        const uint8_t *uv_row = uv_plane + (size_t)uv_y * (size_t)src_w;
        uint16_t *out_row = dst + (size_t)(off_y + dy) * (size_t)VID_CANVAS_W + off_x;
#if defined(__ARM_FEATURE_MVE) && (__ARM_FEATURE_MVE & 1)
        if (fast_2x && ((dst_w & 7U) == 0U)) {
            const uint8_t *yp0 = y_row;
            const uint8_t *yp1 = y_row + src_w;
            const uint8_t *uvp = uv_row;
            uint16_t *op = out_row;
            uint32_t chunks = dst_w >> 3U;
            for (uint32_t i = 0U; i < chunks; i++) {
                /* 2x2 box-filtered luma reduces aliasing on small UI text/subtitles */
                uint8x16_t ym = vhaddq_u8(vld1q_u8(yp0), vld1q_u8(yp1));
                int16x8_t y16 = vreinterpretq_s16_u16(
                    vrhaddq_u16(vmovlbq_u8(ym), vmovltq_u8(ym)));
                uint8x16_t uv_raw = vld1q_u8(uvp);
                int16x8_t u16 = vsubq_n_s16(vreinterpretq_s16_u16(vmovlbq_u8(uv_raw)), 128);
                int16x8_t v16 = vsubq_n_s16(vreinterpretq_s16_u16(vmovltq_u8(uv_raw)), 128);

                vst1q_u16(op, mve_yuv_to_rgb565_x8(y16, u16, v16));
                yp0 += 16;
                yp1 += 16;
                uvp += 16;
                op += 8;
            }
            continue;
        }
        if (fast_4x && ((dst_w & 15U) == 0U)) {
            const uint8_t *yp0 = y_row;
            const uint8_t *yp2 = y_row + (size_t)src_w * 2U;
            const uint8_t *uvp0 = uv_row;
            const uint8_t *uvp1 = uv_row + src_w;
            uint16_t *op = out_row;
            uint32_t chunks = dst_w >> 4U;
            for (uint32_t i = 0U; i < chunks; i++) {
                /* 64-byte stride-4 deinterleave produces 16 averaged output pixels per iteration */
                uint8x16x4_t y4a = vld4q_u8(yp0);
                uint8x16x4_t y4b = vld4q_u8(yp2);
                uint8x16_t ym = vhaddq_u8(vhaddq_u8(y4a.val[0], y4a.val[2]),
                                          vhaddq_u8(y4b.val[0], y4b.val[2]));
                uint8x16x4_t uv4a = vld4q_u8(uvp0);
                uint8x16x4_t uv4b = vld4q_u8(uvp1);
                uint8x16_t um = vhaddq_u8(vhaddq_u8(uv4a.val[0], uv4a.val[2]),
                                          vhaddq_u8(uv4b.val[0], uv4b.val[2]));
                uint8x16_t vm = vhaddq_u8(vhaddq_u8(uv4a.val[1], uv4a.val[3]),
                                          vhaddq_u8(uv4b.val[1], uv4b.val[3]));

                int16x8_t ye = vreinterpretq_s16_u16(vmovlbq_u8(ym));
                int16x8_t ue = vsubq_n_s16(vreinterpretq_s16_u16(vmovlbq_u8(um)), 128);
                int16x8_t ve = vsubq_n_s16(vreinterpretq_s16_u16(vmovlbq_u8(vm)), 128);
                uint16x8_t rgb_e = mve_yuv_to_rgb565_x8(ye, ue, ve);

                int16x8_t yo = vreinterpretq_s16_u16(vmovltq_u8(ym));
                int16x8_t uo = vsubq_n_s16(vreinterpretq_s16_u16(vmovltq_u8(um)), 128);
                int16x8_t vo = vsubq_n_s16(vreinterpretq_s16_u16(vmovltq_u8(vm)), 128);
                uint16x8_t rgb_o = mve_yuv_to_rgb565_x8(yo, uo, vo);

                uint16x8x2_t out_pair = {{rgb_e, rgb_o}};
                vst2q_u16(op, out_pair);
                yp0 += 64;
                yp2 += 64;
                uvp0 += 64;
                uvp1 += 64;
                op += 16;
            }
            continue;
        }
#endif
        if (use_line_buf) {
            fast_burst_copy_u32(y_line, y_row, src_w);
            y_row = y_line;
            if (uv_y != last_uv_row) {
                fast_burst_copy_u32(uv_line, uv_row, src_w);
                last_uv_row = uv_y;
            }
            uv_row = uv_line;
        }
        if (fast_2x && ((dst_w & 1U) == 0U)) {
            const uint8_t *yp = y_row;
            const uint8_t *uvp = uv_row;
            uint32_t *out32 = out_line_u32;
            uint32_t pairs = dst_w >> 1U;
            for (uint32_t i = 0U; i < pairs; i++) {
                int y0 = s_y_lut[yp[0]];
                uint8_t u0 = uvp[0];
                uint8_t v0 = uvp[1];
                uint16_t r0 = s_clip_u8[y0 + s_rv_lut[v0]];
                uint16_t g0 = s_clip_u8[y0 + s_gu_lut[u0] + s_gv_lut[v0]];
                uint16_t b0 = s_clip_u8[y0 + s_bu_lut[u0]];
                uint32_t p0 = (((uint32_t)(r0 & 0xF8U) << 8U) |
                               ((uint32_t)(g0 & 0xFCU) << 3U) |
                               ((uint32_t)b0 >> 3U));

                int y1 = s_y_lut[yp[2]];
                uint8_t u1 = uvp[2];
                uint8_t v1 = uvp[3];
                uint16_t r1 = s_clip_u8[y1 + s_rv_lut[v1]];
                uint16_t g1 = s_clip_u8[y1 + s_gu_lut[u1] + s_gv_lut[v1]];
                uint16_t b1 = s_clip_u8[y1 + s_bu_lut[u1]];
                uint32_t p1 = (((uint32_t)(r1 & 0xF8U) << 8U) |
                               ((uint32_t)(g1 & 0xFCU) << 3U) |
                               ((uint32_t)b1 >> 3U));

                yp += 4;
                uvp += 4;
                out32[i] = p0 | (p1 << 16U);
            }
        } else {
            uint32_t sx_fp = 0U;
            for (uint32_t dx = 0U; dx < dst_w; dx++) {
                uint32_t sx = sx_fp >> 16U;
                sx_fp += step_x;
                int yv = s_y_lut[y_row[sx]];
                uint32_t uv_idx = (sx & ~1U);
                if (uv_idx + 1U >= src_w) {
                    uv_idx = (src_w >= 2U) ? (src_w - 2U) : 0U;
                }
                uint8_t u = uv_row[uv_idx];
                uint8_t v = (src_w >= 2U) ? uv_row[uv_idx + 1U] : 128U;
                uint16_t r = s_clip_u8[yv + s_rv_lut[v]];
                uint16_t g = s_clip_u8[yv + s_gu_lut[u] + s_gv_lut[v]];
                uint16_t b = s_clip_u8[yv + s_bu_lut[u]];
                out_line[dx] = (uint16_t)(((r & 0xF8U) << 8U) |
                                          ((g & 0xFCU) << 3U) |
                                          (b >> 3U));
            }
        }
        fast_burst_copy_u32(out_row, out_line, dst_w * (uint32_t)sizeof(uint16_t));
    }

    uint32_t t_cvt_ms = (uint32_t)rtos_get_time() - t0_ms;

    /* Publish latest frame to mailbox without blocking on lv_vendor_disp_lock() */
    flags = rtos_enter_critical();
    if (s_vid_accept_frames) {
        s_vid_ready_idx = write_idx;
    }
    rtos_exit_critical(flags);

    static uint32_t s_rf_cnt = 0U, s_rf_cvt = 0U;
    s_rf_cnt++;
    s_rf_cvt += t_cvt_ms;
    if ((s_rf_cnt % 60U) == 0U) {
        bool used_mve2x = false;
        bool used_mve4x = false;
#if defined(__ARM_FEATURE_MVE) && (__ARM_FEATURE_MVE & 1)
        used_mve2x = (fast_2x && ((dst_w & 7U) == 0U));
        used_mve4x = (!used_mve2x && fast_4x && ((dst_w & 15U) == 0U));
#endif
        LOGI("render perf (60f): cvt_avg=%ums mode=%s\r\n",
             (unsigned)(s_rf_cvt / 60U),
             used_mve2x ? "mve2x" : used_mve4x ? "mve4x" : use_line_buf ? "sram" : "raw");
        s_rf_cvt = 0U;
    }
}

static void show_ready_qr(void);

static void sanitize_ascii_label(const char *src, const char *fallback, char *out, size_t cap)
{
    if (out == NULL || cap == 0U) {
        return;
    }
    if (src == NULL || src[0] == '\0') {
        snprintf(out, cap, "%s", fallback);
        return;
    }
    size_t di = 0U;
    size_t non_ascii = 0U;
    for (const unsigned char *p = (const unsigned char *)src; *p != '\0' && di + 1U < cap; p++) {
        if (*p >= 0x20U && *p <= 0x7EU) {
            out[di++] = (char)*p;
        } else if (*p >= 0x80U) {
            non_ascii++;
        }
    }
    out[di] = '\0';
    if (di < 3U && non_ascii > 0U) {
        snprintf(out, cap, "%s", fallback);
    }
}

static void save_wifi_nvs(const char *ssid, const char *psk)
{
    if (ssid == NULL || ssid[0] == '\0') {
        return;
    }
    if (s_net != NULL) {
        (void)bk_net_save_credential(s_net, ssid, (psk != NULL) ? psk : "");
    }
#if CONFIG_EASY_FLASH
    (void)bk_set_env_enhance("vp_ssid", ssid, (int)strlen(ssid) + 1);
    const char *p = (psk != NULL) ? psk : "";
    (void)bk_set_env_enhance("vp_psk", p, (int)strlen(p) + 1);
    LOGI("Wi-Fi saved to EasyFlash: SSID=%s\r\n", ssid);
#endif
}

static bool load_wifi_nvs(char *ssid, size_t ssid_cap, char *psk, size_t psk_cap)
{
    if (ssid == NULL || ssid_cap == 0U || psk == NULL || psk_cap == 0U) {
        return false;
    }
    ssid[0] = '\0';
    psk[0] = '\0';
#if CONFIG_EASY_FLASH
    int slen = bk_get_env_enhance("vp_ssid", ssid, (int)ssid_cap - 1);
    if (slen > 0) {
        ssid[ssid_cap - 1U] = '\0';
        int plen = bk_get_env_enhance("vp_psk", psk, (int)psk_cap - 1);
        if (plen <= 0) {
            psk[0] = '\0';
        } else {
            psk[psk_cap - 1U] = '\0';
        }
        return (ssid[0] != '\0');
    }
#endif
    return false;
}

static void on_player_state(const bk_push_status_t *st, void *user_ctx)
{
    (void)user_ctx;
    if (st == NULL) {
        return;
    }
    if (s_push != NULL) {
        (void)bk_push_server_set_status(s_push, st);
    }
    if (!s_display_ready) {
        return;
    }

    if (st->state == BK_PUSH_STATE_READY) {
        show_ready_qr();
        return;
    }

    char info[64];
    char hint[64];
    if (st->state == BK_PUSH_STATE_PLAYING) {
        uint32_t flags = rtos_enter_critical();
        s_vid_accept_frames = true;
        rtos_exit_critical(flags);
        unsigned p_s = (unsigned)(st->pos_ms / 1000U);
        unsigned d_s = (unsigned)(st->dur_ms / 1000U);
        snprintf(info, sizeof(info), "PLAYING %02u:%02u / %02u:%02u",
                 p_s / 60U, p_s % 60U, d_s / 60U, d_s % 60U);
        lv_vendor_disp_lock();
        if (s_title_lbl != NULL) {
            lv_label_set_text(s_title_lbl, "Online Video");
        }
        if (s_info_lbl != NULL) {
            lv_label_set_text(s_info_lbl, info);
        }
        if (s_hint_lbl != NULL) {
            lv_label_set_text(s_hint_lbl, "Phone remote or tap Exit");
        }
        ui_set_exit_btn_visible_locked(true);
        lv_vendor_disp_unlock();
    } else if (st->state == BK_PUSH_STATE_RESOLVING || st->state == BK_PUSH_STATE_BUFFERING) {
        snprintf(info, sizeof(info), "%s (%u%%)",
                 bk_push_state_to_str(st->state), (unsigned)st->buf_pct);
        sanitize_ascii_label(st->title, "Loading online video...", hint, sizeof(hint));
        ui_show_screen("Preparing Video...", NULL, info, hint, true);
    } else if (st->state == BK_PUSH_STATE_ERROR) {
        snprintf(info, sizeof(info), "Error: %s",
                 (st->err[0] != '\0') ? st->err : "PLAY_FAIL");
        ui_show_screen("Playback Error", NULL, info, "Tap Exit or push again", true);
    }
}

static void build_ui(void)
{
    lv_obj_t *scr = lv_scr_act();
    lv_obj_set_style_bg_color(scr, lv_color_hex(0x0B132B), 0);
    lv_obj_set_style_bg_opa(scr, LV_OPA_COVER, 0);

    /* Landscape 385x320 layout (after ROTATE_90) */
    s_title_lbl = lv_label_create(scr);
    lv_obj_set_width(s_title_lbl, UI_W - 24);
    lv_obj_set_style_text_align(s_title_lbl, LV_TEXT_ALIGN_CENTER, 0);
    lv_obj_set_style_text_color(s_title_lbl, lv_color_hex(0xF8FAFC), 0);
    lv_obj_set_style_text_font(s_title_lbl, &lv_font_montserrat_14, 0);
    lv_label_set_text(s_title_lbl, "BK7259 Video Push");
    lv_obj_align(s_title_lbl, LV_ALIGN_TOP_MID, 0, 6);

    s_qr_canvas = lv_canvas_create(scr);
    lv_canvas_set_buffer(s_qr_canvas, s_qr_buf, QR_CANVAS_SIZE, QR_CANVAS_SIZE, LV_COLOR_FORMAT_RGB565);
    lv_obj_set_size(s_qr_canvas, QR_CANVAS_SIZE, QR_CANVAS_SIZE);
    lv_obj_align(s_qr_canvas, LV_ALIGN_TOP_MID, 0, 28);

    s_vid_canvas = lv_canvas_create(scr);
    lv_canvas_set_buffer(s_vid_canvas, s_vid_bufs[0], VID_CANVAS_W, VID_CANVAS_H, LV_COLOR_FORMAT_RGB565);
    lv_obj_set_size(s_vid_canvas, VID_CANVAS_W, VID_CANVAS_H);
    lv_obj_align(s_vid_canvas, LV_ALIGN_TOP_MID, 0, 28);
    lv_obj_add_flag(s_vid_canvas, LV_OBJ_FLAG_HIDDEN);

    s_info_lbl = lv_label_create(scr);
    lv_obj_set_width(s_info_lbl, UI_W - 28);
    lv_label_set_long_mode(s_info_lbl, LV_LABEL_LONG_DOT);
    lv_obj_set_style_text_align(s_info_lbl, LV_TEXT_ALIGN_CENTER, 0);
    lv_obj_set_style_text_color(s_info_lbl, lv_color_hex(0x38BDF8), 0);
    lv_obj_set_style_text_font(s_info_lbl, &lv_font_montserrat_14, 0);
    lv_label_set_text(s_info_lbl, "Initializing...");
    lv_obj_align(s_info_lbl, LV_ALIGN_TOP_MID, 0, 214);

    s_hint_lbl = lv_label_create(scr);
    lv_obj_set_width(s_hint_lbl, UI_W - 28);
    lv_label_set_long_mode(s_hint_lbl, LV_LABEL_LONG_DOT);
    lv_obj_set_style_text_align(s_hint_lbl, LV_TEXT_ALIGN_CENTER, 0);
    lv_obj_set_style_text_color(s_hint_lbl, lv_color_hex(0x94A3B8), 0);
    lv_obj_set_style_text_font(s_hint_lbl, &lv_font_montserrat_14, 0);
    lv_label_set_text(s_hint_lbl, "Same Wi-Fi, no AP isolation");
    lv_obj_align(s_hint_lbl, LV_ALIGN_TOP_MID, 0, 236);

    /* Bottom touch action bar: Re-WiFi (left) + Exit Video (right) */
    s_btn_rewifi = lv_button_create(scr);
    lv_obj_set_size(s_btn_rewifi, 152, 40);
    lv_obj_align(s_btn_rewifi, LV_ALIGN_BOTTOM_LEFT, 24, -12);
    lv_obj_set_style_bg_color(s_btn_rewifi, lv_color_hex(0x1E40AF), 0);
    lv_obj_set_style_radius(s_btn_rewifi, 10, 0);
    lv_obj_add_event_cb(s_btn_rewifi, on_btn_rewifi_cb, LV_EVENT_CLICKED, NULL);
    lv_obj_t *lbl_rw = lv_label_create(s_btn_rewifi);
    lv_obj_set_style_text_font(lbl_rw, &lv_font_montserrat_14, 0);
    lv_label_set_text(lbl_rw, "Re-WiFi");
    lv_obj_center(lbl_rw);

    s_btn_exit = lv_button_create(scr);
    lv_obj_set_size(s_btn_exit, 152, 40);
    lv_obj_align(s_btn_exit, LV_ALIGN_BOTTOM_RIGHT, -24, -12);
    lv_obj_set_style_bg_color(s_btn_exit, lv_color_hex(0xDC2626), 0);
    lv_obj_set_style_radius(s_btn_exit, 10, 0);
    lv_obj_add_event_cb(s_btn_exit, on_btn_exit_cb, LV_EVENT_CLICKED, NULL);
    lv_obj_t *lbl_ex = lv_label_create(s_btn_exit);
    lv_obj_set_style_text_font(lbl_ex, &lv_font_montserrat_14, 0);
    lv_label_set_text(lbl_ex, "Exit Video");
    lv_obj_center(lbl_ex);
    lv_obj_add_flag(s_btn_exit, LV_OBJ_FLAG_HIDDEN);

    (void)lv_timer_create(vid_frame_timer_cb, 10U, NULL);
}

static void init_display_if_available(void)
{
    if (BOARD_LCD_PIN_RESET < 0) {
        LOGW("No LCD mapped on this board; running headless\r\n");
        return;
    }

    set_gpio_out(BOARD_PIN_PERIPH_3V3, true);
    media_service_init();
    bk_frame_buffer_init();

    if (bk_display_dsi_bus_new(&s_dsi_bus, NULL) != AVDK_ERR_OK) {
        LOGE("bk_display_dsi_bus_new failed\r\n");
        return;
    }

    bk_lcd_panel_config_t panel_cfg = {
        .reset_pin = (int8_t)BOARD_LCD_PIN_RESET,
    };
    if (bk_lcd_mipi_panel_new(s_dsi_bus, &panel_cfg,
                              &lcd_device_jd9855_mipi_320x385,
                              &s_panel) != AVDK_ERR_OK) {
        LOGE("bk_lcd_mipi_panel_new failed\r\n");
        return;
    }

    bk_display_dpu_config_t dpu_cfg = {
        .video.enable = true,
        .video.format = BK_PIXEL_FORMAT_ARGB8888,
        .video.decompress = true,
    };
    if (bk_display_dpu_ctlr_new(&s_dpu, s_panel, &dpu_cfg) != AVDK_ERR_OK ||
        bk_display_init(s_dpu) != AVDK_ERR_OK ||
        bk_display_open(s_dpu) != AVDK_ERR_OK) {
        LOGE("bk_display_dpu init/open failed\r\n");
        return;
    }

    set_gpio_out(BOARD_LCD_PIN_BACKLIGHT, BOARD_LCD_BACKLIGHT_ACTIVE_LOW ? false : true);

    s_qr_buf = (uint16_t *)bk_port_malloc(
        (size_t)QR_CANVAS_SIZE * (size_t)QR_CANVAS_SIZE * sizeof(uint16_t),
        BK_MEM_CAP_PSRAM, "push_qr_buf");
    const size_t vid_bytes = (size_t)VID_CANVAS_W * (size_t)VID_CANVAS_H * sizeof(uint16_t);
    s_vid_bufs[0] = (uint16_t *)bk_port_malloc(vid_bytes, BK_MEM_CAP_PSRAM, "push_vid0");
    s_vid_bufs[1] = (uint16_t *)bk_port_malloc(vid_bytes, BK_MEM_CAP_PSRAM, "push_vid1");
    s_vid_bufs[2] = (uint16_t *)bk_port_malloc(vid_bytes, BK_MEM_CAP_PSRAM, "push_vid2");
    const size_t fb_bytes = (size_t)DISP_COMP_W * (size_t)DISP_COMP_H;
    void *fb0 = bk_port_malloc(fb_bytes, BK_MEM_CAP_PSRAM_SLAB_CODED, "push_fb0");
    void *fb1 = bk_port_malloc(fb_bytes, BK_MEM_CAP_PSRAM_SLAB_UNCODED, "push_fb1");
    if (s_qr_buf == NULL || s_vid_bufs[0] == NULL || s_vid_bufs[1] == NULL ||
        s_vid_bufs[2] == NULL || fb0 == NULL || fb1 == NULL) {
        LOGE("display buffer alloc failed\r\n");
        return;
    }
    if (bk_port_addr_is_cacheable(fb0) || bk_port_addr_is_cacheable(fb1)) {
        LOGW("DPU framebuffer fell back to cacheable PSRAM (fb0=%p fb1=%p)\r\n", fb0, fb1);
    }
    memset(s_vid_bufs[0], 0, vid_bytes);
    memset(s_vid_bufs[1], 0, vid_bytes);
    memset(s_vid_bufs[2], 0, vid_bytes);

    lv_vnd_config_t lv_cfg = {0};
    lv_cfg.width = DISP_W;
    lv_cfg.height = DISP_H;
    lv_cfg.render_mode = RENDER_PARTIAL_MODE;
    lv_cfg.rotation = ROTATE_90;
    lv_cfg.output_compress = true;
    lv_cfg.disp_width = DISP_COMP_W;
    lv_cfg.disp_height = DISP_COMP_H;
    /* 128 KB HSRAM draw buffer covers the full 16x4 tile-aligned video dirty rect (121.5 KB)
     * in a single VG-Lite blit/finish instead of splitting into 5-6 partial strips. */
    lv_cfg.draw_pixel_size = LV_DRAW_BUF_SZ;
    lv_cfg.frame_buffer[0] = fb0;
    lv_cfg.frame_buffer[1] = fb1;
    lv_cfg.args = &s_dpu;
    lv_cfg.flush_cb = lvgl_flush_cb;
    lv_vendor_init(&lv_cfg);

#if CONFIG_TP
    if (drv_tp_open(DISP_W, DISP_H, TP_MIRROR_NONE) != kNoErr) {
        LOGW("drv_tp_open failed (touch disabled)\r\n");
    }
#endif

    lv_vendor_disp_lock();
    build_ui();
    lv_vendor_disp_unlock();
    lv_vendor_start();

    s_display_ready = true;
}

static void show_ready_qr(void)
{
    if (s_push == NULL || s_active_ip[0] == '\0') {
        return;
    }
    char qr_url[128] = {0};
    if (bk_push_server_format_qr_url(s_push, qr_url, sizeof(qr_url)) != BK_OK) {
        return;
    }
    char title[48];
    snprintf(title, sizeof(title), "%s | Scan to Push", s_device_name);
    char info[64];
    snprintf(info, sizeof(info), "http://%s:%u",
             s_active_ip, (unsigned)bk_push_server_get_port(s_push));
    ui_show_screen(title, qr_url, info, "Same Wi-Fi, no AP isolation", false);
    LOGI("READY QR: %s\r\n", qr_url);
}

static void on_push_urgent_cmd(bk_push_cmd_type_t type, bk_push_ctl_act_t act, void *user_ctx)
{
    (void)user_ctx;
    if (type == BK_PUSH_CMD_PLAY || (type == BK_PUSH_CMD_CTL && act == BK_PUSH_CTL_STOP)) {
        bk_http_vfs_abort_active();
    }
}

static void on_softap_configured(const char *ssid, const char *psk, void *user_ctx)
{
    (void)user_ctx;
    if (ssid == NULL || ssid[0] == '\0') {
        return;
    }
    if (s_cmd_lock == NULL || bk_port_mutex_lock(s_cmd_lock, 2000U) != BK_OK) {
        return;
    }
    snprintf(s_prov_ssid, sizeof(s_prov_ssid), "%s", ssid);
    snprintf(s_prov_psk, sizeof(s_prov_psk), "%s", (psk != NULL) ? psk : "");
    s_prov_cred_ready = true;
    (void)bk_port_mutex_unlock(s_cmd_lock);
    LOGI("SoftAP provisioned SSID=%s\r\n", ssid);
}

static void start_provisioning_ui(void)
{
    char ap_ssid[33] = {0};
    char ap_ip[20] = {0};
    bk_softap_prov_config_t pcfg = {
        .net = s_net,
        .ap_ssid_prefix = "BKPush",
        .on_configured = on_softap_configured,
        .user_ctx = NULL,
    };
    if (bk_softap_prov_start(&pcfg, ap_ssid, sizeof(ap_ssid), ap_ip, sizeof(ap_ip)) == BK_OK) {
        char wifi_qr[96];
        snprintf(wifi_qr, sizeof(wifi_qr), "WIFI:T:nopass;S:%s;;", ap_ssid);
        char info[64];
        snprintf(info, sizeof(info), "AP: %s (%s)", ap_ssid, ap_ip);
        ui_show_screen("Scan to Setup Wi-Fi", wifi_qr, info, "Open 192.168.4.1 to set Wi-Fi", false);
        LOGI("SoftAP provisioning active: ssid=%s ip=%s\r\n", ap_ssid, ap_ip);
    }
}

static void cli_wifi_cmd(char *buf, int len, int argc, char **argv)
{
    (void)buf;
    (void)len;
    if (argc < 2) {
        LOGI("Usage: wifi <ssid> [psk]\r\n");
        return;
    }
    const char *ssid = argv[1];
    const char *psk = (argc >= 3) ? argv[2] : "";
    /* Abort active HTTP/TLS I/O BEFORE queuing the new request so we cannot abort the new one */
    bk_http_vfs_abort_active();
    if (s_cmd_lock == NULL || bk_port_mutex_lock(s_cmd_lock, 2000U) != BK_OK) {
        return;
    }
    snprintf(s_cli_wifi_ssid, sizeof(s_cli_wifi_ssid), "%s", ssid);
    snprintf(s_cli_wifi_psk, sizeof(s_cli_wifi_psk), "%s", psk);
    s_cli_wifi_req = true;
    (void)bk_port_mutex_unlock(s_cmd_lock);
    LOGI("CLI wifi queued: SSID=%s\r\n", ssid);
}

static void cli_play_cmd(char *buf, int len, int argc, char **argv)
{
    (void)buf;
    (void)len;
    if (argc < 2) {
        LOGI("Usage: play <mp4_url>\r\n");
        return;
    }
    bk_http_vfs_abort_active();
    if (s_cmd_lock == NULL || bk_port_mutex_lock(s_cmd_lock, 2000U) != BK_OK) {
        return;
    }
    snprintf(s_cli_play_url, sizeof(s_cli_play_url), "%s", argv[1]);
    s_cli_play_req = true;
    (void)bk_port_mutex_unlock(s_cmd_lock);
    LOGI("CLI play queued: %s\r\n", argv[1]);
}

static void cli_stop_cmd(char *buf, int len, int argc, char **argv)
{
    (void)buf;
    (void)len;
    (void)argc;
    (void)argv;
    bk_http_vfs_abort_active();
    s_cli_stop_req = true;
}

static void cli_push_info_cmd(char *buf, int len, int argc, char **argv)
{
    (void)buf;
    (void)len;
    (void)argc;
    (void)argv;
    if (s_push == NULL) {
        return;
    }
    char tok[BK_PUSH_TOKEN_LEN + 1U] = {0};
    char qr[128] = {0};
    bk_push_status_t st = {0};
    (void)bk_push_server_get_token(s_push, tok, sizeof(tok));
    (void)bk_push_server_get_status(s_push, &st);
    (void)bk_push_server_format_qr_url(s_push, qr, sizeof(qr));
    LOGI("ip=%s port=%u token=%s state=%s session=%u qr=%s\r\n",
         s_active_ip, (unsigned)bk_push_server_get_port(s_push), tok,
         bk_push_state_to_str(st.state), (unsigned)st.session, qr);
    bk_http_vfs_stats_t vs = {0};
    if (bk_http_vfs_get_stats(&vs) == BK_OK) {
        LOGI("httpfs: size=%llu hits=%u misses=%u net_req=%u retries=%u fetched=%llu\r\n",
             (unsigned long long)vs.total_size, (unsigned)vs.cache_hits,
             (unsigned)vs.cache_misses, (unsigned)vs.net_requests,
             (unsigned)vs.net_retries, (unsigned long long)vs.bytes_fetched);
    }
    LOGI("heap: sram_free=%u psram_free=%u\r\n",
         (unsigned)rtos_get_free_heap_size(),
         (unsigned)rtos_get_psram_free_heap_size());
}

static void cli_push_reset_token_cmd(char *buf, int len, int argc, char **argv)
{
    (void)buf;
    (void)len;
    (void)argc;
    (void)argv;
    if (s_push == NULL) {
        return;
    }
    s_cli_reset_tok_req = true;
    LOGI("CLI token reset queued\r\n");
}

static const struct cli_command s_push_cmds[] = {
    {"wifi", "connect Wi-Fi STA: wifi <ssid> [psk]", cli_wifi_cmd},
    {"play", "play online video URL: play <url>", cli_play_cmd},
    {"push_stop", "stop current playback", cli_stop_cmd},
    {"push_info", "show push server info, QR, httpfs stats, and free heap", cli_push_info_cmd},
    {"push_reset_token", "rotate pairing token and refresh QR", cli_push_reset_token_cmd},
};

static void video_push_task(void *arg)
{
    (void)arg;

    if (bk_board_init(BK_BOARD_PROFILE_ROBOT) != BK_OK) {
        LOGE("bk_board_init failed\r\n");
        goto out;
    }
    if (bk_port_mutex_create(false, &s_cmd_lock) != BK_OK) {
        LOGE("s_cmd_lock create failed\r\n");
        goto out;
    }

    init_display_if_available();

    uint8_t mac[6] = {0};
    (void)bk_wifi_sta_get_mac(mac);
    snprintf(s_device_name, sizeof(s_device_name), "BK-%02X%02X", mac[4], mac[5]);

    (void)bk_storage_open(NULL, &s_storage);
    bk_event_loop_config_t ev_cfg = {
        .queue_depth = 8,
        .worker_stack_size = 4096,
        .worker_name = "push_evt",
    };
    (void)bk_event_loop_create(&ev_cfg, &s_ev_loop);
    bk_net_config_t net_cfg = {
        .event_loop = s_ev_loop,
        .storage = s_storage,
        .sntp_timeout_ms = 5000U,
    };
    (void)bk_net_create(&net_cfg, &s_net);

    vp_player_cfg_t vp_cfg = {
        .on_frame = on_video_frame_nv12,
        .on_state = on_player_state,
        .user_ctx = NULL,
    };
    if (vp_player_init(&vp_cfg) != BK_OK) {
        LOGE("vp_player_init failed\r\n");
    }

    bk_push_server_config_t push_cfg = {
        .device_name = s_device_name,
        .device_ip = NULL,
        .version = "0.2.0",
        .token = NULL,
        .port = BK_PUSH_DEFAULT_PORT,
        .bind_ephemeral_port = false,
        .on_urgent_cmd = on_push_urgent_cmd,
        .user_ctx = NULL,
    };
    if (bk_push_server_create(&push_cfg, &s_push) != BK_OK ||
        bk_push_server_start(s_push) != BK_OK) {
        LOGE("bk_push_server start failed\r\n");
        goto out;
    }

    (void)cli_register_commands(s_push_cmds, sizeof(s_push_cmds) / sizeof(s_push_cmds[0]));

    char saved_ssid[BK_NET_MAX_SSID_LEN + 1U] = {0};
    char saved_psk[BK_NET_MAX_PSK_LEN + 1U] = {0};
    if (load_wifi_nvs(saved_ssid, sizeof(saved_ssid), saved_psk, sizeof(saved_psk))) {
        bk_push_status_t st = {.state = BK_PUSH_STATE_CONNECTING};
        (void)bk_push_server_set_status(s_push, &st);
        ui_show_screen("Connecting Wi-Fi...", NULL, saved_ssid, "Waiting for DHCP IP", false);
        LOGI("Connecting saved Wi-Fi SSID=%s\r\n", saved_ssid);
        (void)demo_sta_app_init(saved_ssid, saved_psk);
    } else {
        bk_push_status_t st = {.state = BK_PUSH_STATE_NO_WIFI};
        (void)bk_push_server_set_status(s_push, &st);
        start_provisioning_ui();
    }

    LOGI("PASS: example video_push online player ready (port=%u psram_free=%u)\r\n",
         (unsigned)bk_push_server_get_port(s_push),
         (unsigned)rtos_get_psram_free_heap_size());

    bk_push_cmd_t *cmd_buf = (bk_push_cmd_t *)bk_port_malloc(
        sizeof(*cmd_buf), BK_MEM_CAP_PSRAM, "push_cmd");
    if (cmd_buf == NULL) {
        LOGE("push_cmd alloc failed\r\n");
        goto out;
    }

    uint32_t tick_cnt = 0U;
    for (;;) {
        if (s_ui_rewifi_req) {
            s_ui_rewifi_req = false;
            vp_player_stop();
            (void)bk_wifi_sta_stop();
            s_active_ip[0] = '\0';
            bk_softap_prov_stop();
            rtos_delay_milliseconds(300);
            bk_push_status_t st = {.state = BK_PUSH_STATE_NO_WIFI};
            (void)bk_push_server_set_status(s_push, &st);
            start_provisioning_ui();
        }

        if (s_prov_cred_ready) {
            char ssid_copy[BK_NET_MAX_SSID_LEN + 1U] = {0};
            char psk_copy[BK_NET_MAX_PSK_LEN + 1U] = {0};
            bool have_cred = false;
            if (bk_port_mutex_lock(s_cmd_lock, 2000U) == BK_OK) {
                if (s_prov_cred_ready) {
                    s_prov_cred_ready = false;
                    snprintf(ssid_copy, sizeof(ssid_copy), "%s", s_prov_ssid);
                    snprintf(psk_copy, sizeof(psk_copy), "%s", s_prov_psk);
                    have_cred = true;
                }
                (void)bk_port_mutex_unlock(s_cmd_lock);
            }
            if (have_cred) {
                s_active_ip[0] = '\0';
                bk_softap_prov_stop();
                rtos_delay_milliseconds(300);
                save_wifi_nvs(ssid_copy, psk_copy);
                ui_show_screen("Connecting Wi-Fi...", NULL, ssid_copy, "Waiting for DHCP IP", false);
                (void)demo_sta_app_init(ssid_copy, psk_copy);
            }
        }

        if (s_cli_wifi_req) {
            char ssid_copy[BK_NET_MAX_SSID_LEN + 1U] = {0};
            char psk_copy[BK_NET_MAX_PSK_LEN + 1U] = {0};
            bool have_wifi = false;
            if (bk_port_mutex_lock(s_cmd_lock, 2000U) == BK_OK) {
                if (s_cli_wifi_req) {
                    s_cli_wifi_req = false;
                    snprintf(ssid_copy, sizeof(ssid_copy), "%s", s_cli_wifi_ssid);
                    snprintf(psk_copy, sizeof(psk_copy), "%s", s_cli_wifi_psk);
                    have_wifi = true;
                }
                (void)bk_port_mutex_unlock(s_cmd_lock);
            }
            if (have_wifi) {
                vp_player_stop();
                (void)bk_wifi_sta_stop();
                s_active_ip[0] = '\0';
                bk_softap_prov_stop();
                rtos_delay_milliseconds(300);
                save_wifi_nvs(ssid_copy, psk_copy);
                ui_show_screen("Connecting Wi-Fi...", NULL, ssid_copy, "Waiting for DHCP IP", false);
                int rc = demo_sta_app_init(ssid_copy, psk_copy);
                LOGI("demo_sta_app_init(%s) rc=%d\r\n", ssid_copy, rc);
            }
        }

        if (s_cli_reset_tok_req) {
            s_cli_reset_tok_req = false;
            char tok[BK_PUSH_TOKEN_LEN + 1U] = {0};
            if (s_push != NULL && bk_push_server_reset_token(s_push, tok, sizeof(tok)) == BK_OK) {
                LOGI("token reset: %s\r\n", tok);
                if (!s_vid_accept_frames) {
                    show_ready_qr();
                }
            }
        }

        netif_ip4_config_t ip4 = {0};
        if (bk_netif_get_ip4_config(NETIF_IF_STA, &ip4) == BK_OK &&
            ip4.ip[0] != '\0' && strcmp(ip4.ip, "0.0.0.0") != 0) {
            if (strcmp(s_active_ip, ip4.ip) != 0) {
                snprintf(s_active_ip, sizeof(s_active_ip), "%s", ip4.ip);
                (void)bk_push_server_set_device_ip(s_push, s_active_ip);
                bk_push_status_t st = {.state = BK_PUSH_STATE_READY};
                (void)bk_push_server_set_status(s_push, &st);
                show_ready_qr();
            }
        }

        if (s_cli_stop_req) {
            s_cli_stop_req = false;
            vp_player_stop();
        }
        if (s_cli_play_req) {
            bool have_play = false;
            if (bk_port_mutex_lock(s_cmd_lock, 2000U) == BK_OK) {
                if (s_cli_play_req) {
                    s_cli_play_req = false;
                    snprintf(cmd_buf->url, sizeof(cmd_buf->url), "%s", s_cli_play_url);
                    have_play = true;
                }
                (void)bk_port_mutex_unlock(s_cmd_lock);
            }
            if (have_play) {
                s_cli_session++;
                (void)vp_player_start_url(s_cli_session, cmd_buf->url);
            }
        }

        while (bk_push_server_poll_cmd(s_push, cmd_buf) == BK_OK) {
            if (cmd_buf->type == BK_PUSH_CMD_PLAY) {
                LOGI("[PUSH PLAY] session=%u url=%s\r\n", (unsigned)cmd_buf->session, cmd_buf->url);
                (void)vp_player_start_url(cmd_buf->session, cmd_buf->url);
            } else if (cmd_buf->type == BK_PUSH_CMD_CTL) {
                LOGI("[PUSH CTL] session=%u act=%s v=%d\r\n",
                     (unsigned)cmd_buf->session, bk_push_ctl_act_to_str(cmd_buf->ctl_act),
                     (int)cmd_buf->ctl_value);
                (void)vp_player_handle_ctl(cmd_buf->ctl_act, cmd_buf->ctl_value);
            }
        }

        if ((++tick_cnt % 10U) == 0U) {
            vp_player_tick_status();
        }
        rtos_delay_milliseconds(100);
    }

out:
    rtos_delete_thread(NULL);
}

int main(void)
{
    bk_init();

    beken_thread_t thread = NULL;
    if (rtos_create_thread(&thread, BEKEN_APPLICATION_PRIORITY, "vid_push",
                           (beken_thread_function_t)video_push_task, 16384, NULL) != BK_OK) {
        LOGE("create vid_push task failed\r\n");
        return -1;
    }
    return 0;
}
