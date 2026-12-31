/* SPDX-License-Identifier: Apache-2.0 */
#ifndef USB_KEY_MATE_H
#define USB_KEY_MATE_H

#include <stdbool.h>
#include <stdint.h>

#include "key_mate_audio_sync.h"

#ifdef __cplusplus
extern "C" {
#endif

/* Beken USB VID (same VID used by BK7259 SDK MTP) + dedicated PID for KeyMate. */
#define KEY_MATE_USB_VID    0x25A7U
#define KEY_MATE_USB_PID    0x0120U
#define KEY_MATE_USB_BCD    0x0100U

typedef enum {
    KEY_MATE_AUDIO_SRC_TONE = 0, /* Phase 1: 800 Hz phase-continuous sine wave */
    KEY_MATE_AUDIO_SRC_RING = 1, /* Phase 2: live DMIC PCM via key_mate_audio_sync_t */
} key_mate_audio_src_t;

typedef struct {
    bool     inited;
    bool     configured;
    bool     suspended;
    bool     audio_open;
    bool     host_muted;
    bool     local_muted;
    int      host_volume_db;
    uint32_t sample_rate_hz;
    uint32_t reset_count;
    uint32_t configured_count;
    uint32_t suspend_count;
    uint32_t resume_count;
    uint32_t open_count;
    uint32_t close_count;
    uint32_t iso_cb_count;
    uint32_t iso_err_count;
    uint32_t iso_recoveries;
    uint32_t hid_tx_count;
    uint32_t hid_err_count;
    uint32_t hid_cons_tx_count;
    uint32_t hid_led_rx_count;
    uint8_t  kbd_led_mask;
    key_mate_audio_stats_t audio;
} usb_key_mate_status_t;

typedef void (*usb_key_mate_led_cb_t)(uint8_t led_mask);

int  usb_key_mate_init(key_mate_audio_sync_t *audio_sync);
void usb_key_mate_deinit(void);
void usb_key_mate_connect(bool enable);
void usb_key_mate_set_led_cb(usb_key_mate_led_cb_t cb);

void usb_key_mate_set_audio_source(key_mate_audio_src_t src);
void usb_key_mate_set_local_mute(bool muted);
bool usb_key_mate_is_effective_muted(void);

/* Send a Boot Keyboard HID key tap (press -> hold_ms -> release).
 * Safe to call from task context; returns 0 on success, negative on error/not configured. */
int  usb_key_mate_hid_tap(uint8_t modifier, uint8_t keycode, uint32_t hold_ms);

/* Non-blocking latest-state forwarding for full 6KRO Boot Keyboard reports (8 bytes). */
int  usb_key_mate_hid_send_kbd_report(const uint8_t report[8]);

/* Non-blocking latest-state forwarding for 16-bit HID Consumer Control usage (EP 0x83). */
int  usb_key_mate_hid_send_consumer(uint16_t usage);

/* Periodic task hook (call every ~20 ms) to recover ISO IN chain if stalled after LPM/resume. */
void usb_key_mate_poll(void);

void usb_key_mate_get_status(usb_key_mate_status_t *out);

#ifdef __cplusplus
}
#endif

#endif /* USB_KEY_MATE_H */
