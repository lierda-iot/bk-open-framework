/* SPDX-License-Identifier: Apache-2.0 */
#ifndef KEY_MATE_UI_H
#define KEY_MATE_UI_H

#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef enum {
    KM_UI_ACT_PTT_TAP = 1,
    KM_UI_ACT_PTT_HOLD = 2,
    KM_UI_ACT_MUTE_TOG = 3,
    KM_UI_ACT_USB_TOG = 4,
    KM_UI_ACT_PRESET_0 = 5, /* Win+H */
    KM_UI_ACT_PRESET_1 = 6, /* Ctrl+F12 */
    KM_UI_ACT_PRESET_2 = 7, /* Ctrl+Shift+A */
    KM_UI_ACT_PRESET_3 = 8, /* Alt+Space */
    KM_UI_ACT_PRESET_4 = 9, /* Ctrl+Alt+Space */
    KM_UI_ACT_PRESET_5 = 10, /* Cmd+Space */
    KM_UI_ACT_PRESET_6 = 11, /* F19 */
    KM_UI_ACT_TOGGLE_AUTO_USB = 12,
    KM_UI_ACT_TOGGLE_PRIVACY = 13,
    KM_UI_ACT_BT_RECONN = 14,
    KM_UI_ACT_BT_SCAN = 15,
    KM_UI_ACT_BT_STOP_SCAN = 16,
    KM_UI_ACT_BT_DISC = 17,
    KM_UI_ACT_BT_FORGET = 18,
    KM_UI_ACT_BT_CONN_0 = 20,
    KM_UI_ACT_BT_CONN_1 = 21,
    KM_UI_ACT_BT_CONN_2 = 22,
    KM_UI_ACT_BT_CONN_3 = 23,
    KM_UI_ACT_BT_CONN_4 = 24,
    KM_UI_ACT_BT_CONN_5 = 25,
} key_mate_ui_action_t;

#define KM_UI_BT_LIST_MAX 6U

typedef struct {
    bool   is_hid;
    bool   is_bonded;
    int8_t rssi;
    char   label[24]; /* Device name or formatted MAC address */
} key_mate_ui_bt_item_t;

typedef struct {
    bool     usb_mode;
    bool     usb_configured;
    bool     usb_suspended;
    bool     audio_open;
    bool     host_muted;
    bool     local_muted;
    bool     dmic_ready;
    bool     auto_usb_on_boot;
    bool     bt_connected;
    bool     bt_connecting;
    bool     bt_scanning;
    bool     bt_bonded;
    bool     bt_passkey_active;
    bool     caps_led;
    bool     privacy_mode;
    bool     key_is_down;
    uint8_t  key_accent;
    uint16_t mic_peak;
    uint16_t wpm;
    uint32_t key_down_seq;
    uint32_t bt_passkey;
    uint8_t  bt_item_count;
    key_mate_ui_bt_item_t bt_items[KM_UI_BT_LIST_MAX];
    uint8_t  tap_modifier;
    uint8_t  tap_keycode;
    uint8_t  feedback_ticks;   /* >0 while highlighting recent key/action feedback */
    uint8_t  key_pulse_ticks;  /* >0 while pulsing live keycap pill on keystroke */
    char     tap_label[24];
    char     feedback_title[32];
    char     feedback_sub[40];
    char     live_key_label[24];
    char     live_mod_label[16];
    char     live_main_label[16];
    char     key_trail[32];
    char     bt_name[24];
} key_mate_ui_state_t;

typedef void (*key_mate_ui_action_cb_t)(key_mate_ui_action_t action);

/* Initialize bk7259_robot MIPI DSI + LVGL v9 + CST9217 touch panel (Chinese curved-bezel UI).
 * Returns true if display UI is active, false if display hardware is absent or init failed. */
bool key_mate_ui_init(key_mate_ui_action_cb_t on_action, const key_mate_ui_state_t *initial_state);

/* Refresh status pill, 5-bar voice waveform, feedback pulse, and settings state (~10 Hz). */
void key_mate_ui_update(const key_mate_ui_state_t *state);

#ifdef __cplusplus
}
#endif

#endif /* KEY_MATE_UI_H */
