/* SPDX-License-Identifier: Apache-2.0 */
#include "key_mate_kbd.h"
#include "key_mate_config.h"

#include <stdio.h>
#include <string.h>

static bool key_in_array(uint8_t key, const uint8_t arr[6])
{
    if (key == 0U) {
        return false;
    }
    for (int i = 0; i < 6; ++i) {
        if (arr[i] == key) {
            return true;
        }
    }
    return false;
}

static bool has_other_key_besides_caps(const uint8_t keys[6])
{
    for (int i = 0; i < 6; ++i) {
        if (keys[i] != 0U && keys[i] != KEY_MATE_KEY_CAPSLOCK) {
            return true;
        }
    }
    return false;
}

static void strip_capslock_key(const uint8_t in[8], uint8_t out[8])
{
    out[0] = in[0];
    out[1] = 0U;
    int dst = 2;
    for (int i = 2; i < 8; ++i) {
        if (in[i] != 0U && in[i] != KEY_MATE_KEY_CAPSLOCK) {
            out[dst++] = in[i];
        }
    }
    while (dst < 8) {
        out[dst++] = 0U;
    }
}

static bool is_typing_key(uint8_t kc)
{
    if (kc >= 0x04U && kc <= 0x27U) { /* A-Z, 1-9, 0 */
        return true;
    }
    if (kc == 0x2AU || kc == 0x2CU) { /* Backspace, Space */
        return true;
    }
    if (kc >= 0x2DU && kc <= 0x38U) { /* Punctuation - = [ ] \ ; ' ` , . / */
        return true;
    }
    return false;
}

static bool is_sensitive_key(uint8_t mod, uint8_t kc)
{
    /* Only mask plain typing or Shift-shifted characters; show Ctrl/Alt/Cmd shortcuts and Fn keys */
    uint8_t non_shift_mod = mod & (uint8_t)(~(KEY_MATE_MOD_LSHIFT | KEY_MATE_MOD_RSHIFT));
    if (non_shift_mod != 0U) {
        return false;
    }
    if (kc >= 0x04U && kc <= 0x28U) { /* A-Z, 0-9, Enter */
        return true;
    }
    if (kc == 0x2AU || kc == 0x2CU) { /* Backspace, Space */
        return true;
    }
    if (kc >= 0x2DU && kc <= 0x38U) { /* Punctuation */
        return true;
    }
    if (kc >= 0x54U && kc <= 0x63U) { /* Keypad */
        return true;
    }
    return false;
}

static void append_token(char *buf, size_t buf_len, bool *first, const char *tok)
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
    (void)snprintf(buf + used, buf_len - used, "%s", tok);
}

void key_mate_kbd_format_key(uint8_t modifier, uint8_t keycode, char *buf, size_t buf_len)
{
    if (buf == NULL || buf_len == 0U) {
        return;
    }
    buf[0] = '\0';

    bool first = true;
    if ((modifier & (KEY_MATE_MOD_LCTRL | KEY_MATE_MOD_RCTRL)) != 0U) {
        append_token(buf, buf_len, &first, "Ctrl");
    }
    if ((modifier & (KEY_MATE_MOD_LSHIFT | KEY_MATE_MOD_RSHIFT)) != 0U) {
        append_token(buf, buf_len, &first, "Shift");
    }
    if ((modifier & (KEY_MATE_MOD_LALT | KEY_MATE_MOD_RALT)) != 0U) {
        append_token(buf, buf_len, &first, "Alt");
    }
    if ((modifier & (KEY_MATE_MOD_LGUI | KEY_MATE_MOD_RGUI)) != 0U) {
        append_token(buf, buf_len, &first, "Cmd");
    }

    if (keycode == 0U) {
        if (first) {
            (void)snprintf(buf, buf_len, "-");
        }
        return;
    }

    char tmp[16];
    const char *name = tmp;

    if (keycode >= 0x04U && keycode <= 0x1DU) {
        tmp[0] = (char)('A' + (keycode - 0x04U));
        tmp[1] = '\0';
    } else if (keycode >= 0x1EU && keycode <= 0x26U) {
        tmp[0] = (char)('1' + (keycode - 0x1EU));
        tmp[1] = '\0';
    } else if (keycode >= 0x3AU && keycode <= 0x45U) {
        (void)snprintf(tmp, sizeof(tmp), "F%u", (unsigned)(1U + (keycode - 0x3AU)));
    } else if (keycode >= 0x68U && keycode <= 0x73U) {
        (void)snprintf(tmp, sizeof(tmp), "F%u", (unsigned)(13U + (keycode - 0x68U)));
    } else {
        switch (keycode) {
            case 0x27U: name = "0"; break;
            case 0x28U: name = "Enter"; break;
            case 0x29U: name = "Esc"; break;
            case 0x2AU: name = "Bksp"; break;
            case 0x2BU: name = "Tab"; break;
            case 0x2CU: name = "Space"; break;
            case 0x2DU: name = "-"; break;
            case 0x2EU: name = "="; break;
            case 0x2FU: name = "["; break;
            case 0x30U: name = "]"; break;
            case 0x31U: name = "\\"; break;
            case 0x33U: name = ";"; break;
            case 0x34U: name = "'"; break;
            case 0x35U: name = "`"; break;
            case 0x36U: name = ","; break;
            case 0x37U: name = "."; break;
            case 0x38U: name = "/"; break;
            case 0x39U: name = "Caps"; break;
            case 0x46U: name = "PrtSc"; break;
            case 0x47U: name = "ScrLk"; break;
            case 0x48U: name = "Pause"; break;
            case 0x49U: name = "Ins"; break;
            case 0x4AU: name = "Home"; break;
            case 0x4BU: name = "PgUp"; break;
            case 0x4CU: name = "Del"; break;
            case 0x4DU: name = "End"; break;
            case 0x4EU: name = "PgDn"; break;
            case 0x4FU: name = "Right"; break;
            case 0x50U: name = "Left"; break;
            case 0x51U: name = "Down"; break;
            case 0x52U: name = "Up"; break;
            default:
                (void)snprintf(tmp, sizeof(tmp), "K%02X", (unsigned)keycode);
                break;
        }
    }

    append_token(buf, buf_len, &first, name);
}

static void format_consumer_label(uint16_t usage, char *buf, size_t buf_len)
{
    const char *name = NULL;
    switch (usage) {
        case 0x00E9U: name = "Vol+"; break;
        case 0x00EAU: name = "Vol-"; break;
        case 0x00E2U: name = "Mute"; break;
        case 0x00CDU: name = "Play"; break;
        case 0x00B5U: name = "Next"; break;
        case 0x00B6U: name = "Prev"; break;
        case 0x00B7U: name = "Stop"; break;
        case 0x006FU: name = "Bri+"; break;
        case 0x0070U: name = "Bri-"; break;
        case 0x0221U: name = "Search"; break;
        case 0x0223U: name = "Home"; break;
        default: break;
    }
    if (name != NULL) {
        (void)snprintf(buf, buf_len, "%s", name);
    } else {
        (void)snprintf(buf, buf_len, "Med 0x%02X", (unsigned)usage);
    }
}

static uint16_t recalc_wpm(key_mate_kbd_t *ctx, uint32_t now_ms)
{
    uint16_t active = 0U;
    for (uint16_t i = 0U; i < ctx->ts_count; ++i) {
        uint16_t idx = (uint16_t)((ctx->ts_head + KEY_MATE_KBD_WPM_CAP - 1U - i) % KEY_MATE_KBD_WPM_CAP);
        uint32_t age = now_ms - ctx->ts_ring[idx];
        if (age <= KEY_MATE_KBD_WPM_WIN_MS) {
            active++;
        } else {
            break;
        }
    }
    /* 10 s sliding window, 5 chars per word -> WPM = active * 60 / (10 * 5) = active * 6 / 5 */
    return (uint16_t)((active * 6U + 2U) / 5U);
}

static void record_wpm_keystroke(key_mate_kbd_t *ctx, uint32_t now_ms)
{
    ctx->ts_ring[ctx->ts_head] = now_ms;
    ctx->ts_head = (uint16_t)((ctx->ts_head + 1U) % KEY_MATE_KBD_WPM_CAP);
    if (ctx->ts_count < KEY_MATE_KBD_WPM_CAP) {
        ctx->ts_count++;
    }
}

static bool update_label(key_mate_kbd_t *ctx, const char *label)
{
    if (strcmp(ctx->live_label, label) != 0) {
        (void)snprintf(ctx->live_label, sizeof(ctx->live_label), "%s", label);
        return true;
    }
    return false;
}

static void push_trail_token(key_mate_kbd_t *ctx, const char *tok)
{
    if (tok == NULL || tok[0] == '\0') {
        return;
    }
    if (ctx->trail_count >= KEY_MATE_KBD_TRAIL_MAX) {
        for (uint8_t i = 0; i + 1U < KEY_MATE_KBD_TRAIL_MAX; ++i) {
            memcpy(ctx->trail_items[i], ctx->trail_items[i + 1U], sizeof(ctx->trail_items[i]));
        }
        ctx->trail_count = KEY_MATE_KBD_TRAIL_MAX - 1U;
    }
    (void)snprintf(ctx->trail_items[ctx->trail_count], sizeof(ctx->trail_items[0]), "%s", tok);
    ctx->trail_count++;
}

static void format_mod_only(uint8_t modifier, char *buf, size_t buf_len)
{
    buf[0] = '\0';
    bool first = true;
    if ((modifier & (KEY_MATE_MOD_LCTRL | KEY_MATE_MOD_RCTRL)) != 0U) {
        append_token(buf, buf_len, &first, "Ctrl");
    }
    if ((modifier & (KEY_MATE_MOD_LSHIFT | KEY_MATE_MOD_RSHIFT)) != 0U) {
        append_token(buf, buf_len, &first, "Shift");
    }
    if ((modifier & (KEY_MATE_MOD_LALT | KEY_MATE_MOD_RALT)) != 0U) {
        append_token(buf, buf_len, &first, "Alt");
    }
    if ((modifier & (KEY_MATE_MOD_LGUI | KEY_MATE_MOD_RGUI)) != 0U) {
        append_token(buf, buf_len, &first, "Cmd");
    }
}

static uint8_t classify_key_accent(uint8_t mod, uint8_t kc)
{
    uint8_t non_shift = mod & (uint8_t)(~(KEY_MATE_MOD_LSHIFT | KEY_MATE_MOD_RSHIFT));
    if (non_shift != 0U) {
        return (uint8_t)KM_KEY_ACCENT_COMBO;
    }
    if ((kc >= 0x28U && kc <= 0x2CU) || (kc >= 0x39U && kc <= 0x52U) || (kc >= 0x68U && kc <= 0x73U)) {
        return (uint8_t)KM_KEY_ACCENT_FUNC;
    }
    return (uint8_t)KM_KEY_ACCENT_NORMAL;
}

static void set_live_parts(key_mate_kbd_t *ctx, const char *mod_s, const char *main_s,
                           uint8_t accent, const char *trail_tok)
{
    (void)snprintf(ctx->live_mod_label, sizeof(ctx->live_mod_label), "%s", mod_s ? mod_s : "");
    (void)snprintf(ctx->live_main_label, sizeof(ctx->live_main_label), "%s", main_s ? main_s : "");
    ctx->live_accent = accent;
    if (trail_tok != NULL && trail_tok[0] != '\0') {
        push_trail_token(ctx, trail_tok);
    }
}

void key_mate_kbd_init(key_mate_kbd_t *ctx, uint32_t caps_hold_ms, bool privacy_mode)
{
    if (ctx == NULL) {
        return;
    }
    memset(ctx, 0, sizeof(*ctx));
    ctx->caps_hold_ms = (caps_hold_ms > 0U) ? caps_hold_ms : KEY_MATE_KBD_CAPS_HOLD_MS;
    ctx->privacy_mode = privacy_mode;
}

void key_mate_kbd_set_privacy(key_mate_kbd_t *ctx, bool privacy_mode)
{
    if (ctx == NULL) {
        return;
    }
    ctx->privacy_mode = privacy_mode;
    if (privacy_mode) {
        ctx->trail_count = 0U;
        if (ctx->live_label[0] != '\0') {
            (void)snprintf(ctx->live_label, sizeof(ctx->live_label), "***");
            set_live_parts(ctx, "", "***", (uint8_t)KM_KEY_ACCENT_NORMAL, NULL);
        }
    }
}

static void handle_keyboard_report(key_mate_kbd_t *ctx,
                                   const uint8_t raw[8],
                                   uint32_t now_ms,
                                   key_mate_kbd_action_t *out)
{
    uint8_t mod = raw[0];
    const uint8_t *keys = &raw[2];
    bool caps_present = key_in_array(KEY_MATE_KEY_CAPSLOCK, keys);
    bool other_present = has_other_key_besides_caps(keys);

    uint8_t eff_report[8];
    memcpy(eff_report, raw, 8);
    bool suppress_report = false;

    /* CapsLock Tap-Hold Gesture State Machine */
    switch (ctx->caps_state) {
        case KM_CAPS_IDLE:
            if (caps_present && !other_present && mod == 0U) {
                ctx->caps_state = KM_CAPS_PENDING;
                ctx->caps_down_ms = now_ms;
                suppress_report = true;
            } else if (caps_present) {
                ctx->caps_state = KM_CAPS_PASSTHROUGH;
            }
            break;

        case KM_CAPS_PENDING:
            if (!caps_present) {
                /* Released before threshold -> emit normal short CapsLock tap */
                ctx->caps_state = KM_CAPS_IDLE;
                if ((now_ms - ctx->caps_down_ms) < ctx->caps_hold_ms) {
                    out->caps_short_tap = true;
                    out->ui_changed |= update_label(ctx, "Caps");
                    set_live_parts(ctx, "", "Caps", (uint8_t)KM_KEY_ACCENT_FUNC, "CAP");
                    ctx->last_key_ms = now_ms;
                }
            } else if (other_present || mod != 0U) {
                /* User combined CapsLock with another key -> forward everything */
                ctx->caps_state = KM_CAPS_PASSTHROUGH;
            } else {
                suppress_report = true;
            }
            break;

        case KM_CAPS_HELD_PTT:
            if (!caps_present) {
                ctx->caps_state = KM_CAPS_IDLE;
            } else {
                strip_capslock_key(raw, eff_report);
            }
            break;

        case KM_CAPS_PASSTHROUGH:
            if (!caps_present) {
                ctx->caps_state = KM_CAPS_IDLE;
            }
            break;

        default:
            ctx->caps_state = KM_CAPS_IDLE;
            break;
    }

    /* Detect newly pressed keys for WPM and live keycap UI */
    uint8_t new_key = 0U;
    for (int i = 0; i < 6; ++i) {
        uint8_t k = keys[i];
        if (k != 0U && !key_in_array(k, &ctx->last_in_report[2])) {
            /* Do not display raw CapsLock while pending hold detection */
            if (k == KEY_MATE_KEY_CAPSLOCK && ctx->caps_state == KM_CAPS_PENDING) {
                continue;
            }
            new_key = k;
            ctx->total_key_downs++;
            ctx->last_key_ms = now_ms;
            if (is_typing_key(k) &&
                (mod & (uint8_t)(~(KEY_MATE_MOD_LSHIFT | KEY_MATE_MOD_RSHIFT))) == 0U) {
                record_wpm_keystroke(ctx, now_ms);
            }
        }
    }

    /* Track physical key-down state for tactile 3D keycap depression */
    bool any_down = false;
    for (int i = 0; i < 6; ++i) {
        if (keys[i] != 0U) {
            if (keys[i] == KEY_MATE_KEY_CAPSLOCK && ctx->caps_state == KM_CAPS_PENDING) {
                continue;
            }
            any_down = true;
            break;
        }
    }
    if (any_down != ctx->key_is_down) {
        ctx->key_is_down = any_down;
        out->ui_changed = true;
    }

    if (new_key != 0U) {
        char lbl[KEY_MATE_KBD_LABEL_LEN];
        if (ctx->privacy_mode && is_sensitive_key(mod, new_key)) {
            (void)snprintf(lbl, sizeof(lbl), "***");
            set_live_parts(ctx, "", "***", (uint8_t)KM_KEY_ACCENT_NORMAL, "*");
        } else {
            char mod_s[16];
            char main_s[16];
            key_mate_kbd_format_key(mod, new_key, lbl, sizeof(lbl));
            format_mod_only(mod, mod_s, sizeof(mod_s));
            key_mate_kbd_format_key(0U, new_key, main_s, sizeof(main_s));
            char trail_tok[6];
            if (strcmp(main_s, "Space") == 0) {
                (void)snprintf(trail_tok, sizeof(trail_tok), "SPC");
            } else if (strcmp(main_s, "Enter") == 0) {
                (void)snprintf(trail_tok, sizeof(trail_tok), "ENT");
            } else if (strcmp(main_s, "Bksp") == 0) {
                (void)snprintf(trail_tok, sizeof(trail_tok), "DEL");
            } else {
                (void)snprintf(trail_tok, sizeof(trail_tok), "%.4s", main_s);
            }
            set_live_parts(ctx, mod_s, main_s, classify_key_accent(mod, new_key), trail_tok);
        }
        out->ui_changed |= update_label(ctx, lbl);
    }

    uint16_t next_wpm = recalc_wpm(ctx, now_ms);
    if (next_wpm != ctx->wpm) {
        ctx->wpm = next_wpm;
        out->ui_changed = true;
    }

    memcpy(ctx->last_in_report, raw, 8);

    if (!suppress_report) {
        if (memcmp(eff_report, ctx->last_out_report, 8) != 0) {
            memcpy(ctx->last_out_report, eff_report, 8);
            memcpy(out->kbd_report, eff_report, 8);
            out->send_kbd = true;
        }
    }
}

void key_mate_kbd_process_report(key_mate_kbd_t *ctx,
                                 const uint8_t *payload,
                                 size_t payload_len,
                                 uint32_t now_ms,
                                 key_mate_kbd_action_t *out)
{
    if (out != NULL) {
        memset(out, 0, sizeof(*out));
    }
    if (ctx == NULL || payload == NULL || payload_len == 0U || out == NULL) {
        return;
    }

    /* Case 1: Standard BT HID Keyboard with Report ID = 0x01 (Keychron K8 sends 10 bytes:
     * [0x01, mod, 0x00, k0, k1, k2, k3, k4, k5, 0x00]) */
    if (payload[0] == 0x01U && payload_len >= 9U) {
        uint8_t raw[8];
        memcpy(raw, &payload[1], 8);
        raw[1] = 0U;
        handle_keyboard_report(ctx, raw, now_ms, out);
        return;
    }

    /* Case 2: Raw 8-byte Boot Keyboard report without Report ID */
    if (payload_len == 8U && payload[1] == 0x00U) {
        handle_keyboard_report(ctx, payload, now_ms, out);
        return;
    }

    /* Case 3: Consumer Control report (Report ID 0x02 or 0x03, 16-bit LE usage) */
    if ((payload[0] == 0x02U || payload[0] == 0x03U) && payload_len >= 2U && payload_len <= 5U) {
        uint16_t usage = (uint16_t)payload[1];
        if (payload_len >= 3U) {
            usage |= (uint16_t)((uint16_t)payload[2] << 8);
        }
        if (usage != ctx->last_consumer) {
            ctx->last_consumer = usage;
            out->send_consumer = true;
            out->consumer_usage = usage;
            if (usage != 0U) {
                char lbl[KEY_MATE_KBD_LABEL_LEN];
                format_consumer_label(usage, lbl, sizeof(lbl));
                out->ui_changed |= update_label(ctx, lbl);
                set_live_parts(ctx, "Media", lbl, (uint8_t)KM_KEY_ACCENT_MEDIA, lbl);
                ctx->key_is_down = true;
                ctx->last_key_ms = now_ms;
            } else {
                ctx->key_is_down = false;
                out->ui_changed = true;
            }
        }
        return;
    }
}

void key_mate_kbd_tick(key_mate_kbd_t *ctx,
                       uint32_t now_ms,
                       key_mate_kbd_action_t *out)
{
    if (out != NULL) {
        memset(out, 0, sizeof(*out));
    }
    if (ctx == NULL || out == NULL) {
        return;
    }

    if (ctx->caps_state == KM_CAPS_PENDING &&
        (now_ms - ctx->caps_down_ms) >= ctx->caps_hold_ms) {
        ctx->caps_state = KM_CAPS_HELD_PTT;
        ctx->caps_ptt_count++;
        ctx->last_key_ms = now_ms;
        out->ptt_trigger = true;
        out->ui_changed |= update_label(ctx, "Caps PTT");
        set_live_parts(ctx, "Caps", "PTT", (uint8_t)KM_KEY_ACCENT_PTT, "PTT");
        ctx->key_is_down = true;
    }

    uint16_t next_wpm = recalc_wpm(ctx, now_ms);
    if (next_wpm != ctx->wpm) {
        ctx->wpm = next_wpm;
        out->ui_changed = true;
    }
}

void key_mate_kbd_reset(key_mate_kbd_t *ctx, key_mate_kbd_action_t *out)
{
    if (out != NULL) {
        memset(out, 0, sizeof(*out));
    }
    if (ctx == NULL) {
        return;
    }

    bool had_kbd = false;
    for (int i = 0; i < 8; ++i) {
        if (ctx->last_out_report[i] != 0U) {
            had_kbd = true;
            break;
        }
    }
    bool had_cons = (ctx->last_consumer != 0U);

    ctx->caps_state = KM_CAPS_IDLE;
    memset(ctx->last_in_report, 0, sizeof(ctx->last_in_report));
    memset(ctx->last_out_report, 0, sizeof(ctx->last_out_report));
    ctx->last_consumer = 0U;
    ctx->wpm = 0U;
    ctx->ts_count = 0U;
    ctx->ts_head = 0U;
    ctx->key_is_down = false;
    ctx->live_accent = (uint8_t)KM_KEY_ACCENT_NORMAL;
    ctx->live_label[0] = '\0';
    ctx->live_mod_label[0] = '\0';
    ctx->live_main_label[0] = '\0';
    ctx->trail_count = 0U;

    if (out != NULL) {
        if (had_kbd) {
            out->send_kbd = true;
            memset(out->kbd_report, 0, sizeof(out->kbd_report));
        }
        if (had_cons) {
            out->send_consumer = true;
            out->consumer_usage = 0U;
        }
        out->ui_changed = true;
    }
}

uint16_t key_mate_kbd_get_wpm(const key_mate_kbd_t *ctx)
{
    return (ctx != NULL) ? ctx->wpm : 0U;
}

const char *key_mate_kbd_get_label(const key_mate_kbd_t *ctx)
{
    return (ctx != NULL) ? ctx->live_label : "";
}

void key_mate_kbd_get_trail(const key_mate_kbd_t *ctx, char *buf, size_t buf_len)
{
    if (buf == NULL || buf_len == 0U) {
        return;
    }
    buf[0] = '\0';
    if (ctx == NULL || ctx->trail_count == 0U) {
        return;
    }
    size_t pos = 0U;
    for (uint8_t i = 0; i < ctx->trail_count; ++i) {
        int n = snprintf(buf + pos, buf_len - pos, "%s%s", (i > 0U) ? " " : "", ctx->trail_items[i]);
        if (n <= 0 || (size_t)n >= buf_len - pos) {
            break;
        }
        pos += (size_t)n;
    }
}
