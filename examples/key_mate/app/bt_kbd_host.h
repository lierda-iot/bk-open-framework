/* SPDX-License-Identifier: Apache-2.0 */
#ifndef BT_KBD_HOST_H
#define BT_KBD_HOST_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define BT_KBD_MAX_SCAN_DEVS    12U
#define BT_KBD_NAME_MAX_LEN     32U
#define BT_KBD_MAX_DSCP_LEN     884U

typedef enum {
    BT_KBD_EVT_PASSKEY = 1,     /* 6-digit SSP passkey to display for user to type on keyboard */
    BT_KBD_EVT_CONNECTED,       /* Classic BT HIDH connection opened */
    BT_KBD_EVT_DISCONNECTED,    /* Classic BT HIDH connection closed */
    BT_KBD_EVT_SDP_DSCP,        /* HID Report Descriptor fetched via SDP */
    BT_KBD_EVT_REPORT_RX,       /* Raw HID input report received (for Slice 2 parser) */
    BT_KBD_EVT_SCAN_UPDATE,     /* Classic BT scan state or discovered device list changed */
} bt_kbd_evt_type_t;

typedef struct {
    uint8_t bda[6];
    int8_t  rssi;
    bool    is_hid;
    bool    is_bonded;
    char    name[BT_KBD_NAME_MAX_LEN];
} bt_kbd_scan_item_t;

typedef struct {
    bt_kbd_evt_type_t type;
    uint8_t           bda[6];         /* LSB-first Beken BT address */
    uint32_t          passkey;        /* Valid for BT_KBD_EVT_PASSKEY */
    uint16_t          data_len;       /* Valid for SDP_DSCP / REPORT_RX */
    const uint8_t    *data;           /* Valid during callback only */
    uint8_t           report_type;    /* Valid for REPORT_RX */
} bt_kbd_evt_t;

typedef void (*bt_kbd_evt_cb_t)(const bt_kbd_evt_t *evt);

typedef struct {
    bool     inited;
    bool     hidh_ready;
    bool     bt_scanning;
    bool     ble_scanning;
    bool     connecting;
    bool     connected;
    bool     bonded;
    bool     debug_dump;
    uint8_t  peer_bda[6];
    uint8_t  bonded_bda[6];
    char     bonded_name[BT_KBD_NAME_MAX_LEN];
    uint16_t peer_vid;
    uint16_t peer_pid;
    uint16_t dscp_len;
    uint32_t report_rx_count;
    uint16_t last_report_len;
    uint32_t last_report_ms;
    uint32_t ble_adv_seen;
    uint32_t ble_hid_seen;
    uint8_t  bt_scan_count;
} bt_kbd_status_t;

int  bt_kbd_host_init(bt_kbd_evt_cb_t cb);

/* Periodic watchdog hook (call every ~20 ms from task context) to recover half-open ACL/L2CAP states. */
void bt_kbd_host_poll(uint32_t now_ms);

/* Classic BT Inquiry scan (duration_sec: 1..30) */
int  bt_kbd_host_start_bt_scan(uint8_t duration_sec);
void bt_kbd_host_stop_bt_scan(void);

/* BLE passive/active probe scan (duration_sec: 1..30) to check 0x1812 HID advertising */
int  bt_kbd_host_start_ble_scan(uint8_t duration_sec);
void bt_kbd_host_stop_ble_scan(void);

/* Connect by LSB-first bda, cached scan index, or persisted bonded device */
int  bt_kbd_host_connect(const uint8_t bda[6]);
int  bt_kbd_host_connect_index(int idx);
int  bt_kbd_host_reconnect(void);
int  bt_kbd_host_disconnect(void);
int  bt_kbd_host_clear_bond(void);

/* Write keyboard LED Output Report (Caps/Num/Scroll Lock) to connected BT keyboard */
int  bt_kbd_host_set_led(uint8_t led_mask);

/* Privacy guard: raw HID hex dump is OFF by default; enable only for explicit CLI diagnostics */
void bt_kbd_host_set_debug_dump(bool enable);

void    bt_kbd_host_get_status(bt_kbd_status_t *out);
void    bt_kbd_host_print_scan_results(void);
uint8_t bt_kbd_host_get_scan_results(bt_kbd_scan_item_t *out, uint8_t max_items);

/* Helpers: format/parse human-readable "AA:BB:CC:DD:EE:FF" <-> LSB-first bda[6] */
void bt_kbd_format_bda(const uint8_t bda[6], char *buf, size_t buf_len);
bool bt_kbd_parse_bda(const char *str, uint8_t out_bda[6]);

#ifdef __cplusplus
}
#endif

#endif /* BT_KBD_HOST_H */
