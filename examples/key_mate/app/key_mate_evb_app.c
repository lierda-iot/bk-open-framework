/* SPDX-License-Identifier: Apache-2.0 */
#include "key_mate_evb_app.h"
#include "usb_ls_sniffer.h"

#if KEY_MATE_EVB_LS_SNIFFER

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <os/os.h>
#include <components/log.h>
#include <components/system.h>
#include <bk_private/bk_cli.h>
#include <driver/gpio.h>
#include <modules/pm.h>
#include "gpio_driver.h"
#include "media_service.h"

#include "bk_board.h"
#include "key_mate_evb_fonts.h"
#include "key_mate_font_zh.h"
#include "key_mate_kbd.h"

#if CONFIG_BK_DISPLAY && CONFIG_LVGL
#include <components/bk_display.h>
#include <components/bk_display_bus.h>
#include <components/bk_frame_buffer.h>
#include <components/bk_lcd_panel.h>
#include <lcd/lcd_mipi_hx8399c_1080x1920.h>
#include "lvgl.h"
#include "lv_vendor.h"
#endif

#ifndef BOARD_LCD_PIN_RESET
#define BOARD_LCD_PIN_RESET 55
#endif
#ifndef BOARD_LCD_PIN_BACKLIGHT
#define BOARD_LCD_PIN_BACKLIGHT 7
#endif
#ifndef BOARD_LCD_BACKLIGHT_ACTIVE_LOW
#define BOARD_LCD_BACKLIGHT_ACTIVE_LOW 0
#endif

#define TAG "km_evb_ls"
#define LOGI(...) BK_LOGI(TAG, ##__VA_ARGS__)
#define LOGW(...) BK_LOGW(TAG, ##__VA_ARGS__)
#define LOGE(...) BK_LOGE(TAG, ##__VA_ARGS__)

#define EVB_DISP_W      1080
#define EVB_DISP_H      1920
#define EVB_DISP_COMP_W ((EVB_DISP_W + 15) & ~15)
#define EVB_DISP_COMP_H ((EVB_DISP_H + 3) & ~3)

#define EVB_MAX_CHIPS   6

typedef struct {
    uint8_t addr;
    uint8_t ep;
    uint8_t len;
    uint8_t data[8];
} evb_hid_msg_t;

typedef struct {
    char     label[20];
    uint8_t  accent;
    uint16_t repeat;
} evb_key_chip_t;

static beken_queue_t  s_hid_queue = NULL;
static key_mate_kbd_t s_kbd;
static uint8_t        s_last_raw_report[8] = {0};
static uint8_t        s_latched_report[8] = {0};
static bool           s_has_latched = false;
static bool           s_frame_is_live = false;
static uint8_t        s_last_dev_addr = 0U;
static uint8_t        s_last_dev_ep = 0U;
static uint32_t       s_ui_report_seq = 0U;
static uint32_t       s_prev_key_downs = 0U;

static evb_key_chip_t s_chips[EVB_MAX_CHIPS];
static uint8_t        s_chip_count = 0U;

static void push_key_chip(const char *label, uint8_t accent)
{
    if (label == NULL || label[0] == '\0') {
        return;
    }
    if (s_chip_count > 0U && strcmp(s_chips[s_chip_count - 1U].label, label) == 0) {
        if (s_chips[s_chip_count - 1U].repeat < 99U) {
            s_chips[s_chip_count - 1U].repeat++;
        }
        return;
    }
    if (s_chip_count >= EVB_MAX_CHIPS) {
        memmove(&s_chips[0], &s_chips[1], sizeof(s_chips[0]) * (EVB_MAX_CHIPS - 1U));
        s_chip_count = EVB_MAX_CHIPS - 1U;
    }
    evb_key_chip_t *c = &s_chips[s_chip_count++];
    snprintf(c->label, sizeof(c->label), "%s", label);
    c->accent = accent;
    c->repeat = 1U;
}

#if CONFIG_BK_DISPLAY && CONFIG_LVGL
static bk_display_bus_handle_t    s_dsi_bus = NULL;
static bk_avdk_lcd_panel_handle_t s_panel = NULL;
static bk_display_ctlr_handle_t   s_dpu = NULL;
static void                      *s_fb[CONFIG_LVGL_FRAME_BUFFER_NUM] = { NULL };
static bool                       s_ui_ready = false;

static lv_obj_t *s_status_pill = NULL;
static lv_obj_t *s_status_dot = NULL;
static lv_obj_t *s_status_lbl = NULL;

static lv_obj_t *s_state_pill = NULL;
static lv_obj_t *s_state_lbl = NULL;
static lv_obj_t *s_keycap_outer = NULL;
static lv_obj_t *s_keycap_dish = NULL;
static lv_obj_t *s_keycap_code_lbl = NULL;
static lv_obj_t *s_keycap_cat_lbl = NULL;
static lv_obj_t *s_keycap_lbl = NULL;
static lv_obj_t *s_mod_box[4] = { NULL };
static lv_obj_t *s_mod_lbl[4] = { NULL };
static lv_obj_t *s_key_sub_lbl = NULL;

static lv_obj_t *s_wpm_lbl = NULL;
static lv_obj_t *s_cnt_lbl = NULL;
static lv_obj_t *s_chip_empty_lbl = NULL;
static lv_obj_t *s_chip_box[EVB_MAX_CHIPS] = { NULL };
static lv_obj_t *s_chip_lbl[EVB_MAX_CHIPS] = { NULL };

static lv_obj_t *s_raw_badge_lbl = NULL;
static lv_obj_t *s_raw_cell_box[8] = { NULL };
static lv_obj_t *s_raw_cell_val[8] = { NULL };

static lv_obj_t *s_diag_rate_lbl = NULL;
static lv_obj_t *s_diag_val[6] = { NULL };
static lv_obj_t *s_footer_lbl = NULL;

static void evb_enable_lcd_power_rails(void)
{
    /* BK7259 QFN128B EVB V1.0 display power rails (board schematic sheet 3/5):
     * FPC1 VDDIO(1.8V) -> AUXLDOS_SEL_1P8V, VCC(2.8V) -> AUXLDOS_SEL_2P8V. */
    pm_auxldo_ctrl_cfg_t ldo_1p8 = {
        .ldo = AUXLDOS_SEL_1P8V,
        .out = PM_AUXLDO_1P8V_OUT_1P8V,
        .user = PM_AUXLDO_USER_DISPLAY,
        .state = PM_AUXLDO_ENABLE,
    };
    if (bk_pm_auxldo_ctrl_vote(&ldo_1p8) != BK_OK) {
        LOGW("AUXLDOS_SEL_1P8V enable failed\r\n");
    }

    pm_auxldo_ctrl_cfg_t ldo_2p8 = {
        .ldo = AUXLDOS_SEL_2P8V,
        .out = PM_AUXLDO_2P8V_OUT_2P8V,
        .user = PM_AUXLDO_USER_DISPLAY,
        .state = PM_AUXLDO_ENABLE,
    };
    if (bk_pm_auxldo_ctrl_vote(&ldo_2p8) != BK_OK) {
        LOGW("AUXLDOS_SEL_2P8V enable failed\r\n");
    }
    rtos_delay_milliseconds(5);
}

static void evb_lvgl_flush_cb(void *args, void *frame_buffer, int (*cb)(void *args))
{
    bk_display_flush(args, frame_buffer, cb);
}

static uint32_t accent_hex_color(uint8_t accent)
{
    switch (accent) {
        case KM_KEY_ACCENT_FUNC:  return 0xF59E0BU; /* Amber */
        case KM_KEY_ACCENT_COMBO: return 0xA855F7U; /* Violet */
        case KM_KEY_ACCENT_PTT:   return 0x10B981U; /* Emerald */
        case KM_KEY_ACCENT_MEDIA: return 0xF43F5EU; /* Rose */
        default:                  return 0x38BDF8U; /* Sky Cyan */
    }
}

static const char *accent_zh_name(uint8_t accent)
{
    switch (accent) {
        case KM_KEY_ACCENT_FUNC:  return "功能键";
        case KM_KEY_ACCENT_COMBO: return "组合键";
        case KM_KEY_ACCENT_PTT:   return "语音键";
        case KM_KEY_ACCENT_MEDIA: return "媒体键";
        default:                  return "常规键";
    }
}

static lv_obj_t *make_surface(lv_obj_t *parent, int x, int y, int w, int h,
                              uint32_t bg, uint32_t border, int radius, int pad)
{
    lv_obj_t *obj = lv_obj_create(parent);
    lv_obj_remove_flag(obj, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_set_pos(obj, x, y);
    lv_obj_set_size(obj, w, h);
    lv_obj_set_style_bg_color(obj, lv_color_hex(bg), 0);
    lv_obj_set_style_bg_opa(obj, LV_OPA_COVER, 0);
    lv_obj_set_style_border_color(obj, lv_color_hex(border), 0);
    lv_obj_set_style_border_width(obj, border ? 1 : 0, 0);
    lv_obj_set_style_radius(obj, radius, 0);
    lv_obj_set_style_pad_all(obj, pad, 0);
    return obj;
}

static void build_evb_ui_locked(void)
{
    static const char *const k_mod_names[4] = { "CTRL", "SHIFT", "ALT", "META" };
    static const char *const k_raw_names[8] = { "修饰", "保留", "键1", "键2", "键3", "键4", "键5", "键6" };
    static const char *const k_diag_names[6] = {
        "心跳包 KA",    "DMA 缓冲对",
        "轮询 IN/NAK",  "有效帧 / 确认",
        "HID 报告数",   "差分线 / 校验",
    };

    /* True black base eliminates IPS backlight washout and creates razor-sharp contrast. */
    lv_obj_t *scr = lv_scr_act();
    lv_obj_remove_flag(scr, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_set_style_bg_color(scr, lv_color_hex(0x000000), 0);
    lv_obj_set_style_bg_opa(scr, LV_OPA_COVER, 0);

    /* 1. Top Status Bar (y=40..124) */
    lv_obj_t *title = lv_label_create(scr);
    lv_obj_set_pos(title, 48, 38);
    lv_obj_set_style_text_font(title, &km_evb_font_zh_36, 0);
    lv_obj_set_style_text_color(title, lv_color_hex(0xFFFFFF), 0);
    lv_label_set_text(title, "键伴 · KEYMATE");

    lv_obj_t *subtitle = lv_label_create(scr);
    lv_obj_set_pos(subtitle, 50, 90);
    lv_obj_set_style_text_font(subtitle, &km_evb_font_zh_26, 0);
    lv_obj_set_style_text_color(subtitle, lv_color_hex(0x6E7681), 0);
    lv_label_set_text(subtitle, "USB 低速 1.5M 被动监听");

    s_status_pill = lv_obj_create(scr);
    lv_obj_remove_flag(s_status_pill, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_set_pos(s_status_pill, 692, 46);
    lv_obj_set_size(s_status_pill, 340, 64);
    lv_obj_set_style_bg_color(s_status_pill, lv_color_hex(0x111318), 0);
    lv_obj_set_style_bg_opa(s_status_pill, LV_OPA_COVER, 0);
    lv_obj_set_style_border_color(s_status_pill, lv_color_hex(0x262C36), 0);
    lv_obj_set_style_border_width(s_status_pill, 2, 0);
    lv_obj_set_style_radius(s_status_pill, 32, 0);
    lv_obj_set_style_pad_all(s_status_pill, 0, 0);

    s_status_dot = lv_obj_create(s_status_pill);
    lv_obj_remove_flag(s_status_dot, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_set_size(s_status_dot, 14, 14);
    lv_obj_align(s_status_dot, LV_ALIGN_LEFT_MID, 26, 0);
    lv_obj_set_style_radius(s_status_dot, LV_RADIUS_CIRCLE, 0);
    lv_obj_set_style_border_width(s_status_dot, 0, 0);
    lv_obj_set_style_bg_color(s_status_dot, lv_color_hex(0x6E7681), 0);
    lv_obj_set_style_bg_opa(s_status_dot, LV_OPA_COVER, 0);

    s_status_lbl = lv_label_create(s_status_pill);
    lv_obj_align(s_status_lbl, LV_ALIGN_CENTER, 12, 0);
    lv_obj_set_style_text_font(s_status_lbl, &km_evb_font_zh_26, 0);
    lv_obj_set_style_text_color(s_status_lbl, lv_color_hex(0xF0F6FC), 0);
    lv_label_set_text(s_status_lbl, "等待键盘信号");

    /* 2. Hero 3D Mechanical Keycap Card (y=148..848, h=700) */
    lv_obj_t *hero = make_surface(scr, 48, 148, 984, 700, 0x111318, 0x1D212B, 32, 28);

    lv_obj_t *hero_hdr = lv_label_create(hero);
    lv_obj_align(hero_hdr, LV_ALIGN_TOP_LEFT, 4, 2);
    lv_obj_set_style_text_font(hero_hdr, &km_evb_font_zh_26, 0);
    lv_obj_set_style_text_color(hero_hdr, lv_color_hex(0x6E7681), 0);
    lv_label_set_text(hero_hdr, "实时按键");

    s_state_pill = lv_obj_create(hero);
    lv_obj_remove_flag(s_state_pill, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_align(s_state_pill, LV_ALIGN_TOP_RIGHT, -4, -4);
    lv_obj_set_size(s_state_pill, 124, 44);
    lv_obj_set_style_bg_color(s_state_pill, lv_color_hex(0x1C212B), 0);
    lv_obj_set_style_bg_opa(s_state_pill, LV_OPA_COVER, 0);
    lv_obj_set_style_border_width(s_state_pill, 0, 0);
    lv_obj_set_style_radius(s_state_pill, 22, 0);
    lv_obj_set_style_pad_all(s_state_pill, 0, 0);

    s_state_lbl = lv_label_create(s_state_pill);
    lv_obj_center(s_state_lbl);
    lv_obj_set_style_text_font(s_state_lbl, &km_evb_font_zh_26, 0);
    lv_obj_set_style_text_color(s_state_lbl, lv_color_hex(0x8B949E), 0);
    lv_label_set_text(s_state_lbl, "待机");

    /* Two-layer 3D Keycap: dark skirt + elevated bright sculpted top dish */
    s_keycap_outer = lv_obj_create(hero);
    lv_obj_remove_flag(s_keycap_outer, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_align(s_keycap_outer, LV_ALIGN_CENTER, 0, -56);
    lv_obj_set_size(s_keycap_outer, 824, 360);
    lv_obj_set_style_bg_color(s_keycap_outer, lv_color_hex(0x07090D), 0);
    lv_obj_set_style_bg_opa(s_keycap_outer, LV_OPA_COVER, 0);
    lv_obj_set_style_border_color(s_keycap_outer, lv_color_hex(0x262C3A), 0);
    lv_obj_set_style_border_width(s_keycap_outer, 3, 0);
    lv_obj_set_style_radius(s_keycap_outer, 44, 0);
    lv_obj_set_style_pad_all(s_keycap_outer, 0, 0);
    lv_obj_set_style_shadow_color(s_keycap_outer, lv_color_hex(0x000000), 0);
    lv_obj_set_style_shadow_opa(s_keycap_outer, LV_OPA_COVER, 0);
    lv_obj_set_style_shadow_width(s_keycap_outer, 0, 0);
    lv_obj_set_style_shadow_spread(s_keycap_outer, 0, 0);
    lv_obj_set_style_shadow_ofs_y(s_keycap_outer, 16, 0);

    s_keycap_dish = lv_obj_create(s_keycap_outer);
    lv_obj_remove_flag(s_keycap_dish, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_align(s_keycap_dish, LV_ALIGN_TOP_MID, 0, 14);
    lv_obj_set_size(s_keycap_dish, 780, 310);
    lv_obj_set_style_bg_color(s_keycap_dish, lv_color_hex(0x171B24), 0);
    lv_obj_set_style_bg_opa(s_keycap_dish, LV_OPA_COVER, 0);
    lv_obj_set_style_border_color(s_keycap_dish, lv_color_hex(0x2B3242), 0);
    lv_obj_set_style_border_width(s_keycap_dish, 1, 0);
    lv_obj_set_style_radius(s_keycap_dish, 32, 0);
    lv_obj_set_style_pad_all(s_keycap_dish, 0, 0);

    s_keycap_code_lbl = lv_label_create(s_keycap_dish);
    lv_obj_align(s_keycap_code_lbl, LV_ALIGN_TOP_LEFT, 28, 20);
    lv_obj_set_style_text_font(s_keycap_code_lbl, &km_evb_font_zh_26, 0);
    lv_obj_set_style_text_color(s_keycap_code_lbl, lv_color_hex(0x525B6B), 0);
    lv_label_set_text(s_keycap_code_lbl, "");

    s_keycap_cat_lbl = lv_label_create(s_keycap_dish);
    lv_obj_align(s_keycap_cat_lbl, LV_ALIGN_TOP_RIGHT, -28, 20);
    lv_obj_set_style_text_font(s_keycap_cat_lbl, &km_evb_font_zh_26, 0);
    lv_obj_set_style_text_color(s_keycap_cat_lbl, lv_color_hex(0x525B6B), 0);
    lv_label_set_text(s_keycap_cat_lbl, "");

    s_keycap_lbl = lv_label_create(s_keycap_dish);
    lv_obj_align(s_keycap_lbl, LV_ALIGN_CENTER, 0, 8);
    lv_obj_set_style_text_font(s_keycap_lbl, &km_evb_font_zh_36, 0);
    lv_obj_set_style_text_color(s_keycap_lbl, lv_color_hex(0x525B6B), 0);
    lv_label_set_text(s_keycap_lbl, "等待按键");

    /* Borderless 4-Pill Live Modifier Bar (lights up only when active) */
    for (int i = 0; i < 4; ++i) {
        int x = 52 + i * 210; /* 4*192 + 3*18 = 822, centered in 928 inner width */
        s_mod_box[i] = lv_obj_create(hero);
        lv_obj_remove_flag(s_mod_box[i], LV_OBJ_FLAG_SCROLLABLE);
        lv_obj_set_pos(s_mod_box[i], x, 496);
        lv_obj_set_size(s_mod_box[i], 192, 60);
        lv_obj_set_style_bg_color(s_mod_box[i], lv_color_hex(0x080A0E), 0);
        lv_obj_set_style_bg_opa(s_mod_box[i], LV_OPA_COVER, 0);
        lv_obj_set_style_border_width(s_mod_box[i], 0, 0);
        lv_obj_set_style_radius(s_mod_box[i], 18, 0);
        lv_obj_set_style_pad_all(s_mod_box[i], 0, 0);

        s_mod_lbl[i] = lv_label_create(s_mod_box[i]);
        lv_obj_center(s_mod_lbl[i]);
        lv_obj_set_style_text_font(s_mod_lbl[i], &km_evb_font_zh_26, 0);
        lv_obj_set_style_text_color(s_mod_lbl[i], lv_color_hex(0x484F58), 0);
        lv_label_set_text(s_mod_lbl[i], k_mod_names[i]);
    }

    s_key_sub_lbl = lv_label_create(hero);
    lv_obj_align(s_key_sub_lbl, LV_ALIGN_BOTTOM_MID, 0, -2);
    lv_obj_set_style_text_font(s_key_sub_lbl, &km_evb_font_zh_26, 0);
    lv_obj_set_style_text_color(s_key_sub_lbl, lv_color_hex(0x6E7681), 0);
    lv_label_set_text(s_key_sub_lbl, "修饰 0x00  ·  键值 0x00  ·  设备 - / 端点 -");

    /* 3. Recent Keystroke Chips Card (y=876..1108, h=232) */
    lv_obj_t *trail_card = make_surface(scr, 48, 876, 984, 232, 0x111318, 0x1D212B, 28, 28);

    lv_obj_t *trail_hdr = lv_label_create(trail_card);
    lv_obj_align(trail_hdr, LV_ALIGN_TOP_LEFT, 4, 0);
    lv_obj_set_style_text_font(trail_hdr, &km_evb_font_zh_26, 0);
    lv_obj_set_style_text_color(trail_hdr, lv_color_hex(0x6E7681), 0);
    lv_label_set_text(trail_hdr, "最近按键");

    s_cnt_lbl = lv_label_create(trail_card);
    lv_obj_align(s_cnt_lbl, LV_ALIGN_TOP_RIGHT, -4, 0);
    lv_obj_set_style_text_font(s_cnt_lbl, &km_evb_font_zh_26, 0);
    lv_obj_set_style_text_color(s_cnt_lbl, lv_color_hex(0xCBD5E1), 0);
    lv_label_set_text(s_cnt_lbl, "累计 0 次");

    s_wpm_lbl = lv_label_create(trail_card);
    lv_obj_align(s_wpm_lbl, LV_ALIGN_TOP_RIGHT, -172, 0);
    lv_obj_set_style_text_font(s_wpm_lbl, &km_evb_font_zh_26, 0);
    lv_obj_set_style_text_color(s_wpm_lbl, lv_color_hex(0x10B981), 0);
    lv_label_set_text(s_wpm_lbl, "0 字/分");

    /* Flex row of independent keycap chips with repeat collapse (e.g. Bksp x5) */
    lv_obj_t *chip_row = lv_obj_create(trail_card);
    lv_obj_remove_flag(chip_row, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_set_pos(chip_row, 0, 56);
    lv_obj_set_size(chip_row, 928, 114);
    lv_obj_set_style_bg_color(chip_row, lv_color_hex(0x080A0E), 0);
    lv_obj_set_style_bg_opa(chip_row, LV_OPA_COVER, 0);
    lv_obj_set_style_border_width(chip_row, 0, 0);
    lv_obj_set_style_radius(chip_row, 20, 0);
    lv_obj_set_style_pad_hor(chip_row, 18, 0);
    lv_obj_set_style_pad_ver(chip_row, 0, 0);
    lv_obj_set_flex_flow(chip_row, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(chip_row, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_set_style_pad_column(chip_row, 14, 0);

    s_chip_empty_lbl = lv_label_create(chip_row);
    lv_obj_set_style_text_font(s_chip_empty_lbl, &km_evb_font_zh_26, 0);
    lv_obj_set_style_text_color(s_chip_empty_lbl, lv_color_hex(0x3E4652), 0);
    lv_label_set_text(s_chip_empty_lbl, "暂无按键记录");

    for (int i = 0; i < EVB_MAX_CHIPS; ++i) {
        s_chip_box[i] = lv_obj_create(chip_row);
        lv_obj_remove_flag(s_chip_box[i], LV_OBJ_FLAG_SCROLLABLE);
        lv_obj_set_size(s_chip_box[i], LV_SIZE_CONTENT, 72);
        lv_obj_set_style_min_width(s_chip_box[i], 76, 0);
        lv_obj_set_style_bg_color(s_chip_box[i], lv_color_hex(0x171B24), 0);
        lv_obj_set_style_bg_opa(s_chip_box[i], LV_OPA_COVER, 0);
        lv_obj_set_style_border_width(s_chip_box[i], 0, 0);
        lv_obj_set_style_radius(s_chip_box[i], 16, 0);
        lv_obj_set_style_pad_hor(s_chip_box[i], 22, 0);
        lv_obj_set_style_pad_ver(s_chip_box[i], 0, 0);
        lv_obj_add_flag(s_chip_box[i], LV_OBJ_FLAG_HIDDEN);

        s_chip_lbl[i] = lv_label_create(s_chip_box[i]);
        lv_obj_center(s_chip_lbl[i]);
        lv_obj_set_style_text_font(s_chip_lbl[i], &km_evb_font_zh_36, 0);
        lv_obj_set_style_text_color(s_chip_lbl[i], lv_color_hex(0xE6EDF3), 0);
        lv_label_set_text(s_chip_lbl[i], "");
    }

    /* 4. Raw 8-Byte HID Packet Card with Last-Down Latch (y=1136..1400, h=264) */
    lv_obj_t *raw_card = make_surface(scr, 48, 1136, 984, 264, 0x111318, 0x1D212B, 28, 28);

    lv_obj_t *raw_hdr = lv_label_create(raw_card);
    lv_obj_align(raw_hdr, LV_ALIGN_TOP_LEFT, 4, 0);
    lv_obj_set_style_text_font(raw_hdr, &km_evb_font_zh_26, 0);
    lv_obj_set_style_text_color(raw_hdr, lv_color_hex(0x6E7681), 0);
    lv_label_set_text(raw_hdr, "原始 HID 报文");

    s_raw_badge_lbl = lv_label_create(raw_card);
    lv_obj_align(s_raw_badge_lbl, LV_ALIGN_TOP_RIGHT, -4, 0);
    lv_obj_set_style_text_font(s_raw_badge_lbl, &km_evb_font_zh_26, 0);
    lv_obj_set_style_text_color(s_raw_badge_lbl, lv_color_hex(0x525B6B), 0);
    lv_label_set_text(s_raw_badge_lbl, "等待首帧报文");

    for (int i = 0; i < 8; ++i) {
        int x = i * 117; /* 8*106 + 7*11 = 925 inside 928 inner width */
        s_raw_cell_box[i] = lv_obj_create(raw_card);
        lv_obj_remove_flag(s_raw_cell_box[i], LV_OBJ_FLAG_SCROLLABLE);
        lv_obj_set_pos(s_raw_cell_box[i], x, 56);
        lv_obj_set_size(s_raw_cell_box[i], 106, 150);
        lv_obj_set_style_bg_color(s_raw_cell_box[i], lv_color_hex(0x080A0E), 0);
        lv_obj_set_style_bg_opa(s_raw_cell_box[i], LV_OPA_COVER, 0);
        lv_obj_set_style_border_width(s_raw_cell_box[i], 0, 0);
        lv_obj_set_style_radius(s_raw_cell_box[i], 18, 0);
        lv_obj_set_style_pad_all(s_raw_cell_box[i], 0, 0);

        lv_obj_t *cap = lv_label_create(s_raw_cell_box[i]);
        lv_obj_align(cap, LV_ALIGN_TOP_MID, 0, 14);
        lv_obj_set_style_text_font(cap, &km_evb_font_zh_26, 0);
        lv_obj_set_style_text_color(cap, lv_color_hex(0x525B6B), 0);
        lv_label_set_text(cap, k_raw_names[i]);

        s_raw_cell_val[i] = lv_label_create(s_raw_cell_box[i]);
        lv_obj_align(s_raw_cell_val[i], LV_ALIGN_BOTTOM_MID, 0, -22);
        lv_obj_set_style_text_font(s_raw_cell_val[i], &key_mate_font_48, 0);
        lv_obj_set_style_text_color(s_raw_cell_val[i], lv_color_hex(0x3A404D), 0);
        lv_label_set_text(s_raw_cell_val[i], "00");
    }

    /* 5. Compact Borderless-Grid Bus Telemetry Card (y=1428..1768, h=340) */
    lv_obj_t *diag_card = make_surface(scr, 48, 1428, 984, 340, 0x0A0C10, 0x191D26, 28, 28);

    lv_obj_t *diag_hdr = lv_label_create(diag_card);
    lv_obj_align(diag_hdr, LV_ALIGN_TOP_LEFT, 4, 0);
    lv_obj_set_style_text_font(diag_hdr, &km_evb_font_zh_26, 0);
    lv_obj_set_style_text_color(diag_hdr, lv_color_hex(0x6E7681), 0);
    lv_label_set_text(diag_hdr, "双 SPI + DMA 总线监测");

    s_diag_rate_lbl = lv_label_create(diag_card);
    lv_obj_align(s_diag_rate_lbl, LV_ALIGN_TOP_RIGHT, -4, 0);
    lv_obj_set_style_text_font(s_diag_rate_lbl, &km_evb_font_zh_26, 0);
    lv_obj_set_style_text_color(s_diag_rate_lbl, lv_color_hex(0x38BDF8), 0);
    lv_label_set_text(s_diag_rate_lbl, "13.33MHz · 8.89× · 极性自动");

    /* 2-col x 3-row hairline grid without wireframe boxes */
    for (int row = 0; row < 3; ++row) {
        int y = 60 + row * 78;
        if (row > 0) {
            lv_obj_t *div = lv_obj_create(diag_card);
            lv_obj_remove_flag(div, LV_OBJ_FLAG_SCROLLABLE);
            lv_obj_set_pos(div, 0, y - 10);
            lv_obj_set_size(div, 928, 1);
            lv_obj_set_style_bg_color(div, lv_color_hex(0x181C24), 0);
            lv_obj_set_style_bg_opa(div, LV_OPA_COVER, 0);
            lv_obj_set_style_border_width(div, 0, 0);
            lv_obj_set_style_pad_all(div, 0, 0);
        }
        for (int col = 0; col < 2; ++col) {
            int idx = row * 2 + col;
            int x = col * 484; /* 444px per col + 40px center gutter */

            lv_obj_t *k = lv_label_create(diag_card);
            lv_obj_set_pos(k, x + 4, y + 10);
            lv_obj_set_style_text_font(k, &km_evb_font_zh_26, 0);
            lv_obj_set_style_text_color(k, lv_color_hex(0x6E7681), 0);
            lv_label_set_text(k, k_diag_names[idx]);

            s_diag_val[idx] = lv_label_create(diag_card);
            lv_obj_set_width(s_diag_val[idx], 260);
            lv_obj_set_pos(s_diag_val[idx], x + 180, y + 10);
            lv_obj_set_style_text_align(s_diag_val[idx], LV_TEXT_ALIGN_RIGHT, 0);
            lv_obj_set_style_text_font(s_diag_val[idx], &km_evb_font_zh_26, 0);
            lv_obj_set_style_text_color(s_diag_val[idx], lv_color_hex(0xE6EDF3), 0);
            lv_label_set_text(s_diag_val[idx], "0");
        }
    }

    /* Vertical subtle center divider inside diagnostics grid */
    lv_obj_t *vdiv = lv_obj_create(diag_card);
    lv_obj_remove_flag(vdiv, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_set_pos(vdiv, 464, 58);
    lv_obj_set_size(vdiv, 1, 220);
    lv_obj_set_style_bg_color(vdiv, lv_color_hex(0x181C24), 0);
    lv_obj_set_style_bg_opa(vdiv, LV_OPA_COVER, 0);
    lv_obj_set_style_border_width(vdiv, 0, 0);
    lv_obj_set_style_pad_all(vdiv, 0, 0);

    /* 6. Subtle Footer (switches to amber wiring guide only if no SCK clock) */
    s_footer_lbl = lv_label_create(scr);
    lv_obj_align(s_footer_lbl, LV_ALIGN_BOTTOM_MID, 0, -56);
    lv_obj_set_style_text_font(s_footer_lbl, &km_evb_font_zh_26, 0);
    lv_obj_set_style_text_color(s_footer_lbl, lv_color_hex(0x3B4252), 0);
    lv_label_set_text(s_footer_lbl, "双 SPI 旁路监听 · 无侵入采样 · 自动极性识别");
}

static bool evb_ui_init(void)
{
    if (s_ui_ready) {
        return true;
    }

    evb_enable_lcd_power_rails();
    media_service_init();
    bk_frame_buffer_init();

    if (bk_display_dsi_bus_new(&s_dsi_bus, NULL) != AVDK_ERR_OK) {
        LOGE("bk_display_dsi_bus_new failed\r\n");
        return false;
    }

    const bk_lcd_panel_config_t panel_cfg = {
        .reset_pin = (int8_t)BOARD_LCD_PIN_RESET,
    };
    if (bk_lcd_mipi_panel_new(s_dsi_bus, &panel_cfg,
                              &lcd_device_hx8399c_mipi_1080x1920,
                              &s_panel) != AVDK_ERR_OK) {
        LOGE("bk_lcd_mipi_panel_new(hx8399c) failed\r\n");
        return false;
    }

    bk_display_dpu_config_t dpu_cfg = {
        .video.enable = true,
        .video.decompress = true,
        .video.format = BK_PIXEL_FORMAT_ARGB8888,
        .video.disp_x = 0,
        .video.disp_y = 0,
        .video.disp_w = lcd_device_hx8399c_mipi_1080x1920.timing.h_size,
        .video.disp_h = lcd_device_hx8399c_mipi_1080x1920.timing.v_size,
    };
    if (bk_display_dpu_ctlr_new(&s_dpu, s_panel, &dpu_cfg) != AVDK_ERR_OK ||
        bk_display_init(s_dpu) != AVDK_ERR_OK ||
        bk_display_open(s_dpu) != AVDK_ERR_OK) {
        LOGE("bk_display_dpu init/open failed\r\n");
        return false;
    }

    if (BOARD_LCD_PIN_BACKLIGHT >= 0) {
        gpio_id_t bl = (gpio_id_t)BOARD_LCD_PIN_BACKLIGHT;
        gpio_dev_unmap(bl);
        bk_gpio_enable_output(bl);
        bk_gpio_pull_up(bl);
        bk_gpio_set_capacity(bl, GPIO_DRIVER_CAPACITY_3);
        if (BOARD_LCD_BACKLIGHT_ACTIVE_LOW) {
            bk_gpio_set_output_low(bl);
        } else {
            bk_gpio_set_output_high(bl);
        }
    }

    lv_vnd_config_t lv_cfg;
    memset(&lv_cfg, 0, sizeof(lv_cfg));
    lv_cfg.width = EVB_DISP_W;
    lv_cfg.height = EVB_DISP_H;
    lv_cfg.render_mode = RENDER_PARTIAL_MODE;
    lv_cfg.draw_pixel_size = EVB_DISP_W * 64U * sizeof(bk_color_t);
    lv_cfg.rotation = ROTATE_NONE;
    lv_cfg.output_compress = true;
    lv_cfg.disp_width = EVB_DISP_COMP_W;
    lv_cfg.disp_height = EVB_DISP_COMP_H;

    uint32_t fb_size = (uint32_t)EVB_DISP_COMP_W * (uint32_t)EVB_DISP_COMP_H;
    for (int i = 0; i < CONFIG_LVGL_FRAME_BUFFER_NUM; ++i) {
        s_fb[i] = bk_frame_buffer_malloc((i % 2) ? MEM_SLAB_HEAP_UNCODED : MEM_SLAB_HEAP_CODED, fb_size);
        if (s_fb[i] == NULL) {
            LOGE("EVB LVGL fb[%d] alloc %u bytes failed\r\n", i, (unsigned)fb_size);
            return false;
        }
        lv_cfg.frame_buffer[i] = s_fb[i];
    }
    lv_cfg.args = s_dpu;
    lv_cfg.flush_cb = evb_lvgl_flush_cb;

    if (lv_vendor_init(&lv_cfg) != BK_OK) {
        LOGE("lv_vendor_init failed\r\n");
        return false;
    }

    lv_vendor_disp_lock();
    build_evb_ui_locked();
    lv_vendor_disp_unlock();
    lv_vendor_start();

    s_ui_ready = true;
    LOGI("EVB HX8399C 1080x1920 Chinese instrument UI ready (rst=%d bl=%d)\r\n",
         BOARD_LCD_PIN_RESET, BOARD_LCD_PIN_BACKLIGHT);
    return true;
}

static void fmt_compact_u32(char *out, size_t out_sz, uint32_t v)
{
    if (v >= 1000000U) {
        snprintf(out, out_sz, "%lu.%luM", (unsigned long)(v / 1000000U),
                 (unsigned long)((v % 1000000U) / 100000U));
    } else if (v >= 10000U) {
        snprintf(out, out_sz, "%lu.%luk", (unsigned long)(v / 1000U),
                 (unsigned long)((v % 1000U) / 100U));
    } else {
        snprintf(out, out_sz, "%lu", (unsigned long)v);
    }
}

static const lv_font_t *pick_keycap_font(const char *label)
{
    size_t n = strlen(label);
    if (n <= 5U) {
        return &km_evb_font_keycap_120;
    }
    if (n <= 9U) {
        return &km_evb_font_keycap_72;
    }
    return &key_mate_font_48;
}

static void evb_ui_refresh(const usb_ls_sniffer_status_t *st, bool key_updated)
{
    static const uint8_t k_mod_masks[4] = { 0x11U, 0x22U, 0x44U, 0x88U };

    if (!s_ui_ready || st == NULL) {
        return;
    }

    uint32_t total = st->dec.samples_total;
    uint32_t j_pct = (total > 0U) ? (uint32_t)(((uint64_t)st->dec.j_samples * 100ULL) / total) : 0U;
    uint32_t k_pct = (total > 0U) ? (uint32_t)(((uint64_t)st->dec.k_samples * 100ULL) / total) : 0U;
    uint32_t se0_pct = (total > 0U) ? (uint32_t)(((uint64_t)st->dec.se0_samples * 100ULL) / total) : 0U;

    const char *pill_txt = "等待键盘信号";
    uint32_t pill_bg = 0x111318;
    uint32_t pill_dot = 0x6E7681;
    bool no_clk = (st->dma_pairs_processed == 0U);
    if (no_clk) {
        pill_txt = "未检测到时钟";
        pill_bg = 0x2A1705;
        pill_dot = 0xF59E0B;
    } else if (st->dec.hid_report_count > 0U) {
        pill_txt = "监听中 · 13.3M";
        pill_bg = 0x071F17;
        pill_dot = 0x10B981;
    } else if (st->dec.keepalive_count > 0U || st->dec.tok_in_count > 0U) {
        pill_txt = "总线就绪 · 13.3M";
        pill_bg = 0x081E2E;
        pill_dot = 0x38BDF8;
    } else if (k_pct >= 80U && j_pct < 10U) {
        pill_txt = "极性识别中";
        pill_bg = 0x261015;
        pill_dot = 0xF43F5E;
    } else if (se0_pct >= 90U) {
        pill_txt = "总线复位中";
        pill_bg = 0x181C24;
        pill_dot = 0x94A3B8;
    }

    lv_vendor_disp_lock();

    lv_obj_set_style_bg_color(s_status_pill, lv_color_hex(pill_bg), 0);
    lv_obj_set_style_border_color(s_status_pill, lv_color_hex(pill_dot), 0);
    lv_obj_set_style_bg_color(s_status_dot, lv_color_hex(pill_dot), 0);
    lv_label_set_text(s_status_lbl, pill_txt);

    if (key_updated) {
        const char *label = key_mate_kbd_get_label(&s_kbd);
        bool has_label = (label != NULL && label[0] != '\0');
        uint32_t accent = accent_hex_color(s_kbd.live_accent);
        bool down = s_kbd.key_is_down;

        if (has_label) {
            lv_obj_set_style_text_font(s_keycap_lbl, pick_keycap_font(label), 0);
            lv_obj_set_style_text_color(s_keycap_lbl, lv_color_hex(down ? 0xFFFFFFU : 0xD0D7DEU), 0);
            lv_label_set_text(s_keycap_lbl, label);
            lv_label_set_text(s_keycap_cat_lbl, accent_zh_name(s_kbd.live_accent));
            lv_obj_set_style_text_color(s_keycap_cat_lbl,
                                        lv_color_hex(down ? accent : 0x6E7681U), 0);
        }

        const uint8_t *disp_pkt = s_has_latched ? s_latched_report : s_last_raw_report;
        if (s_has_latched) {
            lv_label_set_text_fmt(s_keycap_code_lbl, "0x%02X", (unsigned)disp_pkt[2]);
            lv_obj_set_style_text_color(s_keycap_code_lbl,
                                        lv_color_hex(down ? 0x94A3B8U : 0x525B6BU), 0);
        }

        /* Tactile 3D press animation: skirt border glows, dish depresses +10px */
        lv_obj_set_style_border_color(s_keycap_outer, lv_color_hex(down ? accent : 0x262C3AU), 0);
        lv_obj_set_style_shadow_ofs_y(s_keycap_outer, down ? 4 : 16, 0);
        lv_obj_align(s_keycap_outer, LV_ALIGN_CENTER, 0, down ? -46 : -56);
        lv_obj_set_style_bg_color(s_keycap_dish, lv_color_hex(down ? 0x1F2533U : 0x171B24U), 0);
        lv_obj_set_style_border_color(s_keycap_dish, lv_color_hex(down ? accent : 0x2B3242U), 0);

        lv_obj_set_style_bg_color(s_state_pill, lv_color_hex(down ? accent : 0x1C212BU), 0);
        lv_obj_set_style_text_color(s_state_lbl, lv_color_hex(down ? 0x000000U : 0x8B949EU), 0);
        lv_label_set_text(s_state_lbl, down ? "按下" : "抬起");

        /* Modifier bar always reflects real-time live modifier bits */
        uint8_t mod_bits = s_last_raw_report[0];
        for (int i = 0; i < 4; ++i) {
            bool active = ((mod_bits & k_mod_masks[i]) != 0U);
            lv_obj_set_style_bg_color(s_mod_box[i], lv_color_hex(active ? 0x2E1065U : 0x080A0EU), 0);
            lv_obj_set_style_border_width(s_mod_box[i], active ? 2 : 0, 0);
            lv_obj_set_style_border_color(s_mod_box[i], lv_color_hex(0xA855F7U), 0);
            lv_obj_set_style_text_color(s_mod_lbl[i], lv_color_hex(active ? 0xF3E8FFU : 0x484F58U), 0);
        }

        lv_label_set_text_fmt(s_key_sub_lbl, "修饰 0x%02X  ·  键值 0x%02X  ·  设备 %u / 端点 %u",
                              (unsigned)disp_pkt[0],
                              (unsigned)disp_pkt[2],
                              (unsigned)s_last_dev_addr,
                              (unsigned)s_last_dev_ep);

        /* Update Recent Keycap Chips */
        if (s_chip_count > 0U) {
            lv_obj_add_flag(s_chip_empty_lbl, LV_OBJ_FLAG_HIDDEN);
            for (int i = 0; i < EVB_MAX_CHIPS; ++i) {
                if ((uint8_t)i < s_chip_count) {
                    const evb_key_chip_t *c = &s_chips[i];
                    bool newest = ((uint8_t)i == s_chip_count - 1U);
                    uint32_t c_acc = accent_hex_color(c->accent);

                    lv_obj_remove_flag(s_chip_box[i], LV_OBJ_FLAG_HIDDEN);
                    if (c->repeat > 1U) {
                        lv_label_set_text_fmt(s_chip_lbl[i], "%s ×%u", c->label, (unsigned)c->repeat);
                    } else {
                        lv_label_set_text(s_chip_lbl[i], c->label);
                    }
                    lv_obj_set_style_bg_color(s_chip_box[i],
                                              lv_color_hex(newest ? 0x1D2432U : 0x13161EU), 0);
                    lv_obj_set_style_border_width(s_chip_box[i], newest ? 2 : 0, 0);
                    lv_obj_set_style_border_color(s_chip_box[i], lv_color_hex(c_acc), 0);
                    lv_obj_set_style_text_color(s_chip_lbl[i],
                                                lv_color_hex(newest ? 0xFFFFFFU : 0x9BA3B0U), 0);
                } else {
                    lv_obj_add_flag(s_chip_box[i], LV_OBJ_FLAG_HIDDEN);
                }
            }
        }

        /* Update 8-Byte HID Cells (latched last-down packet so release never wipes to 00) */
        if (s_has_latched) {
            lv_label_set_text(s_raw_badge_lbl,
                              s_frame_is_live ? "实时帧 · 8 字节" : "已锁存最近按下帧");
            lv_obj_set_style_text_color(s_raw_badge_lbl,
                                        lv_color_hex(s_frame_is_live ? 0x38BDF8U : 0x8B949EU), 0);
        }
        for (int i = 0; i < 8; ++i) {
            uint8_t b = disp_pkt[i];
            bool nz = (b != 0U);
            uint32_t hi_col = (i == 0) ? 0xC084FCU : 0x38BDF8U;
            uint32_t soft_col = (i == 0) ? 0xD8B4FEU : 0x7DD3FCU;

            lv_label_set_text_fmt(s_raw_cell_val[i], "%02X", (unsigned)b);
            if (!nz) {
                lv_obj_set_style_bg_color(s_raw_cell_box[i], lv_color_hex(0x080A0E), 0);
                lv_obj_set_style_border_width(s_raw_cell_box[i], 0, 0);
                lv_obj_set_style_text_color(s_raw_cell_val[i], lv_color_hex(0x3A404D), 0);
            } else if (s_frame_is_live) {
                lv_obj_set_style_bg_color(s_raw_cell_box[i],
                                          lv_color_hex((i == 0) ? 0x2B1055U : 0x0C2638U), 0);
                lv_obj_set_style_border_width(s_raw_cell_box[i], 2, 0);
                lv_obj_set_style_border_color(s_raw_cell_box[i], lv_color_hex(hi_col), 0);
                lv_obj_set_style_text_color(s_raw_cell_val[i], lv_color_hex(0xFFFFFF), 0);
            } else {
                lv_obj_set_style_bg_color(s_raw_cell_box[i], lv_color_hex(0x161B26), 0);
                lv_obj_set_style_border_width(s_raw_cell_box[i], 1, 0);
                lv_obj_set_style_border_color(s_raw_cell_box[i], lv_color_hex(0x2C3A4E), 0);
                lv_obj_set_style_text_color(s_raw_cell_val[i], lv_color_hex(soft_col), 0);
            }
        }
    }

    lv_label_set_text_fmt(s_wpm_lbl, "%u 字/分", (unsigned)key_mate_kbd_get_wpm(&s_kbd));
    lv_label_set_text_fmt(s_cnt_lbl, "累计 %lu 次", (unsigned long)s_kbd.total_key_downs);

    lv_label_set_text_fmt(s_diag_rate_lbl, "13.33MHz · 8.89× · %s",
                          st->polarity_swapped ? "极性翻转" : "极性正常");

    char a[16], b[16];
    fmt_compact_u32(a, sizeof(a), st->dec.keepalive_count);
    lv_label_set_text(s_diag_val[0], a);

    fmt_compact_u32(a, sizeof(a), st->dma_pairs_processed);
    lv_label_set_text(s_diag_val[1], a);

    fmt_compact_u32(a, sizeof(a), st->dec.tok_in_count);
    fmt_compact_u32(b, sizeof(b), st->dec.nak_count);
    lv_label_set_text_fmt(s_diag_val[2], "%s / %s", a, b);

    fmt_compact_u32(a, sizeof(a), st->dec.data_ok_count);
    fmt_compact_u32(b, sizeof(b), st->dec.ack_count);
    lv_label_set_text_fmt(s_diag_val[3], "%s / %s", a, b);

    fmt_compact_u32(a, sizeof(a), st->dec.hid_report_count);
    lv_label_set_text(s_diag_val[4], a);
    lv_obj_set_style_text_color(s_diag_val[4],
                                lv_color_hex((st->dec.hid_report_count > 0U) ? 0x38BDF8U : 0x8B949EU),
                                0);

    uint32_t crc_err = st->dec.crc5_errors + st->dec.crc16_errors;
    lv_label_set_text_fmt(s_diag_val[5], "%02X/%02X J%lu%% · CRC %lu",
                          (unsigned)st->last_dp_byte,
                          (unsigned)st->last_dm_byte,
                          (unsigned long)j_pct,
                          (unsigned long)crc_err);
    lv_obj_set_style_text_color(s_diag_val[5],
                                lv_color_hex((crc_err > 0U || st->spi_overflow_resyncs > 0U)
                                                 ? 0xF59E0BU
                                                 : 0x10B981U),
                                0);

    if (no_clk) {
        lv_label_set_text(s_footer_lbl, "请检查 H18 接线：P15 ↔ P13 (时钟) · P18/P17 (D+/D-) · GND");
        lv_obj_set_style_text_color(s_footer_lbl, lv_color_hex(0xF59E0B), 0);
    } else {
        lv_label_set_text(s_footer_lbl, "双 SPI 旁路监听 · 无侵入采样 · 自动极性识别");
        lv_obj_set_style_text_color(s_footer_lbl, lv_color_hex(0x3B4252), 0);
    }

    lv_vendor_disp_unlock();
}
#else
static bool evb_ui_init(void) { return false; }
static void evb_ui_refresh(const usb_ls_sniffer_status_t *st, bool key_updated)
{
    (void)st;
    (void)key_updated;
}
#endif

static void on_ls_hid_report(uint8_t dev_addr,
                             uint8_t ep,
                             const uint8_t *report,
                             size_t report_len,
                             void *user_ctx)
{
    (void)user_ctx;
    if (s_hid_queue == NULL || report == NULL || report_len == 0U) {
        return;
    }
    evb_hid_msg_t msg;
    memset(&msg, 0, sizeof(msg));
    msg.addr = dev_addr;
    msg.ep = ep;
    msg.len = (uint8_t)(report_len > sizeof(msg.data) ? sizeof(msg.data) : report_len);
    memcpy(msg.data, report, msg.len);
    (void)rtos_push_to_queue(&s_hid_queue, &msg, 0);
}

static void print_sniffer_stat(void)
{
    usb_ls_sniffer_status_t st;
    usb_ls_sniffer_get_status(&st);

    uint32_t total = st.dec.samples_total;
    uint32_t j_pct = (total > 0U) ? (uint32_t)(((uint64_t)st.dec.j_samples * 100ULL) / total) : 0U;
    uint32_t k_pct = (total > 0U) ? (uint32_t)(((uint64_t)st.dec.k_samples * 100ULL) / total) : 0U;
    uint32_t se0_pct = (total > 0U) ? (uint32_t)(((uint64_t)st.dec.se0_samples * 100ULL) / total) : 0U;

    LOGI("EVB LS Sniffer: running=%d clk=%luHz pol=%s pairs=%lu drop=%lu ovf=%lu\r\n",
         st.running ? 1 : 0, (unsigned long)st.sample_clk_hz,
         st.polarity_swapped ? "SWAP" : "NORM",
         (unsigned long)st.dma_pairs_processed, (unsigned long)st.dma_pairs_dropped,
         (unsigned long)st.spi_overflow_resyncs);
    LOGI("  LINE: last_dp=0x%02X last_dm=0x%02X | J=%lu%% K=%lu%% SE0=%lu%% SE1=%lu\r\n",
         (unsigned)st.last_dp_byte, (unsigned)st.last_dm_byte,
         (unsigned long)j_pct, (unsigned long)k_pct, (unsigned long)se0_pct,
         (unsigned long)st.dec.se1_samples);
    LOGI("  USB : KA=%lu RST=%lu PKT=%lu IN=%lu OUT=%lu SETUP=%lu DATA=%lu ACK=%lu NAK=%lu HID=%lu\r\n",
         (unsigned long)st.dec.keepalive_count, (unsigned long)st.dec.bus_reset_count,
         (unsigned long)st.dec.pkt_total, (unsigned long)st.dec.tok_in_count,
         (unsigned long)st.dec.tok_out_count, (unsigned long)st.dec.tok_setup_count,
         (unsigned long)st.dec.data_ok_count, (unsigned long)st.dec.ack_count,
         (unsigned long)st.dec.nak_count, (unsigned long)st.dec.hid_report_count);
    LOGI("  ERR : sync=%lu pid=%lu crc5=%lu crc16=%lu stuff=%lu | last_key=\"%s\" wpm=%u\r\n",
         (unsigned long)st.dec.sync_errors, (unsigned long)st.dec.pid_errors,
         (unsigned long)st.dec.crc5_errors, (unsigned long)st.dec.crc16_errors,
         (unsigned long)st.dec.stuff_errors, key_mate_kbd_get_label(&s_kbd),
         (unsigned)key_mate_kbd_get_wpm(&s_kbd));

    if (st.dma_pairs_processed == 0U) {
        LOGW("  HINT: 0 DMA pairs -> check H18 Pin15(GPIO35) <-> Pin13(GPIO36) SCK jumper\r\n");
    } else if (k_pct >= 80U && j_pct < 10U) {
        LOGW("  HINT: bus stays in K state -> D+/D- polarity inverted (try km_ls restart)\r\n");
    }
}

static void km_ls_cmd(char *buf, int len, int argc, char **argv)
{
    (void)buf;
    (void)len;
    if (argc < 2 || strcmp(argv[1], "stat") == 0) {
        print_sniffer_stat();
        return;
    }
    if (strcmp(argv[1], "raw") == 0 && argc >= 3) {
        bool en = (strcmp(argv[2], "on") == 0 || strcmp(argv[2], "1") == 0);
        usb_ls_sniffer_set_raw_dump(en);
        LOGI("raw packet dump=%d\r\n", en ? 1 : 0);
    } else if (strcmp(argv[1], "ack") == 0 && argc >= 3) {
        bool en = (strcmp(argv[2], "on") == 0 || strcmp(argv[2], "1") == 0);
        usb_ls_sniffer_set_require_ack(en);
        LOGI("require_ack=%d\r\n", en ? 1 : 0);
    } else if (strcmp(argv[1], "restart") == 0) {
        int rc = usb_ls_sniffer_restart();
        LOGI("sniffer restart rc=%d\r\n", rc);
    } else {
        LOGI("usage: ap_cmd km_ls <stat|raw <on|off>|ack <on|off>|restart>\r\n");
    }
}

static const struct cli_command s_evb_ls_cmds[] = {
    {"km_ls", "USB LS 1.5M sniffer: km_ls <stat|raw|ack|restart>", km_ls_cmd},
};

static bool report_has_activity(const uint8_t data[8])
{
    if (data[0] != 0U) {
        return true;
    }
    for (int i = 2; i < 8; ++i) {
        if (data[i] != 0U) {
            return true;
        }
    }
    return false;
}

static void evb_ls_app_task(void *arg)
{
    (void)arg;
    (void)bk_board_init(BK_BOARD_PROFILE_MINIMAL);

    /* Passive sniffer does not intercept CapsLock; set huge threshold so CapsLock displays cleanly. */
    key_mate_kbd_init(&s_kbd, 60000U, false);

    if (rtos_init_queue(&s_hid_queue, "km_ls_q", sizeof(evb_hid_msg_t), 32) != BK_OK) {
        LOGE("init km_ls_q failed\r\n");
    }

    bool ui_ok = evb_ui_init();
    int snif_rc = usb_ls_sniffer_start(on_ls_hid_report, NULL);

    (void)cli_register_commands(s_evb_ls_cmds, sizeof(s_evb_ls_cmds) / sizeof(s_evb_ls_cmds[0]));

    LOGI("READY: key_mate EVB USB LS 1.5M passive sniffer (ui=%d sniffer=%d)\r\n",
         ui_ok ? 1 : 0, snif_rc);
    LOGI("Wiring H18: Pin15(GPIO%d,SPI0_SCK)->Pin13(GPIO%d,SPI1_SCK) | Pin18(GPIO%d)+Pin17(GPIO%d)=D+/D-(auto) | GND\r\n",
         USB_LS_SNIFFER_SCK0_GPIO, USB_LS_SNIFFER_SCK1_GPIO,
         USB_LS_SNIFFER_DP_GPIO, USB_LS_SNIFFER_DM_GPIO);

    uint32_t last_diag_ms = (uint32_t)rtos_get_time();
    uint32_t last_tick_ms = last_diag_ms;

    for (;;) {
        evb_hid_msg_t msg;
        bool key_updated = false;

        if (s_hid_queue != NULL && rtos_pop_from_queue(&s_hid_queue, &msg, 30) == BK_OK) {
            uint32_t now_ms = (uint32_t)rtos_get_time();
            do {
                bool changed = (memcmp(s_last_raw_report, msg.data, sizeof(s_last_raw_report)) != 0);
                memcpy(s_last_raw_report, msg.data, sizeof(s_last_raw_report));
                s_last_dev_addr = msg.addr;
                s_last_dev_ep = msg.ep;

                bool active = report_has_activity(msg.data);
                if (active) {
                    memcpy(s_latched_report, msg.data, sizeof(s_latched_report));
                    s_has_latched = true;
                }
                s_frame_is_live = active;

                key_mate_kbd_action_t act;
                key_mate_kbd_process_report(&s_kbd, msg.data, msg.len, now_ms, &act);

                if (s_kbd.total_key_downs > s_prev_key_downs) {
                    s_prev_key_downs = s_kbd.total_key_downs;
                    push_key_chip(key_mate_kbd_get_label(&s_kbd), s_kbd.live_accent);
                }

                if (changed || act.ui_changed) {
                    s_ui_report_seq++;
                    key_updated = true;
                    LOGI("HID[%lu] addr=%u ep=%u [%02X %02X %02X %02X %02X %02X %02X %02X] -> \"%s\" (%s)\r\n",
                         (unsigned long)s_ui_report_seq,
                         (unsigned)msg.addr, (unsigned)msg.ep,
                         (unsigned)msg.data[0], (unsigned)msg.data[1],
                         (unsigned)msg.data[2], (unsigned)msg.data[3],
                         (unsigned)msg.data[4], (unsigned)msg.data[5],
                         (unsigned)msg.data[6], (unsigned)msg.data[7],
                         key_mate_kbd_get_label(&s_kbd),
                         s_kbd.key_is_down ? "DOWN" : "UP");
                }
            } while (rtos_pop_from_queue(&s_hid_queue, &msg, 0) == BK_OK);
        }

        uint32_t now_ms = (uint32_t)rtos_get_time();
        if ((now_ms - last_tick_ms) >= 50U) {
            last_tick_ms = now_ms;
            key_mate_kbd_action_t tick_act;
            key_mate_kbd_tick(&s_kbd, now_ms, &tick_act);
        }

        if (ui_ok && (key_updated || (now_ms - last_diag_ms) >= 250U)) {
            last_diag_ms = now_ms;
            usb_ls_sniffer_status_t st;
            usb_ls_sniffer_get_status(&st);
            evb_ui_refresh(&st, key_updated);
        }
    }
}

int key_mate_evb_app_start(void)
{
    beken_thread_t thread = NULL;
    if (rtos_create_thread(&thread,
                           BEKEN_DEFAULT_WORKER_PRIORITY,
                           "km_evb_ls",
                           (beken_thread_function_t)evb_ls_app_task,
                           8192,
                           NULL) != BK_OK) {
        LOGE("create km_evb_ls task failed\r\n");
        return -1;
    }
    return 0;
}

#else /* !KEY_MATE_EVB_LS_SNIFFER */

int key_mate_evb_app_start(void)
{
    return -1;
}

#endif /* KEY_MATE_EVB_LS_SNIFFER */
