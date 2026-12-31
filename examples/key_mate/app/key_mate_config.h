/* SPDX-License-Identifier: Apache-2.0 */
#ifndef KEY_MATE_CONFIG_H
#define KEY_MATE_CONFIG_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* USB HID Boot Keyboard modifier bits */
#define KEY_MATE_MOD_LCTRL      0x01U
#define KEY_MATE_MOD_LSHIFT     0x02U
#define KEY_MATE_MOD_LALT       0x04U
#define KEY_MATE_MOD_LGUI       0x08U
#define KEY_MATE_MOD_RCTRL      0x10U
#define KEY_MATE_MOD_RSHIFT     0x20U
#define KEY_MATE_MOD_RALT       0x40U
#define KEY_MATE_MOD_RGUI       0x80U

/* Common USB HID Keyboard Usage IDs (Usage Page 0x07) */
#define KEY_MATE_KEY_NONE       0x00U
#define KEY_MATE_KEY_ENTER      0x28U
#define KEY_MATE_KEY_ESC        0x29U
#define KEY_MATE_KEY_SPACE      0x2CU
#define KEY_MATE_KEY_F1         0x3AU
#define KEY_MATE_KEY_F12        0x45U
#define KEY_MATE_KEY_F13        0x68U
#define KEY_MATE_KEY_F19        0x6EU
#define KEY_MATE_KEY_F24        0x73U

#define KEY_MATE_LONG_PRESS_MIN_MS  250U
#define KEY_MATE_LONG_PRESS_MAX_MS  2000U

#define KEY_MATE_CONFIG_BLOB_SIZE   16U

typedef struct {
    uint8_t  tap_modifier;
    uint8_t  tap_keycode;
    uint8_t  hold_modifier;
    uint8_t  hold_keycode;
    uint16_t long_press_ms;
    uint8_t  auto_usb_on_boot; /* 0=stay in UART CLI, 1=auto-switch to USB after 2s */
    uint8_t  privacy_mode;     /* 0=show live keys, 1=mask regular typing keys on screen */
} key_mate_config_t;

void key_mate_config_default(key_mate_config_t *cfg);
bool key_mate_config_validate(const key_mate_config_t *cfg);

/* Deterministic little-endian blob serialization (magic + version + payload + checksum)
 * for EasyFlash persistence. Returns true on success. */
bool key_mate_config_encode(const key_mate_config_t *cfg,
                            uint8_t out_blob[KEY_MATE_CONFIG_BLOB_SIZE]);
bool key_mate_config_decode(const uint8_t blob[KEY_MATE_CONFIG_BLOB_SIZE],
                            key_mate_config_t *out_cfg);

/* Parse CLI hotkey string like "ctrl+f12", "enter", "cmd+shift+space", "f19".
 * Case-insensitive, '+'-separated. Returns true on valid hotkey. */
bool key_mate_parse_hotkey(const char *expr,
                           bool allow_none,
                           uint8_t *out_modifier,
                           uint8_t *out_keycode);

/* Format a modifier + HID keycode into a concise human-readable label (e.g. "Ctrl+F12", "Enter", "None"). */
void key_mate_format_hotkey(uint8_t modifier,
                            uint8_t keycode,
                            char *buf,
                            size_t buf_len);

#ifdef __cplusplus
}
#endif

#endif /* KEY_MATE_CONFIG_H */
