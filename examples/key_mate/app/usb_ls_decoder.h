/* SPDX-License-Identifier: Apache-2.0 */
#ifndef USB_LS_DECODER_H
#define USB_LS_DECODER_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* Standard USB PIDs (full byte = (~pid << 4) | pid) */
#define USB_PID_OUT     0xE1U
#define USB_PID_IN      0x69U
#define USB_PID_SOF     0xA5U
#define USB_PID_SETUP   0x2DU
#define USB_PID_DATA0   0xC3U
#define USB_PID_DATA1   0x4BU
#define USB_PID_ACK     0xD2U
#define USB_PID_NAK     0x5AU
#define USB_PID_STALL   0x1EU
#define USB_PID_PRE     0x3CU

#define USB_LS_MAX_PKT_BYTES 16U

typedef struct {
    uint32_t samples_total;
    uint32_t j_samples;
    uint32_t k_samples;
    uint32_t se0_samples;
    uint32_t se1_samples;
    uint32_t keepalive_count;
    uint32_t bus_reset_count;
    uint32_t pkt_total;
    uint32_t tok_in_count;
    uint32_t tok_out_count;
    uint32_t tok_setup_count;
    uint32_t data_ok_count;
    uint32_t ack_count;
    uint32_t nak_count;
    uint32_t hid_report_count;
    uint32_t sync_errors;
    uint32_t pid_errors;
    uint32_t crc5_errors;
    uint32_t crc16_errors;
    uint32_t stuff_errors;
    uint8_t  last_dev_addr;
    uint8_t  last_hid_ep;
} usb_ls_decoder_stats_t;

typedef void (*usb_ls_hid_report_cb_t)(uint8_t dev_addr,
                                       uint8_t ep,
                                       const uint8_t *report,
                                       size_t report_len,
                                       void *user_ctx);

typedef void (*usb_ls_raw_pkt_cb_t)(const uint8_t *pkt,
                                    size_t pkt_len,
                                    bool crc_ok,
                                    void *user_ctx);

typedef enum {
    USB_LS_ST_IDLE = 0,
    USB_LS_ST_SYNC = 1,
    USB_LS_ST_DATA = 2,
    USB_LS_ST_WAIT_J = 3,
} usb_ls_rx_state_t;

typedef struct {
    uint8_t  samples_per_bit; /* integer rounded spb (e.g. 10 for 15 MHz) */
    uint16_t spb_q8;          /* Q8 fixed-point samples per 1.5 Mbps bit */
    uint8_t  se0_eop_thresh;  /* consecutive SE0 samples to qualify EOP (spb/2) */
    bool     require_ack;     /* true: emit HID report only on Host ACK */

    usb_ls_rx_state_t state;
    uint8_t  prev_raw_line;   /* 0=SE0, 1=K(DP=1,DM=0), 2=J(DP=0,DM=1), 3=SE1 */
    uint8_t  last_jk_line;    /* last clean J or K for edge resync */
    int32_t  phase_q8;        /* Q8 countdown to bit-center sample */
    uint32_t se0_run;         /* consecutive SE0 samples */

    /* SYNC tracking */
    uint8_t  sync_prev_bit;
    uint8_t  sync_edges;

    /* NRZI + bit-unstuffing */
    uint8_t  nrzi_prev;
    uint8_t  ones_count;
    uint8_t  cur_byte;
    uint8_t  bit_pos;
    uint8_t  pkt_buf[USB_LS_MAX_PKT_BYTES];
    uint8_t  pkt_len;

    /* USB transaction state (Token -> Data -> Handshake) */
    uint8_t  tx_tok_pid;
    uint8_t  tx_addr;
    uint8_t  tx_ep;
    bool     tx_has_in_data;
    uint8_t  tx_in_data_len;
    uint8_t  tx_in_data[8];

    usb_ls_hid_report_cb_t hid_cb;
    void                  *hid_ctx;
    usb_ls_raw_pkt_cb_t    raw_cb;
    void                  *raw_ctx;

    usb_ls_decoder_stats_t stats;
} usb_ls_decoder_t;

void usb_ls_decoder_init(usb_ls_decoder_t *dec,
                         uint8_t samples_per_bit,
                         usb_ls_hid_report_cb_t hid_cb,
                         void *hid_ctx);

/* Configure exact fractional Q8 DPLL period for any sampling clock (Hz). */
void usb_ls_decoder_set_sample_rate(usb_ls_decoder_t *dec, uint32_t sample_hz);

void usb_ls_decoder_set_raw_cb(usb_ls_decoder_t *dec,
                               usb_ls_raw_pkt_cb_t raw_cb,
                               void *raw_ctx);

void usb_ls_decoder_set_require_ack(usb_ls_decoder_t *dec, bool require_ack);

void usb_ls_decoder_reset(usb_ls_decoder_t *dec);

/* Feed synchronized LSB-first oversampled D+ and D- byte streams.
 * Bit 0 of byte 0 is sample 0 (earliest), bit 7 of byte 0 is sample 7. */
void usb_ls_decoder_feed(usb_ls_decoder_t *dec,
                         const uint8_t *dp_buf,
                         const uint8_t *dm_buf,
                         size_t nbytes);

/* Pure USB CRC helpers (also used by host unit tests). */
uint8_t  usb_ls_crc5(uint16_t data11);
uint16_t usb_ls_crc16(const uint8_t *data, size_t len);

#ifdef __cplusplus
}
#endif

#endif /* USB_LS_DECODER_H */
