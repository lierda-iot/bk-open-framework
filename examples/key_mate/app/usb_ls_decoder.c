/* SPDX-License-Identifier: Apache-2.0 */
#include "usb_ls_decoder.h"

#include <string.h>

/* Line state encoding: (DM << 1) | DP
 *   0 = SE0 (DP=0, DM=0)
 *   1 = K   (DP=1, DM=0) in Low-Speed
 *   2 = J   (DP=0, DM=1) in Low-Speed (Idle)
 *   3 = SE1 (DP=1, DM=1) invalid */
#define LINE_SE0 0U
#define LINE_K   1U
#define LINE_J   2U
#define LINE_SE1 3U

uint8_t usb_ls_crc5(uint16_t data11)
{
    uint8_t crc = 0x1FU;
    for (int i = 0; i < 11; ++i) {
        uint8_t bit = (uint8_t)((data11 >> i) & 1U);
        uint8_t fb = (uint8_t)((crc ^ bit) & 1U);
        crc >>= 1;
        if (fb) {
            crc ^= 0x14U; /* Reflected polynomial for x^5 + x^2 + 1 */
        }
    }
    return (uint8_t)((~crc) & 0x1FU);
}

uint16_t usb_ls_crc16(const uint8_t *data, size_t len)
{
    uint16_t crc = 0xFFFFU;
    for (size_t i = 0; i < len; ++i) {
        crc ^= (uint16_t)data[i];
        for (int b = 0; b < 8; ++b) {
            if (crc & 1U) {
                crc = (uint16_t)((crc >> 1) ^ 0xA001U);
            } else {
                crc >>= 1;
            }
        }
    }
    return (uint16_t)(~crc);
}

static void reset_rx_fsm(usb_ls_decoder_t *dec, usb_ls_rx_state_t next_state)
{
    dec->state = next_state;
    dec->phase_q8 = 0;
    dec->sync_prev_bit = LINE_J;
    dec->sync_edges = 0U;
    dec->nrzi_prev = LINE_K;
    dec->ones_count = 0U;
    dec->cur_byte = 0U;
    dec->bit_pos = 0U;
    dec->pkt_len = 0U;
}

void usb_ls_decoder_init(usb_ls_decoder_t *dec,
                         uint8_t samples_per_bit,
                         usb_ls_hid_report_cb_t hid_cb,
                         void *hid_ctx)
{
    if (dec == NULL) {
        return;
    }
    memset(dec, 0, sizeof(*dec));
    if (samples_per_bit < 4U) {
        samples_per_bit = 4U;
    } else if (samples_per_bit > 32U) {
        samples_per_bit = 32U;
    }
    dec->samples_per_bit = samples_per_bit;
    dec->spb_q8 = (uint16_t)((uint16_t)samples_per_bit << 8);
    dec->se0_eop_thresh = (uint8_t)(samples_per_bit / 2U);
    if (dec->se0_eop_thresh < 2U) {
        dec->se0_eop_thresh = 2U;
    }
    dec->require_ack = true;
    dec->prev_raw_line = LINE_J;
    dec->last_jk_line = LINE_J;
    dec->hid_cb = hid_cb;
    dec->hid_ctx = hid_ctx;
    reset_rx_fsm(dec, USB_LS_ST_IDLE);
}

void usb_ls_decoder_set_sample_rate(usb_ls_decoder_t *dec, uint32_t sample_hz)
{
    if (dec == NULL || sample_hz < 6000000U) {
        return;
    }
    uint32_t q8 = (uint32_t)(((uint64_t)sample_hz * 256ULL + 750000ULL) / 1500000ULL);
    if (q8 < (4U << 8)) {
        q8 = (4U << 8);
    } else if (q8 > (32U << 8)) {
        q8 = (32U << 8);
    }
    dec->spb_q8 = (uint16_t)q8;
    dec->samples_per_bit = (uint8_t)((q8 + 128U) >> 8);
    dec->se0_eop_thresh = (uint8_t)(dec->samples_per_bit / 2U);
    if (dec->se0_eop_thresh < 2U) {
        dec->se0_eop_thresh = 2U;
    }
}

void usb_ls_decoder_set_raw_cb(usb_ls_decoder_t *dec,
                               usb_ls_raw_pkt_cb_t raw_cb,
                               void *raw_ctx)
{
    if (dec == NULL) {
        return;
    }
    dec->raw_cb = raw_cb;
    dec->raw_ctx = raw_ctx;
}

void usb_ls_decoder_set_require_ack(usb_ls_decoder_t *dec, bool require_ack)
{
    if (dec == NULL) {
        return;
    }
    dec->require_ack = require_ack;
}

void usb_ls_decoder_reset(usb_ls_decoder_t *dec)
{
    if (dec == NULL) {
        return;
    }
    uint8_t spb = dec->samples_per_bit;
    uint16_t spb_q8 = dec->spb_q8;
    uint8_t se0_th = dec->se0_eop_thresh;
    bool req_ack = dec->require_ack;
    usb_ls_hid_report_cb_t hid_cb = dec->hid_cb;
    void *hid_ctx = dec->hid_ctx;
    usb_ls_raw_pkt_cb_t raw_cb = dec->raw_cb;
    void *raw_ctx = dec->raw_ctx;
    usb_ls_decoder_init(dec, spb, hid_cb, hid_ctx);
    dec->spb_q8 = spb_q8;
    dec->se0_eop_thresh = se0_th;
    dec->require_ack = req_ack;
    dec->raw_cb = raw_cb;
    dec->raw_ctx = raw_ctx;
}

static void emit_hid_report(usb_ls_decoder_t *dec,
                            uint8_t addr,
                            uint8_t ep,
                            const uint8_t *payload,
                            uint8_t payload_len)
{
    dec->stats.hid_report_count++;
    dec->stats.last_dev_addr = addr;
    dec->stats.last_hid_ep = ep;
    if (dec->hid_cb != NULL) {
        dec->hid_cb(addr, ep, payload, payload_len, dec->hid_ctx);
    }
}

static void handle_completed_packet(usb_ls_decoder_t *dec)
{
    if (dec->pkt_len == 0U) {
        return;
    }

    dec->stats.pkt_total++;

    uint8_t pid_byte = dec->pkt_buf[0];
    uint8_t lo = (uint8_t)(pid_byte & 0x0FU);
    uint8_t hi = (uint8_t)((pid_byte >> 4) & 0x0FU);
    if ((uint8_t)(lo ^ hi) != 0x0FU) {
        dec->stats.pid_errors++;
        if (dec->raw_cb != NULL) {
            dec->raw_cb(dec->pkt_buf, dec->pkt_len, false, dec->raw_ctx);
        }
        dec->tx_has_in_data = false;
        return;
    }

    switch (pid_byte) {
        case USB_PID_IN:
        case USB_PID_OUT:
        case USB_PID_SETUP: {
            if (dec->pkt_len != 3U) {
                dec->stats.crc5_errors++;
                if (dec->raw_cb != NULL) {
                    dec->raw_cb(dec->pkt_buf, dec->pkt_len, false, dec->raw_ctx);
                }
                dec->tx_tok_pid = 0U;
                dec->tx_has_in_data = false;
                return;
            }
            uint16_t raw16 = (uint16_t)dec->pkt_buf[1] | ((uint16_t)dec->pkt_buf[2] << 8);
            uint16_t data11 = (uint16_t)(raw16 & 0x07FFU);
            uint8_t got_crc5 = (uint8_t)((raw16 >> 11) & 0x1FU);
            uint8_t exp_crc5 = usb_ls_crc5(data11);
            if (got_crc5 != exp_crc5) {
                dec->stats.crc5_errors++;
                if (dec->raw_cb != NULL) {
                    dec->raw_cb(dec->pkt_buf, dec->pkt_len, false, dec->raw_ctx);
                }
                dec->tx_tok_pid = 0U;
                dec->tx_has_in_data = false;
                return;
            }
            dec->tx_tok_pid = pid_byte;
            dec->tx_addr = (uint8_t)(data11 & 0x7FU);
            dec->tx_ep = (uint8_t)((data11 >> 7) & 0x0FU);
            dec->tx_has_in_data = false;
            if (pid_byte == USB_PID_IN) {
                dec->stats.tok_in_count++;
            } else if (pid_byte == USB_PID_OUT) {
                dec->stats.tok_out_count++;
            } else {
                dec->stats.tok_setup_count++;
            }
            if (dec->raw_cb != NULL) {
                dec->raw_cb(dec->pkt_buf, dec->pkt_len, true, dec->raw_ctx);
            }
            break;
        }

        case USB_PID_DATA0:
        case USB_PID_DATA1: {
            if (dec->pkt_len < 3U || dec->pkt_len > 11U) {
                dec->stats.crc16_errors++;
                if (dec->raw_cb != NULL) {
                    dec->raw_cb(dec->pkt_buf, dec->pkt_len, false, dec->raw_ctx);
                }
                dec->tx_has_in_data = false;
                return;
            }
            uint8_t payload_len = (uint8_t)(dec->pkt_len - 3U);
            uint16_t got_crc16 = (uint16_t)dec->pkt_buf[1U + payload_len] |
                                 ((uint16_t)dec->pkt_buf[2U + payload_len] << 8);
            uint16_t exp_crc16 = usb_ls_crc16(&dec->pkt_buf[1], payload_len);
            if (got_crc16 != exp_crc16) {
                dec->stats.crc16_errors++;
                if (dec->raw_cb != NULL) {
                    dec->raw_cb(dec->pkt_buf, dec->pkt_len, false, dec->raw_ctx);
                }
                dec->tx_has_in_data = false;
                return;
            }
            dec->stats.data_ok_count++;
            if (dec->raw_cb != NULL) {
                dec->raw_cb(dec->pkt_buf, dec->pkt_len, true, dec->raw_ctx);
            }

            /* Only non-EP0 IN data packets carry HID keyboard interrupt reports. */
            if (dec->tx_tok_pid == USB_PID_IN && dec->tx_ep != 0U &&
                payload_len >= 1U && payload_len <= sizeof(dec->tx_in_data)) {
                if (dec->require_ack) {
                    memcpy(dec->tx_in_data, &dec->pkt_buf[1], payload_len);
                    dec->tx_in_data_len = payload_len;
                    dec->tx_has_in_data = true;
                } else {
                    emit_hid_report(dec, dec->tx_addr, dec->tx_ep,
                                    &dec->pkt_buf[1], payload_len);
                    dec->tx_has_in_data = false;
                }
            } else {
                dec->tx_has_in_data = false;
            }
            break;
        }

        case USB_PID_ACK:
            dec->stats.ack_count++;
            if (dec->raw_cb != NULL) {
                dec->raw_cb(dec->pkt_buf, dec->pkt_len, true, dec->raw_ctx);
            }
            if (dec->tx_has_in_data) {
                emit_hid_report(dec, dec->tx_addr, dec->tx_ep,
                                dec->tx_in_data, dec->tx_in_data_len);
                dec->tx_has_in_data = false;
            }
            dec->tx_tok_pid = 0U;
            break;

        case USB_PID_NAK:
            dec->stats.nak_count++;
            if (dec->raw_cb != NULL) {
                dec->raw_cb(dec->pkt_buf, dec->pkt_len, true, dec->raw_ctx);
            }
            dec->tx_has_in_data = false;
            dec->tx_tok_pid = 0U;
            break;

        default:
            if (dec->raw_cb != NULL) {
                dec->raw_cb(dec->pkt_buf, dec->pkt_len, true, dec->raw_ctx);
            }
            dec->tx_has_in_data = false;
            dec->tx_tok_pid = 0U;
            break;
    }
}

static inline void process_sample(usb_ls_decoder_t *dec, uint8_t line)
{
    dec->stats.samples_total++;
    if (line == LINE_J) {
        dec->stats.j_samples++;
    } else if (line == LINE_K) {
        dec->stats.k_samples++;
    } else if (line == LINE_SE0) {
        dec->stats.se0_samples++;
    } else {
        dec->stats.se1_samples++;
    }

    const uint8_t spb = dec->samples_per_bit;
    const int32_t spb_q8 = (int32_t)dec->spb_q8;
    const int32_t half_spb_q8 = spb_q8 / 2;

    switch (dec->state) {
        case USB_LS_ST_IDLE:
            if (line == LINE_SE0) {
                dec->se0_run++;
            } else {
                if (dec->se0_run >= dec->se0_eop_thresh) {
                    if (dec->se0_run >= (uint32_t)spb * 100U) {
                        dec->stats.bus_reset_count++;
                        dec->tx_tok_pid = 0U;
                        dec->tx_has_in_data = false;
                    } else if (line == LINE_J) {
                        /* Low-Speed 1 ms Keep-Alive EOP (2 bit SE0 + J). */
                        dec->stats.keepalive_count++;
                    }
                }
                dec->se0_run = 0U;
                if (line == LINE_K) {
                    /* Potential start of USB SYNC (J -> K). */
                    reset_rx_fsm(dec, USB_LS_ST_SYNC);
                    dec->last_jk_line = LINE_K;
                    dec->sync_prev_bit = LINE_J;
                    dec->sync_edges = 0U;
                    dec->phase_q8 = half_spb_q8;
                }
            }
            break;

        case USB_LS_ST_SYNC:
            if (line == LINE_SE0) {
                dec->se0_run++;
                if (dec->se0_run >= dec->se0_eop_thresh) {
                    dec->stats.sync_errors++;
                    reset_rx_fsm(dec, USB_LS_ST_WAIT_J);
                }
                break;
            }
            dec->se0_run = 0U;

            if (line == LINE_J || line == LINE_K) {
                if (line != dec->last_jk_line) {
                    dec->last_jk_line = line;
                    dec->phase_q8 = half_spb_q8;
                }
            }

            dec->phase_q8 -= 256;
            if (dec->phase_q8 <= 0) {
                dec->phase_q8 += spb_q8;
                uint8_t sym = (line == LINE_J || line == LINE_K) ? line : dec->last_jk_line;
                if (sym == LINE_K && dec->sync_prev_bit == LINE_K) {
                    if (dec->sync_edges >= 2U) {
                        /* End of SYNC (K K) detected: next bit is PID bit 0. */
                        dec->state = USB_LS_ST_DATA;
                        dec->nrzi_prev = LINE_K;
                        dec->ones_count = 1U;
                        dec->cur_byte = 0U;
                        dec->bit_pos = 0U;
                        dec->pkt_len = 0U;
                    } else {
                        dec->stats.sync_errors++;
                        reset_rx_fsm(dec, USB_LS_ST_WAIT_J);
                    }
                } else if (sym != dec->sync_prev_bit) {
                    dec->sync_prev_bit = sym;
                    dec->sync_edges++;
                    if (dec->sync_edges > 10U) {
                        dec->stats.sync_errors++;
                        reset_rx_fsm(dec, USB_LS_ST_WAIT_J);
                    }
                } else {
                    /* Two consecutive J bits before K-K: not a valid SYNC. */
                    dec->stats.sync_errors++;
                    reset_rx_fsm(dec, USB_LS_ST_IDLE);
                }
            }
            break;

        case USB_LS_ST_DATA:
            if (line == LINE_SE0) {
                dec->se0_run++;
                if (dec->se0_run >= dec->se0_eop_thresh) {
                    /* End-of-Packet SE0 reached: finalize packet. */
                    if (dec->pkt_len > 0U && dec->bit_pos <= 1U) {
                        handle_completed_packet(dec);
                    }
                    reset_rx_fsm(dec, USB_LS_ST_WAIT_J);
                }
                break;
            }
            dec->se0_run = 0U;

            if (line == LINE_J || line == LINE_K) {
                if (line != dec->last_jk_line) {
                    dec->last_jk_line = line;
                    dec->phase_q8 = half_spb_q8;
                }
            }

            dec->phase_q8 -= 256;
            if (dec->phase_q8 <= 0) {
                dec->phase_q8 += spb_q8;
                uint8_t sym = (line == LINE_J || line == LINE_K) ? line : dec->last_jk_line;
                uint8_t bit = (sym == dec->nrzi_prev) ? 1U : 0U;
                dec->nrzi_prev = sym;

                if (dec->ones_count == 6U) {
                    if (bit == 0U) {
                        /* Discard USB stuffed zero bit. */
                        dec->ones_count = 0U;
                    } else {
                        dec->stats.stuff_errors++;
                        reset_rx_fsm(dec, USB_LS_ST_WAIT_J);
                    }
                } else {
                    if (bit != 0U) {
                        dec->cur_byte |= (uint8_t)(1U << dec->bit_pos);
                        dec->ones_count++;
                    } else {
                        dec->ones_count = 0U;
                    }
                    dec->bit_pos++;
                    if (dec->bit_pos == 8U) {
                        if (dec->pkt_len < USB_LS_MAX_PKT_BYTES) {
                            dec->pkt_buf[dec->pkt_len++] = dec->cur_byte;
                        } else {
                            /* Packet too long for USB LS: drop and wait for EOP/Idle. */
                            reset_rx_fsm(dec, USB_LS_ST_WAIT_J);
                            break;
                        }
                        dec->cur_byte = 0U;
                        dec->bit_pos = 0U;
                    }
                }
            }
            break;

        case USB_LS_ST_WAIT_J:
        default:
            if (line == LINE_J) {
                dec->se0_run = 0U;
                dec->last_jk_line = LINE_J;
                reset_rx_fsm(dec, USB_LS_ST_IDLE);
            }
            break;
    }

    dec->prev_raw_line = line;
}

void usb_ls_decoder_feed(usb_ls_decoder_t *dec,
                         const uint8_t *dp_buf,
                         const uint8_t *dm_buf,
                         size_t nbytes)
{
    if (dec == NULL || dp_buf == NULL || dm_buf == NULL || nbytes == 0U) {
        return;
    }

    size_t i = 0U;
    while (i < nbytes) {
        /* Fast-skip 32 pure-Idle (J: DP=0, DM=1) samples in one check. */
        if (dec->state == USB_LS_ST_IDLE && dec->se0_run == 0U && (i + 4U) <= nbytes) {
            uint32_t dp_w;
            uint32_t dm_w;
            memcpy(&dp_w, &dp_buf[i], sizeof(dp_w));
            memcpy(&dm_w, &dm_buf[i], sizeof(dm_w));
            if (dp_w == 0x00000000U && dm_w == 0xFFFFFFFFU) {
                dec->stats.samples_total += 32U;
                dec->stats.j_samples += 32U;
                dec->prev_raw_line = LINE_J;
                dec->last_jk_line = LINE_J;
                i += 4U;
                continue;
            }
        }

        uint8_t dp = dp_buf[i];
        uint8_t dm = dm_buf[i];
        for (int b = 0; b < 8; ++b) {
            uint8_t line = (uint8_t)(((dp >> b) & 1U) | (((dm >> b) & 1U) << 1));
            process_sample(dec, line);
        }
        i++;
    }
}
