/* SPDX-License-Identifier: Apache-2.0 */
#ifndef KEY_MATE_KBD_H
#define KEY_MATE_KBD_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define KEY_MATE_KEY_CAPSLOCK       0x39U
#define KEY_MATE_KBD_CAPS_HOLD_MS   250U
#define KEY_MATE_KBD_WPM_WIN_MS     10000U
#define KEY_MATE_KBD_WPM_CAP        128U
#define KEY_MATE_KBD_LABEL_LEN      24U
#define KEY_MATE_KBD_TRAIL_MAX      8U

typedef enum {
    KM_KEY_ACCENT_NORMAL = 0, /* Sky blue: alphanumeric / punctuation */
    KM_KEY_ACCENT_FUNC   = 1, /* Amber: Enter / Esc / Tab / Space / Arrows / F-keys */
    KM_KEY_ACCENT_COMBO  = 2, /* Purple: Ctrl / Alt / Cmd shortcut combo */
    KM_KEY_ACCENT_PTT    = 3, /* Emerald: CapsLock PTT voice trigger */
    KM_KEY_ACCENT_MEDIA  = 4, /* Rose: Consumer media keys */
} key_mate_key_accent_t;

typedef enum {
    KM_CAPS_IDLE = 0,
    KM_CAPS_PENDING,      /* CapsLock pressed alone, waiting up to caps_hold_ms */
    KM_CAPS_HELD_PTT,     /* Held >= caps_hold_ms: intercepted locally as PTT */
    KM_CAPS_PASSTHROUGH,  /* Combined with another key before threshold: forwarded */
} key_mate_caps_state_t;

typedef struct {
    bool     send_kbd;        /* true: forward kbd_report[8] to USB Boot Keyboard */
    uint8_t  kbd_report[8];
    bool     send_consumer;   /* true: forward consumer_usage to USB Consumer Control */
    uint16_t consumer_usage;
    bool     caps_short_tap;  /* true: CapsLock released < threshold -> send short 0x39 tap */
    bool     ptt_trigger;     /* true: CapsLock held >= threshold -> trigger dictation hotkey */
    bool     ui_changed;      /* true: live key label or WPM changed */
} key_mate_kbd_action_t;

typedef struct {
    uint32_t              caps_hold_ms;
    bool                  privacy_mode;
    key_mate_caps_state_t caps_state;
    uint32_t              caps_down_ms;

    uint8_t               last_in_report[8];
    uint8_t               last_out_report[8];
    uint16_t              last_consumer;

    uint32_t              ts_ring[KEY_MATE_KBD_WPM_CAP];
    uint16_t              ts_head;
    uint16_t              ts_count;
    uint16_t              wpm;

    uint32_t              total_key_downs;
    uint32_t              caps_ptt_count;
    uint32_t              last_key_ms;
    bool                  key_is_down;
    uint8_t               live_accent;
    char                  live_label[KEY_MATE_KBD_LABEL_LEN];
    char                  live_mod_label[16];
    char                  live_main_label[16];
    char                  trail_items[KEY_MATE_KBD_TRAIL_MAX][6];
    uint8_t               trail_count;
} key_mate_kbd_t;

void key_mate_kbd_init(key_mate_kbd_t *ctx, uint32_t caps_hold_ms, bool privacy_mode);
void key_mate_kbd_set_privacy(key_mate_kbd_t *ctx, bool privacy_mode);

/* Process a BT HID input report payload (after 1-byte 0xA1 BT HID header has been stripped).
 * Handles Keychron K8 10-byte [0x01, mod, 0x00, k0..k5, 0x00], raw 8-byte boot keyboard,
 * and Consumer Control [0x02/0x03, lo, hi]. */
void key_mate_kbd_process_report(key_mate_kbd_t *ctx,
                                 const uint8_t *payload,
                                 size_t payload_len,
                                 uint32_t now_ms,
                                 key_mate_kbd_action_t *out);

/* Periodic timer tick (call every ~20 ms) to detect CapsLock long-press >= caps_hold_ms
 * and decay sliding-window WPM back to 0 when idle. */
void key_mate_kbd_tick(key_mate_kbd_t *ctx,
                       uint32_t now_ms,
                       key_mate_kbd_action_t *out);

/* Reset all held keys (e.g. on BT disconnect) and emit all-zero release reports. */
void key_mate_kbd_reset(key_mate_kbd_t *ctx, key_mate_kbd_action_t *out);

uint16_t    key_mate_kbd_get_wpm(const key_mate_kbd_t *ctx);
const char *key_mate_kbd_get_label(const key_mate_kbd_t *ctx);
void        key_mate_kbd_get_trail(const key_mate_kbd_t *ctx, char *buf, size_t buf_len);

/* Format an ASCII keycap/combo label (e.g. "Ctrl+C", "Shift+A", "Enter", "F12"). */
void key_mate_kbd_format_key(uint8_t modifier, uint8_t keycode, char *buf, size_t buf_len);

#ifdef __cplusplus
}
#endif

#endif /* KEY_MATE_KBD_H */
