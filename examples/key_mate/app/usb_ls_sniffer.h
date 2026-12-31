/* SPDX-License-Identifier: Apache-2.0 */
#ifndef USB_LS_SNIFFER_H
#define USB_LS_SNIFFER_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "usb_ls_decoder.h"

#if defined(__has_include)
#if __has_include("board_pins.h")
#include "board_pins.h"
#endif
#endif

/* Auto-enable EVB Dual-SPI USB Low-Speed passive sniffer app on bk7259_qfn128b_evb_v1.
 * Keeps bk7259_robot key_mate main business completely untouched (0).
 * Can also be overridden explicitly via compiler flag -DKEY_MATE_EVB_LS_SNIFFER=0/1. */
#ifndef KEY_MATE_EVB_LS_SNIFFER
#ifdef BK_OPEN_FRAMEWORK_BOARD_BK7259_QFN128B_EVB_V1_PINS_H
#define KEY_MATE_EVB_LS_SNIFFER 1
#else
#define KEY_MATE_EVB_LS_SNIFFER 0
#endif
#endif

/* EVB H18 (2x10 2.54mm DVP header) pin assignment for Dual-SPI + DMA passive tap:
 *   H18 Pin 15: GPIO_35 (DVP_D3 -> SPI0_SCK Master 13.333 MHz, jumpered to Pin 13)
 *   H18 Pin 13: GPIO_36 (DVP_D4 -> SPI1_SCK Slave, jumpered to Pin 15)
 *   H18 Pin 18: GPIO_33 (DVP_D1 -> SPI0_MISO = USB D+/D-, auto-polarity)
 *   H18 Pin 17: GPIO_34 (DVP_D2 -> SPI1_MOSI = USB D-/D+, auto-polarity)
 * Note: Avoids H18 Pin 16 (GPIO_32 / DVP_D0) which drives UVC_ON VBUS switch on EVB. */
#ifndef USB_LS_SNIFFER_DP_GPIO
#define USB_LS_SNIFFER_DP_GPIO     33
#endif
#ifndef USB_LS_SNIFFER_DM_GPIO
#define USB_LS_SNIFFER_DM_GPIO     34
#endif
#ifndef USB_LS_SNIFFER_SCK0_GPIO
#define USB_LS_SNIFFER_SCK0_GPIO   35
#endif
#ifndef USB_LS_SNIFFER_SCK1_GPIO
#define USB_LS_SNIFFER_SCK1_GPIO   36
#endif

/* SPI0 Master 160 MHz / (2 * 6) = 13.333 MHz -> 8.89x oversampling of 1.5 Mbps USB LS. */
#define USB_LS_SNIFFER_SPI_CLK_DIV 6U
#define USB_LS_SNIFFER_CLK_HZ      (160000000U / (2U * USB_LS_SNIFFER_SPI_CLK_DIV))

#ifdef __cplusplus
extern "C" {
#endif

typedef struct {
    bool                   running;
    bool                   polarity_swapped;
    uint32_t               sample_clk_hz;
    uint32_t               dma_half_irqs;
    uint32_t               dma_full_irqs;
    uint32_t               dma_pairs_processed;
    uint32_t               dma_pairs_dropped;
    uint32_t               spi_overflow_resyncs;
    uint8_t                last_dp_byte;
    uint8_t                last_dm_byte;
    usb_ls_decoder_stats_t dec;
} usb_ls_sniffer_status_t;

int  usb_ls_sniffer_start(usb_ls_hid_report_cb_t hid_cb, void *hid_ctx);
void usb_ls_sniffer_stop(void);
int  usb_ls_sniffer_restart(void);
void usb_ls_sniffer_set_raw_dump(bool enable);
void usb_ls_sniffer_set_require_ack(bool require_ack);
void usb_ls_sniffer_get_status(usb_ls_sniffer_status_t *out);

#ifdef __cplusplus
}
#endif

#endif /* USB_LS_SNIFFER_H */
