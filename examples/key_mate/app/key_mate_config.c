/* SPDX-License-Identifier: Apache-2.0 */
#include "key_mate_config.h"

#include <ctype.h>
#include <stdio.h>
#include <string.h>

#define KM_BLOB_MAGIC_0  0x4BU /* 'K' */
#define KM_BLOB_MAGIC_1  0x4DU /* 'M' */
#define KM_BLOB_VERSION  0x02U

static bool keycode_valid(uint8_t keycode, bool allow_none)
{
    if (keycode == KEY_MATE_KEY_NONE) {
        return allow_none;
    }
    return (keycode >= 0x04U && keycode <= 0x73U);
}

static uint16_t blob_checksum(const uint8_t *data, size_t len)
{
    uint32_t sum = 0x5A3CU;
    for (size_t i = 0; i < len; ++i) {
        sum = ((sum << 5) ^ (sum >> 3)) + (uint32_t)data[i];
    }
    return (uint16_t)(sum & 0xFFFFU);
}

void key_mate_config_default(key_mate_config_t *cfg)
{
    if (cfg == NULL) {
        return;
    }
    cfg->tap_modifier = KEY_MATE_MOD_LGUI;
    cfg->tap_keycode = KEY_MATE_KEY_SPACE;
    cfg->hold_modifier = 0U;
    cfg->hold_keycode = KEY_MATE_KEY_ENTER;
    cfg->long_press_ms = 600U;
    cfg->auto_usb_on_boot = 1U;
    cfg->privacy_mode = 0U;
}

bool key_mate_config_validate(const key_mate_config_t *cfg)
{
    if (cfg == NULL) {
        return false;
    }
    if (!keycode_valid(cfg->tap_keycode, false)) {
        return false;
    }
    if (!keycode_valid(cfg->hold_keycode, true)) {
        return false;
    }
    if (cfg->long_press_ms < KEY_MATE_LONG_PRESS_MIN_MS ||
        cfg->long_press_ms > KEY_MATE_LONG_PRESS_MAX_MS) {
        return false;
    }
    if (cfg->auto_usb_on_boot > 1U) {
        return false;
    }
    if (cfg->privacy_mode > 1U) {
        return false;
    }
    return true;
}

bool key_mate_config_encode(const key_mate_config_t *cfg,
                            uint8_t out_blob[KEY_MATE_CONFIG_BLOB_SIZE])
{
    if (!key_mate_config_validate(cfg) || out_blob == NULL) {
        return false;
    }
    memset(out_blob, 0, KEY_MATE_CONFIG_BLOB_SIZE);
    out_blob[0] = KM_BLOB_MAGIC_0;
    out_blob[1] = KM_BLOB_MAGIC_1;
    out_blob[2] = KM_BLOB_VERSION;
    out_blob[3] = cfg->auto_usb_on_boot ? 1U : 0U;
    out_blob[4] = cfg->tap_modifier;
    out_blob[5] = cfg->tap_keycode;
    out_blob[6] = cfg->hold_modifier;
    out_blob[7] = cfg->hold_keycode;
    out_blob[8] = (uint8_t)(cfg->long_press_ms & 0xFFU);
    out_blob[9] = (uint8_t)((cfg->long_press_ms >> 8) & 0xFFU);
    out_blob[10] = cfg->privacy_mode ? 1U : 0U;
    /* bytes 11..13 reserved (0) */
    uint16_t csum = blob_checksum(out_blob, 14U);
    out_blob[14] = (uint8_t)(csum & 0xFFU);
    out_blob[15] = (uint8_t)((csum >> 8) & 0xFFU);
    return true;
}

bool key_mate_config_decode(const uint8_t blob[KEY_MATE_CONFIG_BLOB_SIZE],
                            key_mate_config_t *out_cfg)
{
    if (blob == NULL || out_cfg == NULL) {
        return false;
    }
    if (blob[0] != KM_BLOB_MAGIC_0 || blob[1] != KM_BLOB_MAGIC_1 ||
        blob[2] != KM_BLOB_VERSION) {
        return false;
    }
    uint16_t expected = blob_checksum(blob, 14U);
    uint16_t actual = (uint16_t)blob[14] | ((uint16_t)blob[15] << 8);
    if (expected != actual) {
        return false;
    }

    key_mate_config_t parsed = {
        .tap_modifier = blob[4],
        .tap_keycode = blob[5],
        .hold_modifier = blob[6],
        .hold_keycode = blob[7],
        .long_press_ms = (uint16_t)((uint16_t)blob[8] | ((uint16_t)blob[9] << 8)),
        .auto_usb_on_boot = blob[3],
        .privacy_mode = blob[10],
    };
    if (!key_mate_config_validate(&parsed)) {
        return false;
    }
    *out_cfg = parsed;
    return true;
}

static bool tok_eq(const char *tok, size_t len, const char *lit)
{
    size_t lit_len = strlen(lit);
    if (len != lit_len) {
        return false;
    }
    for (size_t i = 0; i < len; ++i) {
        if ((char)tolower((unsigned char)tok[i]) != lit[i]) {
            return false;
        }
    }
    return true;
}

static bool parse_key_token(const char *tok, size_t len, uint8_t *out_key)
{
    if (len == 1U) {
        char c = (char)tolower((unsigned char)tok[0]);
        if (c >= 'a' && c <= 'z') {
            *out_key = (uint8_t)(0x04U + (uint8_t)(c - 'a'));
            return true;
        }
        if (c >= '1' && c <= '9') {
            *out_key = (uint8_t)(0x1EU + (uint8_t)(c - '1'));
            return true;
        }
        if (c == '0') {
            *out_key = 0x27U;
            return true;
        }
        return false;
    }

    if (tok_eq(tok, len, "none")) {
        *out_key = KEY_MATE_KEY_NONE;
        return true;
    }
    if (tok_eq(tok, len, "enter") || tok_eq(tok, len, "return")) {
        *out_key = KEY_MATE_KEY_ENTER;
        return true;
    }
    if (tok_eq(tok, len, "esc") || tok_eq(tok, len, "escape")) {
        *out_key = KEY_MATE_KEY_ESC;
        return true;
    }
    if (tok_eq(tok, len, "space")) {
        *out_key = KEY_MATE_KEY_SPACE;
        return true;
    }
    if (tok_eq(tok, len, "tab")) {
        *out_key = 0x2BU;
        return true;
    }
    if (tok_eq(tok, len, "backspace")) {
        *out_key = 0x2AU;
        return true;
    }

    /* Function keys F1..F24 */
    if ((tok[0] == 'f' || tok[0] == 'F') && len >= 2U && len <= 3U) {
        unsigned num = 0U;
        for (size_t i = 1; i < len; ++i) {
            if (tok[i] < '0' || tok[i] > '9') {
                return false;
            }
            num = num * 10U + (unsigned)(tok[i] - '0');
        }
        if (num >= 1U && num <= 12U) {
            *out_key = (uint8_t)(KEY_MATE_KEY_F1 + (num - 1U));
            return true;
        }
        if (num >= 13U && num <= 24U) {
            *out_key = (uint8_t)(KEY_MATE_KEY_F13 + (num - 13U));
            return true;
        }
    }

    return false;
}

bool key_mate_parse_hotkey(const char *expr,
                           bool allow_none,
                           uint8_t *out_modifier,
                           uint8_t *out_keycode)
{
    if (expr == NULL || expr[0] == '\0' || out_modifier == NULL || out_keycode == NULL) {
        return false;
    }

    uint8_t mod = 0U;
    uint8_t key = KEY_MATE_KEY_NONE;
    bool has_key = false;

    const char *p = expr;
    while (*p != '\0') {
        const char *plus = strchr(p, '+');
        size_t len = (plus != NULL) ? (size_t)(plus - p) : strlen(p);
        if (len == 0U) {
            return false;
        }

        if (tok_eq(p, len, "ctrl") || tok_eq(p, len, "lctrl")) {
            mod |= KEY_MATE_MOD_LCTRL;
        } else if (tok_eq(p, len, "rctrl")) {
            mod |= KEY_MATE_MOD_RCTRL;
        } else if (tok_eq(p, len, "shift") || tok_eq(p, len, "lshift")) {
            mod |= KEY_MATE_MOD_LSHIFT;
        } else if (tok_eq(p, len, "rshift")) {
            mod |= KEY_MATE_MOD_RSHIFT;
        } else if (tok_eq(p, len, "alt") || tok_eq(p, len, "opt") || tok_eq(p, len, "lalt")) {
            mod |= KEY_MATE_MOD_LALT;
        } else if (tok_eq(p, len, "ralt") || tok_eq(p, len, "ropt")) {
            mod |= KEY_MATE_MOD_RALT;
        } else if (tok_eq(p, len, "cmd") || tok_eq(p, len, "win") || tok_eq(p, len, "gui") || tok_eq(p, len, "lgui")) {
            mod |= KEY_MATE_MOD_LGUI;
        } else if (tok_eq(p, len, "rgui") || tok_eq(p, len, "rcmd")) {
            mod |= KEY_MATE_MOD_RGUI;
        } else {
            if (has_key) {
                return false;
            }
            if (!parse_key_token(p, len, &key)) {
                return false;
            }
            has_key = true;
        }

        if (plus == NULL) {
            break;
        }
        p = plus + 1;
        if (*p == '\0') {
            return false;
        }
    }

    if (!has_key) {
        return false;
    }
    if (key == KEY_MATE_KEY_NONE && mod != 0U) {
        return false;
    }
    if (!keycode_valid(key, allow_none)) {
        return false;
    }

    *out_modifier = mod;
    *out_keycode = key;
    return true;
}

static void append_part(char *buf, size_t buf_len, bool *first, const char *part)
{
    size_t used = strlen(buf);
    if (used + 1U >= buf_len) {
        return;
    }
    if (!*first) {
        buf[used++] = '+';
        buf[used] = '\0';
        if (used + 1U >= buf_len) {
            return;
        }
    }
    *first = false;
    (void)snprintf(buf + used, buf_len - used, "%s", part);
}

void key_mate_format_hotkey(uint8_t modifier,
                            uint8_t keycode,
                            char *buf,
                            size_t buf_len)
{
    if (buf == NULL || buf_len == 0U) {
        return;
    }
    buf[0] = '\0';

    if (keycode == KEY_MATE_KEY_NONE) {
        (void)snprintf(buf, buf_len, "None");
        return;
    }

    bool first = true;
    if ((modifier & (KEY_MATE_MOD_LCTRL | KEY_MATE_MOD_RCTRL)) != 0U) {
        append_part(buf, buf_len, &first, "Ctrl");
    }
    if ((modifier & (KEY_MATE_MOD_LSHIFT | KEY_MATE_MOD_RSHIFT)) != 0U) {
        append_part(buf, buf_len, &first, "Shift");
    }
    if ((modifier & (KEY_MATE_MOD_LALT | KEY_MATE_MOD_RALT)) != 0U) {
        append_part(buf, buf_len, &first, "Alt");
    }
    if ((modifier & (KEY_MATE_MOD_LGUI | KEY_MATE_MOD_RGUI)) != 0U) {
        append_part(buf, buf_len, &first, "Cmd");
    }

    char key_buf[16];
    const char *key_name = key_buf;
    if (keycode >= 0x04U && keycode <= 0x1DU) {
        key_buf[0] = (char)('A' + (keycode - 0x04U));
        key_buf[1] = '\0';
    } else if (keycode >= 0x1EU && keycode <= 0x26U) {
        key_buf[0] = (char)('1' + (keycode - 0x1EU));
        key_buf[1] = '\0';
    } else if (keycode == 0x27U) {
        key_name = "0";
    } else if (keycode == KEY_MATE_KEY_ENTER) {
        key_name = "Enter";
    } else if (keycode == KEY_MATE_KEY_ESC) {
        key_name = "Esc";
    } else if (keycode == 0x2AU) {
        key_name = "Bksp";
    } else if (keycode == 0x2BU) {
        key_name = "Tab";
    } else if (keycode == KEY_MATE_KEY_SPACE) {
        key_name = "Space";
    } else if (keycode >= KEY_MATE_KEY_F1 && keycode <= KEY_MATE_KEY_F12) {
        (void)snprintf(key_buf, sizeof(key_buf), "F%u", (unsigned)(1U + (keycode - KEY_MATE_KEY_F1)));
    } else if (keycode >= KEY_MATE_KEY_F13 && keycode <= KEY_MATE_KEY_F24) {
        (void)snprintf(key_buf, sizeof(key_buf), "F%u", (unsigned)(13U + (keycode - KEY_MATE_KEY_F13)));
    } else {
        (void)snprintf(key_buf, sizeof(key_buf), "0x%02X", (unsigned)keycode);
    }

    append_part(buf, buf_len, &first, key_name);
}
