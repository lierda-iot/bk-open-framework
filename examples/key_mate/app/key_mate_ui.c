/* SPDX-License-Identifier: Apache-2.0 */
#include "key_mate_ui.h"
#include "key_mate_config.h"
#include "key_mate_font_zh.h"

#include <stdio.h>
#include <string.h>

#include <components/log.h>
#include <driver/gpio.h>
#include "gpio_driver.h"

#if CONFIG_BK_DISPLAY && CONFIG_LVGL
#include <components/bk_display.h>
#include <components/bk_display_bus.h>
#include <components/bk_frame_buffer.h>
#include <components/bk_lcd_panel.h>
#include "lvgl.h"
#include "lv_vendor.h"
#include "bk_port_mem.h"
#if CONFIG_TP
#include <driver/drv_tp.h>
#endif

#if defined(__has_include)
#if __has_include("board_pins.h")
#include "board_pins.h"
#endif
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

#define TAG "km_ui"
#define LOGI(...) BK_LOGI(TAG, ##__VA_ARGS__)
#define LOGW(...) BK_LOGW(TAG, ##__VA_ARGS__)
#define LOGE(...) BK_LOGE(TAG, ##__VA_ARGS__)

#define DISP_W      320
#define DISP_H      385
#define DISP_COMP_W ((DISP_W + 15) & ~15)
#define DISP_COMP_H ((DISP_H + 3) & ~3)

typedef enum {
    CONN_UART = 0,
    CONN_USB_WAIT,
    CONN_USB_READY,
    CONN_USB_SLEEP,
} ui_conn_state_t;

typedef enum {
    UI_PAGE_VOICE = 0,
    UI_PAGE_KBD = 1,
    UI_PAGE_CFG = 2,
    UI_PAGE_BT = 3,
} ui_page_t;

static bk_display_bus_handle_t    s_dsi_bus = NULL;
static bk_avdk_lcd_panel_handle_t s_panel = NULL;
static bk_display_ctlr_handle_t   s_dpu = NULL;
static key_mate_ui_action_cb_t    s_on_action = NULL;
static bool                       s_ui_ready = false;
static ui_page_t                  s_cur_page = UI_PAGE_VOICE;
static bool                       s_cur_usb_mode = false;
static bool                       s_cur_bt_conn = false;
static bool                       s_cur_bt_scanning = false;

/* Four full-screen containers on the active screen for instant glitch-free page toggling */
static lv_obj_t *s_page_main = NULL;
static lv_obj_t *s_page_kbd = NULL;
static lv_obj_t *s_page_cfg = NULL;
static lv_obj_t *s_page_bt = NULL;

/* Voice main screen widgets */
static lv_obj_t *s_status_dot = NULL;
static lv_obj_t *s_status_lbl = NULL;
static lv_obj_t *s_bt_dot = NULL;
static lv_obj_t *s_bt_lbl = NULL;
static lv_obj_t *s_caps_dot = NULL;
static lv_obj_t *s_hero_btn = NULL;
static lv_obj_t *s_hero_title = NULL;
static lv_obj_t *s_hero_sub = NULL;
static lv_obj_t *s_wave_bars[5] = { NULL };
static lv_obj_t *s_kbd_key_pill = NULL;
static lv_obj_t *s_kbd_key_lbl = NULL;
static lv_obj_t *s_kbd_wpm_lbl = NULL;
static lv_obj_t *s_kbd_priv_lbl = NULL;
static lv_obj_t *s_btn_mute = NULL;
static lv_obj_t *s_btn_mute_lbl = NULL;
static lv_obj_t *s_btn_send = NULL;

/* 3D Keycap Stage widgets (s_page_kbd) */
static lv_obj_t *s_k_usb_dot = NULL;
static lv_obj_t *s_k_usb_lbl = NULL;
static lv_obj_t *s_k_bt_dot = NULL;
static lv_obj_t *s_k_caps_dot = NULL;
static lv_obj_t *s_k_mod_base = NULL;
static lv_obj_t *s_k_mod_cap = NULL;
static lv_obj_t *s_k_mod_lbl = NULL;
static lv_obj_t *s_k_plus_lbl = NULL;
static lv_obj_t *s_k_main_base = NULL;
static lv_obj_t *s_k_main_cap = NULL;
static lv_obj_t *s_k_main_lbl = NULL;
static lv_obj_t *s_k_trail_tag = NULL;
static lv_obj_t *s_k_trail_lbl = NULL;
static lv_obj_t *s_k_wpm_num = NULL;
static lv_obj_t *s_k_wpm_fill = NULL;
static lv_obj_t *s_k_btn_priv = NULL;
static lv_obj_t *s_k_btn_priv_lbl = NULL;
static lv_obj_t *s_k_btn_mute = NULL;
static lv_obj_t *s_k_btn_mute_lbl = NULL;

/* Settings screen widgets */
#define KM_UI_PRESET_COUNT 7
static lv_obj_t *s_preset_btns[KM_UI_PRESET_COUNT] = { NULL };
static lv_obj_t *s_btn_auto_usb = NULL;
static lv_obj_t *s_btn_auto_usb_lbl = NULL;
static lv_obj_t *s_btn_uart_usb = NULL;
static lv_obj_t *s_btn_uart_usb_lbl = NULL;
static lv_obj_t *s_cfg_bt_lbl = NULL;
static lv_obj_t *s_btn_priv = NULL;
static lv_obj_t *s_btn_priv_lbl = NULL;

/* BT Device Picker page widgets (s_page_bt) */
static lv_obj_t *s_bt_btn_scan = NULL;
static lv_obj_t *s_bt_btn_scan_lbl = NULL;
static lv_obj_t *s_bt_banner_lbl = NULL;
static lv_obj_t *s_bt_act1_btn = NULL;
static lv_obj_t *s_bt_act1_lbl = NULL;
static lv_obj_t *s_bt_act2_btn = NULL;
static lv_obj_t *s_bt_empty_lbl = NULL;
static lv_obj_t *s_bt_rows[KM_UI_BT_LIST_MAX] = { NULL };
static lv_obj_t *s_bt_row_badge[KM_UI_BT_LIST_MAX] = { NULL };
static lv_obj_t *s_bt_row_badge_lbl[KM_UI_BT_LIST_MAX] = { NULL };
static lv_obj_t *s_bt_row_name[KM_UI_BT_LIST_MAX] = { NULL };
static lv_obj_t *s_bt_row_rssi[KM_UI_BT_LIST_MAX] = { NULL };

/* Cached visual state to avoid redundant redraws */
static int      s_prev_conn = -1;
static int      s_prev_bt_state = -1;
static int      s_prev_caps_led = -1;
static int      s_prev_privacy = -1;
static int      s_prev_key_pulse = -1;
static int      s_prev_wpm = -1;
static int      s_prev_hero_style = -1;
static int      s_prev_mute = -1;
static int      s_prev_preset = -2;
static int      s_prev_auto_usb = -1;
static int      s_prev_usb_mode = -1;
static int      s_prev_k_pressed = -1;
static int      s_prev_k_accent = -1;
static int      s_prev_bt_banner_mode = -1;
static int      s_prev_bt_scan_btn = -1;
static int      s_prev_bt_item_cnt = -1;
static uint32_t s_last_key_seq = 0U;
static uint32_t s_smooth_level = 0U;
static uint32_t s_wave_phase = 0U;
static char     s_prev_hero_title[32] = "";
static char     s_prev_hero_sub[40] = "";
static char     s_prev_key_lbl[24] = "";
static char     s_prev_k_main[16] = "";
static char     s_prev_k_mod[16] = "";
static char     s_prev_k_trail[32] = "";
static char     s_prev_cfg_bt[40] = "";
static char     s_prev_bt_banner[40] = "";
static char     s_prev_bt_row_lbl[KM_UI_BT_LIST_MAX][24] = {{0}};
static int8_t   s_prev_bt_row_rssi[KM_UI_BT_LIST_MAX] = {0};
static uint8_t  s_prev_bt_row_kind[KM_UI_BT_LIST_MAX] = {0xFFU, 0xFFU, 0xFFU, 0xFFU, 0xFFU, 0xFFU};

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

static uint32_t isqrt_u32(uint32_t x)
{
    uint32_t res = 0U;
    uint32_t bit = 1U << 30;
    while (bit > x) {
        bit >>= 2;
    }
    while (bit != 0U) {
        if (x >= res + bit) {
            x -= res + bit;
            res = (res >> 1) + bit;
        } else {
            res >>= 1;
        }
        bit >>= 2;
    }
    return res;
}

static uint32_t peak_to_level_pct(uint16_t peak)
{
    uint32_t pct = isqrt_u32((uint32_t)peak);
    if (pct > 100U) {
        pct = 100U;
    }
    return pct;
}

static ui_conn_state_t compute_conn(const key_mate_ui_state_t *st)
{
    if (!st->usb_mode) {
        return CONN_UART;
    }
    if (st->usb_suspended) {
        return CONN_USB_SLEEP;
    }
    if (!st->usb_configured) {
        return CONN_USB_WAIT;
    }
    return CONN_USB_READY;
}

static int detect_preset_idx(uint8_t mod, uint8_t key)
{
    if (mod == KEY_MATE_MOD_LGUI && key == 0x0BU) { /* Win+H */
        return 0;
    }
    if (mod == KEY_MATE_MOD_LCTRL && key == KEY_MATE_KEY_F12) { /* Ctrl+F12 */
        return 1;
    }
    if (mod == (KEY_MATE_MOD_LCTRL | KEY_MATE_MOD_LSHIFT) && key == 0x04U) { /* Ctrl+Shift+A */
        return 2;
    }
    if (mod == KEY_MATE_MOD_LALT && key == KEY_MATE_KEY_SPACE) { /* Alt+Space */
        return 3;
    }
    if (mod == (KEY_MATE_MOD_LCTRL | KEY_MATE_MOD_LALT) && key == KEY_MATE_KEY_SPACE) { /* Ctrl+Alt+Space */
        return 4;
    }
    if (mod == KEY_MATE_MOD_LGUI && key == KEY_MATE_KEY_SPACE) { /* Cmd+Space */
        return 5;
    }
    if (mod == 0U && key == KEY_MATE_KEY_F19) { /* F19 */
        return 6;
    }
    return -1;
}

static void set_active_page(ui_page_t page)
{
    s_cur_page = page;
    if (page == UI_PAGE_VOICE) {
        lv_obj_remove_flag(s_page_main, LV_OBJ_FLAG_HIDDEN);
        lv_obj_add_flag(s_page_kbd, LV_OBJ_FLAG_HIDDEN);
        lv_obj_add_flag(s_page_cfg, LV_OBJ_FLAG_HIDDEN);
        lv_obj_add_flag(s_page_bt, LV_OBJ_FLAG_HIDDEN);
    } else if (page == UI_PAGE_KBD) {
        lv_obj_add_flag(s_page_main, LV_OBJ_FLAG_HIDDEN);
        lv_obj_remove_flag(s_page_kbd, LV_OBJ_FLAG_HIDDEN);
        lv_obj_add_flag(s_page_cfg, LV_OBJ_FLAG_HIDDEN);
        lv_obj_add_flag(s_page_bt, LV_OBJ_FLAG_HIDDEN);
    } else if (page == UI_PAGE_BT) {
        lv_obj_add_flag(s_page_main, LV_OBJ_FLAG_HIDDEN);
        lv_obj_add_flag(s_page_kbd, LV_OBJ_FLAG_HIDDEN);
        lv_obj_add_flag(s_page_cfg, LV_OBJ_FLAG_HIDDEN);
        lv_obj_remove_flag(s_page_bt, LV_OBJ_FLAG_HIDDEN);
    } else {
        lv_obj_add_flag(s_page_main, LV_OBJ_FLAG_HIDDEN);
        lv_obj_add_flag(s_page_kbd, LV_OBJ_FLAG_HIDDEN);
        lv_obj_add_flag(s_page_bt, LV_OBJ_FLAG_HIDDEN);
        lv_obj_remove_flag(s_page_cfg, LV_OBJ_FLAG_HIDDEN);
    }
}

static void on_open_bt_page_cb(lv_event_t *e)
{
    (void)e;
    set_active_page(UI_PAGE_BT);
    if (!s_cur_bt_conn && !s_cur_bt_scanning && s_on_action != NULL) {
        s_on_action(KM_UI_ACT_BT_SCAN);
    }
}

static void on_close_bt_page_cb(lv_event_t *e)
{
    (void)e;
    if (s_cur_bt_scanning && s_on_action != NULL) {
        s_on_action(KM_UI_ACT_BT_STOP_SCAN);
    }
    set_active_page(UI_PAGE_VOICE);
}

static void on_bt_scan_toggle_cb(lv_event_t *e)
{
    (void)e;
    if (s_on_action == NULL) {
        return;
    }
    s_on_action(s_cur_bt_scanning ? KM_UI_ACT_BT_STOP_SCAN : KM_UI_ACT_BT_SCAN);
}

static void on_bt_act1_cb(lv_event_t *e)
{
    (void)e;
    if (s_on_action == NULL) {
        return;
    }
    s_on_action(s_cur_bt_conn ? KM_UI_ACT_BT_DISC : KM_UI_ACT_BT_RECONN);
}

static void on_bt_forget_cb(lv_event_t *e)
{
    (void)e;
    if (s_on_action != NULL) {
        s_on_action(KM_UI_ACT_BT_FORGET);
    }
}

static void on_bt_row_click_cb(lv_event_t *e)
{
    int idx = (int)(intptr_t)lv_event_get_user_data(e);
    if (s_on_action == NULL || idx < 0 || idx >= (int)KM_UI_BT_LIST_MAX) {
        return;
    }
    s_on_action((key_mate_ui_action_t)(KM_UI_ACT_BT_CONN_0 + idx));
}

static void on_open_settings_cb(lv_event_t *e)
{
    (void)e;
    set_active_page(UI_PAGE_CFG);
}

static void on_close_settings_cb(lv_event_t *e)
{
    (void)e;
    set_active_page(UI_PAGE_VOICE);
}

static void on_open_kbd_page_cb(lv_event_t *e)
{
    (void)e;
    set_active_page(UI_PAGE_KBD);
}

static void on_open_voice_page_cb(lv_event_t *e)
{
    (void)e;
    set_active_page(UI_PAGE_VOICE);
}

static void on_ptt_direct_cb(lv_event_t *e)
{
    (void)e;
    if (s_on_action != NULL) {
        s_on_action(KM_UI_ACT_PTT_TAP);
    }
}

static void on_hero_click_cb(lv_event_t *e)
{
    (void)e;
    if (s_on_action == NULL) {
        return;
    }
    /* Zero dead buttons: if currently in UART mode, tapping the Hero button enters USB mode. */
    if (!s_cur_usb_mode) {
        s_on_action(KM_UI_ACT_USB_TOG);
    } else {
        s_on_action(KM_UI_ACT_PTT_TAP);
    }
}

static void on_mute_click_cb(lv_event_t *e)
{
    (void)e;
    if (s_on_action != NULL) {
        s_on_action(KM_UI_ACT_MUTE_TOG);
    }
}

static void on_send_click_cb(lv_event_t *e)
{
    (void)e;
    if (s_on_action != NULL) {
        s_on_action(KM_UI_ACT_PTT_HOLD);
    }
}

static void on_preset_click_cb(lv_event_t *e)
{
    int idx = (int)(intptr_t)lv_event_get_user_data(e);
    if (s_on_action == NULL || idx < 0 || idx >= KM_UI_PRESET_COUNT) {
        return;
    }
    s_on_action((key_mate_ui_action_t)(KM_UI_ACT_PRESET_0 + idx));
}

static void on_toggle_auto_usb_cb(lv_event_t *e)
{
    (void)e;
    if (s_on_action != NULL) {
        s_on_action(KM_UI_ACT_TOGGLE_AUTO_USB);
    }
}

static void on_mode_switch_cb(lv_event_t *e)
{
    (void)e;
    if (s_on_action != NULL) {
        s_on_action(KM_UI_ACT_USB_TOG);
    }
    set_active_page(UI_PAGE_VOICE);
}

static void on_toggle_privacy_cb(lv_event_t *e)
{
    (void)e;
    if (s_on_action != NULL) {
        s_on_action(KM_UI_ACT_TOGGLE_PRIVACY);
    }
}

static void on_bt_reconn_cb(lv_event_t *e)
{
    (void)e;
    if (s_on_action != NULL) {
        s_on_action(KM_UI_ACT_BT_RECONN);
    }
    set_active_page(UI_PAGE_VOICE);
}

static void on_bt_scan_cb(lv_event_t *e)
{
    (void)e;
    set_active_page(UI_PAGE_BT);
    if (s_on_action != NULL) {
        s_on_action(KM_UI_ACT_BT_SCAN);
    }
}

static void style_clean_box(lv_obj_t *obj, uint32_t bg_hex, int32_t radius)
{
    lv_obj_remove_flag(obj, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_set_style_bg_color(obj, lv_color_hex(bg_hex), 0);
    lv_obj_set_style_bg_opa(obj, LV_OPA_COVER, 0);
    lv_obj_set_style_radius(obj, radius, 0);
    lv_obj_set_style_border_width(obj, 0, 0);
    lv_obj_set_style_shadow_width(obj, 0, 0);
    lv_obj_set_style_pad_all(obj, 0, 0);
}

static void build_main_page(lv_obj_t *scr)
{
    s_page_main = lv_obj_create(scr);
    lv_obj_set_size(s_page_main, DISP_H, DISP_W);
    lv_obj_set_pos(s_page_main, 0, 0);
    style_clean_box(s_page_main, 0x000000, 0);

    /* Top row inside curved-bezel safe area: x=46..339, y=16..46 */
    lv_obj_t *status_pill = lv_obj_create(s_page_main);
    lv_obj_set_size(status_pill, 134, 30);
    lv_obj_set_pos(status_pill, 46, 16);
    style_clean_box(status_pill, 0x141A26, 15);

    s_status_dot = lv_obj_create(status_pill);
    lv_obj_set_size(s_status_dot, 8, 8);
    lv_obj_align(s_status_dot, LV_ALIGN_LEFT_MID, 12, 0);
    style_clean_box(s_status_dot, 0x3B82F6, 4);

    s_status_lbl = lv_label_create(status_pill);
    lv_obj_set_style_text_font(s_status_lbl, &key_mate_font_13, 0);
    lv_obj_set_style_text_color(s_status_lbl, lv_color_hex(0xE2E8F0), 0);
    lv_label_set_text(s_status_lbl, "串口模式");
    lv_obj_align(s_status_lbl, LV_ALIGN_LEFT_MID, 25, 0);

    /* BT + CapsLock status badge pill (tappable to open BT Device Picker) */
    lv_obj_t *bt_pill = lv_button_create(s_page_main);
    lv_obj_set_size(bt_pill, 78, 30);
    lv_obj_set_pos(bt_pill, 185, 16);
    style_clean_box(bt_pill, 0x141A26, 15);
    lv_obj_set_style_bg_color(bt_pill, lv_color_hex(0x28354E), LV_STATE_PRESSED);
    lv_obj_add_event_cb(bt_pill, on_open_bt_page_cb, LV_EVENT_CLICKED, NULL);

    s_bt_dot = lv_obj_create(bt_pill);
    lv_obj_set_size(s_bt_dot, 8, 8);
    lv_obj_align(s_bt_dot, LV_ALIGN_LEFT_MID, 10, 0);
    lv_obj_remove_flag(s_bt_dot, LV_OBJ_FLAG_CLICKABLE);
    style_clean_box(s_bt_dot, 0x64748B, 4);

    s_bt_lbl = lv_label_create(bt_pill);
    lv_obj_set_style_text_font(s_bt_lbl, &key_mate_font_13, 0);
    lv_obj_set_style_text_color(s_bt_lbl, lv_color_hex(0xCBD5E1), 0);
    lv_label_set_text(s_bt_lbl, "BT");
    lv_obj_align(s_bt_lbl, LV_ALIGN_LEFT_MID, 23, 0);

    s_caps_dot = lv_obj_create(bt_pill);
    lv_obj_set_size(s_caps_dot, 8, 8);
    lv_obj_align(s_caps_dot, LV_ALIGN_RIGHT_MID, -10, 0);
    lv_obj_remove_flag(s_caps_dot, LV_OBJ_FLAG_CLICKABLE);
    style_clean_box(s_caps_dot, 0x1F2937, 4);

    lv_obj_t *btn_cfg = lv_button_create(s_page_main);
    lv_obj_set_size(btn_cfg, 70, 30);
    lv_obj_set_pos(btn_cfg, 269, 16);
    style_clean_box(btn_cfg, 0x1A2233, 15);
    lv_obj_set_style_bg_color(btn_cfg, lv_color_hex(0x28354E), LV_STATE_PRESSED);
    lv_obj_add_event_cb(btn_cfg, on_open_settings_cb, LV_EVENT_CLICKED, NULL);
    lv_obj_t *cfg_lbl = lv_label_create(btn_cfg);
    lv_obj_set_style_text_font(cfg_lbl, &key_mate_font_13, 0);
    lv_obj_set_style_text_color(cfg_lbl, lv_color_hex(0xCBD5E1), 0);
    lv_label_set_text(cfg_lbl, "设置 ›");
    lv_obj_center(cfg_lbl);

    /* Center Hero Voice Touch Card: x=34..351 (w=317), y=54..172 (h=118), radius=28 */
    s_hero_btn = lv_button_create(s_page_main);
    lv_obj_set_size(s_hero_btn, 317, 118);
    lv_obj_set_pos(s_hero_btn, 34, 54);
    style_clean_box(s_hero_btn, 0x0F1F3D, 28);
    lv_obj_set_style_border_width(s_hero_btn, 2, 0);
    lv_obj_set_style_border_color(s_hero_btn, lv_color_hex(0x2563EB), 0);
    lv_obj_set_style_bg_color(s_hero_btn, lv_color_hex(0x1D4ED8), LV_STATE_PRESSED);
    lv_obj_add_event_cb(s_hero_btn, on_hero_click_cb, LV_EVENT_CLICKED, NULL);

    s_hero_title = lv_label_create(s_hero_btn);
    lv_obj_set_style_text_font(s_hero_title, &key_mate_font_24, 0);
    lv_obj_set_style_text_color(s_hero_title, lv_color_hex(0xFFFFFF), 0);
    lv_label_set_text(s_hero_title, "点一下说话");
    lv_obj_align(s_hero_title, LV_ALIGN_TOP_MID, 0, 10);

    s_hero_sub = lv_label_create(s_hero_btn);
    lv_obj_set_style_text_font(s_hero_sub, &key_mate_font_13, 0);
    lv_obj_set_style_text_color(s_hero_sub, lv_color_hex(0x94A3B8), 0);
    lv_label_set_text(s_hero_sub, "快捷键：Cmd+Space");
    lv_obj_align(s_hero_sub, LV_ALIGN_TOP_MID, 0, 42);

    /* 5 symmetrical live audio waveform bars centered in lower half of Hero Card */
    lv_obj_t *wave_box = lv_obj_create(s_hero_btn);
    lv_obj_set_size(wave_box, 124, 38);
    lv_obj_align(wave_box, LV_ALIGN_BOTTOM_MID, 0, -8);
    lv_obj_remove_flag(wave_box, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_remove_flag(wave_box, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_set_style_bg_opa(wave_box, LV_OPA_TRANSP, 0);
    lv_obj_set_style_border_width(wave_box, 0, 0);
    lv_obj_set_style_pad_all(wave_box, 0, 0);

    for (int i = 0; i < 5; ++i) {
        s_wave_bars[i] = lv_obj_create(wave_box);
        lv_obj_set_size(s_wave_bars[i], 10, 8);
        lv_obj_align(s_wave_bars[i], LV_ALIGN_CENTER, (i - 2) * 24, 0);
        lv_obj_remove_flag(s_wave_bars[i], LV_OBJ_FLAG_CLICKABLE);
        style_clean_box(s_wave_bars[i], 0x34D399, 5);
    }

    /* Live Keyboard Monitor & WPM Strip: x=38..347 (w=309), y=180..222 (h=42); tap opens 3D Keycap Stage */
    lv_obj_t *kbd_strip = lv_button_create(s_page_main);
    lv_obj_set_size(kbd_strip, 309, 42);
    lv_obj_set_pos(kbd_strip, 38, 180);
    style_clean_box(kbd_strip, 0x111827, 16);
    lv_obj_set_style_border_width(kbd_strip, 1, 0);
    lv_obj_set_style_border_color(kbd_strip, lv_color_hex(0x1F2937), 0);
    lv_obj_set_style_bg_color(kbd_strip, lv_color_hex(0x1E293B), LV_STATE_PRESSED);
    lv_obj_add_event_cb(kbd_strip, on_open_kbd_page_cb, LV_EVENT_CLICKED, NULL);

    s_kbd_key_pill = lv_obj_create(kbd_strip);
    lv_obj_set_size(s_kbd_key_pill, 148, 30);
    lv_obj_align(s_kbd_key_pill, LV_ALIGN_LEFT_MID, 6, 0);
    lv_obj_remove_flag(s_kbd_key_pill, LV_OBJ_FLAG_CLICKABLE);
    style_clean_box(s_kbd_key_pill, 0x1E293B, 10);
    lv_obj_set_style_border_width(s_kbd_key_pill, 1, 0);
    lv_obj_set_style_border_color(s_kbd_key_pill, lv_color_hex(0x334155), 0);

    s_kbd_key_lbl = lv_label_create(s_kbd_key_pill);
    lv_obj_set_style_text_font(s_kbd_key_lbl, &key_mate_font_16, 0);
    lv_obj_set_style_text_color(s_kbd_key_lbl, lv_color_hex(0xF8FAFC), 0);
    lv_label_set_text(s_kbd_key_lbl, "BT Idle");
    lv_obj_center(s_kbd_key_lbl);

    s_kbd_wpm_lbl = lv_label_create(kbd_strip);
    lv_obj_set_style_text_font(s_kbd_wpm_lbl, &key_mate_font_13, 0);
    lv_obj_set_style_text_color(s_kbd_wpm_lbl, lv_color_hex(0x64748B), 0);
    lv_label_set_text(s_kbd_wpm_lbl, "0 WPM");
    lv_obj_align(s_kbd_wpm_lbl, LV_ALIGN_LEFT_MID, 164, 0);

    s_kbd_priv_lbl = lv_label_create(kbd_strip);
    lv_obj_set_style_text_font(s_kbd_priv_lbl, &key_mate_font_13, 0);
    lv_obj_set_style_text_color(s_kbd_priv_lbl, lv_color_hex(0x64748B), 0);
    lv_label_set_text(s_kbd_priv_lbl, "SHOW");
    lv_obj_align(s_kbd_priv_lbl, LV_ALIGN_RIGHT_MID, -12, 0);

    /* Bottom 2 symmetrical pill buttons safely inset from bottom curved corners: x=42..343, y=232..288 */
    s_btn_mute = lv_button_create(s_page_main);
    lv_obj_set_size(s_btn_mute, 144, 56);
    lv_obj_set_pos(s_btn_mute, 42, 232);
    style_clean_box(s_btn_mute, 0x161D2C, 28);
    lv_obj_set_style_border_width(s_btn_mute, 1, 0);
    lv_obj_set_style_border_color(s_btn_mute, lv_color_hex(0x2A3650), 0);
    lv_obj_set_style_bg_color(s_btn_mute, lv_color_hex(0x28354E), LV_STATE_PRESSED);
    lv_obj_add_event_cb(s_btn_mute, on_mute_click_cb, LV_EVENT_CLICKED, NULL);
    s_btn_mute_lbl = lv_label_create(s_btn_mute);
    lv_obj_set_style_text_font(s_btn_mute_lbl, &key_mate_font_16, 0);
    lv_obj_set_style_text_color(s_btn_mute_lbl, lv_color_hex(0xF1F5F9), 0);
    lv_label_set_text(s_btn_mute_lbl, "静音");
    lv_obj_center(s_btn_mute_lbl);

    s_btn_send = lv_button_create(s_page_main);
    lv_obj_set_size(s_btn_send, 144, 56);
    lv_obj_set_pos(s_btn_send, 199, 232);
    style_clean_box(s_btn_send, 0x161D2C, 28);
    lv_obj_set_style_border_width(s_btn_send, 1, 0);
    lv_obj_set_style_border_color(s_btn_send, lv_color_hex(0x2A3650), 0);
    lv_obj_set_style_bg_color(s_btn_send, lv_color_hex(0x2563EB), LV_STATE_PRESSED);
    lv_obj_add_event_cb(s_btn_send, on_send_click_cb, LV_EVENT_CLICKED, NULL);
    lv_obj_t *send_lbl = lv_label_create(s_btn_send);
    lv_obj_set_style_text_font(send_lbl, &key_mate_font_16, 0);
    lv_obj_set_style_text_color(send_lbl, lv_color_hex(0xF1F5F9), 0);
    lv_label_set_text(send_lbl, "发送 ↵");
    lv_obj_center(send_lbl);
}

static void build_kbd_page(lv_obj_t *scr)
{
    s_page_kbd = lv_obj_create(scr);
    lv_obj_set_size(s_page_kbd, DISP_H, DISP_W);
    lv_obj_set_pos(s_page_kbd, 0, 0);
    style_clean_box(s_page_kbd, 0x000000, 0);
    lv_obj_add_flag(s_page_kbd, LV_OBJ_FLAG_HIDDEN);

    /* Top bar inside curved-bezel safe area: x=46..339, y=14..42 (tap status pill to open BT Picker) */
    lv_obj_t *k_stat = lv_button_create(s_page_kbd);
    lv_obj_set_size(k_stat, 126, 28);
    lv_obj_set_pos(k_stat, 46, 14);
    style_clean_box(k_stat, 0x111827, 14);
    lv_obj_set_style_bg_color(k_stat, lv_color_hex(0x1E293B), LV_STATE_PRESSED);
    lv_obj_add_event_cb(k_stat, on_open_bt_page_cb, LV_EVENT_CLICKED, NULL);

    s_k_usb_dot = lv_obj_create(k_stat);
    lv_obj_set_size(s_k_usb_dot, 7, 7);
    lv_obj_align(s_k_usb_dot, LV_ALIGN_LEFT_MID, 10, 0);
    style_clean_box(s_k_usb_dot, 0x3B82F6, 4);

    s_k_usb_lbl = lv_label_create(k_stat);
    lv_obj_set_style_text_font(s_k_usb_lbl, &key_mate_font_13, 0);
    lv_obj_set_style_text_color(s_k_usb_lbl, lv_color_hex(0xCBD5E1), 0);
    lv_label_set_text(s_k_usb_lbl, "USB");
    lv_obj_align(s_k_usb_lbl, LV_ALIGN_LEFT_MID, 21, 0);

    s_k_bt_dot = lv_obj_create(k_stat);
    lv_obj_set_size(s_k_bt_dot, 7, 7);
    lv_obj_align(s_k_bt_dot, LV_ALIGN_LEFT_MID, 64, 0);
    style_clean_box(s_k_bt_dot, 0x64748B, 4);

    lv_obj_t *k_bt_txt = lv_label_create(k_stat);
    lv_obj_set_style_text_font(k_bt_txt, &key_mate_font_13, 0);
    lv_obj_set_style_text_color(k_bt_txt, lv_color_hex(0xCBD5E1), 0);
    lv_label_set_text(k_bt_txt, "BT");
    lv_obj_align(k_bt_txt, LV_ALIGN_LEFT_MID, 75, 0);

    s_k_caps_dot = lv_obj_create(k_stat);
    lv_obj_set_size(s_k_caps_dot, 8, 8);
    lv_obj_align(s_k_caps_dot, LV_ALIGN_RIGHT_MID, -10, 0);
    style_clean_box(s_k_caps_dot, 0x1F2937, 4);

    lv_obj_t *btn_voice = lv_button_create(s_page_kbd);
    lv_obj_set_size(btn_voice, 82, 28);
    lv_obj_set_pos(btn_voice, 180, 14);
    style_clean_box(btn_voice, 0x141C2B, 14);
    lv_obj_set_style_bg_color(btn_voice, lv_color_hex(0x28354E), LV_STATE_PRESSED);
    lv_obj_add_event_cb(btn_voice, on_open_voice_page_cb, LV_EVENT_CLICKED, NULL);
    lv_obj_t *voice_lbl = lv_label_create(btn_voice);
    lv_obj_set_style_text_font(voice_lbl, &key_mate_font_13, 0);
    lv_obj_set_style_text_color(voice_lbl, lv_color_hex(0x93C5FD), 0);
    lv_label_set_text(voice_lbl, "‹ 语音");
    lv_obj_center(voice_lbl);

    lv_obj_t *btn_cfg2 = lv_button_create(s_page_kbd);
    lv_obj_set_size(btn_cfg2, 70, 28);
    lv_obj_set_pos(btn_cfg2, 269, 14);
    style_clean_box(btn_cfg2, 0x1A2233, 14);
    lv_obj_set_style_bg_color(btn_cfg2, lv_color_hex(0x28354E), LV_STATE_PRESSED);
    lv_obj_add_event_cb(btn_cfg2, on_open_settings_cb, LV_EVENT_CLICKED, NULL);
    lv_obj_t *cfg2_lbl = lv_label_create(btn_cfg2);
    lv_obj_set_style_text_font(cfg2_lbl, &key_mate_font_13, 0);
    lv_obj_set_style_text_color(cfg2_lbl, lv_color_hex(0xCBD5E1), 0);
    lv_label_set_text(cfg2_lbl, "设置 ›");
    lv_obj_center(cfg2_lbl);

    /* Centerpiece 3D Mechanical Keycap Stage: x=26..359 (w=333), y=50..182 (h=132) */
    lv_obj_t *stage = lv_obj_create(s_page_kbd);
    lv_obj_set_size(stage, 333, 132);
    lv_obj_set_pos(stage, 26, 50);
    lv_obj_remove_flag(stage, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_set_style_bg_opa(stage, LV_OPA_TRANSP, 0);
    lv_obj_set_style_border_width(stage, 0, 0);
    lv_obj_set_style_pad_all(stage, 0, 0);

    /* Split Modifier 3D Keycap (visible only on modifier combos like Cmd+C, Ctrl+F12) */
    s_k_mod_base = lv_obj_create(stage);
    lv_obj_set_size(s_k_mod_base, 94, 84);
    lv_obj_set_pos(s_k_mod_base, 18, 24);
    style_clean_box(s_k_mod_base, 0x0B1120, 18);
    lv_obj_add_flag(s_k_mod_base, LV_OBJ_FLAG_HIDDEN);

    s_k_mod_cap = lv_obj_create(stage);
    lv_obj_set_size(s_k_mod_cap, 94, 74);
    lv_obj_set_pos(s_k_mod_cap, 18, 24);
    style_clean_box(s_k_mod_cap, 0x1E1B4B, 16);
    lv_obj_set_style_border_width(s_k_mod_cap, 2, 0);
    lv_obj_set_style_border_color(s_k_mod_cap, lv_color_hex(0xA855F7), 0);
    lv_obj_add_flag(s_k_mod_cap, LV_OBJ_FLAG_HIDDEN);

    s_k_mod_lbl = lv_label_create(s_k_mod_cap);
    lv_obj_set_style_text_font(s_k_mod_lbl, &key_mate_font_16, 0);
    lv_obj_set_style_text_color(s_k_mod_lbl, lv_color_hex(0xE9D5FF), 0);
    lv_label_set_text(s_k_mod_lbl, "Cmd");
    lv_obj_center(s_k_mod_lbl);

    s_k_plus_lbl = lv_label_create(stage);
    lv_obj_set_style_text_font(s_k_plus_lbl, &key_mate_font_24, 0);
    lv_obj_set_style_text_color(s_k_plus_lbl, lv_color_hex(0x64748B), 0);
    lv_label_set_text(s_k_plus_lbl, "+");
    lv_obj_set_pos(s_k_plus_lbl, 118, 48);
    lv_obj_add_flag(s_k_plus_lbl, LV_OBJ_FLAG_HIDDEN);

    /* Main Sculpted 3D PBT Keycap (base skirt + moving top cap with tactile travel) */
    s_k_main_base = lv_obj_create(stage);
    lv_obj_set_size(s_k_main_base, 212, 108);
    lv_obj_set_pos(s_k_main_base, 60, 12);
    style_clean_box(s_k_main_base, 0x0B1120, 24);
    lv_obj_set_style_border_width(s_k_main_base, 1, 0);
    lv_obj_set_style_border_color(s_k_main_base, lv_color_hex(0x1E293B), 0);

    s_k_main_cap = lv_obj_create(stage);
    lv_obj_set_size(s_k_main_cap, 212, 98);
    lv_obj_set_pos(s_k_main_cap, 60, 12);
    style_clean_box(s_k_main_cap, 0x182032, 22);
    lv_obj_set_style_border_width(s_k_main_cap, 2, 0);
    lv_obj_set_style_border_color(s_k_main_cap, lv_color_hex(0x334155), 0);

    s_k_main_lbl = lv_label_create(s_k_main_cap);
    lv_obj_set_style_text_font(s_k_main_lbl, &key_mate_font_28, 0);
    lv_obj_set_style_text_color(s_k_main_lbl, lv_color_hex(0x94A3B8), 0);
    lv_label_set_text(s_k_main_lbl, "READY");
    lv_obj_center(s_k_main_lbl);

    /* Keystroke Trail & WPM Telemetry Strip: x=34..351 (w=317), y=188..236 (h=48) */
    lv_obj_t *telem = lv_obj_create(s_page_kbd);
    lv_obj_set_size(telem, 317, 48);
    lv_obj_set_pos(telem, 34, 188);
    style_clean_box(telem, 0x0D1320, 15);
    lv_obj_set_style_border_width(telem, 1, 0);
    lv_obj_set_style_border_color(telem, lv_color_hex(0x1E293B), 0);

    s_k_trail_tag = lv_label_create(telem);
    lv_obj_set_style_text_font(s_k_trail_tag, &key_mate_font_13, 0);
    lv_obj_set_style_text_color(s_k_trail_tag, lv_color_hex(0x475569), 0);
    lv_label_set_text(s_k_trail_tag, "RECENT");
    lv_obj_set_pos(s_k_trail_tag, 14, 4);

    s_k_trail_lbl = lv_label_create(telem);
    lv_obj_set_width(s_k_trail_lbl, 192);
    lv_label_set_long_mode(s_k_trail_lbl, LV_LABEL_LONG_CLIP);
    lv_obj_set_style_text_font(s_k_trail_lbl, &key_mate_font_16, 0);
    lv_obj_set_style_text_color(s_k_trail_lbl, lv_color_hex(0x94A3B8), 0);
    lv_label_set_text(s_k_trail_lbl, "-");
    lv_obj_set_pos(s_k_trail_lbl, 14, 21);

    /* Vertical subtle divider */
    lv_obj_t *div_line = lv_obj_create(telem);
    lv_obj_set_size(div_line, 1, 30);
    lv_obj_set_pos(div_line, 212, 9);
    style_clean_box(div_line, 0x1E293B, 0);

    s_k_wpm_num = lv_label_create(telem);
    lv_obj_set_style_text_font(s_k_wpm_num, &key_mate_font_28, 0);
    lv_obj_set_style_text_color(s_k_wpm_num, lv_color_hex(0x64748B), 0);
    lv_label_set_text(s_k_wpm_num, "0");
    lv_obj_align(s_k_wpm_num, LV_ALIGN_TOP_RIGHT, -46, 2);

    lv_obj_t *wpm_unit = lv_label_create(telem);
    lv_obj_set_style_text_font(wpm_unit, &key_mate_font_13, 0);
    lv_obj_set_style_text_color(wpm_unit, lv_color_hex(0x64748B), 0);
    lv_label_set_text(wpm_unit, "WPM");
    lv_obj_align(wpm_unit, LV_ALIGN_TOP_RIGHT, -12, 13);

    lv_obj_t *wpm_bg = lv_obj_create(telem);
    lv_obj_set_size(wpm_bg, 86, 4);
    lv_obj_set_pos(wpm_bg, 220, 38);
    style_clean_box(wpm_bg, 0x1E293B, 2);

    s_k_wpm_fill = lv_obj_create(wpm_bg);
    lv_obj_set_size(s_k_wpm_fill, 0, 4);
    lv_obj_set_pos(s_k_wpm_fill, 0, 0);
    style_clean_box(s_k_wpm_fill, 0x34D399, 2);

    /* Bottom compact action dock safely inset from curved bottom corners: x=46..339, y=246..288 */
    lv_obj_t *btn_ptt = lv_button_create(s_page_kbd);
    lv_obj_set_size(btn_ptt, 92, 42);
    lv_obj_set_pos(btn_ptt, 46, 246);
    style_clean_box(btn_ptt, 0x14223B, 21);
    lv_obj_set_style_border_width(btn_ptt, 1, 0);
    lv_obj_set_style_border_color(btn_ptt, lv_color_hex(0x2563EB), 0);
    lv_obj_set_style_bg_color(btn_ptt, lv_color_hex(0x1D4ED8), LV_STATE_PRESSED);
    lv_obj_add_event_cb(btn_ptt, on_ptt_direct_cb, LV_EVENT_CLICKED, NULL);
    lv_obj_t *ptt_lbl = lv_label_create(btn_ptt);
    lv_obj_set_style_text_font(ptt_lbl, &key_mate_font_16, 0);
    lv_obj_set_style_text_color(ptt_lbl, lv_color_hex(0x93C5FD), 0);
    lv_label_set_text(ptt_lbl, "听写");
    lv_obj_center(ptt_lbl);

    s_k_btn_priv = lv_button_create(s_page_kbd);
    lv_obj_set_size(s_k_btn_priv, 93, 42);
    lv_obj_set_pos(s_k_btn_priv, 146, 246);
    style_clean_box(s_k_btn_priv, 0x161D2C, 21);
    lv_obj_set_style_border_width(s_k_btn_priv, 1, 0);
    lv_obj_set_style_border_color(s_k_btn_priv, lv_color_hex(0x2A3650), 0);
    lv_obj_set_style_bg_color(s_k_btn_priv, lv_color_hex(0x28354E), LV_STATE_PRESSED);
    lv_obj_add_event_cb(s_k_btn_priv, on_toggle_privacy_cb, LV_EVENT_CLICKED, NULL);
    s_k_btn_priv_lbl = lv_label_create(s_k_btn_priv);
    lv_obj_set_style_text_font(s_k_btn_priv_lbl, &key_mate_font_13, 0);
    lv_obj_set_style_text_color(s_k_btn_priv_lbl, lv_color_hex(0xCBD5E1), 0);
    lv_label_set_text(s_k_btn_priv_lbl, "SHOW");
    lv_obj_center(s_k_btn_priv_lbl);

    s_k_btn_mute = lv_button_create(s_page_kbd);
    lv_obj_set_size(s_k_btn_mute, 92, 42);
    lv_obj_set_pos(s_k_btn_mute, 247, 246);
    style_clean_box(s_k_btn_mute, 0x161D2C, 21);
    lv_obj_set_style_border_width(s_k_btn_mute, 1, 0);
    lv_obj_set_style_border_color(s_k_btn_mute, lv_color_hex(0x2A3650), 0);
    lv_obj_set_style_bg_color(s_k_btn_mute, lv_color_hex(0x28354E), LV_STATE_PRESSED);
    lv_obj_add_event_cb(s_k_btn_mute, on_mute_click_cb, LV_EVENT_CLICKED, NULL);
    s_k_btn_mute_lbl = lv_label_create(s_k_btn_mute);
    lv_obj_set_style_text_font(s_k_btn_mute_lbl, &key_mate_font_16, 0);
    lv_obj_set_style_text_color(s_k_btn_mute_lbl, lv_color_hex(0xF1F5F9), 0);
    lv_label_set_text(s_k_btn_mute_lbl, "静音");
    lv_obj_center(s_k_btn_mute_lbl);
}

static void build_bt_page(lv_obj_t *scr)
{
    s_page_bt = lv_obj_create(scr);
    lv_obj_set_size(s_page_bt, DISP_H, DISP_W);
    lv_obj_set_pos(s_page_bt, 0, 0);
    style_clean_box(s_page_bt, 0x000000, 0);
    lv_obj_add_flag(s_page_bt, LV_OBJ_FLAG_HIDDEN);

    /* Top bar inside curved-bezel safe area: x=46..339, y=14..42 */
    lv_obj_t *btn_back = lv_button_create(s_page_bt);
    lv_obj_set_size(btn_back, 74, 28);
    lv_obj_set_pos(btn_back, 46, 14);
    style_clean_box(btn_back, 0x1A2233, 14);
    lv_obj_set_style_bg_color(btn_back, lv_color_hex(0x28354E), LV_STATE_PRESSED);
    lv_obj_add_event_cb(btn_back, on_close_bt_page_cb, LV_EVENT_CLICKED, NULL);
    lv_obj_t *back_lbl = lv_label_create(btn_back);
    lv_obj_set_style_text_font(back_lbl, &key_mate_font_13, 0);
    lv_obj_set_style_text_color(back_lbl, lv_color_hex(0xE2E8F0), 0);
    lv_label_set_text(back_lbl, "‹ 返回");
    lv_obj_center(back_lbl);

    lv_obj_t *bt_title = lv_label_create(s_page_bt);
    lv_obj_set_style_text_font(bt_title, &key_mate_font_16, 0);
    lv_obj_set_style_text_color(bt_title, lv_color_hex(0xF8FAFC), 0);
    lv_label_set_text(bt_title, "BT Devices");
    lv_obj_set_pos(bt_title, 134, 18);

    s_bt_btn_scan = lv_button_create(s_page_bt);
    lv_obj_set_size(s_bt_btn_scan, 78, 28);
    lv_obj_set_pos(s_bt_btn_scan, 261, 14);
    style_clean_box(s_bt_btn_scan, 0x1D4ED8, 14);
    lv_obj_set_style_bg_color(s_bt_btn_scan, lv_color_hex(0x2563EB), LV_STATE_PRESSED);
    lv_obj_add_event_cb(s_bt_btn_scan, on_bt_scan_toggle_cb, LV_EVENT_CLICKED, NULL);
    s_bt_btn_scan_lbl = lv_label_create(s_bt_btn_scan);
    lv_obj_set_style_text_font(s_bt_btn_scan_lbl, &key_mate_font_13, 0);
    lv_obj_set_style_text_color(s_bt_btn_scan_lbl, lv_color_hex(0xFFFFFF), 0);
    lv_label_set_text(s_bt_btn_scan_lbl, "Scan");
    lv_obj_center(s_bt_btn_scan_lbl);

    /* Status & Bond Action Banner: x=30..355 (w=325), y=48..94 (h=46) */
    lv_obj_t *banner = lv_obj_create(s_page_bt);
    lv_obj_set_size(banner, 325, 46);
    lv_obj_set_pos(banner, 30, 48);
    style_clean_box(banner, 0x111827, 14);
    lv_obj_set_style_border_width(banner, 1, 0);
    lv_obj_set_style_border_color(banner, lv_color_hex(0x1E293B), 0);

    s_bt_banner_lbl = lv_label_create(banner);
    lv_obj_set_width(s_bt_banner_lbl, 192);
    lv_label_set_long_mode(s_bt_banner_lbl, LV_LABEL_LONG_CLIP);
    lv_obj_set_style_text_font(s_bt_banner_lbl, &key_mate_font_13, 0);
    lv_obj_set_style_text_color(s_bt_banner_lbl, lv_color_hex(0xCBD5E1), 0);
    lv_label_set_text(s_bt_banner_lbl, "Tap Scan (Hold Fn+1/2/3)");
    lv_obj_align(s_bt_banner_lbl, LV_ALIGN_LEFT_MID, 12, 0);

    s_bt_act1_btn = lv_button_create(banner);
    lv_obj_set_size(s_bt_act1_btn, 58, 30);
    lv_obj_align(s_bt_act1_btn, LV_ALIGN_RIGHT_MID, -64, 0);
    style_clean_box(s_bt_act1_btn, 0x1E3A5F, 10);
    lv_obj_add_event_cb(s_bt_act1_btn, on_bt_act1_cb, LV_EVENT_CLICKED, NULL);
    s_bt_act1_lbl = lv_label_create(s_bt_act1_btn);
    lv_obj_set_style_text_font(s_bt_act1_lbl, &key_mate_font_13, 0);
    lv_obj_set_style_text_color(s_bt_act1_lbl, lv_color_hex(0xFFFFFF), 0);
    lv_label_set_text(s_bt_act1_lbl, "Reconn");
    lv_obj_center(s_bt_act1_lbl);
    lv_obj_add_flag(s_bt_act1_btn, LV_OBJ_FLAG_HIDDEN);

    s_bt_act2_btn = lv_button_create(banner);
    lv_obj_set_size(s_bt_act2_btn, 52, 30);
    lv_obj_align(s_bt_act2_btn, LV_ALIGN_RIGHT_MID, -8, 0);
    style_clean_box(s_bt_act2_btn, 0x7F1D1D, 10);
    lv_obj_add_event_cb(s_bt_act2_btn, on_bt_forget_cb, LV_EVENT_CLICKED, NULL);
    lv_obj_t *act2_lbl = lv_label_create(s_bt_act2_btn);
    lv_obj_set_style_text_font(act2_lbl, &key_mate_font_13, 0);
    lv_obj_set_style_text_color(act2_lbl, lv_color_hex(0xFCA5A5), 0);
    lv_label_set_text(act2_lbl, "Clear");
    lv_obj_center(act2_lbl);
    lv_obj_add_flag(s_bt_act2_btn, LV_OBJ_FLAG_HIDDEN);

    /* Scrollable pre-allocated device list: x=28..357 (w=329), y=100..294 (h=194) */
    lv_obj_t *list = lv_obj_create(s_page_bt);
    lv_obj_set_size(list, 329, 194);
    lv_obj_set_pos(list, 28, 100);
    lv_obj_set_style_bg_opa(list, LV_OPA_TRANSP, 0);
    lv_obj_set_style_border_width(list, 0, 0);
    lv_obj_set_style_pad_all(list, 0, 0);
    lv_obj_set_style_pad_bottom(list, 20, 0);
    lv_obj_set_scroll_dir(list, LV_DIR_VER);
    lv_obj_set_scrollbar_mode(list, LV_SCROLLBAR_MODE_AUTO);
    lv_obj_set_flex_flow(list, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_style_pad_row(list, 8, 0);

    s_bt_empty_lbl = lv_label_create(list);
    lv_obj_set_width(s_bt_empty_lbl, 325);
    lv_obj_set_style_text_align(s_bt_empty_lbl, LV_TEXT_ALIGN_CENTER, 0);
    lv_obj_set_style_text_font(s_bt_empty_lbl, &key_mate_font_13, 0);
    lv_obj_set_style_text_color(s_bt_empty_lbl, lv_color_hex(0x64748B), 0);
    lv_obj_set_style_pad_top(s_bt_empty_lbl, 36, 0);
    lv_label_set_text(s_bt_empty_lbl, "No devices yet.\nTap Scan, hold Fn+1/2/3 on KBD");

    for (uint8_t i = 0U; i < KM_UI_BT_LIST_MAX; ++i) {
        lv_obj_t *row = lv_button_create(list);
        lv_obj_set_size(row, 325, 44);
        style_clean_box(row, 0x141C2B, 12);
        lv_obj_set_style_border_width(row, 1, 0);
        lv_obj_set_style_border_color(row, lv_color_hex(0x23304A), 0);
        lv_obj_set_style_bg_color(row, lv_color_hex(0x1D4ED8), LV_STATE_PRESSED);
        lv_obj_add_event_cb(row, on_bt_row_click_cb, LV_EVENT_CLICKED, (void *)(intptr_t)i);
        lv_obj_add_flag(row, LV_OBJ_FLAG_HIDDEN);

        lv_obj_t *badge = lv_obj_create(row);
        lv_obj_set_size(badge, 40, 22);
        lv_obj_align(badge, LV_ALIGN_LEFT_MID, 10, 0);
        lv_obj_remove_flag(badge, LV_OBJ_FLAG_CLICKABLE);
        style_clean_box(badge, 0x1E293B, 6);

        lv_obj_t *blbl = lv_label_create(badge);
        lv_obj_set_style_text_font(blbl, &key_mate_font_13, 0);
        lv_obj_set_style_text_color(blbl, lv_color_hex(0xFFFFFF), 0);
        lv_label_set_text(blbl, "BT");
        lv_obj_center(blbl);

        lv_obj_t *nlbl = lv_label_create(row);
        lv_obj_set_width(nlbl, 180);
        lv_label_set_long_mode(nlbl, LV_LABEL_LONG_CLIP);
        lv_obj_set_style_text_font(nlbl, &key_mate_font_13, 0);
        lv_obj_set_style_text_color(nlbl, lv_color_hex(0xF8FAFC), 0);
        lv_label_set_text(nlbl, "");
        lv_obj_align(nlbl, LV_ALIGN_LEFT_MID, 58, 0);

        lv_obj_t *rlbl = lv_label_create(row);
        lv_obj_set_style_text_font(rlbl, &key_mate_font_13, 0);
        lv_obj_set_style_text_color(rlbl, lv_color_hex(0x94A3B8), 0);
        lv_label_set_text(rlbl, "");
        lv_obj_align(rlbl, LV_ALIGN_RIGHT_MID, -26, 0);

        lv_obj_t *chev = lv_label_create(row);
        lv_obj_set_style_text_font(chev, &key_mate_font_16, 0);
        lv_obj_set_style_text_color(chev, lv_color_hex(0x60A5FA), 0);
        lv_label_set_text(chev, "›");
        lv_obj_align(chev, LV_ALIGN_RIGHT_MID, -10, 0);

        s_bt_rows[i] = row;
        s_bt_row_badge[i] = badge;
        s_bt_row_badge_lbl[i] = blbl;
        s_bt_row_name[i] = nlbl;
        s_bt_row_rssi[i] = rlbl;
    }
}

static void build_settings_page(lv_obj_t *scr)
{
    s_page_cfg = lv_obj_create(scr);
    lv_obj_set_size(s_page_cfg, DISP_H, DISP_W);
    lv_obj_set_pos(s_page_cfg, 0, 0);
    style_clean_box(s_page_cfg, 0x000000, 0);
    lv_obj_add_flag(s_page_cfg, LV_OBJ_FLAG_HIDDEN);

    /* Top Bar inside safe area */
    lv_obj_t *btn_back = lv_button_create(s_page_cfg);
    lv_obj_set_size(btn_back, 78, 30);
    lv_obj_set_pos(btn_back, 46, 16);
    style_clean_box(btn_back, 0x1A2233, 15);
    lv_obj_set_style_bg_color(btn_back, lv_color_hex(0x28354E), LV_STATE_PRESSED);
    lv_obj_add_event_cb(btn_back, on_close_settings_cb, LV_EVENT_CLICKED, NULL);
    lv_obj_t *back_lbl = lv_label_create(btn_back);
    lv_obj_set_style_text_font(back_lbl, &key_mate_font_13, 0);
    lv_obj_set_style_text_color(back_lbl, lv_color_hex(0xE2E8F0), 0);
    lv_label_set_text(back_lbl, "‹ 返回");
    lv_obj_center(back_lbl);

    lv_obj_t *cfg_title = lv_label_create(s_page_cfg);
    lv_obj_set_style_text_font(cfg_title, &key_mate_font_16, 0);
    lv_obj_set_style_text_color(cfg_title, lv_color_hex(0xF8FAFC), 0);
    lv_label_set_text(cfg_title, "设置与使用说明");
    lv_obj_set_pos(cfg_title, 146, 20);

    /* Scrollable content column inside curved-bezel safe area */
    lv_obj_t *scroll = lv_obj_create(s_page_cfg);
    lv_obj_set_size(scroll, 329, 240);
    lv_obj_set_pos(scroll, 28, 54);
    lv_obj_set_style_bg_opa(scroll, LV_OPA_TRANSP, 0);
    lv_obj_set_style_border_width(scroll, 0, 0);
    lv_obj_set_style_pad_all(scroll, 0, 0);
    lv_obj_set_style_pad_bottom(scroll, 18, 0);
    lv_obj_set_scroll_dir(scroll, LV_DIR_VER);
    lv_obj_set_scrollbar_mode(scroll, LV_SCROLLBAR_MODE_AUTO);
    lv_obj_set_flex_flow(scroll, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_style_pad_row(scroll, 10, 0);

    /* Card 1: Hotkey Presets (7 presets: 3x2 grid + 1 full-width pill, instant save to Flash) */
    lv_obj_t *c1 = lv_obj_create(scroll);
    lv_obj_set_size(c1, 325, 226);
    style_clean_box(c1, 0x111725, 18);

    lv_obj_t *c1_t = lv_label_create(c1);
    lv_obj_set_style_text_font(c1_t, &key_mate_font_13, 0);
    lv_obj_set_style_text_color(c1_t, lv_color_hex(0x60A5FA), 0);
    lv_label_set_text(c1_t, "选择主按钮快捷键（点选即保存）");
    lv_obj_set_pos(c1_t, 14, 10);

    static const char *const k_preset_names[KM_UI_PRESET_COUNT] = {
        "Win+H",
        "Ctrl+F12",
        "Ctrl+Shift+A",
        "Alt+Space",
        "Ctrl+Alt+Space",
        "Cmd+Space",
        "F19 · 专用无冲突键",
    };
    static const char *const k_preset_hints[KM_UI_PRESET_COUNT] = {
        "Win 语音",
        "Mac 听写",
        "常用热键",
        "语音工具",
        "AI 语音",
        "聚焦测试",
        "",
    };

    for (int i = 0; i < KM_UI_PRESET_COUNT; ++i) {
        lv_obj_t *b = lv_button_create(c1);
        if (i < 6) {
            int col = i % 2;
            int row = i / 2;
            lv_obj_set_size(b, 145, 42);
            lv_obj_set_pos(b, 12 + col * 156, 36 + row * 48);
        } else {
            lv_obj_set_size(b, 301, 36);
            lv_obj_set_pos(b, 12, 36 + 3 * 48);
        }
        style_clean_box(b, 0x1D2638, 12);
        lv_obj_add_event_cb(b, on_preset_click_cb, LV_EVENT_CLICKED, (void *)(intptr_t)i);

        if (i < 6) {
            lv_obj_t *l1 = lv_label_create(b);
            lv_obj_set_style_text_font(l1, &key_mate_font_13, 0);
            lv_obj_set_style_text_color(l1, lv_color_hex(0xFFFFFF), 0);
            lv_label_set_text_fmt(l1, "%s", k_preset_names[i]);
            lv_obj_align(l1, LV_ALIGN_TOP_MID, 0, 4);

            lv_obj_t *l2 = lv_label_create(b);
            lv_obj_set_style_text_font(l2, &key_mate_font_13, 0);
            lv_obj_set_style_text_color(l2, lv_color_hex(0x94A3B8), 0);
            lv_label_set_text_fmt(l2, "%s", k_preset_hints[i]);
            lv_obj_align(l2, LV_ALIGN_BOTTOM_MID, 0, -2);
        } else {
            lv_obj_t *l1 = lv_label_create(b);
            lv_obj_set_style_text_font(l1, &key_mate_font_13, 0);
            lv_obj_set_style_text_color(l1, lv_color_hex(0xFFFFFF), 0);
            lv_label_set_text(l1, k_preset_names[i]);
            lv_obj_center(l1);
        }

        s_preset_btns[i] = b;
    }

    /* Card 2: Cross-platform Mac & Windows Setup Guide */
    lv_obj_t *c2 = lv_obj_create(scroll);
    lv_obj_set_size(c2, 325, 106);
    style_clean_box(c2, 0x111725, 18);

    lv_obj_t *c2_t = lv_label_create(c2);
    lv_obj_set_style_text_font(c2_t, &key_mate_font_13, 0);
    lv_obj_set_style_text_color(c2_t, lv_color_hex(0x34D399), 0);
    lv_label_set_text(c2_t, "电脑听写怎么配？（选 BK-KeyMate）");
    lv_obj_set_pos(c2_t, 14, 10);

    lv_obj_t *c2_b = lv_label_create(c2);
    lv_obj_set_width(c2_b, 297);
    lv_obj_set_style_text_font(c2_b, &key_mate_font_13, 0);
    lv_obj_set_style_text_color(c2_b, lv_color_hex(0xCBD5E1), 0);
    lv_obj_set_style_text_line_space(c2_b, 4, 0);
    lv_label_set_text(c2_b,
                      "Mac：系统设置→键盘→听写，自定义按主按钮\n"
                      "Win：声音选 BK-KeyMate，热键选 Win+H");
    lv_obj_set_pos(c2_b, 14, 34);

    /* Card 3: Connection & Developer Flashing Controls */
    lv_obj_t *c3 = lv_obj_create(scroll);
    lv_obj_set_size(c3, 325, 86);
    style_clean_box(c3, 0x111725, 18);

    lv_obj_t *c3_t = lv_label_create(c3);
    lv_obj_set_style_text_font(c3_t, &key_mate_font_13, 0);
    lv_obj_set_style_text_color(c3_t, lv_color_hex(0x94A3B8), 0);
    lv_label_set_text(c3_t, "连接与开发者刷机");
    lv_obj_set_pos(c3_t, 14, 10);

    s_btn_auto_usb = lv_button_create(c3);
    lv_obj_set_size(s_btn_auto_usb, 145, 38);
    lv_obj_set_pos(s_btn_auto_usb, 12, 36);
    style_clean_box(s_btn_auto_usb, 0x1D2638, 12);
    lv_obj_add_event_cb(s_btn_auto_usb, on_toggle_auto_usb_cb, LV_EVENT_CLICKED, NULL);
    s_btn_auto_usb_lbl = lv_label_create(s_btn_auto_usb);
    lv_obj_set_style_text_font(s_btn_auto_usb_lbl, &key_mate_font_13, 0);
    lv_obj_set_style_text_color(s_btn_auto_usb_lbl, lv_color_hex(0xE2E8F0), 0);
    lv_label_set_text(s_btn_auto_usb_lbl, "开机直连：开启");
    lv_obj_center(s_btn_auto_usb_lbl);

    s_btn_uart_usb = lv_button_create(c3);
    lv_obj_set_size(s_btn_uart_usb, 145, 38);
    lv_obj_set_pos(s_btn_uart_usb, 168, 36);
    style_clean_box(s_btn_uart_usb, 0x92400E, 12);
    lv_obj_add_event_cb(s_btn_uart_usb, on_mode_switch_cb, LV_EVENT_CLICKED, NULL);
    s_btn_uart_usb_lbl = lv_label_create(s_btn_uart_usb);
    lv_obj_set_style_text_font(s_btn_uart_usb_lbl, &key_mate_font_13, 0);
    lv_obj_set_style_text_color(s_btn_uart_usb_lbl, lv_color_hex(0xFFFFFF), 0);
    lv_label_set_text(s_btn_uart_usb_lbl, "切回串口模式");
    lv_obj_center(s_btn_uart_usb_lbl);

    /* Card 4: Bluetooth Keyboard & Privacy Controls (ASCII-safe for subset font) */
    lv_obj_t *c4 = lv_obj_create(scroll);
    lv_obj_set_size(c4, 325, 114);
    style_clean_box(c4, 0x111725, 18);

    lv_obj_t *c4_t = lv_label_create(c4);
    lv_obj_set_style_text_font(c4_t, &key_mate_font_13, 0);
    lv_obj_set_style_text_color(c4_t, lv_color_hex(0x60A5FA), 0);
    lv_label_set_text(c4_t, "BT Keyboard & Privacy (Hold Caps=PTT)");
    lv_obj_set_pos(c4_t, 14, 10);

    s_cfg_bt_lbl = lv_label_create(c4);
    lv_obj_set_style_text_font(s_cfg_bt_lbl, &key_mate_font_13, 0);
    lv_obj_set_style_text_color(s_cfg_bt_lbl, lv_color_hex(0xCBD5E1), 0);
    lv_label_set_text(s_cfg_bt_lbl, "BT: Idle");
    lv_obj_set_pos(s_cfg_bt_lbl, 14, 34);

    s_btn_priv = lv_button_create(c4);
    lv_obj_set_size(s_btn_priv, 95, 38);
    lv_obj_set_pos(s_btn_priv, 12, 62);
    style_clean_box(s_btn_priv, 0x1D2638, 12);
    lv_obj_add_event_cb(s_btn_priv, on_toggle_privacy_cb, LV_EVENT_CLICKED, NULL);
    s_btn_priv_lbl = lv_label_create(s_btn_priv);
    lv_obj_set_style_text_font(s_btn_priv_lbl, &key_mate_font_13, 0);
    lv_obj_set_style_text_color(s_btn_priv_lbl, lv_color_hex(0xE2E8F0), 0);
    lv_label_set_text(s_btn_priv_lbl, "Priv: OFF");
    lv_obj_center(s_btn_priv_lbl);

    lv_obj_t *btn_reconn = lv_button_create(c4);
    lv_obj_set_size(btn_reconn, 95, 38);
    lv_obj_set_pos(btn_reconn, 115, 62);
    style_clean_box(btn_reconn, 0x1E3A5F, 12);
    lv_obj_add_event_cb(btn_reconn, on_bt_reconn_cb, LV_EVENT_CLICKED, NULL);
    lv_obj_t *reconn_lbl = lv_label_create(btn_reconn);
    lv_obj_set_style_text_font(reconn_lbl, &key_mate_font_13, 0);
    lv_obj_set_style_text_color(reconn_lbl, lv_color_hex(0xFFFFFF), 0);
    lv_label_set_text(reconn_lbl, "BT Reconn");
    lv_obj_center(reconn_lbl);

    lv_obj_t *btn_scan = lv_button_create(c4);
    lv_obj_set_size(btn_scan, 95, 38);
    lv_obj_set_pos(btn_scan, 218, 62);
    style_clean_box(btn_scan, 0x1D2638, 12);
    lv_obj_add_event_cb(btn_scan, on_bt_scan_cb, LV_EVENT_CLICKED, NULL);
    lv_obj_t *scan_lbl = lv_label_create(btn_scan);
    lv_obj_set_style_text_font(scan_lbl, &key_mate_font_13, 0);
    lv_obj_set_style_text_color(scan_lbl, lv_color_hex(0xE2E8F0), 0);
    lv_label_set_text(scan_lbl, "BT Scan");
    lv_obj_center(scan_lbl);
}

static void accent_palette(uint8_t accent, uint32_t *border, uint32_t *cap_bg,
                           uint32_t *skirt_bg, uint32_t *txt_col)
{
    switch (accent) {
        case 1U: /* FUNC (amber) */
            *border = 0xF59E0B; *cap_bg = 0x3B2006; *skirt_bg = 0x92400E; *txt_col = 0xFEF3C7;
            break;
        case 2U: /* COMBO (purple) */
            *border = 0xA855F7; *cap_bg = 0x2E1065; *skirt_bg = 0x6B21A8; *txt_col = 0xF3E8FF;
            break;
        case 3U: /* PTT (emerald) */
            *border = 0x10B981; *cap_bg = 0x064E3B; *skirt_bg = 0x047857; *txt_col = 0xECFDF5;
            break;
        case 4U: /* MEDIA (rose) */
            *border = 0xF43F5E; *cap_bg = 0x4C0519; *skirt_bg = 0x9F1239; *txt_col = 0xFFE4E6;
            break;
        case 0U: /* NORMAL (sky blue) */
        default:
            *border = 0x38BDF8; *cap_bg = 0x0C2A4A; *skirt_bg = 0x075985; *txt_col = 0xFFFFFF;
            break;
    }
}

static void apply_state_locked(const key_mate_ui_state_t *st)
{
    bool was_bt_conn = s_cur_bt_conn;
    s_cur_usb_mode = st->usb_mode;
    s_cur_bt_conn = st->bt_connected;
    s_cur_bt_scanning = st->bt_scanning;

    /* Auto-jump to 3D Keycap Stage when a keyboard finishes connecting from BT Picker */
    if (!was_bt_conn && st->bt_connected && s_cur_page == UI_PAGE_BT) {
        set_active_page(UI_PAGE_KBD);
    }

    /* Auto-enter 3D Keycap Stage when typing on BT keyboard (unless inside Settings/BT Picker) */
    if (st->key_down_seq != s_last_key_seq) {
        s_last_key_seq = st->key_down_seq;
        if (s_cur_page == UI_PAGE_VOICE) {
            set_active_page(UI_PAGE_KBD);
        }
    }

    /* 1. Top status pill + BT badge + CapsLock LED dot (synced across Voice & KBD pages) */
    ui_conn_state_t conn = compute_conn(st);
    if ((int)conn != s_prev_conn) {
        s_prev_conn = (int)conn;
        switch (conn) {
            case CONN_USB_READY:
                lv_obj_set_style_bg_color(s_status_dot, lv_color_hex(0x22C55E), 0);
                lv_label_set_text(s_status_lbl, "已连接电脑");
                lv_obj_set_style_bg_color(s_k_usb_dot, lv_color_hex(0x22C55E), 0);
                lv_label_set_text(s_k_usb_lbl, "USB");
                break;
            case CONN_USB_WAIT:
                lv_obj_set_style_bg_color(s_status_dot, lv_color_hex(0xF59E0B), 0);
                lv_label_set_text(s_status_lbl, "等待连接");
                lv_obj_set_style_bg_color(s_k_usb_dot, lv_color_hex(0xF59E0B), 0);
                lv_label_set_text(s_k_usb_lbl, "USB");
                break;
            case CONN_USB_SLEEP:
                lv_obj_set_style_bg_color(s_status_dot, lv_color_hex(0x64748B), 0);
                lv_label_set_text(s_status_lbl, "电脑休眠");
                lv_obj_set_style_bg_color(s_k_usb_dot, lv_color_hex(0x64748B), 0);
                lv_label_set_text(s_k_usb_lbl, "SLP");
                break;
            case CONN_UART:
            default:
                lv_obj_set_style_bg_color(s_status_dot, lv_color_hex(0x3B82F6), 0);
                lv_label_set_text(s_status_lbl, "串口模式");
                lv_obj_set_style_bg_color(s_k_usb_dot, lv_color_hex(0x3B82F6), 0);
                lv_label_set_text(s_k_usb_lbl, "CLI");
                break;
        }
    }

    int bt_state = st->bt_connected ? 3 : (st->bt_scanning ? 2 : (st->bt_connecting ? 1 : 0));
    if (bt_state != s_prev_bt_state) {
        s_prev_bt_state = bt_state;
        uint32_t bt_hex = (bt_state == 3) ? 0x22C55E :
                          (bt_state == 2) ? 0x38BDF8 :
                          (bt_state == 1) ? 0xF59E0B : 0x64748B;
        lv_obj_set_style_bg_color(s_bt_dot, lv_color_hex(bt_hex), 0);
        lv_obj_set_style_bg_color(s_k_bt_dot, lv_color_hex(bt_hex), 0);
        lv_label_set_text(s_bt_lbl, (bt_state == 2) ? "SCN" : ((bt_state == 1) ? "BT." : "BT"));
    }

    int caps_i = st->caps_led ? 1 : 0;
    if (caps_i != s_prev_caps_led) {
        s_prev_caps_led = caps_i;
        uint32_t caps_hex = st->caps_led ? 0xFBBF24 : 0x1F2937;
        lv_obj_set_style_bg_color(s_caps_dot, lv_color_hex(caps_hex), 0);
        lv_obj_set_style_bg_color(s_k_caps_dot, lv_color_hex(caps_hex), 0);
    }

    /* 2. Hero card visual style & copy */
    bool eff_muted = (st->local_muted || st->host_muted);
    int hero_style = 0; /* 0=ready, 1=flash, 2=muted, 3=wait/uart */
    char want_title[32];
    char want_sub[40];

    if (st->feedback_ticks > 0U && st->feedback_title[0] != '\0') {
        hero_style = 1;
        (void)snprintf(want_title, sizeof(want_title), "%s", st->feedback_title);
        (void)snprintf(want_sub, sizeof(want_sub), "%s", st->feedback_sub);
    } else if (!st->usb_mode) {
        hero_style = 3;
        (void)snprintf(want_title, sizeof(want_title), "点此连接电脑");
        (void)snprintf(want_sub, sizeof(want_sub), "当前处于串口刷机模式");
    } else if (!st->usb_configured) {
        hero_style = 3;
        (void)snprintf(want_title, sizeof(want_title), "等待电脑识别");
        (void)snprintf(want_sub, sizeof(want_sub), "请保持 USB 数据线连接");
    } else if (eff_muted) {
        hero_style = 2;
        (void)snprintf(want_title, sizeof(want_title), "麦克风已静音");
        (void)snprintf(want_sub, sizeof(want_sub), "点左下角恢复收音");
    } else {
        hero_style = 0;
        (void)snprintf(want_title, sizeof(want_title), "点一下说话");
        (void)snprintf(want_sub, sizeof(want_sub), "快捷键：%s", st->tap_label);
    }

    if (hero_style != s_prev_hero_style) {
        s_prev_hero_style = hero_style;
        if (hero_style == 1) {
            lv_obj_set_style_bg_color(s_hero_btn, lv_color_hex(0x1D4ED8), 0);
            lv_obj_set_style_border_color(s_hero_btn, lv_color_hex(0x60A5FA), 0);
            lv_obj_set_style_text_color(s_hero_sub, lv_color_hex(0xDBEAFE), 0);
        } else if (hero_style == 2) {
            lv_obj_set_style_bg_color(s_hero_btn, lv_color_hex(0x2B1117), 0);
            lv_obj_set_style_border_color(s_hero_btn, lv_color_hex(0xDC2626), 0);
            lv_obj_set_style_text_color(s_hero_sub, lv_color_hex(0xFCA5A5), 0);
        } else if (hero_style == 3) {
            lv_obj_set_style_bg_color(s_hero_btn, lv_color_hex(0x141A26), 0);
            lv_obj_set_style_border_color(s_hero_btn, lv_color_hex(0x334155), 0);
            lv_obj_set_style_text_color(s_hero_sub, lv_color_hex(0x94A3B8), 0);
        } else {
            lv_obj_set_style_bg_color(s_hero_btn, lv_color_hex(0x0E1E3C), 0);
            lv_obj_set_style_border_color(s_hero_btn, lv_color_hex(0x2563EB), 0);
            lv_obj_set_style_text_color(s_hero_sub, lv_color_hex(0x93C5FD), 0);
        }
    }

    if (strcmp(want_title, s_prev_hero_title) != 0) {
        (void)snprintf(s_prev_hero_title, sizeof(s_prev_hero_title), "%s", want_title);
        lv_label_set_text(s_hero_title, s_prev_hero_title);
    }
    if (strcmp(want_sub, s_prev_hero_sub) != 0) {
        (void)snprintf(s_prev_hero_sub, sizeof(s_prev_hero_sub), "%s", want_sub);
        lv_label_set_text(s_hero_sub, s_prev_hero_sub);
    }

    /* 3. Smooth 5-bar symmetrical live voice waveform */
    uint32_t target = eff_muted ? 0U : peak_to_level_pct(st->mic_peak);
    if (target >= s_smooth_level) {
        s_smooth_level = target;
    } else if (s_smooth_level > 9U) {
        s_smooth_level -= 9U;
    } else {
        s_smooth_level = 0U;
    }

    if (s_cur_page == UI_PAGE_VOICE) {
        static const uint8_t k_weights[5] = { 45U, 78U, 100U, 78U, 45U };
        static const int8_t  k_jitter[8][5] = {
            {  0,  3,  0, -2,  1 },
            {  2, -1,  3,  2, -1 },
            { -1,  2, -2,  3,  0 },
            {  1,  0,  2, -1,  2 },
            { -2,  3,  1,  0, -1 },
            {  2, -2,  0,  2,  1 },
            {  0,  1, -1, -2,  2 },
            { -1,  2,  2,  1, -2 },
        };
        s_wave_phase = (s_wave_phase + 1U) & 7U;
        uint32_t bar_hex = eff_muted ? 0x991B1B :
                           (hero_style == 1 ? 0x93C5FD :
                           (s_smooth_level >= 75U ? 0xFBBF24 : 0x34D399));
        for (int i = 0; i < 5; ++i) {
            int32_t h = 8;
            if (!eff_muted && st->dmic_ready) {
                int32_t scaled = (int32_t)((s_smooth_level * k_weights[i]) / 100U);
                if (s_smooth_level >= 10U) {
                    scaled += k_jitter[s_wave_phase][i];
                }
                if (scaled < 0) {
                    scaled = 0;
                }
                h = 8 + (scaled * 26) / 100;
                if (h > 34) {
                    h = 34;
                }
            }
            lv_obj_set_height(s_wave_bars[i], h);
            lv_obj_set_style_bg_color(s_wave_bars[i], lv_color_hex(bar_hex), 0);
        }
    }

    /* 3b. Live Keyboard Monitor & WPM Strip */
    char want_key[24];
    if (st->live_key_label[0] != '\0') {
        (void)snprintf(want_key, sizeof(want_key), "%s", st->live_key_label);
    } else if (st->bt_connected) {
        (void)snprintf(want_key, sizeof(want_key), "%s", st->privacy_mode ? "Privacy ON" : "KBD Ready");
    } else if (st->bt_bonded) {
        (void)snprintf(want_key, sizeof(want_key), "BT Standby");
    } else {
        (void)snprintf(want_key, sizeof(want_key), "No BT KBD");
    }
    if (strcmp(want_key, s_prev_key_lbl) != 0) {
        (void)snprintf(s_prev_key_lbl, sizeof(s_prev_key_lbl), "%s", want_key);
        lv_label_set_text(s_kbd_key_lbl, s_prev_key_lbl);
    }

    int pulse_i = (st->key_pulse_ticks > 0U) ? 1 : 0;
    if (pulse_i != s_prev_key_pulse) {
        s_prev_key_pulse = pulse_i;
        lv_obj_set_style_bg_color(s_kbd_key_pill,
                                  lv_color_hex(pulse_i ? 0x1D4ED8 : 0x1E293B), 0);
        lv_obj_set_style_border_color(s_kbd_key_pill,
                                      lv_color_hex(pulse_i ? 0x60A5FA : 0x334155), 0);
    }

    if ((int)st->wpm != s_prev_wpm) {
        s_prev_wpm = (int)st->wpm;
        uint32_t wpm_col = (st->wpm >= 80U) ? 0xF59E0B :
                           (st->wpm > 0U) ? 0x34D399 : 0x64748B;
        lv_label_set_text_fmt(s_kbd_wpm_lbl, "%u WPM", (unsigned)st->wpm);
        lv_obj_set_style_text_color(s_kbd_wpm_lbl, lv_color_hex(wpm_col), 0);

        lv_label_set_text_fmt(s_k_wpm_num, "%u", (unsigned)st->wpm);
        lv_obj_set_style_text_color(s_k_wpm_num, lv_color_hex(wpm_col), 0);
        int32_t bar_w = (int32_t)((st->wpm * 86U) / 100U);
        if (bar_w > 86) {
            bar_w = 86;
        }
        if (st->wpm > 0U && bar_w < 6) {
            bar_w = 6;
        }
        lv_obj_set_width(s_k_wpm_fill, bar_w);
        lv_obj_set_style_bg_color(s_k_wpm_fill, lv_color_hex(wpm_col), 0);
    }

    int priv_i = st->privacy_mode ? 1 : 0;
    if (priv_i != s_prev_privacy) {
        s_prev_privacy = priv_i;
        lv_label_set_text(s_kbd_priv_lbl, st->privacy_mode ? "PRIV" : "SHOW");
        lv_obj_set_style_text_color(s_kbd_priv_lbl,
                                    lv_color_hex(st->privacy_mode ? 0xF59E0B : 0x64748B), 0);
        lv_label_set_text(s_btn_priv_lbl, st->privacy_mode ? "Priv: ON" : "Priv: OFF");
        lv_obj_set_style_bg_color(s_btn_priv,
                                  lv_color_hex(st->privacy_mode ? 0x92400E : 0x1D2638), 0);

        lv_label_set_text(s_k_trail_tag, st->privacy_mode ? "PRIVACY" : "RECENT");
        lv_obj_set_style_text_color(s_k_trail_tag,
                                    lv_color_hex(st->privacy_mode ? 0xF59E0B : 0x475569), 0);
        lv_label_set_text(s_k_btn_priv_lbl, st->privacy_mode ? "PRIV ON" : "SHOW");
        lv_obj_set_style_bg_color(s_k_btn_priv,
                                  lv_color_hex(st->privacy_mode ? 0x451A03 : 0x161D2C), 0);
        lv_obj_set_style_border_color(s_k_btn_priv,
                                      lv_color_hex(st->privacy_mode ? 0xF59E0B : 0x2A3650), 0);
        lv_obj_set_style_text_color(s_k_btn_priv_lbl,
                                    lv_color_hex(st->privacy_mode ? 0xFBBF24 : 0xCBD5E1), 0);
    }

    /* 3c. 3D Mechanical Keycap Stage layout, typography, tactile travel & trail */
    char want_main[16];
    char want_mod[16];
    if (st->live_main_label[0] != '\0') {
        (void)snprintf(want_main, sizeof(want_main), "%s", st->live_main_label);
        (void)snprintf(want_mod, sizeof(want_mod), "%s", st->live_mod_label);
    } else if (st->bt_connected) {
        (void)snprintf(want_main, sizeof(want_main), "%s", st->privacy_mode ? "PRIV" : "READY");
        want_mod[0] = '\0';
    } else {
        (void)snprintf(want_main, sizeof(want_main), "NO BT");
        want_mod[0] = '\0';
    }

    bool pressed = (st->key_is_down || st->key_pulse_ticks > 0U);
    int pressed_i = pressed ? 1 : 0;
    bool k_text_chg = (strcmp(want_main, s_prev_k_main) != 0) || (strcmp(want_mod, s_prev_k_mod) != 0);
    if (k_text_chg || pressed_i != s_prev_k_pressed || (int)st->key_accent != s_prev_k_accent) {
        (void)snprintf(s_prev_k_main, sizeof(s_prev_k_main), "%s", want_main);
        (void)snprintf(s_prev_k_mod, sizeof(s_prev_k_mod), "%s", want_mod);
        s_prev_k_pressed = pressed_i;
        s_prev_k_accent = (int)st->key_accent;

        bool has_mod = (want_mod[0] != '\0');
        size_t mlen = strlen(want_main);
        int32_t travel_y = pressed ? 5 : 0;

        uint32_t border_hex, cap_hex, skirt_hex, txt_hex;
        if (pressed) {
            accent_palette(st->key_accent, &border_hex, &cap_hex, &skirt_hex, &txt_hex);
        } else {
            border_hex = (st->live_main_label[0] != '\0') ? 0x334155 : 0x1E293B;
            cap_hex = 0x182032;
            skirt_hex = 0x0B1120;
            txt_hex = (st->live_main_label[0] != '\0') ? 0xE2E8F0 : 0x64748B;
        }

        if (has_mod) {
            int32_t mod_w = (strlen(want_mod) > 5U) ? 110 : 94;
            int32_t main_w = (mlen <= 2U) ? 124 : ((mlen <= 4U) ? 156 : 176);
            int32_t gap = 24;
            int32_t total_w = mod_w + gap + main_w;
            int32_t start_x = (333 - total_w) / 2;
            if (start_x < 6) {
                start_x = 6;
            }
            int32_t base_y = 18;

            lv_obj_remove_flag(s_k_mod_base, LV_OBJ_FLAG_HIDDEN);
            lv_obj_remove_flag(s_k_mod_cap, LV_OBJ_FLAG_HIDDEN);
            lv_obj_remove_flag(s_k_plus_lbl, LV_OBJ_FLAG_HIDDEN);

            lv_obj_set_size(s_k_mod_base, mod_w, 92);
            lv_obj_set_pos(s_k_mod_base, start_x, base_y + 4);
            lv_obj_set_style_bg_color(s_k_mod_base, lv_color_hex(skirt_hex), 0);

            lv_obj_set_size(s_k_mod_cap, mod_w, 82);
            lv_obj_set_pos(s_k_mod_cap, start_x, base_y + 4 + travel_y);
            lv_obj_set_style_bg_color(s_k_mod_cap, lv_color_hex(cap_hex), 0);
            lv_obj_set_style_border_color(s_k_mod_cap, lv_color_hex(border_hex), 0);
            lv_label_set_text(s_k_mod_lbl, want_mod);
            lv_obj_set_style_text_color(s_k_mod_lbl, lv_color_hex(txt_hex), 0);

            lv_obj_set_pos(s_k_plus_lbl, start_x + mod_w + 5, base_y + 34);

            int32_t main_x = start_x + mod_w + gap;
            lv_obj_set_size(s_k_main_base, main_w, 102);
            lv_obj_set_pos(s_k_main_base, main_x, base_y);
            lv_obj_set_style_bg_color(s_k_main_base, lv_color_hex(skirt_hex), 0);

            lv_obj_set_size(s_k_main_cap, main_w, 92);
            lv_obj_set_pos(s_k_main_cap, main_x, base_y + travel_y);
        } else {
            lv_obj_add_flag(s_k_mod_base, LV_OBJ_FLAG_HIDDEN);
            lv_obj_add_flag(s_k_mod_cap, LV_OBJ_FLAG_HIDDEN);
            lv_obj_add_flag(s_k_plus_lbl, LV_OBJ_FLAG_HIDDEN);

            int32_t main_w = (mlen <= 1U) ? 136 :
                             (mlen == 2U) ? 156 :
                             (mlen == 3U) ? 186 : 232;
            int32_t main_h = (mlen <= 3U) ? 116 : 106;
            int32_t main_x = (333 - main_w) / 2;
            int32_t base_y = (132 - main_h) / 2;

            lv_obj_set_size(s_k_main_base, main_w, main_h);
            lv_obj_set_pos(s_k_main_base, main_x, base_y);
            lv_obj_set_style_bg_color(s_k_main_base, lv_color_hex(skirt_hex), 0);

            lv_obj_set_size(s_k_main_cap, main_w, main_h - 10);
            lv_obj_set_pos(s_k_main_cap, main_x, base_y + travel_y);
        }

        lv_obj_set_style_bg_color(s_k_main_cap, lv_color_hex(cap_hex), 0);
        lv_obj_set_style_border_color(s_k_main_cap, lv_color_hex(border_hex), 0);
        lv_obj_set_style_text_font(s_k_main_lbl,
                                   (mlen <= 3U) ? &key_mate_font_48 : &key_mate_font_28, 0);
        lv_obj_set_style_text_color(s_k_main_lbl, lv_color_hex(txt_hex), 0);
        lv_label_set_text(s_k_main_lbl, want_main);
    }

    const char *want_trail = (st->key_trail[0] != '\0') ? st->key_trail : "-";
    if (strcmp(want_trail, s_prev_k_trail) != 0) {
        (void)snprintf(s_prev_k_trail, sizeof(s_prev_k_trail), "%s", want_trail);
        lv_label_set_text(s_k_trail_lbl, s_prev_k_trail);
    }

    /* 4. Bottom mute pill (synced across Voice & KBD pages) */
    int mute_i = eff_muted ? 1 : 0;
    if (mute_i != s_prev_mute) {
        s_prev_mute = mute_i;
        if (eff_muted) {
            lv_obj_set_style_bg_color(s_btn_mute, lv_color_hex(0xDC2626), 0);
            lv_obj_set_style_border_color(s_btn_mute, lv_color_hex(0xF87171), 0);
            lv_label_set_text(s_btn_mute_lbl, "已静音");
            lv_obj_set_style_bg_color(s_k_btn_mute, lv_color_hex(0xDC2626), 0);
            lv_obj_set_style_border_color(s_k_btn_mute, lv_color_hex(0xF87171), 0);
            lv_label_set_text(s_k_btn_mute_lbl, "已静音");
        } else {
            lv_obj_set_style_bg_color(s_btn_mute, lv_color_hex(0x161D2C), 0);
            lv_obj_set_style_border_color(s_btn_mute, lv_color_hex(0x2A3650), 0);
            lv_label_set_text(s_btn_mute_lbl, "静音");
            lv_obj_set_style_bg_color(s_k_btn_mute, lv_color_hex(0x161D2C), 0);
            lv_obj_set_style_border_color(s_k_btn_mute, lv_color_hex(0x2A3650), 0);
            lv_label_set_text(s_k_btn_mute_lbl, "静音");
        }
    }

    /* 5. Settings page active preset & toggles */
    int preset = detect_preset_idx(st->tap_modifier, st->tap_keycode);
    if (preset != s_prev_preset) {
        s_prev_preset = preset;
        for (int i = 0; i < KM_UI_PRESET_COUNT; ++i) {
            lv_obj_set_style_bg_color(s_preset_btns[i],
                                      lv_color_hex(i == preset ? 0x2563EB : 0x1D2638), 0);
        }
    }

    int auto_i = st->auto_usb_on_boot ? 1 : 0;
    if (auto_i != s_prev_auto_usb) {
        s_prev_auto_usb = auto_i;
        lv_label_set_text(s_btn_auto_usb_lbl,
                          st->auto_usb_on_boot ? "开机直连：开启" : "开机直连：关闭");
        lv_obj_set_style_bg_color(s_btn_auto_usb,
                                  lv_color_hex(st->auto_usb_on_boot ? 0x1E3A5F : 0x1D2638), 0);
    }

    int usb_i = st->usb_mode ? 1 : 0;
    if (usb_i != s_prev_usb_mode) {
        s_prev_usb_mode = usb_i;
        if (st->usb_mode) {
            lv_label_set_text(s_btn_uart_usb_lbl, "切回串口模式");
            lv_obj_set_style_bg_color(s_btn_uart_usb, lv_color_hex(0x92400E), 0);
        } else {
            lv_label_set_text(s_btn_uart_usb_lbl, "进入键麦模式");
            lv_obj_set_style_bg_color(s_btn_uart_usb, lv_color_hex(0x0F766E), 0);
        }
    }

    char want_cfg_bt[40];
    if (st->bt_connected) {
        (void)snprintf(want_cfg_bt, sizeof(want_cfg_bt), "BT: Connected (%s)",
                       st->bt_name[0] ? st->bt_name : "HID");
    } else if (st->bt_scanning) {
        (void)snprintf(want_cfg_bt, sizeof(want_cfg_bt), "BT: Scanning...");
    } else if (st->bt_connecting) {
        (void)snprintf(want_cfg_bt, sizeof(want_cfg_bt), "BT: Connecting...");
    } else if (st->bt_bonded) {
        (void)snprintf(want_cfg_bt, sizeof(want_cfg_bt), "BT: Bonded (%s)",
                       st->bt_name[0] ? st->bt_name : "Saved");
    } else {
        (void)snprintf(want_cfg_bt, sizeof(want_cfg_bt), "BT: Not paired");
    }
    if (strcmp(want_cfg_bt, s_prev_cfg_bt) != 0) {
        (void)snprintf(s_prev_cfg_bt, sizeof(s_prev_cfg_bt), "%s", want_cfg_bt);
        lv_label_set_text(s_cfg_bt_lbl, s_prev_cfg_bt);
    }

    /* 6. BT Device Picker page refresh */
    int scan_btn_i = st->bt_scanning ? 1 : 0;
    if (scan_btn_i != s_prev_bt_scan_btn) {
        s_prev_bt_scan_btn = scan_btn_i;
        lv_label_set_text(s_bt_btn_scan_lbl, st->bt_scanning ? "Stop" : "Scan");
        lv_obj_set_style_bg_color(s_bt_btn_scan,
                                  lv_color_hex(st->bt_scanning ? 0xB45309 : 0x1D4ED8), 0);
    }

    int banner_mode = st->bt_connected ? 2 : (st->bt_bonded ? 1 : 0);
    if (banner_mode != s_prev_bt_banner_mode) {
        s_prev_bt_banner_mode = banner_mode;
        if (banner_mode == 2) {
            lv_obj_remove_flag(s_bt_act1_btn, LV_OBJ_FLAG_HIDDEN);
            lv_obj_remove_flag(s_bt_act2_btn, LV_OBJ_FLAG_HIDDEN);
            lv_label_set_text(s_bt_act1_lbl, "Disc");
            lv_obj_set_style_bg_color(s_bt_act1_btn, lv_color_hex(0x92400E), 0);
            lv_obj_set_width(s_bt_banner_lbl, 192);
        } else if (banner_mode == 1) {
            lv_obj_remove_flag(s_bt_act1_btn, LV_OBJ_FLAG_HIDDEN);
            lv_obj_remove_flag(s_bt_act2_btn, LV_OBJ_FLAG_HIDDEN);
            lv_label_set_text(s_bt_act1_lbl, "Reconn");
            lv_obj_set_style_bg_color(s_bt_act1_btn, lv_color_hex(0x1E3A5F), 0);
            lv_obj_set_width(s_bt_banner_lbl, 192);
        } else {
            lv_obj_add_flag(s_bt_act1_btn, LV_OBJ_FLAG_HIDDEN);
            lv_obj_add_flag(s_bt_act2_btn, LV_OBJ_FLAG_HIDDEN);
            lv_obj_set_width(s_bt_banner_lbl, 300);
        }
    }

    char want_banner[40];
    uint32_t banner_col = 0xCBD5E1;
    if (st->bt_passkey_active) {
        (void)snprintf(want_banner, sizeof(want_banner), "PIN %06lu (Type+Enter)",
                       (unsigned long)st->bt_passkey);
        banner_col = 0xFBBF24;
    } else if (st->bt_connected) {
        (void)snprintf(want_banner, sizeof(want_banner), "OK: %s",
                       st->bt_name[0] ? st->bt_name : "HID KBD");
        banner_col = 0x34D399;
    } else if (st->bt_connecting) {
        (void)snprintf(want_banner, sizeof(want_banner), "Connecting...");
        banner_col = 0xF59E0B;
    } else if (st->bt_scanning) {
        (void)snprintf(want_banner, sizeof(want_banner), "Scanning (%u found)...",
                       (unsigned)st->bt_item_count);
        banner_col = 0x38BDF8;
    } else if (st->bt_bonded) {
        (void)snprintf(want_banner, sizeof(want_banner), "Saved: %s",
                       st->bt_name[0] ? st->bt_name : "BT KBD");
        banner_col = 0x94A3B8;
    } else {
        (void)snprintf(want_banner, sizeof(want_banner), "Tap Scan (Hold Fn+1/2/3)");
        banner_col = 0x94A3B8;
    }
    if (strcmp(want_banner, s_prev_bt_banner) != 0) {
        (void)snprintf(s_prev_bt_banner, sizeof(s_prev_bt_banner), "%s", want_banner);
        lv_label_set_text(s_bt_banner_lbl, s_prev_bt_banner);
        lv_obj_set_style_text_color(s_bt_banner_lbl, lv_color_hex(banner_col), 0);
    }

    uint8_t cnt = st->bt_item_count;
    if (cnt > KM_UI_BT_LIST_MAX) {
        cnt = KM_UI_BT_LIST_MAX;
    }
    if ((int)cnt != s_prev_bt_item_cnt) {
        s_prev_bt_item_cnt = (int)cnt;
        if (cnt == 0U) {
            lv_obj_remove_flag(s_bt_empty_lbl, LV_OBJ_FLAG_HIDDEN);
        } else {
            lv_obj_add_flag(s_bt_empty_lbl, LV_OBJ_FLAG_HIDDEN);
        }
        for (uint8_t i = 0U; i < KM_UI_BT_LIST_MAX; ++i) {
            if (i < cnt) {
                lv_obj_remove_flag(s_bt_rows[i], LV_OBJ_FLAG_HIDDEN);
            } else {
                lv_obj_add_flag(s_bt_rows[i], LV_OBJ_FLAG_HIDDEN);
            }
        }
    }

    for (uint8_t i = 0U; i < cnt; ++i) {
        const key_mate_ui_bt_item_t *it = &st->bt_items[i];
        uint8_t kind = it->is_bonded ? 2U : (it->is_hid ? 1U : 0U);
        if (kind != s_prev_bt_row_kind[i]) {
            s_prev_bt_row_kind[i] = kind;
            if (kind == 2U) {
                lv_obj_set_style_bg_color(s_bt_row_badge[i], lv_color_hex(0x92400E), 0);
                lv_label_set_text(s_bt_row_badge_lbl[i], "SAV");
            } else if (kind == 1U) {
                lv_obj_set_style_bg_color(s_bt_row_badge[i], lv_color_hex(0x065F46), 0);
                lv_label_set_text(s_bt_row_badge_lbl[i], "HID");
            } else {
                lv_obj_set_style_bg_color(s_bt_row_badge[i], lv_color_hex(0x1E293B), 0);
                lv_label_set_text(s_bt_row_badge_lbl[i], "BT");
            }
        }
        if (strcmp(it->label, s_prev_bt_row_lbl[i]) != 0) {
            (void)snprintf(s_prev_bt_row_lbl[i], sizeof(s_prev_bt_row_lbl[i]), "%s", it->label);
            lv_label_set_text(s_bt_row_name[i], s_prev_bt_row_lbl[i]);
        }
        if (it->rssi != s_prev_bt_row_rssi[i]) {
            s_prev_bt_row_rssi[i] = it->rssi;
            lv_label_set_text_fmt(s_bt_row_rssi[i], "%ddB", (int)it->rssi);
        }
    }
}

bool key_mate_ui_init(key_mate_ui_action_cb_t on_action, const key_mate_ui_state_t *initial_state)
{
    if (s_ui_ready) {
        return true;
    }
    if (BOARD_LCD_PIN_RESET < 0) {
        LOGW("LCD reset pin not mapped on this board; UI disabled\r\n");
        return false;
    }

    s_on_action = on_action;
    bk_frame_buffer_init();

    if (bk_display_dsi_bus_new(&s_dsi_bus, NULL) != AVDK_ERR_OK) {
        LOGE("bk_display_dsi_bus_new failed\r\n");
        return false;
    }

    bk_lcd_panel_config_t panel_cfg = {
        .reset_pin = (int8_t)BOARD_LCD_PIN_RESET,
    };
    if (bk_lcd_mipi_panel_new(s_dsi_bus, &panel_cfg,
                              &lcd_device_jd9855_mipi_320x385,
                              &s_panel) != AVDK_ERR_OK) {
        LOGE("bk_lcd_mipi_panel_new failed\r\n");
        return false;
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
        return false;
    }

    set_gpio_out(BOARD_LCD_PIN_BACKLIGHT, BOARD_LCD_BACKLIGHT_ACTIVE_LOW ? false : true);

    const size_t fb_bytes = (size_t)DISP_COMP_W * (size_t)DISP_COMP_H;
    void *fb0 = bk_port_malloc(fb_bytes, BK_MEM_CAP_PSRAM_SLAB_CODED, "km_lv_fb0");
    void *fb1 = bk_port_malloc(fb_bytes, BK_MEM_CAP_PSRAM_SLAB_UNCODED, "km_lv_fb1");
    if (fb0 == NULL || fb1 == NULL) {
        LOGE("PSRAM framebuffer alloc failed (%p, %p)\r\n", fb0, fb1);
        return false;
    }

    lv_vnd_config_t lv_cfg = {0};
    lv_cfg.width = DISP_W;
    lv_cfg.height = DISP_H;
    lv_cfg.render_mode = RENDER_PARTIAL_MODE;
    lv_cfg.rotation = ROTATE_90;
    lv_cfg.output_compress = true;
    lv_cfg.disp_width = DISP_COMP_W;
    lv_cfg.disp_height = DISP_COMP_H;
    lv_cfg.frame_buffer[0] = fb0;
    lv_cfg.frame_buffer[1] = fb1;
    lv_cfg.args = &s_dpu;
    lv_cfg.flush_cb = lvgl_flush_cb;
    lv_vendor_init(&lv_cfg);

#if CONFIG_TP
    drv_tp_open(DISP_W, DISP_H, TP_MIRROR_NONE);
#endif

    lv_vendor_disp_lock();
    lv_obj_t *scr = lv_scr_act();
    lv_obj_remove_flag(scr, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_set_style_bg_color(scr, lv_color_hex(0x000000), 0);
    lv_obj_set_style_bg_opa(scr, LV_OPA_COVER, 0);
    build_main_page(scr);
    build_kbd_page(scr);
    build_bt_page(scr);
    build_settings_page(scr);
    if (initial_state != NULL) {
        apply_state_locked(initial_state);
    }
    lv_vendor_disp_unlock();
    lv_vendor_start();

    s_ui_ready = true;
    LOGI("KeyMate Chinese UI ready (%dx%d curved-bezel + touch)\r\n", DISP_H, DISP_W);
    return true;
}

void key_mate_ui_update(const key_mate_ui_state_t *state)
{
    if (!s_ui_ready || state == NULL) {
        return;
    }
    lv_vendor_disp_lock();
    apply_state_locked(state);
    lv_vendor_disp_unlock();
}

#else

bool key_mate_ui_init(key_mate_ui_action_cb_t on_action, const key_mate_ui_state_t *initial_state)
{
    (void)on_action;
    (void)initial_state;
    return false;
}

void key_mate_ui_update(const key_mate_ui_state_t *state)
{
    (void)state;
}

#endif /* CONFIG_BK_DISPLAY && CONFIG_LVGL */
