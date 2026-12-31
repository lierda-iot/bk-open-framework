/* SPDX-License-Identifier: Apache-2.0 */
#include "bk_private/bk_init.h"
#include "usb_ls_sniffer.h"
#include "key_mate_evb_app.h"

#if KEY_MATE_EVB_LS_SNIFFER

int main(void)
{
    bk_init();
    return key_mate_evb_app_start();
}

#else /* !KEY_MATE_EVB_LS_SNIFFER: original bk7259_robot key_mate business logic */

#include <components/system.h>
#include <os/os.h>
#include <components/log.h>
#include <bk_private/bk_cli.h>
#include <driver/gpio.h>
#include "gpio_driver.h"

#include <components/bk_audio/audio_pipeline/audio_pipeline.h>
#include <components/bk_audio/audio_streams/raw_stream.h>
#include <components/bk_audio/audio_streams/onboard_mic_stream_v2.h>
#include "media_service.h"
#include "adc_key_main.h"
#include "easyflash.h"

#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "bk_board.h"
#include "bt_kbd_host.h"
#include "key_mate_audio_sync.h"
#include "key_mate_config.h"
#include "key_mate_kbd.h"
#include "key_mate_ui.h"
#include "usb_key_mate.h"

#if defined(__has_include)
#if __has_include("board_pins.h")
#include "board_pins.h"
#endif
#endif

#ifndef BOARD_PIN_PERIPH_3V3
#define BOARD_PIN_PERIPH_3V3 (-1)
#endif
#ifndef BOARD_PIN_USB_SW
#define BOARD_PIN_USB_SW (-1)
#endif
#ifndef BOARD_USB_SW_LEVEL_USB
#define BOARD_USB_SW_LEVEL_USB 1
#endif
#ifndef BOARD_AUDIO_DMIC_CLK_GPIO
#define BOARD_AUDIO_DMIC_CLK_GPIO (-1)
#endif
#ifndef BOARD_AUDIO_DMIC_DAT_GPIO
#define BOARD_AUDIO_DMIC_DAT_GPIO (-1)
#endif
#ifndef BOARD_AUDIO_DMIC_MODE
#define BOARD_AUDIO_DMIC_MODE 0
#endif
#ifndef BOARD_AUDIO_CH_BITMAP
#define BOARD_AUDIO_CH_BITMAP 0x1U
#endif

#define TAG "key_mate"
#define LOGI(...) BK_LOGI(TAG, ##__VA_ARGS__)
#define LOGW(...) BK_LOGW(TAG, ##__VA_ARGS__)
#define LOGE(...) BK_LOGE(TAG, ##__VA_ARGS__)

#define KM_EF_CONFIG_KEY     "km_cfg"
#define KM_PCM_20MS_SAMPLES  320U
#define KM_PCM_20MS_BYTES    (KM_PCM_20MS_SAMPLES * sizeof(int16_t))
#define KM_MIC_CHANNELS      ((BOARD_AUDIO_CH_BITMAP == 0x1U) ? 1U : 2U)
#define KM_MIC_READ_BYTES    (KM_PCM_20MS_BYTES * KM_MIC_CHANNELS)

typedef enum {
    KM_EVT_NONE = 0,
    KM_EVT_PTT_TAP,    /* S4 / S2 short or Hero tap: tap PTT hotkey (default Cmd+Space) */
    KM_EVT_PTT_HOLD,   /* S4 / S2 long or Send btn:  hold hotkey (default Enter) */
    KM_EVT_MUTE_TOG,   /* S5 / S3 short or Mute btn: toggle local microphone mute */
    KM_EVT_USB_TOG,    /* S5 / S3 long or Settings:  toggle Type-C USB <-> CH340 UART */
    KM_EVT_PRESET_0,   /* Win+H */
    KM_EVT_PRESET_1,   /* Ctrl+F12 */
    KM_EVT_PRESET_2,   /* Ctrl+Shift+A */
    KM_EVT_PRESET_3,   /* Alt+Space */
    KM_EVT_PRESET_4,   /* Ctrl+Alt+Space */
    KM_EVT_PRESET_5,   /* Cmd+Space */
    KM_EVT_PRESET_6,   /* F19 */
    KM_EVT_TOGGLE_AUTO_USB,
    KM_EVT_TOGGLE_PRIVACY,
    KM_EVT_BT_RECONN,
    KM_EVT_BT_SCAN,
    KM_EVT_BT_STOP_SCAN,
    KM_EVT_BT_DISC,
    KM_EVT_BT_FORGET,
    KM_EVT_BT_CONN_0,
    KM_EVT_BT_CONN_1,
    KM_EVT_BT_CONN_2,
    KM_EVT_BT_CONN_3,
    KM_EVT_BT_CONN_4,
    KM_EVT_BT_CONN_5,
    KM_EVT_BT_SCAN_UPD,
    KM_EVT_BT_PASSKEY,
    KM_EVT_BT_CONN,
    KM_EVT_BT_DISC_EVT,
    KM_EVT_BT_REPORT,
    KM_EVT_USB_LED,
} km_key_evt_t;

typedef struct {
    uint8_t len;
    uint8_t data[16];
} km_bt_rx_msg_t;

typedef struct {
    const char  *name;
    km_key_evt_t short_evt;
    km_key_evt_t long_evt;
} km_adc_key_ctx_t;

static const km_adc_key_ctx_t k_adc_key_ctxs[4] = {
    { "S2", KM_EVT_PTT_TAP,  KM_EVT_PTT_HOLD },
    { "S3", KM_EVT_MUTE_TOG, KM_EVT_USB_TOG  },
    { "S4", KM_EVT_PTT_TAP,  KM_EVT_PTT_HOLD },
    { "S5", KM_EVT_MUTE_TOG, KM_EVT_USB_TOG  },
};

static adc_key_handle_t      s_adc_key_handles[4] = { NULL };
static beken_queue_t         s_key_queue = NULL;
static beken_queue_t         s_bt_rx_queue = NULL;
static volatile bool         s_bt_rx_notified = false;
static volatile bool         s_adc_keys_ready = false;
static volatile uint32_t     s_key_evt_count = 0;

static key_mate_audio_sync_t s_audio_sync;
static key_mate_config_t     s_cfg;
static key_mate_kbd_t        s_kbd;
static volatile bool         s_in_usb_mode = false;
static volatile bool         s_dmic_ready = false;
static volatile uint32_t     s_mic_frames = 0;
static volatile uint32_t     s_mic_read_errs = 0;
static volatile uint16_t     s_mic_last_peak = 0;
static volatile uint16_t     s_mic_ui_peak = 0;
static volatile uint32_t     s_usb_return_ticks = 0;
static volatile uint32_t     s_hid_test_ticks = 0;
static volatile uint8_t      s_hid_test_mod = 0;
static volatile uint8_t      s_hid_test_key = 0;
static char                  s_feedback_title[32] = "";
static char                  s_feedback_sub[40] = "";
static uint8_t               s_feedback_ticks = 0U;
static uint8_t               s_key_pulse_ticks = 0U;
static volatile uint32_t     s_bt_passkey = 0U;
static volatile bool         s_bt_passkey_active = false;
static volatile bool         s_bt_ready = false;
static volatile uint8_t      s_usb_led_mask = 0U;
static bt_kbd_scan_item_t    s_ui_scan_items[KM_UI_BT_LIST_MAX];
static uint8_t               s_ui_scan_count = 0U;

static void trigger_ui_feedback(const char *title, const char *sub, uint8_t ticks)
{
    (void)snprintf(s_feedback_title, sizeof(s_feedback_title), "%s", title ? title : "");
    (void)snprintf(s_feedback_sub, sizeof(s_feedback_sub), "%s", sub ? sub : "");
    s_feedback_ticks = ticks;
}

static void format_hotkey_display(uint8_t mod, uint8_t key, char *buf, size_t buf_len)
{
    if (mod == KEY_MATE_MOD_LGUI && key == 0x0BU) {
        (void)snprintf(buf, buf_len, "Win+H");
        return;
    }
    key_mate_format_hotkey(mod, key, buf, buf_len);
}

static void build_ui_state(key_mate_ui_state_t *out, bool consume_peak)
{
    usb_key_mate_status_t st;
    usb_key_mate_get_status(&st);
    bt_kbd_status_t bt;
    bt_kbd_host_get_status(&bt);

    memset(out, 0, sizeof(*out));
    out->usb_mode = s_in_usb_mode;
    out->usb_configured = st.configured;
    out->usb_suspended = st.suspended;
    out->audio_open = st.audio_open;
    out->host_muted = st.host_muted;
    out->local_muted = st.local_muted;
    out->dmic_ready = s_dmic_ready;
    out->auto_usb_on_boot = (s_cfg.auto_usb_on_boot != 0U);
    out->bt_connected = bt.connected;
    out->bt_connecting = bt.connecting;
    out->bt_scanning = bt.bt_scanning;
    out->bt_bonded = bt.bonded;
    out->bt_passkey_active = s_bt_passkey_active;
    out->bt_passkey = s_bt_passkey;
    out->caps_led = ((s_usb_led_mask & 0x02U) != 0U);
    out->privacy_mode = (s_cfg.privacy_mode != 0U);
    out->key_is_down = s_kbd.key_is_down;
    out->key_accent = s_kbd.live_accent;
    out->wpm = key_mate_kbd_get_wpm(&s_kbd);
    out->key_down_seq = s_kbd.total_key_downs;
    if (consume_peak) {
        out->mic_peak = s_mic_ui_peak;
        s_mic_ui_peak = 0U;
    } else {
        out->mic_peak = s_mic_last_peak;
    }
    out->tap_modifier = s_cfg.tap_modifier;
    out->tap_keycode = s_cfg.tap_keycode;
    out->feedback_ticks = s_feedback_ticks;
    out->key_pulse_ticks = s_key_pulse_ticks;
    format_hotkey_display(s_cfg.tap_modifier, s_cfg.tap_keycode,
                          out->tap_label, sizeof(out->tap_label));
    (void)snprintf(out->feedback_title, sizeof(out->feedback_title), "%s", s_feedback_title);
    (void)snprintf(out->feedback_sub, sizeof(out->feedback_sub), "%s", s_feedback_sub);
    (void)snprintf(out->live_key_label, sizeof(out->live_key_label), "%s", key_mate_kbd_get_label(&s_kbd));
    (void)snprintf(out->live_mod_label, sizeof(out->live_mod_label), "%s", s_kbd.live_mod_label);
    (void)snprintf(out->live_main_label, sizeof(out->live_main_label), "%s", s_kbd.live_main_label);
    key_mate_kbd_get_trail(&s_kbd, out->key_trail, sizeof(out->key_trail));
    (void)snprintf(out->bt_name, sizeof(out->bt_name), "%s", bt.bonded_name);

    s_ui_scan_count = bt_kbd_host_get_scan_results(s_ui_scan_items, KM_UI_BT_LIST_MAX);
    out->bt_item_count = s_ui_scan_count;
    for (uint8_t i = 0U; i < s_ui_scan_count; ++i) {
        out->bt_items[i].is_hid = s_ui_scan_items[i].is_hid;
        out->bt_items[i].is_bonded = s_ui_scan_items[i].is_bonded;
        out->bt_items[i].rssi = s_ui_scan_items[i].rssi;
        if (s_ui_scan_items[i].name[0] != '\0') {
            (void)snprintf(out->bt_items[i].label, sizeof(out->bt_items[i].label),
                           "%s", s_ui_scan_items[i].name);
        } else {
            bt_kbd_format_bda(s_ui_scan_items[i].bda,
                              out->bt_items[i].label, sizeof(out->bt_items[i].label));
        }
    }
}

static void on_ui_action(key_mate_ui_action_t action)
{
    km_key_evt_t evt = KM_EVT_NONE;
    switch (action) {
        case KM_UI_ACT_PTT_TAP:         evt = KM_EVT_PTT_TAP;         break;
        case KM_UI_ACT_PTT_HOLD:        evt = KM_EVT_PTT_HOLD;        break;
        case KM_UI_ACT_MUTE_TOG:        evt = KM_EVT_MUTE_TOG;        break;
        case KM_UI_ACT_USB_TOG:         evt = KM_EVT_USB_TOG;         break;
        case KM_UI_ACT_PRESET_0:        evt = KM_EVT_PRESET_0;        break;
        case KM_UI_ACT_PRESET_1:        evt = KM_EVT_PRESET_1;        break;
        case KM_UI_ACT_PRESET_2:        evt = KM_EVT_PRESET_2;        break;
        case KM_UI_ACT_PRESET_3:        evt = KM_EVT_PRESET_3;        break;
        case KM_UI_ACT_PRESET_4:        evt = KM_EVT_PRESET_4;        break;
        case KM_UI_ACT_PRESET_5:        evt = KM_EVT_PRESET_5;        break;
        case KM_UI_ACT_PRESET_6:        evt = KM_EVT_PRESET_6;        break;
        case KM_UI_ACT_TOGGLE_AUTO_USB: evt = KM_EVT_TOGGLE_AUTO_USB; break;
        case KM_UI_ACT_TOGGLE_PRIVACY:  evt = KM_EVT_TOGGLE_PRIVACY;  break;
        case KM_UI_ACT_BT_RECONN:       evt = KM_EVT_BT_RECONN;       break;
        case KM_UI_ACT_BT_SCAN:         evt = KM_EVT_BT_SCAN;         break;
        case KM_UI_ACT_BT_STOP_SCAN:    evt = KM_EVT_BT_STOP_SCAN;    break;
        case KM_UI_ACT_BT_DISC:         evt = KM_EVT_BT_DISC;         break;
        case KM_UI_ACT_BT_FORGET:       evt = KM_EVT_BT_FORGET;       break;
        case KM_UI_ACT_BT_CONN_0:       evt = KM_EVT_BT_CONN_0;       break;
        case KM_UI_ACT_BT_CONN_1:       evt = KM_EVT_BT_CONN_1;       break;
        case KM_UI_ACT_BT_CONN_2:       evt = KM_EVT_BT_CONN_2;       break;
        case KM_UI_ACT_BT_CONN_3:       evt = KM_EVT_BT_CONN_3;       break;
        case KM_UI_ACT_BT_CONN_4:       evt = KM_EVT_BT_CONN_4;       break;
        case KM_UI_ACT_BT_CONN_5:       evt = KM_EVT_BT_CONN_5;       break;
        default: break;
    }
    if (evt != KM_EVT_NONE && s_key_queue != NULL) {
        uint8_t v = (uint8_t)evt;
        (void)rtos_push_to_queue(&s_key_queue, &v, 0);
    }
}

static void drive_gpio(int gpio_id, int level)
{
    if (gpio_id < 0) {
        return;
    }
    gpio_id_t gid = (gpio_id_t)gpio_id;
    (void)gpio_dev_unmap(gid);
    (void)bk_gpio_disable_pull(gid);
    (void)bk_gpio_enable_output(gid);
    if (level) {
        bk_gpio_set_output_high(gid);
    } else {
        bk_gpio_set_output_low(gid);
    }
}

static void config_load_from_flash(void)
{
    key_mate_config_default(&s_cfg);

    uint8_t blob[KEY_MATE_CONFIG_BLOB_SIZE];
    size_t saved_len = 0;
    size_t got = ef_get_env_blob(KM_EF_CONFIG_KEY, blob, sizeof(blob), &saved_len);
    if (got == sizeof(blob) && saved_len == sizeof(blob)) {
        key_mate_config_t loaded;
        if (key_mate_config_decode(blob, &loaded)) {
            s_cfg = loaded;
            LOGI("config loaded from EasyFlash: tap=(0x%02x,0x%02x) hold=(0x%02x,0x%02x) auto_usb=%u\r\n",
                 s_cfg.tap_modifier, s_cfg.tap_keycode,
                 s_cfg.hold_modifier, s_cfg.hold_keycode,
                 (unsigned)s_cfg.auto_usb_on_boot);
            return;
        }
        LOGW("EasyFlash config blob invalid; using defaults\r\n");
    } else {
        LOGI("EasyFlash config not set; using defaults\r\n");
    }
}

static bool config_save_to_flash(void)
{
    uint8_t blob[KEY_MATE_CONFIG_BLOB_SIZE];
    if (!key_mate_config_encode(&s_cfg, blob)) {
        return false;
    }
    EfErrCode rc = ef_set_env_blob(KM_EF_CONFIG_KEY, blob, sizeof(blob));
    if (rc != EF_NO_ERR) {
        LOGE("ef_set_env_blob failed rc=%d\r\n", (int)rc);
        return false;
    }
    return true;
}

static void push_key_evt(km_key_evt_t evt)
{
    if (evt == KM_EVT_NONE || s_key_queue == NULL) {
        return;
    }
    uint8_t v = (uint8_t)evt;
    (void)rtos_push_to_queue(&s_key_queue, &v, 0);
}

static void on_adc_key_short(void *user_data)
{
    const km_adc_key_ctx_t *ctx = (const km_adc_key_ctx_t *)user_data;
    if (ctx != NULL && ctx->short_evt != KM_EVT_NONE) {
        push_key_evt(ctx->short_evt);
    }
}

static void on_adc_key_long(void *user_data)
{
    const km_adc_key_ctx_t *ctx = (const km_adc_key_ctx_t *)user_data;
    if (ctx != NULL && ctx->long_evt != KM_EVT_NONE) {
        push_key_evt(ctx->long_evt);
    }
}

static void init_robot_adc_keys(void)
{
    typedef struct {
        adc_key_id_t key_id;
        gpio_id_t    gpio_id;
        adc_chan_t   chan;
        uint16_t     low_mv;
        uint16_t     high_mv;
    } key_hw_t;

    /* Verified bk7259_robot ADC resistor-ladder keys (same calibration as face_recognition). */
    static const key_hw_t k_hw[4] = {
        { 2U, (gpio_id_t)13, (adc_chan_t)15,  500U, 1500U }, /* S2: PTT / Hold-Send */
        { 3U, (gpio_id_t)13, (adc_chan_t)15, 4500U, 6000U }, /* S3: Mute / Hold-USB<->UART */
        { 4U, (gpio_id_t)28, (adc_chan_t)4,   500U, 1500U }, /* S4: Enter */
        { 5U, (gpio_id_t)28, (adc_chan_t)4,  4500U, 6000U }, /* S5: Esc */
    };

    adc_key_driver_config_t drv_cfg = {
        .size = sizeof(adc_key_driver_config_t),
        .version = ADC_KEY_CONFIG_VERSION,
        .sample_period_ms = 20U,
        .max_channels = 2U,
        .max_items = 4U,
    };
    bk_err_t ret = bk_adc_key_init_ex(&drv_cfg);
    if (ret != BK_OK) {
        LOGW("bk_adc_key_init_ex failed ret=%d\r\n", (int)ret);
        return;
    }

    for (size_t i = 0U; i < 4U; ++i) {
        adc_key_item_config_ex_t item = {
            .size = sizeof(adc_key_item_config_ex_t),
            .version = ADC_KEY_CONFIG_VERSION,
            .key_id = k_hw[i].key_id,
            .gpio_id = k_hw[i].gpio_id,
            .adc_chan = k_hw[i].chan,
            .lowest_level = k_hw[i].low_mv,
            .highest_level = k_hw[i].high_mv,
            .short_press_cb = on_adc_key_short,
            .double_press_cb = NULL,
            .long_press_cb = (k_adc_key_ctxs[i].long_evt != KM_EVT_NONE) ? on_adc_key_long : NULL,
            .hold_press_cb = NULL,
            .user_data = (void *)&k_adc_key_ctxs[i],
        };
        ret = bk_adc_key_item_configure_ex(&item, &s_adc_key_handles[i]);
        if (ret != BK_OK) {
            LOGW("ADC key %s register failed ret=%d\r\n", k_adc_key_ctxs[i].name, (int)ret);
            (void)bk_adc_key_deinit_ex();
            return;
        }
    }

    s_adc_keys_ready = true;
    LOGI("ADC keys ready: S4/S2(PTT/Hold-Enter) S5/S3(Mute/Hold-USB-UART)\r\n");
}

static void print_status(void)
{
    usb_key_mate_status_t st;
    usb_key_mate_get_status(&st);
    LOGI("KeyMate status: usb_mode=%d auto_usb=%u inited=%d cfg=%d susp=%d open=%d dmic=%d keys=%d mute=(host:%d,local:%d) rate=%lu\r\n",
         s_in_usb_mode ? 1 : 0, (unsigned)s_cfg.auto_usb_on_boot,
         st.inited ? 1 : 0, st.configured ? 1 : 0,
         st.suspended ? 1 : 0, st.audio_open ? 1 : 0,
         s_dmic_ready ? 1 : 0, s_adc_keys_ready ? 1 : 0,
         st.host_muted ? 1 : 0, st.local_muted ? 1 : 0,
         (unsigned long)st.sample_rate_hz);
    LOGI("  events: reset=%lu cfg=%lu susp=%lu resume=%lu open=%lu close=%lu key_evts=%lu\r\n",
         (unsigned long)st.reset_count, (unsigned long)st.configured_count,
         (unsigned long)st.suspend_count, (unsigned long)st.resume_count,
         (unsigned long)st.open_count, (unsigned long)st.close_count,
         (unsigned long)s_key_evt_count);
    LOGI("  mic: frames=%lu err=%lu peak=%u ring_lvl=%lu (min=%lu max=%lu)\r\n",
         (unsigned long)s_mic_frames, (unsigned long)s_mic_read_errs,
         (unsigned)s_mic_last_peak,
         (unsigned long)key_mate_audio_sync_level(&s_audio_sync),
         (unsigned long)st.audio.level_min, (unsigned long)st.audio.level_max);
    LOGI("  iso: tx=%lu cb=%lu err=%lu recov=%lu f15=%lu f16=%lu f17=%lu und=%lu ovr=%lu\r\n",
         (unsigned long)st.audio.frames_tx, (unsigned long)st.iso_cb_count,
         (unsigned long)st.iso_err_count, (unsigned long)st.iso_recoveries,
         (unsigned long)st.audio.frames_15, (unsigned long)st.audio.frames_16,
         (unsigned long)st.audio.frames_17, (unsigned long)st.audio.underruns,
         (unsigned long)st.audio.overruns);
    LOGI("  hid: tx=%lu cons=%lu err=%lu led_rx=%lu led=0x%02x tap=(0x%02x,0x%02x) hold=(0x%02x,0x%02x)\r\n",
         (unsigned long)st.hid_tx_count, (unsigned long)st.hid_cons_tx_count,
         (unsigned long)st.hid_err_count, (unsigned long)st.hid_led_rx_count,
         (unsigned)st.kbd_led_mask,
         s_cfg.tap_modifier, s_cfg.tap_keycode,
         s_cfg.hold_modifier, s_cfg.hold_keycode);
    LOGI("  kbd: downs=%lu wpm=%u caps_ptt=%lu priv=%u\r\n",
         (unsigned long)s_kbd.total_key_downs, (unsigned)key_mate_kbd_get_wpm(&s_kbd),
         (unsigned long)s_kbd.caps_ptt_count, (unsigned)s_cfg.privacy_mode);

    bt_kbd_status_t bt;
    bt_kbd_host_get_status(&bt);
    char peer_mac[18];
    bt_kbd_format_bda(bt.connected ? bt.peer_bda : bt.bonded_bda, peer_mac, sizeof(peer_mac));
    LOGI("  bt : init=%d hidh=%d conn=%d bond=%d mac=%s dscp=%u rx=%lu last_len=%u ble_hid=%lu\r\n",
         bt.inited ? 1 : 0, bt.hidh_ready ? 1 : 0, bt.connected ? 1 : 0,
         bt.bonded ? 1 : 0, (bt.connected || bt.bonded) ? peer_mac : "none",
         (unsigned)bt.dscp_len, (unsigned long)bt.report_rx_count,
         (unsigned)bt.last_report_len, (unsigned long)bt.ble_hid_seen);
}

static void switch_to_uart(void)
{
    s_usb_return_ticks = 0;
    s_hid_test_ticks = 0;
    usb_key_mate_connect(false);
    rtos_delay_milliseconds(50);
    drive_gpio(BOARD_PIN_USB_SW, BOARD_USB_SW_LEVEL_USB ? 0 : 1);
    s_in_usb_mode = false;
    s_feedback_ticks = 0U;
    rtos_delay_milliseconds(50);
    LOGI("Type-C switched to CH340 UART\r\n");
    print_status();
}

static void switch_to_usb(uint32_t auto_return_sec)
{
    if (s_in_usb_mode) {
        LOGI("already in KeyMate USB mode\r\n");
        return;
    }

    int rc = usb_key_mate_init(&s_audio_sync);
    if (rc != 0) {
        LOGE("usb_key_mate_init failed rc=%d\r\n", rc);
        return;
    }
    usb_key_mate_connect(true);

    if (auto_return_sec > 0U) {
        s_usb_return_ticks = auto_return_sec * 50U;
        LOGI("Switching Type-C to KeyMate USB for %lu s (UART pauses until return)...\r\n",
             (unsigned long)auto_return_sec);
    } else {
        s_usb_return_ticks = 0U;
        LOGI("Switching Type-C to KeyMate USB (hold S5/S3 or reset board to return to UART)...\r\n");
    }
    rtos_delay_milliseconds(50);
    drive_gpio(BOARD_PIN_USB_SW, BOARD_USB_SW_LEVEL_USB ? 1 : 0);
    s_in_usb_mode = true;
    s_feedback_ticks = 0U;
}

static void apply_tap_preset(uint8_t mod, uint8_t key)
{
    char hk[24];
    char sub[40];
    s_cfg.tap_modifier = mod;
    s_cfg.tap_keycode = key;
    (void)config_save_to_flash();
    format_hotkey_display(mod, key, hk, sizeof(hk));
    (void)snprintf(sub, sizeof(sub), "快捷键：%s", hk);
    trigger_ui_feedback("已保存快捷键", sub, 45U);
}

static void handle_key_event(km_key_evt_t evt);

static void apply_kbd_action(const key_mate_kbd_action_t *act, bool *ui_dirty)
{
    if (act == NULL) {
        return;
    }
    if (act->send_kbd && s_in_usb_mode) {
        (void)usb_key_mate_hid_send_kbd_report(act->kbd_report);
    }
    if (act->send_consumer && s_in_usb_mode) {
        (void)usb_key_mate_hid_send_consumer(act->consumer_usage);
    }
    if (act->caps_short_tap && s_in_usb_mode) {
        (void)usb_key_mate_hid_tap(0U, KEY_MATE_KEY_CAPSLOCK, 25U);
    }
    if (act->ptt_trigger) {
        handle_key_event(KM_EVT_PTT_TAP);
    }
    if (act->ui_changed) {
        if (key_mate_kbd_get_label(&s_kbd)[0] != '\0') {
            s_key_pulse_ticks = 12U; /* ~240 ms keycap flash */
        }
        if (ui_dirty != NULL) {
            *ui_dirty = true;
        }
    }
}

static void drain_bt_rx_queue(uint32_t now_ms, bool *ui_dirty)
{
    s_bt_rx_notified = false;
    if (s_bt_rx_queue == NULL) {
        return;
    }
    km_bt_rx_msg_t msg;
    while (rtos_pop_from_queue(&s_bt_rx_queue, &msg, 0) == BK_OK) {
        key_mate_kbd_action_t act;
        key_mate_kbd_process_report(&s_kbd, msg.data, msg.len, now_ms, &act);
        apply_kbd_action(&act, ui_dirty);
    }
}

static void on_usb_led_change(uint8_t led_mask)
{
    s_usb_led_mask = led_mask;
    push_key_evt(KM_EVT_USB_LED);
}

static void handle_key_event(km_key_evt_t evt)
{
    char hk[24];
    char sub[40];
    s_key_evt_count++;
    switch (evt) {
        case KM_EVT_PTT_TAP:
            format_hotkey_display(s_cfg.tap_modifier, s_cfg.tap_keycode, hk, sizeof(hk));
            if (s_in_usb_mode) {
                int rc = usb_key_mate_hid_tap(s_cfg.tap_modifier, s_cfg.tap_keycode, 40U);
                if (rc == 0) {
                    (void)snprintf(sub, sizeof(sub), "已发送 %s", hk);
                    trigger_ui_feedback("已触发热键", sub, 45U);
                } else {
                    trigger_ui_feedback("等待电脑连接", "请确认 USB 已识别", 45U);
                }
            } else {
                LOGI("KEY PTT short (not in USB mode; tap=%s; hold S5/S3 to enter USB)\r\n", hk);
            }
            break;
        case KM_EVT_PTT_HOLD:
            format_hotkey_display(s_cfg.hold_modifier, s_cfg.hold_keycode, hk, sizeof(hk));
            if (s_in_usb_mode && s_cfg.hold_keycode != KEY_MATE_KEY_NONE) {
                int rc = usb_key_mate_hid_tap(s_cfg.hold_modifier, s_cfg.hold_keycode, 40U);
                if (rc == 0) {
                    (void)snprintf(sub, sizeof(sub), "已发送 %s", hk);
                    trigger_ui_feedback("已发送回车", sub, 45U);
                } else {
                    trigger_ui_feedback("等待电脑连接", "请确认 USB 已识别", 45U);
                }
            } else {
                LOGI("KEY PTT long (not in USB mode; hold=%s)\r\n", hk);
            }
            break;
        case KM_EVT_MUTE_TOG: {
            usb_key_mate_status_t st;
            usb_key_mate_get_status(&st);
            bool next_mute = !st.local_muted;
            usb_key_mate_set_local_mute(next_mute);
            s_feedback_ticks = 0U;
            if (!s_in_usb_mode) {
                LOGI("KEY Mute short: local_mute=%d\r\n", next_mute ? 1 : 0);
            }
            break;
        }
        case KM_EVT_USB_TOG:
            if (s_in_usb_mode) {
                switch_to_uart();
            } else {
                switch_to_usb(0U);
            }
            break;
        case KM_EVT_PRESET_0: /* Win+H */
            apply_tap_preset(KEY_MATE_MOD_LGUI, 0x0BU);
            break;
        case KM_EVT_PRESET_1: /* Ctrl+F12 */
            apply_tap_preset(KEY_MATE_MOD_LCTRL, KEY_MATE_KEY_F12);
            break;
        case KM_EVT_PRESET_2: /* Ctrl+Shift+A */
            apply_tap_preset(KEY_MATE_MOD_LCTRL | KEY_MATE_MOD_LSHIFT, 0x04U);
            break;
        case KM_EVT_PRESET_3: /* Alt+Space */
            apply_tap_preset(KEY_MATE_MOD_LALT, KEY_MATE_KEY_SPACE);
            break;
        case KM_EVT_PRESET_4: /* Ctrl+Alt+Space */
            apply_tap_preset(KEY_MATE_MOD_LCTRL | KEY_MATE_MOD_LALT, KEY_MATE_KEY_SPACE);
            break;
        case KM_EVT_PRESET_5: /* Cmd+Space */
            apply_tap_preset(KEY_MATE_MOD_LGUI, KEY_MATE_KEY_SPACE);
            break;
        case KM_EVT_PRESET_6: /* F19 */
            apply_tap_preset(0U, KEY_MATE_KEY_F19);
            break;
        case KM_EVT_TOGGLE_AUTO_USB:
            s_cfg.auto_usb_on_boot = s_cfg.auto_usb_on_boot ? 0U : 1U;
            (void)config_save_to_flash();
            break;
        case KM_EVT_TOGGLE_PRIVACY:
            s_cfg.privacy_mode = s_cfg.privacy_mode ? 0U : 1U;
            key_mate_kbd_set_privacy(&s_kbd, s_cfg.privacy_mode != 0U);
            (void)config_save_to_flash();
            if (!s_in_usb_mode) {
                LOGI("privacy_mode=%u\r\n", (unsigned)s_cfg.privacy_mode);
            }
            break;
        case KM_EVT_BT_RECONN:
            if (bt_kbd_host_reconnect() == 0) {
                trigger_ui_feedback("BT KBD", "Reconnecting...", 60U);
            } else {
                trigger_ui_feedback("BT KBD", "No saved keyboard", 60U);
            }
            break;
        case KM_EVT_BT_SCAN:
            if (bt_kbd_host_start_bt_scan(8U) == 0) {
                trigger_ui_feedback("BT Scan", "Searching 8s...", 80U);
            }
            break;
        case KM_EVT_BT_STOP_SCAN:
            bt_kbd_host_stop_bt_scan();
            break;
        case KM_EVT_BT_DISC:
            (void)bt_kbd_host_disconnect();
            break;
        case KM_EVT_BT_FORGET:
            (void)bt_kbd_host_disconnect();
            (void)bt_kbd_host_clear_bond();
            s_bt_passkey_active = false;
            break;
        case KM_EVT_BT_CONN_0:
        case KM_EVT_BT_CONN_1:
        case KM_EVT_BT_CONN_2:
        case KM_EVT_BT_CONN_3:
        case KM_EVT_BT_CONN_4:
        case KM_EVT_BT_CONN_5: {
            uint8_t idx = (uint8_t)(evt - KM_EVT_BT_CONN_0);
            if (idx < s_ui_scan_count) {
                s_bt_passkey_active = false;
                (void)bt_kbd_host_connect(s_ui_scan_items[idx].bda);
            }
            break;
        }
        case KM_EVT_BT_SCAN_UPD:
            /* Triggers immediate UI refresh in main loop */
            break;
        case KM_EVT_BT_PASSKEY: {
            char title[32];
            s_bt_passkey_active = true;
            (void)snprintf(title, sizeof(title), "PIN %06lu", (unsigned long)s_bt_passkey);
            trigger_ui_feedback(title, "Type on KBD + Enter", 250U);
            break;
        }
        case KM_EVT_BT_CONN:
            s_bt_passkey_active = false;
            trigger_ui_feedback("BT KBD", "Connected", 80U);
            if (s_usb_led_mask != 0U) {
                (void)bt_kbd_host_set_led(s_usb_led_mask);
            }
            break;
        case KM_EVT_BT_DISC_EVT: {
            key_mate_kbd_action_t rel_act;
            s_bt_passkey_active = false;
            key_mate_kbd_reset(&s_kbd, &rel_act);
            apply_kbd_action(&rel_act, NULL);
            trigger_ui_feedback("BT KBD", "Disconnected", 80U);
            break;
        }
        case KM_EVT_BT_REPORT:
            /* Drained immediately in main loop */
            break;
        case KM_EVT_USB_LED:
            (void)bt_kbd_host_set_led(s_usb_led_mask);
            break;
        default:
            break;
    }
}

static void dmic_capture_task(void *arg)
{
    (void)arg;

    if (BOARD_AUDIO_DMIC_CLK_GPIO < 0 || BOARD_AUDIO_DMIC_DAT_GPIO < 0) {
        LOGW("DMIC GPIOs not mapped; staying in test-tone mode\r\n");
        usb_key_mate_set_audio_source(KEY_MATE_AUDIO_SRC_TONE);
        rtos_delete_thread(NULL);
        return;
    }

    audio_pipeline_cfg_t pipe_cfg = DEFAULT_AUDIO_PIPELINE_CONFIG();
    audio_pipeline_handle_t pipe = audio_pipeline_init(&pipe_cfg);
    if (pipe == NULL) {
        LOGE("audio_pipeline_init failed\r\n");
        rtos_delete_thread(NULL);
        return;
    }

    onboard_mic_stream_cfg_t mic_cfg = ONBOARD_MIC_ADC_STREAM_CFG_DEFAULT();
    mic_cfg.adc_cfg.sample_rate = KEY_MATE_SAMPLE_RATE_HZ;
    mic_cfg.adc_cfg.chl_num = KM_MIC_CHANNELS;
    mic_cfg.adc_cfg.chl_cfg[0].dig_gain = 24.0f;
    mic_cfg.adc_cfg.aec_en = 0;
    mic_cfg.ch_bitmap = BOARD_AUDIO_CH_BITMAP;
    mic_cfg.dmic_en = 1;
    mic_cfg.dmic_cfg.dmic_clk_gpio = (gpio_id_t)BOARD_AUDIO_DMIC_CLK_GPIO;
    mic_cfg.dmic_cfg.dmic_data_gpio = (gpio_id_t)BOARD_AUDIO_DMIC_DAT_GPIO;
    mic_cfg.dmic_cfg.dmic_mode = (aud_dmic_mode_t)BOARD_AUDIO_DMIC_MODE;
    mic_cfg.frame_size = KM_PCM_20MS_BYTES;
    mic_cfg.out_block_size = KM_MIC_READ_BYTES;
    mic_cfg.out_block_num = 2;
    audio_element_handle_t mic_el = onboard_mic_stream_init(&mic_cfg);

    raw_stream_cfg_t raw_cfg = RAW_STREAM_CFG_DEFAULT();
    raw_cfg.type = AUDIO_STREAM_READER;
    raw_cfg.out_block_size = KM_MIC_READ_BYTES;
    raw_cfg.out_block_num = 2;
    audio_element_handle_t raw_rd = raw_stream_init(&raw_cfg);

    if (mic_el == NULL || raw_rd == NULL) {
        LOGE("DMIC stream elements init failed\r\n");
        if (mic_el != NULL) {
            audio_element_deinit(mic_el);
        }
        if (raw_rd != NULL) {
            audio_element_deinit(raw_rd);
        }
        audio_pipeline_deinit(pipe);
        rtos_delete_thread(NULL);
        return;
    }

    audio_pipeline_register(pipe, mic_el, "mic");
    audio_pipeline_register(pipe, raw_rd, "raw_rd");
    audio_pipeline_link(pipe, (const char *[]){"mic", "raw_rd"}, 2);
    audio_pipeline_run(pipe);

    int16_t raw_buf[KM_MIC_READ_BYTES / sizeof(int16_t)];
    int16_t mono_buf[KM_PCM_20MS_SAMPLES];

    s_dmic_ready = true;
    usb_key_mate_set_audio_source(KEY_MATE_AUDIO_SRC_RING);
    LOGI("DMIC capture active: 16kHz ch=%u bitmap=0x%x clk=%d dat=%d\r\n",
         (unsigned)KM_MIC_CHANNELS, (unsigned)BOARD_AUDIO_CH_BITMAP,
         BOARD_AUDIO_DMIC_CLK_GPIO, BOARD_AUDIO_DMIC_DAT_GPIO);

    for (;;) {
        int rd = raw_stream_read(raw_rd, (char *)raw_buf, (int)sizeof(raw_buf));
        if (rd != (int)sizeof(raw_buf)) {
            s_mic_read_errs++;
            rtos_delay_milliseconds(5);
            continue;
        }

        const int16_t *src = raw_buf;
        if (KM_MIC_CHANNELS > 1U) {
            for (size_t i = 0; i < KM_PCM_20MS_SAMPLES; ++i) {
                mono_buf[i] = raw_buf[i * KM_MIC_CHANNELS];
            }
            src = mono_buf;
        }

        uint16_t peak = 0U;
        for (size_t i = 0; i < KM_PCM_20MS_SAMPLES; ++i) {
            int32_t v = src[i];
            uint32_t a = (v < 0) ? (uint32_t)(-v) : (uint32_t)v;
            if (a > peak) {
                peak = (uint16_t)a;
            }
        }
        s_mic_last_peak = peak;
        if (peak > s_mic_ui_peak) {
            s_mic_ui_peak = peak;
        }
        s_mic_frames++;

        usb_key_mate_status_t st;
        usb_key_mate_get_status(&st);
        if (st.audio_open && st.configured && !st.suspended) {
            (void)key_mate_audio_sync_push(&s_audio_sync, src, KM_PCM_20MS_SAMPLES);
        }
    }
}

static void km_usb_cmd(char *buf, int len, int argc, char **argv)
{
    (void)buf;
    (void)len;
    if (argc < 2) {
        LOGI("usage: ap_cmd km_usb <on|off|timed <sec>>\r\n");
        return;
    }
    if (strcmp(argv[1], "on") == 0) {
        switch_to_usb(0U);
    } else if (strcmp(argv[1], "off") == 0) {
        switch_to_uart();
    } else if (strcmp(argv[1], "timed") == 0 && argc >= 3) {
        long sec = strtol(argv[2], NULL, 10);
        if (sec <= 0 || sec > 3600) {
            LOGW("timed seconds must be 1..3600\r\n");
            return;
        }
        switch_to_usb((uint32_t)sec);
    } else {
        LOGI("usage: ap_cmd km_usb <on|off|timed <sec>>\r\n");
    }
}

static void km_src_cmd(char *buf, int len, int argc, char **argv)
{
    (void)buf;
    (void)len;
    if (argc < 2) {
        LOGI("usage: ap_cmd km_src <mic|tone>\r\n");
        return;
    }
    if (strcmp(argv[1], "mic") == 0) {
        usb_key_mate_set_audio_source(KEY_MATE_AUDIO_SRC_RING);
        LOGI("audio source = live DMIC\r\n");
    } else if (strcmp(argv[1], "tone") == 0) {
        usb_key_mate_set_audio_source(KEY_MATE_AUDIO_SRC_TONE);
        LOGI("audio source = 800Hz test tone\r\n");
    } else {
        LOGI("usage: ap_cmd km_src <mic|tone>\r\n");
    }
}

static void km_hid_test_cmd(char *buf, int len, int argc, char **argv)
{
    (void)buf;
    (void)len;
    uint32_t delay_sec = 5U;
    uint8_t mod = s_cfg.tap_modifier;
    uint8_t key = s_cfg.tap_keycode;

    if (argc >= 2) {
        long d = strtol(argv[1], NULL, 10);
        if (d < 1 || d > 120) {
            LOGW("delay_sec must be 1..120\r\n");
            return;
        }
        delay_sec = (uint32_t)d;
    }
    if (argc >= 3) {
        if (!key_mate_parse_hotkey(argv[2], false, &mod, &key)) {
            LOGW("invalid hotkey: %s\r\n", argv[2]);
            return;
        }
    }

    s_hid_test_mod = mod;
    s_hid_test_key = key;
    s_hid_test_ticks = delay_sec * 50U;
    LOGI("Scheduled HID tap (mod=0x%02x, key=0x%02x) %lu s after USB configured\r\n",
         mod, key, (unsigned long)delay_sec);
}

static void km_set_tap_cmd(char *buf, int len, int argc, char **argv)
{
    (void)buf;
    (void)len;
    if (argc < 2) {
        LOGI("usage: ap_cmd km_set_tap <hotkey> (e.g. ctrl+f12, f19, cmd+shift+space)\r\n");
        return;
    }
    uint8_t mod = 0U, key = 0U;
    if (!key_mate_parse_hotkey(argv[1], false, &mod, &key)) {
        LOGW("invalid hotkey: %s\r\n", argv[1]);
        return;
    }
    s_cfg.tap_modifier = mod;
    s_cfg.tap_keycode = key;
    bool saved = config_save_to_flash();
    LOGI("tap hotkey updated: mod=0x%02x key=0x%02x saved=%d\r\n", mod, key, saved ? 1 : 0);
}

static void km_set_hold_cmd(char *buf, int len, int argc, char **argv)
{
    (void)buf;
    (void)len;
    if (argc < 2) {
        LOGI("usage: ap_cmd km_set_hold <hotkey|none> (e.g. enter, none)\r\n");
        return;
    }
    uint8_t mod = 0U, key = 0U;
    if (!key_mate_parse_hotkey(argv[1], true, &mod, &key)) {
        LOGW("invalid hotkey: %s\r\n", argv[1]);
        return;
    }
    s_cfg.hold_modifier = mod;
    s_cfg.hold_keycode = key;
    bool saved = config_save_to_flash();
    LOGI("hold hotkey updated: mod=0x%02x key=0x%02x saved=%d\r\n", mod, key, saved ? 1 : 0);
}

static void km_autousb_cmd(char *buf, int len, int argc, char **argv)
{
    (void)buf;
    (void)len;
    if (argc < 2) {
        LOGI("usage: ap_cmd km_autousb <on|off> (current=%u)\r\n", (unsigned)s_cfg.auto_usb_on_boot);
        return;
    }
    s_cfg.auto_usb_on_boot = (strcmp(argv[1], "on") == 0 || strcmp(argv[1], "1") == 0) ? 1U : 0U;
    bool saved = config_save_to_flash();
    LOGI("auto_usb_on_boot=%u saved=%d\r\n", (unsigned)s_cfg.auto_usb_on_boot, saved ? 1 : 0);
}

static void km_reset_cfg_cmd(char *buf, int len, int argc, char **argv)
{
    (void)buf;
    (void)len;
    (void)argc;
    (void)argv;
    key_mate_config_default(&s_cfg);
    bool saved = config_save_to_flash();
    LOGI("config reset to defaults (saved=%d)\r\n", saved ? 1 : 0);
    print_status();
}

static void km_mute_cmd(char *buf, int len, int argc, char **argv)
{
    (void)buf;
    (void)len;
    if (argc < 2) {
        LOGI("usage: ap_cmd km_mute <on|off>\r\n");
        return;
    }
    bool mute = (strcmp(argv[1], "on") == 0 || strcmp(argv[1], "1") == 0);
    usb_key_mate_set_local_mute(mute);
    LOGI("local mute=%d\r\n", mute ? 1 : 0);
}

static void on_bt_kbd_event(const bt_kbd_evt_t *evt)
{
    if (evt == NULL) {
        return;
    }
    switch (evt->type) {
        case BT_KBD_EVT_PASSKEY:
            s_bt_passkey = evt->passkey;
            push_key_evt(KM_EVT_BT_PASSKEY);
            break;
        case BT_KBD_EVT_CONNECTED:
            push_key_evt(KM_EVT_BT_CONN);
            break;
        case BT_KBD_EVT_DISCONNECTED:
            push_key_evt(KM_EVT_BT_DISC_EVT);
            break;
        case BT_KBD_EVT_SCAN_UPDATE:
            push_key_evt(KM_EVT_BT_SCAN_UPD);
            break;
        case BT_KBD_EVT_REPORT_RX:
            if (s_bt_rx_queue != NULL && evt->data != NULL && evt->data_len > 0U) {
                km_bt_rx_msg_t msg;
                uint16_t copy_len = evt->data_len;
                if (copy_len > sizeof(msg.data)) {
                    copy_len = sizeof(msg.data);
                }
                msg.len = (uint8_t)copy_len;
                memcpy(msg.data, evt->data, copy_len);
                if (rtos_push_to_queue(&s_bt_rx_queue, &msg, 0) == BK_OK && !s_bt_rx_notified) {
                    s_bt_rx_notified = true;
                    push_key_evt(KM_EVT_BT_REPORT);
                }
            }
            break;
        default:
            break;
    }
}

static void km_privacy_cmd(char *buf, int len, int argc, char **argv)
{
    (void)buf;
    (void)len;
    if (argc < 2) {
        LOGI("usage: ap_cmd km_privacy <on|off> (current=%u)\r\n", (unsigned)s_cfg.privacy_mode);
        return;
    }
    s_cfg.privacy_mode = (strcmp(argv[1], "on") == 0 || strcmp(argv[1], "1") == 0) ? 1U : 0U;
    key_mate_kbd_set_privacy(&s_kbd, s_cfg.privacy_mode != 0U);
    bool saved = config_save_to_flash();
    LOGI("privacy_mode=%u saved=%d\r\n", (unsigned)s_cfg.privacy_mode, saved ? 1 : 0);
}

static void km_bt_cmd(char *buf, int len, int argc, char **argv)
{
    (void)buf;
    (void)len;
    if (argc < 2) {
        LOGI("usage: ap_cmd km_bt <scan [s]|ble [s]|list|conn <idx|mac>|reconn|disc|clear|debug <on|off>|stat>\r\n");
        return;
    }

    if (strcmp(argv[1], "scan") == 0) {
        uint8_t sec = (argc >= 3) ? (uint8_t)strtoul(argv[2], NULL, 10) : 8U;
        (void)bt_kbd_host_start_bt_scan(sec);
    } else if (strcmp(argv[1], "ble") == 0) {
        uint8_t sec = (argc >= 3) ? (uint8_t)strtoul(argv[2], NULL, 10) : 8U;
        (void)bt_kbd_host_start_ble_scan(sec);
    } else if (strcmp(argv[1], "list") == 0) {
        bt_kbd_host_print_scan_results();
    } else if (strcmp(argv[1], "conn") == 0 && argc >= 3) {
        uint8_t bda[6];
        if (bt_kbd_parse_bda(argv[2], bda)) {
            (void)bt_kbd_host_connect(bda);
        } else {
            int idx = (int)strtol(argv[2], NULL, 10);
            (void)bt_kbd_host_connect_index(idx);
        }
    } else if (strcmp(argv[1], "reconn") == 0) {
        (void)bt_kbd_host_reconnect();
    } else if (strcmp(argv[1], "disc") == 0) {
        (void)bt_kbd_host_disconnect();
    } else if (strcmp(argv[1], "clear") == 0) {
        (void)bt_kbd_host_clear_bond();
    } else if (strcmp(argv[1], "debug") == 0 && argc >= 3) {
        bool en = (strcmp(argv[2], "on") == 0 || strcmp(argv[2], "1") == 0);
        bt_kbd_host_set_debug_dump(en);
    } else if (strcmp(argv[1], "led") == 0 && argc >= 3) {
        uint8_t mask = (uint8_t)strtoul(argv[2], NULL, 0);
        s_usb_led_mask = mask;
        int rc = bt_kbd_host_set_led(mask);
        LOGI("BT KBD set LED mask=0x%02x rc=%d\r\n", (unsigned)mask, rc);
    } else if (strcmp(argv[1], "stat") == 0) {
        bt_kbd_status_t bt;
        bt_kbd_host_get_status(&bt);
        char pmac[18], bmac[18];
        bt_kbd_format_bda(bt.peer_bda, pmac, sizeof(pmac));
        bt_kbd_format_bda(bt.bonded_bda, bmac, sizeof(bmac));
        LOGI("BT KBD: inited=%d hidh=%d bt_scan=%d ble_scan=%d conn=%d(%s) bond=%d(%s \"%s\")\r\n",
             bt.inited ? 1 : 0, bt.hidh_ready ? 1 : 0,
             bt.bt_scanning ? 1 : 0, bt.ble_scanning ? 1 : 0,
             bt.connected ? 1 : 0, bt.connected ? pmac : "-",
             bt.bonded ? 1 : 0, bt.bonded ? bmac : "-", bt.bonded_name);
        LOGI("  SDP: vid=0x%04x pid=0x%04x dscp_len=%u | RX: count=%lu last_len=%u debug=%d | BLE: adv=%lu hid=%lu\r\n",
             (unsigned)bt.peer_vid, (unsigned)bt.peer_pid, (unsigned)bt.dscp_len,
             (unsigned long)bt.report_rx_count, (unsigned)bt.last_report_len,
             bt.debug_dump ? 1 : 0, (unsigned long)bt.ble_adv_seen,
             (unsigned long)bt.ble_hid_seen);
    } else {
        LOGI("usage: ap_cmd km_bt <scan [s]|ble [s]|list|conn <idx|mac>|reconn|disc|clear|debug <on|off>|stat>\r\n");
    }
}

static void km_stat_cmd(char *buf, int len, int argc, char **argv)
{
    (void)buf;
    (void)len;
    (void)argc;
    (void)argv;
    print_status();
}

static const struct cli_command s_km_cmds[] = {
    {"km_usb",       "switch Type-C to KeyMate USB: km_usb <on|off|timed <sec>>", km_usb_cmd},
    {"km_src",       "select audio source: km_src <mic|tone>", km_src_cmd},
    {"km_hid_test",  "schedule HID tap in USB mode: km_hid_test [delay_sec] [hotkey]", km_hid_test_cmd},
    {"km_set_tap",   "set & persist S2 tap hotkey: km_set_tap <ctrl+f12|f19|...>", km_set_tap_cmd},
    {"km_set_hold",  "set & persist S2 hold hotkey: km_set_hold <enter|none|...>", km_set_hold_cmd},
    {"km_autousb",   "auto-enter USB mode 2s after boot: km_autousb <on|off>", km_autousb_cmd},
    {"km_reset_cfg", "reset KeyMate config to defaults & save", km_reset_cfg_cmd},
    {"km_mute",      "toggle local mic mute: km_mute <on|off>", km_mute_cmd},
    {"km_privacy",   "toggle keycap screen privacy: km_privacy <on|off>", km_privacy_cmd},
    {"km_bt",        "BT/BLE keyboard host: km_bt <scan|ble|list|conn|reconn|disc|clear|led|debug|stat>", km_bt_cmd},
    {"km_stat",      "print KeyMate USB/DMIC/keys/BT counters", km_stat_cmd},
};

static void key_mate_task(void *arg)
{
    (void)arg;
    if (bk_board_init(BK_BOARD_PROFILE_ROBOT) != BK_OK) {
        LOGE("bk_board_init failed\r\n");
        rtos_delete_thread(NULL);
        return;
    }

    drive_gpio(BOARD_PIN_PERIPH_3V3, 1);
    rtos_delay_milliseconds(30);
    media_service_init();

    config_load_from_flash();
    key_mate_audio_sync_init(&s_audio_sync);
    key_mate_kbd_init(&s_kbd, KEY_MATE_KBD_CAPS_HOLD_MS, s_cfg.privacy_mode != 0U);
    usb_key_mate_set_led_cb(on_usb_led_change);

    if (rtos_init_queue(&s_key_queue, "km_key_q", sizeof(uint8_t), 32) != BK_OK) {
        LOGE("rtos_init_queue km_key_q failed\r\n");
    }
    if (rtos_init_queue(&s_bt_rx_queue, "km_btrx_q", sizeof(km_bt_rx_msg_t), 32) != BK_OK) {
        LOGE("rtos_init_queue km_btrx_q failed\r\n");
    }
    init_robot_adc_keys();

    drive_gpio(BOARD_PIN_USB_SW, BOARD_USB_SW_LEVEL_USB ? 0 : 1);
    s_in_usb_mode = false;

    key_mate_ui_state_t ui_state;
    build_ui_state(&ui_state, false);
    bool ui_ok = key_mate_ui_init(on_ui_action, &ui_state);

    s_bt_ready = (bt_kbd_host_init(on_bt_kbd_event) == 0);

    beken_thread_t mic_thread = NULL;
    /* Lower numeric value = higher priority in Beken RTOS; run audio capture above worker/UI loop */
    if (rtos_create_thread(&mic_thread, BEKEN_DEFAULT_WORKER_PRIORITY - 1, "km_mic",
                           (beken_thread_function_t)dmic_capture_task, 6144, NULL) != BK_OK) {
        LOGE("create km_mic thread failed; falling back to tone\r\n");
        usb_key_mate_set_audio_source(KEY_MATE_AUDIO_SRC_TONE);
    }

    (void)cli_register_commands(s_km_cmds, sizeof(s_km_cmds) / sizeof(s_km_cmds[0]));

    LOGI("READY: example key_mate Slice2+3 (VID=0x%04x PID=0x%04x sw_gpio=%d keys=%d ui=%d bt=%d auto_usb=%u priv=%u)\r\n",
         KEY_MATE_USB_VID, KEY_MATE_USB_PID, BOARD_PIN_USB_SW,
         s_adc_keys_ready ? 1 : 0, ui_ok ? 1 : 0, s_bt_ready ? 1 : 0,
         (unsigned)s_cfg.auto_usb_on_boot, (unsigned)s_cfg.privacy_mode);

    uint32_t auto_usb_countdown_ticks = s_cfg.auto_usb_on_boot ? 100U : 0U; /* 2.0 s boot grace window */
    if (auto_usb_countdown_ticks > 0U) {
        trigger_ui_feedback("正在连接电脑", "开机自动进入键麦模式", 100U);
        LOGI("auto_usb_on_boot enabled: entering USB mode in 2s (hold S5/S3 anytime to toggle UART)...\r\n");
    }

    uint32_t ui_ticks = 0U;
    uint32_t last_20ms_ms = (uint32_t)rtos_get_time();
    for (;;) {
        bool ui_dirty = false;
        uint8_t raw_evt = 0U;
        if (s_key_queue != NULL &&
            rtos_pop_from_queue(&s_key_queue, &raw_evt, 20) == BK_OK) {
            if (raw_evt == (uint8_t)KM_EVT_USB_TOG && auto_usb_countdown_ticks > 0U) {
                auto_usb_countdown_ticks = 0U;
            }
            handle_key_event((km_key_evt_t)raw_evt);
            ui_dirty = true;
        }

        uint32_t now_ms = (uint32_t)rtos_get_time();
        drain_bt_rx_queue(now_ms, &ui_dirty);

        key_mate_kbd_action_t tick_act;
        key_mate_kbd_tick(&s_kbd, now_ms, &tick_act);
        apply_kbd_action(&tick_act, &ui_dirty);

        /* Wall-clock 20 ms maintenance so fast typing never accelerates timers */
        if ((now_ms - last_20ms_ms) >= 20U) {
            last_20ms_ms = now_ms;

            if (s_bt_ready) {
                bt_kbd_host_poll(now_ms);
            }

            if (s_feedback_ticks > 0U) {
                s_feedback_ticks--;
                if (s_feedback_ticks == 0U) {
                    ui_dirty = true;
                }
            }

            if (s_key_pulse_ticks > 0U) {
                s_key_pulse_ticks--;
                if (s_key_pulse_ticks == 0U) {
                    ui_dirty = true;
                }
            }

            if (auto_usb_countdown_ticks > 0U) {
                auto_usb_countdown_ticks--;
                if (auto_usb_countdown_ticks == 0U && !s_in_usb_mode) {
                    switch_to_usb(0U);
                    ui_dirty = true;
                }
            }

            if (s_in_usb_mode) {
                usb_key_mate_poll();

                if (s_hid_test_ticks > 0U) {
                    usb_key_mate_status_t st;
                    usb_key_mate_get_status(&st);
                    if (st.configured && !st.suspended) {
                        s_hid_test_ticks--;
                        if (s_hid_test_ticks == 0U) {
                            (void)usb_key_mate_hid_tap(s_hid_test_mod, s_hid_test_key, 40U);
                            ui_dirty = true;
                        }
                    }
                }

                if (s_usb_return_ticks > 0U) {
                    s_usb_return_ticks--;
                    if (s_usb_return_ticks == 0U) {
                        switch_to_uart();
                        ui_dirty = true;
                    }
                }
            }

            ui_ticks++;
        }

        if (ui_ok && (ui_dirty || ui_ticks >= 5U)) { /* ~10 Hz refresh + immediate on key/touch */
            ui_ticks = 0U;
            build_ui_state(&ui_state, true);
            key_mate_ui_update(&ui_state);
        }
    }
}

int main(void)
{
    bk_init();

    beken_thread_t thread = NULL;
    if (rtos_create_thread(&thread, BEKEN_DEFAULT_WORKER_PRIORITY, "key_mate",
                           (beken_thread_function_t)key_mate_task, 8192, NULL) != BK_OK) {
        LOGE("create key_mate task failed\r\n");
        return -1;
    }
    return 0;
}

#endif /* KEY_MATE_EVB_LS_SNIFFER */
