/* SPDX-License-Identifier: Apache-2.0 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "key_mate_audio_sync.h"
#include "key_mate_config.h"
#include "key_mate_kbd.h"
#include "usb_ls_decoder.h"

#define CHECK(cond)                                                              \
    do {                                                                         \
        if (!(cond)) {                                                           \
            fprintf(stderr, "FAIL: %s:%d: %s\n", __FILE__, __LINE__, #cond);     \
            return 1;                                                            \
        }                                                                        \
    } while (0)

static int test_config_and_hotkey_parser(void)
{
    key_mate_config_t cfg;
    key_mate_config_default(&cfg);
    CHECK(key_mate_config_validate(&cfg));
    CHECK(cfg.tap_modifier == KEY_MATE_MOD_LGUI);
    CHECK(cfg.tap_keycode == KEY_MATE_KEY_SPACE);
    CHECK(cfg.hold_modifier == 0U);
    CHECK(cfg.hold_keycode == KEY_MATE_KEY_ENTER);
    CHECK(cfg.long_press_ms == 600U);
    CHECK(cfg.auto_usb_on_boot == 1U);

    cfg.long_press_ms = 100U;
    CHECK(!key_mate_config_validate(&cfg));
    cfg.long_press_ms = 600U;
    cfg.tap_keycode = KEY_MATE_KEY_NONE;
    CHECK(!key_mate_config_validate(&cfg));
    cfg.tap_keycode = KEY_MATE_KEY_F19;
    cfg.hold_keycode = KEY_MATE_KEY_NONE;
    CHECK(key_mate_config_validate(&cfg));

    uint8_t mod = 0U, key = 0U;
    CHECK(key_mate_parse_hotkey("ctrl+f12", false, &mod, &key));
    CHECK(mod == KEY_MATE_MOD_LCTRL && key == KEY_MATE_KEY_F12);

    CHECK(key_mate_parse_hotkey("Cmd+Shift+Space", false, &mod, &key));
    CHECK(mod == (KEY_MATE_MOD_LGUI | KEY_MATE_MOD_LSHIFT) && key == KEY_MATE_KEY_SPACE);

    CHECK(key_mate_parse_hotkey("F19", false, &mod, &key));
    CHECK(mod == 0U && key == KEY_MATE_KEY_F19);

    CHECK(key_mate_parse_hotkey("enter", false, &mod, &key));
    CHECK(mod == 0U && key == KEY_MATE_KEY_ENTER);

    CHECK(key_mate_parse_hotkey("none", true, &mod, &key));
    CHECK(mod == 0U && key == KEY_MATE_KEY_NONE);

    CHECK(!key_mate_parse_hotkey("none", false, &mod, &key));
    CHECK(!key_mate_parse_hotkey("ctrl+none", true, &mod, &key));
    CHECK(!key_mate_parse_hotkey("ctrl+", false, &mod, &key));
    CHECK(!key_mate_parse_hotkey("f25", false, &mod, &key));
    CHECK(!key_mate_parse_hotkey("ctrl+a+b", false, &mod, &key));

    /* Blob encode/decode round-trip & corruption check */
    key_mate_config_default(&cfg);
    cfg.tap_modifier = KEY_MATE_MOD_LGUI | KEY_MATE_MOD_LSHIFT;
    cfg.tap_keycode = KEY_MATE_KEY_F19;
    cfg.hold_modifier = 0U;
    cfg.hold_keycode = KEY_MATE_KEY_ENTER;
    cfg.long_press_ms = 800U;
    cfg.auto_usb_on_boot = 1U;
    cfg.privacy_mode = 1U;

    uint8_t blob[KEY_MATE_CONFIG_BLOB_SIZE];
    CHECK(key_mate_config_encode(&cfg, blob));
    key_mate_config_t decoded;
    memset(&decoded, 0, sizeof(decoded));
    CHECK(key_mate_config_decode(blob, &decoded));
    CHECK(decoded.tap_modifier == cfg.tap_modifier);
    CHECK(decoded.tap_keycode == cfg.tap_keycode);
    CHECK(decoded.hold_modifier == cfg.hold_modifier);
    CHECK(decoded.hold_keycode == cfg.hold_keycode);
    CHECK(decoded.long_press_ms == cfg.long_press_ms);
    CHECK(decoded.auto_usb_on_boot == cfg.auto_usb_on_boot);
    CHECK(decoded.privacy_mode == cfg.privacy_mode);

    blob[5] ^= 0xFFU; /* Corrupt payload -> checksum must reject */
    CHECK(!key_mate_config_decode(blob, &decoded));

    char fmt[24];
    key_mate_format_hotkey(KEY_MATE_MOD_LCTRL, KEY_MATE_KEY_F12, fmt, sizeof(fmt));
    CHECK(strcmp(fmt, "Ctrl+F12") == 0);
    key_mate_format_hotkey(0U, KEY_MATE_KEY_ENTER, fmt, sizeof(fmt));
    CHECK(strcmp(fmt, "Enter") == 0);
    key_mate_format_hotkey(KEY_MATE_MOD_LGUI | KEY_MATE_MOD_LSHIFT, KEY_MATE_KEY_F19, fmt, sizeof(fmt));
    CHECK(strcmp(fmt, "Shift+Cmd+F19") == 0);
    key_mate_format_hotkey(0U, KEY_MATE_KEY_NONE, fmt, sizeof(fmt));
    CHECK(strcmp(fmt, "None") == 0);
    return 0;
}

static int test_async_clock_drift(int drift_ppm)
{
    key_mate_audio_sync_t sync;
    key_mate_audio_sync_init(&sync);

    int16_t burst[320];
    int16_t out[KEY_MATE_MAX_PKT_SAMPLES];
    int16_t seq_in = 1;
    int16_t seq_expect = 1;
    int64_t frac_accum = 0;

    /* Prime with 2 bursts (40 ms = 640 samples) before steady-state 30 s simulation. */
    for (int b = 0; b < 2; ++b) {
        for (size_t i = 0; i < 320U; ++i) {
            burst[i] = seq_in++;
        }
        CHECK(key_mate_audio_sync_push(&sync, burst, 320U) == 320U);
    }

    /* Simulate 60,000 ms (60 seconds): 1 ms USB SOF vs 20 ms drifted mic bursts.
     * At +/-200 ppm over 60 s, cumulative drift is +/-192 samples, exceeding the deadband
     * and exercising 15/17-sample Async ISO IN rate adaptation with zero over/underruns. */
    for (int ms = 0; ms < 60000; ++ms) {
        /* Producer pushes a 20 ms frame (with drift_ppm applied via fractional accumulator). */
        if (ms > 0 && (ms % 20) == 0) {
            frac_accum += (int64_t)320 * (1000000LL + (int64_t)drift_ppm);
            size_t produce = (size_t)(frac_accum / 1000000LL);
            frac_accum %= 1000000LL;
            while (produce > 0U) {
                size_t chunk = (produce > 320U) ? 320U : produce;
                for (size_t i = 0; i < chunk; ++i) {
                    burst[i] = seq_in++;
                }
                CHECK(key_mate_audio_sync_push(&sync, burst, chunk) == chunk);
                produce -= chunk;
            }
        }

        uint32_t nbytes = key_mate_audio_sync_pop_iso_packet(&sync, out, false);
        CHECK(nbytes == 30U || nbytes == 32U || nbytes == 34U);
        CHECK(nbytes <= KEY_MATE_UAC_ISO_EP_MPS);

        /* Verify exact sample continuity (no dropped or duplicated samples!). */
        uint32_t nsamp = nbytes / (uint32_t)sizeof(int16_t);
        for (uint32_t i = 0; i < nsamp; ++i) {
            CHECK(out[i] == seq_expect++);
        }
    }

    key_mate_audio_stats_t st;
    key_mate_audio_sync_get_stats(&sync, &st);
    CHECK(st.frames_tx == 60000U);
    CHECK(st.overruns == 0U);
    CHECK(st.underruns == 0U);
    if (drift_ppm > 0) {
        CHECK(st.frames_17 > 0U);
    } else if (drift_ppm < 0) {
        CHECK(st.frames_15 > 0U);
    } else {
        CHECK(st.frames_15 == 0U && st.frames_17 == 0U);
    }
    return 0;
}

static int test_mute_and_test_tone(void)
{
    key_mate_audio_sync_t sync;
    key_mate_audio_sync_init(&sync);

    int16_t in[320];
    int16_t out[KEY_MATE_MAX_PKT_SAMPLES];
    for (size_t i = 0; i < 320U; ++i) {
        in[i] = 1234;
    }

    /* Before priming, pop returns 32 bytes of silence without incrementing underrun. */
    CHECK(key_mate_audio_sync_pop_iso_packet(&sync, out, false) == 32U);
    for (size_t i = 0; i < 16U; ++i) {
        CHECK(out[i] == 0);
    }
    key_mate_audio_stats_t st;
    key_mate_audio_sync_get_stats(&sync, &st);
    CHECK(st.underruns == 0U);

    /* Prime and drain in muted state: outputs silence while draining ring buffer. */
    CHECK(key_mate_audio_sync_push(&sync, in, 320U) == 320U);
    CHECK(key_mate_audio_sync_push(&sync, in, 320U) == 320U);
    uint32_t before = key_mate_audio_sync_level(&sync);
    CHECK(before == 640U);

    uint32_t nbytes = key_mate_audio_sync_pop_iso_packet(&sync, out, true);
    CHECK(nbytes == 32U);
    for (size_t i = 0; i < 16U; ++i) {
        CHECK(out[i] == 0);
    }
    CHECK(key_mate_audio_sync_level(&sync) == before - 16U);

    CHECK(key_mate_audio_sync_pop_iso_packet(&sync, out, true) == 32U);
    CHECK(key_mate_audio_sync_level(&sync) == before - 32U);

    /* Consumer-safe flush drops stale backlog and re-arms priming without touching write_idx. */
    key_mate_audio_sync_flush_consumer(&sync);
    CHECK(key_mate_audio_sync_level(&sync) == 0U);
    CHECK(key_mate_audio_sync_pop_iso_packet(&sync, out, false) == 32U);
    for (size_t i = 0; i < 16U; ++i) {
        CHECK(out[i] == 0);
    }

    /* Phase-continuous 800 Hz test tone (period = 20 samples -> 5 packets = 80 samples = 4 cycles). */
    key_mate_audio_sync_reset(&sync);
    int16_t first_pkt[16];
    int16_t sixth_pkt[16];
    CHECK(key_mate_audio_sync_fill_test_tone(&sync, first_pkt, false) == 32U);
    for (int k = 0; k < 4; ++k) {
        CHECK(key_mate_audio_sync_fill_test_tone(&sync, out, false) == 32U);
    }
    CHECK(key_mate_audio_sync_fill_test_tone(&sync, sixth_pkt, false) == 32U);
    CHECK(memcmp(first_pkt, sixth_pkt, sizeof(first_pkt)) == 0);
    CHECK(first_pkt[0] == 0 && first_pkt[5] == 6000);

    CHECK(key_mate_audio_sync_fill_test_tone(&sync, out, true) == 32U);
    for (size_t i = 0; i < 16U; ++i) {
        CHECK(out[i] == 0);
    }
    return 0;
}

static int test_kbd_parser_and_gestures(void)
{
    key_mate_kbd_t kbd;
    key_mate_kbd_action_t act;
    key_mate_kbd_init(&kbd, 250U, false);

    /* 1. Real Keychron K8 10-byte report (after 0xA1 stripped): B + N + M (05 11 10) */
    const uint8_t k8_bnm[10] = {0x01, 0x00, 0x00, 0x05, 0x11, 0x10, 0x00, 0x00, 0x00, 0x00};
    key_mate_kbd_process_report(&kbd, k8_bnm, sizeof(k8_bnm), 1000U, &act);
    CHECK(act.send_kbd);
    CHECK(!act.caps_short_tap && !act.ptt_trigger);
    CHECK(act.kbd_report[0] == 0x00U && act.kbd_report[2] == 0x05U &&
          act.kbd_report[3] == 0x11U && act.kbd_report[4] == 0x10U);
    CHECK(strcmp(key_mate_kbd_get_label(&kbd), "M") == 0);
    CHECK(key_mate_kbd_get_wpm(&kbd) > 0U);

    /* Release all */
    const uint8_t k8_rel[10] = {0x01, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00};
    key_mate_kbd_process_report(&kbd, k8_rel, sizeof(k8_rel), 1050U, &act);
    CHECK(act.send_kbd);
    CHECK(act.kbd_report[2] == 0x00U);

    /* 2. Short-press CapsLock (100 ms < 250 ms) -> suppressed on press, emits caps_short_tap on release */
    const uint8_t k8_caps[10] = {0x01, 0x00, 0x00, KEY_MATE_KEY_CAPSLOCK, 0, 0, 0, 0, 0, 0};
    key_mate_kbd_process_report(&kbd, k8_caps, sizeof(k8_caps), 2000U, &act);
    CHECK(!act.send_kbd);
    CHECK(!act.caps_short_tap && !act.ptt_trigger);
    key_mate_kbd_tick(&kbd, 2080U, &act);
    CHECK(!act.ptt_trigger);
    key_mate_kbd_process_report(&kbd, k8_rel, sizeof(k8_rel), 2100U, &act);
    CHECK(act.caps_short_tap);
    CHECK(!act.ptt_trigger);

    /* 3. Long-press CapsLock (>= 250 ms) -> emits ptt_trigger, never forwards 0x39 to PC */
    key_mate_kbd_process_report(&kbd, k8_caps, sizeof(k8_caps), 3000U, &act);
    CHECK(!act.send_kbd);
    key_mate_kbd_tick(&kbd, 3260U, &act);
    CHECK(act.ptt_trigger);
    CHECK(strcmp(key_mate_kbd_get_label(&kbd), "Caps PTT") == 0);
    key_mate_kbd_process_report(&kbd, k8_rel, sizeof(k8_rel), 3500U, &act);
    CHECK(!act.caps_short_tap);
    CHECK(!act.ptt_trigger);

    /* 4. Privacy mode: masks plain/Shift typing, still shows Cmd+C / F12 */
    key_mate_kbd_set_privacy(&kbd, true);
    const uint8_t k8_a[10] = {0x01, 0x00, 0x00, 0x04, 0, 0, 0, 0, 0, 0};
    key_mate_kbd_process_report(&kbd, k8_a, sizeof(k8_a), 4000U, &act);
    CHECK(act.send_kbd);
    CHECK(strcmp(key_mate_kbd_get_label(&kbd), "***") == 0);
    key_mate_kbd_process_report(&kbd, k8_rel, sizeof(k8_rel), 4050U, &act);

    const uint8_t k8_cmd_c[10] = {0x01, KEY_MATE_MOD_LGUI, 0x00, 0x06, 0, 0, 0, 0, 0, 0};
    key_mate_kbd_process_report(&kbd, k8_cmd_c, sizeof(k8_cmd_c), 4100U, &act);
    CHECK(strcmp(key_mate_kbd_get_label(&kbd), "Cmd+C") == 0);

    /* 5. Consumer Control (Volume Up = 0x00E9) + release */
    const uint8_t cons_volup[3] = {0x02, 0xE9, 0x00};
    key_mate_kbd_process_report(&kbd, cons_volup, sizeof(cons_volup), 4200U, &act);
    CHECK(act.send_consumer && act.consumer_usage == 0x00E9U);
    CHECK(strcmp(key_mate_kbd_get_label(&kbd), "Vol+") == 0);

    /* 6. Disconnect reset releases both stuck keyboard and consumer keys */
    key_mate_kbd_reset(&kbd, &act);
    CHECK(act.send_kbd);
    CHECK(act.kbd_report[0] == 0U && act.kbd_report[2] == 0U);
    CHECK(act.send_consumer && act.consumer_usage == 0U);
    CHECK(key_mate_kbd_get_wpm(&kbd) == 0U);

    /* 7. WPM decays back to 0 after >10s idle */
    key_mate_kbd_set_privacy(&kbd, false);
    for (uint32_t i = 0; i < 25U; ++i) {
        key_mate_kbd_process_report(&kbd, k8_a, sizeof(k8_a), 10000U + i * 200U, &act);
        key_mate_kbd_process_report(&kbd, k8_rel, sizeof(k8_rel), 10050U + i * 200U, &act);
    }
    CHECK(key_mate_kbd_get_wpm(&kbd) == 30U); /* 25 chars / 10s = 30 WPM */
    key_mate_kbd_tick(&kbd, 26000U, &act);
    CHECK(key_mate_kbd_get_wpm(&kbd) == 0U);
    return 0;
}

/* ---- Host synthetic USB 1.5 Mbps Dual-SPI oversampled waveform builder ---- */
typedef struct {
    uint8_t dp[4096];
    uint8_t dm[4096];
    size_t  sample_pos;
} ls_wave_t;

static void ls_wave_push_sample(ls_wave_t *w, uint8_t dp, uint8_t dm)
{
    size_t byte_idx = w->sample_pos >> 3;
    uint8_t bit_mask = (uint8_t)(1U << (w->sample_pos & 7U));
    if (byte_idx >= sizeof(w->dp)) {
        return;
    }
    if (dp) {
        w->dp[byte_idx] |= bit_mask;
    }
    if (dm) {
        w->dm[byte_idx] |= bit_mask;
    }
    w->sample_pos++;
}

/* line: 0=SE0(0,0), 1=K(1,0), 2=J(0,1), 3=SE1(1,1) */
static void ls_wave_push_line(ls_wave_t *w, uint8_t line, size_t count)
{
    uint8_t dp = (uint8_t)(line & 1U);
    uint8_t dm = (uint8_t)((line >> 1) & 1U);
    for (size_t i = 0; i < count; ++i) {
        ls_wave_push_sample(w, dp, dm);
    }
}

static void ls_wave_push_packet(ls_wave_t *w,
                                const uint8_t *pkt,
                                size_t pkt_len,
                                double samples_per_bit,
                                bool inject_edge_glitch)
{
    uint8_t cur_line = 2U; /* Start from Idle J */
    double frac = 0.0;

    /* Helper lambda-like emission via macro for one NRZI line symbol */
#define EMIT_SYM(target_line)                                                         \
    do {                                                                              \
        frac += samples_per_bit;                                                      \
        size_t n = (size_t)(frac + 0.5);                                              \
        frac -= (double)n;                                                            \
        if (inject_edge_glitch && (target_line) != cur_line && n >= 4U) {             \
            ls_wave_push_line(w, 0U /* 1-sample SE0 crossing glitch */, 1U);          \
            ls_wave_push_line(w, (target_line), n - 1U);                              \
        } else {                                                                      \
            ls_wave_push_line(w, (target_line), n);                                   \
        }                                                                             \
        cur_line = (target_line);                                                     \
    } while (0)

    /* USB SYNC: K J K J K J K K (bits: 0 0 0 0 0 0 0 1) */
    const uint8_t sync_lines[8] = { 1U, 2U, 1U, 2U, 1U, 2U, 1U, 1U };
    for (int i = 0; i < 8; ++i) {
        EMIT_SYM(sync_lines[i]);
    }

    int ones = 1; /* Last bit of SYNC is '1' */
    for (size_t i = 0; i < pkt_len; ++i) {
        for (int b = 0; b < 8; ++b) {
            uint8_t bit = (uint8_t)((pkt[i] >> b) & 1U);
            if (bit == 0U) {
                uint8_t next = (cur_line == 1U) ? 2U : 1U;
                EMIT_SYM(next);
                ones = 0;
            } else {
                EMIT_SYM(cur_line);
                ones++;
                if (ones == 6) {
                    /* Insert stuffed 0 bit (forces line toggle). */
                    uint8_t next = (cur_line == 1U) ? 2U : 1U;
                    EMIT_SYM(next);
                    ones = 0;
                }
            }
        }
    }

    /* EOP: 2 bit-times SE0 + 1 bit-time J */
    size_t eop_se0 = (size_t)(samples_per_bit * 2.0 + 0.5);
    size_t eop_j = (size_t)(samples_per_bit + 0.5);
    ls_wave_push_line(w, 0U, eop_se0);
    ls_wave_push_line(w, 2U, eop_j);
#undef EMIT_SYM
}

typedef struct {
    uint32_t count;
    uint8_t  last_addr;
    uint8_t  last_ep;
    uint8_t  last_len;
    uint8_t  last_report[8];
} ls_test_cap_t;

static void on_ls_test_hid(uint8_t dev_addr,
                           uint8_t ep,
                           const uint8_t *report,
                           size_t report_len,
                           void *user_ctx)
{
    ls_test_cap_t *cap = (ls_test_cap_t *)user_ctx;
    cap->count++;
    cap->last_addr = dev_addr;
    cap->last_ep = ep;
    cap->last_len = (uint8_t)(report_len > 8U ? 8U : report_len);
    memcpy(cap->last_report, report, cap->last_len);
}

static int test_usb_ls_decoder(void)
{
    /* 1. Verify USB CRC5 & CRC16 against standard USB 2.0 wire-order vectors */
    CHECK(usb_ls_crc5(0x000U) == 0x02U);
    CHECK(usb_ls_crc5(0x710U) == 0x05U);
    CHECK(usb_ls_crc5(0x055U) == 0x0DU);
    CHECK(usb_ls_crc5(0x083U) == 0x1CU);
    CHECK(usb_ls_crc16(NULL, 0U) == 0x0000U);
    {
        const uint8_t p[8] = {0x01, 0x00, 0x06, 0, 0, 0, 0, 0};
        CHECK(usb_ls_crc16(p, sizeof(p)) == 0x5E7EU);
    }

    /* 2. Build realistic 15 MHz (10x) stream with:
     *    - Idle J + Keep-Alive EOP
     *    - EP0 IN + DATA0 + ACK (must be ignored: enumeration, not HID)
     *    - EP1 IN + DATA0 (Ctrl+C: [0x01, 0x00, 0x06, ...]) + ACK -> must emit
     *    - EP1 IN + DATA1 (bit-stuffing stress: [0xFF, 0x00, 0x3F, ...]) + ACK -> must emit
     *    - EP1 IN + NAK -> must not emit
     *    - Test both nominal 10.0 samples/bit + edge glitches and +1.5% clock drift (10.15 spb) */
    const struct {
        uint32_t sample_hz;
        double   wire_spb;
    } test_cases[4] = {
        { 15000000U, 10.0 },
        { 15000000U, 10.15 },          /* +1.5% USB LS max drift @ 15 MHz */
        { 13333333U, 13.333333 / 1.5 },/* SPI0 Master 160M/12 = 13.333 MHz (8.889x) */
        { 13333333U, (13.333333 / 1.5) * 0.985 }, /* -1.5% drift @ 13.333 MHz */
    };
    for (int r = 0; r < 4; ++r) {
        const double spb_sim = test_cases[r].wire_spb;
        ls_wave_t wave;
        memset(&wave, 0, sizeof(wave));

        /* Idle J (64 samples) + Keep-Alive (20 SE0 + 40 J) */
        ls_wave_push_line(&wave, 2U, 64U);
        ls_wave_push_line(&wave, 0U, 20U);
        ls_wave_push_line(&wave, 2U, 40U);

        /* EP0 transaction (addr=3, ep=0) -> ignored for HID */
        uint16_t tok0 = (uint16_t)(3U | (0U << 7));
        uint16_t tok0_full = (uint16_t)(tok0 | ((uint16_t)usb_ls_crc5(tok0) << 11));
        uint8_t in_ep0[3] = { USB_PID_IN, (uint8_t)(tok0_full & 0xFFU), (uint8_t)(tok0_full >> 8) };
        uint8_t ep0_data[11] = { USB_PID_DATA0, 0x12, 0x01, 0x10, 0x01, 0x00, 0x00, 0x00, 0x08, 0, 0 };
        uint16_t c16 = usb_ls_crc16(&ep0_data[1], 8U);
        ep0_data[9] = (uint8_t)(c16 & 0xFFU);
        ep0_data[10] = (uint8_t)(c16 >> 8);
        uint8_t ack_pkt[1] = { USB_PID_ACK };
        uint8_t nak_pkt[1] = { USB_PID_NAK };

        ls_wave_push_packet(&wave, in_ep0, 3U, spb_sim, true);
        ls_wave_push_line(&wave, 2U, 25U);
        ls_wave_push_packet(&wave, ep0_data, 11U, spb_sim, true);
        ls_wave_push_line(&wave, 2U, 25U);
        ls_wave_push_packet(&wave, ack_pkt, 1U, spb_sim, true);
        ls_wave_push_line(&wave, 2U, 48U);

        /* EP1 IN + DATA0 (Ctrl + C: mod=0x01, key=0x06) + ACK */
        uint16_t tok1 = (uint16_t)(3U | (1U << 7));
        uint16_t tok1_full = (uint16_t)(tok1 | ((uint16_t)usb_ls_crc5(tok1) << 11));
        uint8_t in_ep1[3] = { USB_PID_IN, (uint8_t)(tok1_full & 0xFFU), (uint8_t)(tok1_full >> 8) };
        uint8_t hid_ctrl_c[11] = { USB_PID_DATA0, 0x01, 0x00, 0x06, 0x00, 0x00, 0x00, 0x00, 0x00, 0, 0 };
        c16 = usb_ls_crc16(&hid_ctrl_c[1], 8U);
        hid_ctrl_c[9] = (uint8_t)(c16 & 0xFFU);
        hid_ctrl_c[10] = (uint8_t)(c16 >> 8);

        ls_wave_push_packet(&wave, in_ep1, 3U, spb_sim, true);
        ls_wave_push_line(&wave, 2U, 25U);
        ls_wave_push_packet(&wave, hid_ctrl_c, 11U, spb_sim, true);
        ls_wave_push_line(&wave, 2U, 25U);
        ls_wave_push_packet(&wave, ack_pkt, 1U, spb_sim, true);
        ls_wave_push_line(&wave, 2U, 48U);

        /* EP1 IN + NAK */
        ls_wave_push_packet(&wave, in_ep1, 3U, spb_sim, false);
        ls_wave_push_line(&wave, 2U, 25U);
        ls_wave_push_packet(&wave, nak_pkt, 1U, spb_sim, false);
        ls_wave_push_line(&wave, 2U, 48U);

        /* EP1 IN + DATA1 with heavy bit-stuffing (0xFF, 0x00, 0x04='A', 0xFF, 0x3F...) + ACK */
        uint8_t hid_stuff[11] = { USB_PID_DATA1, 0xFF, 0x00, 0x04, 0x00, 0x00, 0x00, 0x00, 0x00, 0, 0 };
        c16 = usb_ls_crc16(&hid_stuff[1], 8U);
        hid_stuff[9] = (uint8_t)(c16 & 0xFFU);
        hid_stuff[10] = (uint8_t)(c16 >> 8);

        ls_wave_push_packet(&wave, in_ep1, 3U, spb_sim, true);
        ls_wave_push_line(&wave, 2U, 25U);
        ls_wave_push_packet(&wave, hid_stuff, 11U, spb_sim, true);
        ls_wave_push_line(&wave, 2U, 25U);
        ls_wave_push_packet(&wave, ack_pkt, 1U, spb_sim, true);
        ls_wave_push_line(&wave, 2U, 64U);

        size_t total_bytes = (wave.sample_pos + 7U) >> 3;

        usb_ls_decoder_t dec;
        ls_test_cap_t cap;
        memset(&cap, 0, sizeof(cap));
        usb_ls_decoder_init(&dec, 10U, on_ls_test_hid, &cap);
        usb_ls_decoder_set_sample_rate(&dec, test_cases[r].sample_hz);
        /* Feed in odd chunk sizes to verify streaming across DMA half-buffer boundaries */
        size_t off = 0U;
        while (off < total_bytes) {
            size_t chunk = (total_bytes - off > 37U) ? 37U : (total_bytes - off);
            usb_ls_decoder_feed(&dec, &wave.dp[off], &wave.dm[off], chunk);
            off += chunk;
        }

        CHECK(dec.stats.keepalive_count == 1U);
        CHECK(dec.stats.tok_in_count == 4U);
        CHECK(dec.stats.data_ok_count == 3U);
        CHECK(dec.stats.ack_count == 3U);
        CHECK(dec.stats.nak_count == 1U);
        CHECK(dec.stats.crc5_errors == 0U);
        CHECK(dec.stats.crc16_errors == 0U);
        CHECK(dec.stats.stuff_errors == 0U);
        CHECK(cap.count == 2U);
        CHECK(cap.last_addr == 3U && cap.last_ep == 1U && cap.last_len == 8U);
        CHECK(cap.last_report[0] == 0xFFU && cap.last_report[2] == 0x04U);

        /* Verify decoded 8-byte Boot report feeds cleanly into key_mate_kbd_process_report */
        key_mate_kbd_t kbd;
        key_mate_kbd_action_t act;
        key_mate_kbd_init(&kbd, 250U, false);
        key_mate_kbd_process_report(&kbd, &hid_ctrl_c[1], 8U, 5000U, &act);
        CHECK(strcmp(key_mate_kbd_get_label(&kbd), "Ctrl+C") == 0);
    }
    return 0;
}

int main(void)
{
    if (test_config_and_hotkey_parser() != 0) {
        return 1;
    }
    if (test_async_clock_drift(0) != 0) {
        return 1;
    }
    if (test_async_clock_drift(+200) != 0) {
        return 1;
    }
    if (test_async_clock_drift(-200) != 0) {
        return 1;
    }
    if (test_mute_and_test_tone() != 0) {
        return 1;
    }
    if (test_kbd_parser_and_gestures() != 0) {
        return 1;
    }
    if (test_usb_ls_decoder() != 0) {
        return 1;
    }
    printf("PASS: example_key_mate (config + hotkey + async +/-200ppm drift + mute + tone + kbd/gesture/privacy/wpm + usb_ls_decoder)\n");
    return 0;
}
