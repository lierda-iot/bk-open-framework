/* SPDX-License-Identifier: Apache-2.0 */
#include "usb_ls_sniffer.h"

#if KEY_MATE_EVB_LS_SNIFFER

#include <string.h>
#include <os/os.h>
#include <components/log.h>
#include <driver/dma.h>
#include <driver/gpio.h>
#include <modules/pm.h>
#include <soc/soc.h>

#include "cache.h"
#include "gpio_driver.h"
#include "spi_ll.h"
#include "sys_hal.h"

#define TAG "usb_ls_snif"
#define LOGI(...) BK_LOGI(TAG, ##__VA_ARGS__)
#define LOGW(...) BK_LOGW(TAG, ##__VA_ARGS__)
#define LOGE(...) BK_LOGE(TAG, ##__VA_ARGS__)

/* 16 KB circular DMA buffer per SPI channel (8 KB per half-buffer).
 * At 13.333 MHz (1.667 MB/s per channel), each 8 KB half-buffer spans ~4.915 ms. */
#define SNIF_RING_BYTES   16384U
#define SNIF_HALF_BYTES   (SNIF_RING_BYTES / 2U)

static uint8_t s_dp_ring[SNIF_RING_BYTES] __attribute__((aligned(32)));
static uint8_t s_dm_ring[SNIF_RING_BYTES] __attribute__((aligned(32)));

static dma_id_t          s_dp_dma = DMA_ID_MAX;
static dma_id_t          s_dm_dma = DMA_ID_MAX;
static beken_semaphore_t s_half_sema = NULL;
static beken_thread_t    s_worker_thread = NULL;

static volatile bool     s_running = false;
static volatile bool     s_stop_req = false;
static volatile bool     s_raw_dump = false;
static volatile uint8_t  s_half0_mask = 0U;
static volatile uint8_t  s_half1_mask = 0U;
static volatile uint8_t  s_ready_bitmap = 0U; /* bit0: half0 ready, bit1: half1 ready */

static volatile uint32_t s_dma_half_irqs = 0U;
static volatile uint32_t s_dma_full_irqs = 0U;
static volatile uint32_t s_dma_pairs_processed = 0U;
static volatile uint32_t s_dma_pairs_dropped = 0U;
static volatile uint32_t s_spi_overflow_resyncs = 0U;
static volatile uint8_t  s_last_dp_byte = 0U;
static volatile uint8_t  s_last_dm_byte = 0U;
static volatile bool     s_swap_dp_dm = false;
static volatile bool     s_polarity_locked = false;

static usb_ls_decoder_t       s_dec;
static usb_ls_hid_report_cb_t s_hid_cb = NULL;
static void                  *s_hid_ctx = NULL;

static inline spi_hw_t *snif_spi_hw(uint8_t spi_id)
{
    return (spi_hw_t *)SPI_LL_REG_BASE(spi_id);
}

static void on_raw_pkt_dump(const uint8_t *pkt, size_t pkt_len, bool crc_ok, void *user_ctx)
{
    (void)user_ctx;
    if (!s_raw_dump || pkt == NULL || pkt_len == 0U) {
        return;
    }
    if (pkt[0] == USB_PID_NAK && crc_ok) {
        return; /* Suppress noisy NAK floods during raw dump */
    }
    char hex[64];
    size_t pos = 0U;
    for (size_t i = 0U; i < pkt_len && pos + 4U < sizeof(hex); ++i) {
        int n = snprintf(&hex[pos], sizeof(hex) - pos, "%02X ", (unsigned)pkt[i]);
        if (n > 0) {
            pos += (size_t)n;
        }
    }
    LOGI("PKT[%u] %s: %s\r\n", (unsigned)pkt_len, crc_ok ? "OK" : "ERR", hex);
}

static void snif_setup_input_pin(int gpio, gpio_dev_t dev)
{
    gpio_id_t pin = (gpio_id_t)gpio;
    gpio_dev_unmap(pin);
    bk_gpio_disable_pull(pin); /* High-Z passive T-tap: never load USB D+/D- */
    (void)gpio_dev_map(pin, dev);
}

static void snif_configure_spi(uint8_t spi_id, bool is_master)
{
    spi_hw_t *hw = snif_spi_hw(spi_id);

    if (spi_id == 0U) {
        bk_pm_clock_ctrl(CLK_PWR_ID_SPI0, CLK_PWR_CTRL_PWR_UP);
    } else {
        bk_pm_clock_ctrl(CLK_PWR_ID_SPI1, CLK_PWR_CTRL_PWR_UP);
    }
    /* 160 MHz core clock gives 12x internal oversampling margin for 13.33 MHz Slave SCK. */
    sys_hal_spi_select_clock((spi_id_t)spi_id, SPI_CLK_160MHZ);

    hw->global_ctrl.soft_reset = 1U;
    hw->global_ctrl.clk_gate_bypass = 1U; /* Keep SPI DMA request logic un-gated */

    hw->ctrl.v = 0U;
    hw->ctrl.master_en = is_master ? 1U : 0U;
    hw->ctrl.wire3_en = 1U;      /* 3-wire: free-running SCK, no CSN needed */
    hw->ctrl.bit_width = 0U;     /* 8-bit */
    hw->ctrl.lsb_first_en = 1U;  /* LSB first: bit 0 = earliest sample */
    hw->ctrl.cpol = 0U;          /* Mode 0: sample on SCK rising edge */
    hw->ctrl.cpha = 0U;
    hw->ctrl.clk_rate = is_master ? USB_LS_SNIFFER_SPI_CLK_DIV : 0U;
    hw->ctrl.rx_fifo_int_level = 0U;
    hw->ctrl.byte_interval = 0U;
    if (is_master) {
        spi_ll_set_rx_sample_edge(hw, 0U); /* 1st posedge: aligns with SPI1 Slave Mode 0 */
    }

    hw->cfg.v = 0U;
    hw->cfg.rx_trans_len = 0U;   /* 0 = continuous unlimited RX for GDMA Repeat */

    hw->int_status.rx_fifo_clr = 1U;
    hw->int_status.tx_fifo_clr = 1U;
    spi_ll_clear_int_status(hw);
}

static void snif_arm_spi_pair(void)
{
    spi_hw_t *hw0 = snif_spi_hw(0U);
    spi_hw_t *hw1 = snif_spi_hw(1U);

    hw0->int_status.rx_fifo_clr = 1U;
    hw1->int_status.rx_fifo_clr = 1U;
    spi_ll_clear_int_status(hw0);
    spi_ll_clear_int_status(hw1);

    /* Arm SPI1 Slave FIRST so it sees the very first SCK edge when SPI0 Master starts! */
    hw1->ctrl.enable = 1U;
    hw1->cfg.rx_en = 1U;
    __DSB();

    hw0->ctrl.enable = 1U;
    hw0->cfg.rx_en = 1U;
    __DSB();
}

static void snif_disarm_spi_pair(void)
{
    spi_hw_t *hw0 = snif_spi_hw(0U);
    spi_hw_t *hw1 = snif_spi_hw(1U);

    hw0->cfg.rx_en = 0U;
    hw1->cfg.rx_en = 0U;
    hw0->ctrl.enable = 0U;
    hw1->ctrl.enable = 0U;
}

static void snif_dma_half_isr(dma_id_t id)
{
    uint8_t bit = (id == s_dp_dma) ? 0x01U : 0x02U;
    s_dma_half_irqs++;
    s_half0_mask |= bit;
    if (s_half0_mask == 0x03U) {
        s_half0_mask = 0U;
        if ((s_ready_bitmap & 0x01U) != 0U) {
            s_dma_pairs_dropped++;
        }
        s_ready_bitmap |= 0x01U;
        if (s_half_sema != NULL) {
            (void)rtos_set_semaphore(&s_half_sema);
        }
    }
}

static void snif_dma_full_isr(dma_id_t id)
{
    uint8_t bit = (id == s_dp_dma) ? 0x01U : 0x02U;
    s_dma_full_irqs++;
    s_half1_mask |= bit;
    if (s_half1_mask == 0x03U) {
        s_half1_mask = 0U;
        if ((s_ready_bitmap & 0x02U) != 0U) {
            s_dma_pairs_dropped++;
        }
        s_ready_bitmap |= 0x02U;
        if (s_half_sema != NULL) {
            (void)rtos_set_semaphore(&s_half_sema);
        }
    }
}

static int snif_setup_rx_dma(dma_id_t chan,
                             dma_dev_t src_dev,
                             spi_hw_t *spi_hw,
                             uint8_t *ring_buf)
{
    dma_config_t cfg;
    memset(&cfg, 0, sizeof(cfg));

    cfg.mode = DMA_WORK_MODE_REPEAT;
    cfg.chan_prio = 0;
    cfg.trans_type = DMA_TRANS_DEFAULT;

    cfg.src.dev = src_dev;
    cfg.src.width = DMA_DATA_WIDTH_8BITS;
    cfg.src.addr_inc_en = DMA_ADDR_INC_DISABLE;
    cfg.src.addr_loop_en = DMA_ADDR_LOOP_DISABLE;
    cfg.src.start_addr = (uint32_t)(uintptr_t)&spi_hw->data.v;
    cfg.src.end_addr = (uint32_t)(uintptr_t)&spi_hw->data.v + 4U;

    cfg.dst.dev = DMA_DEV_DTCM;
    cfg.dst.width = DMA_DATA_WIDTH_32BITS;
    cfg.dst.addr_inc_en = DMA_ADDR_INC_ENABLE;
    cfg.dst.addr_loop_en = DMA_ADDR_LOOP_ENABLE;
    cfg.dst.start_addr = (uint32_t)(uintptr_t)ring_buf;
    cfg.dst.end_addr = (uint32_t)(uintptr_t)ring_buf + SNIF_RING_BYTES;

    if (bk_dma_init(chan, &cfg) != BK_OK) {
        return -1;
    }
    if (bk_dma_set_transfer_len(chan, SNIF_RING_BYTES) != BK_OK) {
        return -2;
    }
    (void)bk_dma_register_isr(chan, snif_dma_half_isr, snif_dma_full_isr);
    (void)bk_dma_enable_half_finish_interrupt(chan);
    (void)bk_dma_enable_finish_interrupt(chan);
#if CONFIG_SPE
    (void)bk_dma_set_dest_sec_attr(chan, DMA_ATTR_SEC);
    (void)bk_dma_set_src_sec_attr(chan, DMA_ATTR_SEC);
#endif
    return 0;
}

static int snif_hw_start_locked(void)
{
    snif_disarm_spi_pair();

    if (s_dp_dma < DMA_ID_MAX) {
        (void)bk_dma_stop(s_dp_dma);
    }
    if (s_dm_dma < DMA_ID_MAX) {
        (void)bk_dma_stop(s_dm_dma);
    }

    s_half0_mask = 0U;
    s_half1_mask = 0U;
    s_ready_bitmap = 0U;
    s_polarity_locked = false;
    s_dma_pairs_processed = 0U;
    s_dma_pairs_dropped = 0U;

    /* SPI0 Master drives 13.333 MHz SCK (GPIO35 -> GPIO36) and samples MISO (GPIO33).
     * SPI1 Slave receives the same SCK (GPIO36) and samples MOSI (GPIO34) with 0-bit skew. */
    snif_setup_input_pin(USB_LS_SNIFFER_DP_GPIO, GPIO_DEV_SPI0_MISO);
    snif_setup_input_pin(USB_LS_SNIFFER_DM_GPIO, GPIO_DEV_SPI1_MOSI);
    snif_setup_input_pin(USB_LS_SNIFFER_SCK0_GPIO, GPIO_DEV_SPI0_SCK);
    bk_gpio_set_capacity((gpio_id_t)USB_LS_SNIFFER_SCK0_GPIO, GPIO_DRIVER_CAPACITY_3);
    snif_setup_input_pin(USB_LS_SNIFFER_SCK1_GPIO, GPIO_DEV_SPI1_SCK);

    snif_configure_spi(0U, true);
    snif_configure_spi(1U, false);
    usb_ls_decoder_set_sample_rate(&s_dec, USB_LS_SNIFFER_CLK_HZ);

    memset(s_dp_ring, 0x00, sizeof(s_dp_ring));
    memset(s_dm_ring, 0xFF, sizeof(s_dm_ring));
    bk_dcache_clean_for_producer(s_dp_ring, sizeof(s_dp_ring));
    bk_dcache_clean_for_producer(s_dm_ring, sizeof(s_dm_ring));

    if (snif_setup_rx_dma(s_dp_dma, DMA_DEV_GSPI0_RX, snif_spi_hw(0U), s_dp_ring) != 0 ||
        snif_setup_rx_dma(s_dm_dma, DMA_DEV_GSPI1_RX, snif_spi_hw(1U), s_dm_ring) != 0) {
        LOGE("snif_setup_rx_dma failed\r\n");
        return -1;
    }

    /* Arm both DMA channels, then SPI1 Slave, then SPI0 Master -> 0-bit phase skew. */
    (void)bk_dma_start(s_dp_dma);
    (void)bk_dma_start(s_dm_dma);
    snif_arm_spi_pair();
    return 0;
}

static void snif_worker_task(void *arg)
{
    (void)arg;
    while (!s_stop_req) {
        if (rtos_get_semaphore(&s_half_sema, 50) != BK_OK) {
            continue;
        }
        if (s_stop_req) {
            break;
        }

        /* Check hardware SPI RX overflow: any overflow can slip SPI0 vs SPI1 bit phase. */
        spi_hw_t *hw0 = snif_spi_hw(0U);
        spi_hw_t *hw1 = snif_spi_hw(1U);
        if (hw0->int_status.rx_overflow_int || hw1->int_status.rx_overflow_int) {
            s_spi_overflow_resyncs++;
            (void)snif_hw_start_locked();
            continue;
        }

        for (uint8_t half = 0U; half < 2U; ++half) {
            uint8_t mask = (uint8_t)(1U << half);
            uint32_t flags = rtos_enter_critical();
            bool ready = ((s_ready_bitmap & mask) != 0U);
            if (ready) {
                s_ready_bitmap &= (uint8_t)(~mask);
            }
            rtos_exit_critical(flags);

            if (!ready) {
                continue;
            }

            uint8_t *ch0_ptr = &s_dp_ring[half * SNIF_HALF_BYTES];
            uint8_t *ch1_ptr = &s_dm_ring[half * SNIF_HALF_BYTES];
            bk_dcache_invalidate_for_consumer(ch0_ptr, SNIF_HALF_BYTES);
            bk_dcache_invalidate_for_consumer(ch1_ptr, SNIF_HALF_BYTES);

            /* Auto-detect D+/D- polarity on the first clean idle half-buffer:
             * USB Low-Speed Idle (J) has D+ = 0 (0x00) and D- = 1 (0xFF). */
            if (!s_polarity_locked && s_dma_pairs_processed >= 2U) {
                uint32_t c0_ff = 0U, c0_00 = 0U, c1_ff = 0U, c1_00 = 0U;
                for (size_t k = 0U; k < SNIF_HALF_BYTES; k += 16U) {
                    if (ch0_ptr[k] == 0xFFU) c0_ff++;
                    else if (ch0_ptr[k] == 0x00U) c0_00++;
                    if (ch1_ptr[k] == 0xFFU) c1_ff++;
                    else if (ch1_ptr[k] == 0x00U) c1_00++;
                }
                if (c0_ff > 150U && c1_00 > 150U) {
                    s_swap_dp_dm = true;
                    s_polarity_locked = true;
                    LOGI("Auto-detected D+/D- swap: GPIO%d=D-, GPIO%d=D+\r\n",
                         USB_LS_SNIFFER_DP_GPIO, USB_LS_SNIFFER_DM_GPIO);
                } else if (c0_00 > 150U && c1_ff > 150U) {
                    s_swap_dp_dm = false;
                    s_polarity_locked = true;
                    LOGI("Auto-detected D+/D- normal: GPIO%d=D+, GPIO%d=D-\r\n",
                         USB_LS_SNIFFER_DP_GPIO, USB_LS_SNIFFER_DM_GPIO);
                }
            }

            const uint8_t *dp_ptr = s_swap_dp_dm ? ch1_ptr : ch0_ptr;
            const uint8_t *dm_ptr = s_swap_dp_dm ? ch0_ptr : ch1_ptr;

            s_last_dp_byte = dp_ptr[SNIF_HALF_BYTES - 1U];
            s_last_dm_byte = dm_ptr[SNIF_HALF_BYTES - 1U];
            usb_ls_decoder_feed(&s_dec, dp_ptr, dm_ptr, SNIF_HALF_BYTES);
            s_dma_pairs_processed++;
        }
    }

    s_worker_thread = NULL;
    rtos_delete_thread(NULL);
}

int usb_ls_sniffer_start(usb_ls_hid_report_cb_t hid_cb, void *hid_ctx)
{
    if (s_running) {
        return 0;
    }

    s_hid_cb = hid_cb;
    s_hid_ctx = hid_ctx;
    s_stop_req = false;
    s_dma_half_irqs = 0U;
    s_dma_full_irqs = 0U;
    s_dma_pairs_processed = 0U;
    s_dma_pairs_dropped = 0U;
    s_spi_overflow_resyncs = 0U;

    usb_ls_decoder_init(&s_dec, 9U, hid_cb, hid_ctx);
    usb_ls_decoder_set_sample_rate(&s_dec, USB_LS_SNIFFER_CLK_HZ);
    usb_ls_decoder_set_raw_cb(&s_dec, on_raw_pkt_dump, NULL);

    if (s_half_sema == NULL) {
        if (rtos_init_semaphore(&s_half_sema, 8) != BK_OK) {
            LOGE("init sniffer semaphore failed\r\n");
            return -1;
        }
    }

    s_dp_dma = bk_dma_alloc(DMA_DEV_GSPI0_RX);
    s_dm_dma = bk_dma_alloc(DMA_DEV_GSPI1_RX);
    if (s_dp_dma >= DMA_ID_MAX || s_dm_dma >= DMA_ID_MAX) {
        LOGE("alloc dual SPI RX GDMA failed (dp=%d dm=%d)\r\n", (int)s_dp_dma, (int)s_dm_dma);
        usb_ls_sniffer_stop();
        return -2;
    }

    if (snif_hw_start_locked() != 0) {
        usb_ls_sniffer_stop();
        return -3;
    }

    /* Lower numerical value = higher priority in Beken RTOS (DEFAULT_WORKER=6, APP=7).
     * Run decoder above LVGL/app tasks so 8 KB half-buffers (~4.9 ms) are never dropped. */
    if (rtos_create_thread(&s_worker_thread,
                           BEKEN_DEFAULT_WORKER_PRIORITY - 2,
                           "usb_ls_dec",
                           (beken_thread_function_t)snif_worker_task,
                           4096,
                           NULL) != BK_OK) {
        LOGE("create usb_ls_dec worker thread failed\r\n");
        usb_ls_sniffer_stop();
        return -4;
    }

    s_running = true;
    LOGI("Dual-SPI USB LS sniffer started: SCK=GPIO%d->GPIO%d(13.33MHz) DATA=GPIO%d/GPIO%d(auto) DMA=%d/%d\r\n",
         USB_LS_SNIFFER_SCK0_GPIO, USB_LS_SNIFFER_SCK1_GPIO,
         USB_LS_SNIFFER_DP_GPIO, USB_LS_SNIFFER_DM_GPIO,
         (int)s_dp_dma, (int)s_dm_dma);
    return 0;
}

void usb_ls_sniffer_stop(void)
{
    s_stop_req = true;
    s_running = false;
    snif_disarm_spi_pair();

    if (s_half_sema != NULL) {
        (void)rtos_set_semaphore(&s_half_sema);
    }
    for (int i = 0; i < 20 && s_worker_thread != NULL; ++i) {
        rtos_delay_milliseconds(10);
    }

    if (s_dp_dma < DMA_ID_MAX) {
        (void)bk_dma_stop(s_dp_dma);
        (void)bk_dma_deinit(s_dp_dma);
        (void)bk_dma_free(DMA_DEV_GSPI0_RX, s_dp_dma);
        s_dp_dma = DMA_ID_MAX;
    }
    if (s_dm_dma < DMA_ID_MAX) {
        (void)bk_dma_stop(s_dm_dma);
        (void)bk_dma_deinit(s_dm_dma);
        (void)bk_dma_free(DMA_DEV_GSPI1_RX, s_dm_dma);
        s_dm_dma = DMA_ID_MAX;
    }
}

int usb_ls_sniffer_restart(void)
{
    if (!s_running) {
        return usb_ls_sniffer_start(s_hid_cb, s_hid_ctx);
    }
    usb_ls_decoder_reset(&s_dec);
    usb_ls_decoder_set_raw_cb(&s_dec, on_raw_pkt_dump, NULL);
    return snif_hw_start_locked();
}

void usb_ls_sniffer_set_raw_dump(bool enable)
{
    s_raw_dump = enable;
}

void usb_ls_sniffer_set_require_ack(bool require_ack)
{
    usb_ls_decoder_set_require_ack(&s_dec, require_ack);
}

void usb_ls_sniffer_get_status(usb_ls_sniffer_status_t *out)
{
    if (out == NULL) {
        return;
    }
    memset(out, 0, sizeof(*out));
    out->running = s_running;
    out->polarity_swapped = s_swap_dp_dm;
    out->sample_clk_hz = USB_LS_SNIFFER_CLK_HZ;
    out->dma_half_irqs = s_dma_half_irqs;
    out->dma_full_irqs = s_dma_full_irqs;
    out->dma_pairs_processed = s_dma_pairs_processed;
    out->dma_pairs_dropped = s_dma_pairs_dropped;
    out->spi_overflow_resyncs = s_spi_overflow_resyncs;
    out->last_dp_byte = s_last_dp_byte;
    out->last_dm_byte = s_last_dm_byte;
    out->dec = s_dec.stats;
}

#else /* !KEY_MATE_EVB_LS_SNIFFER */

int usb_ls_sniffer_start(usb_ls_hid_report_cb_t hid_cb, void *hid_ctx)
{
    (void)hid_cb;
    (void)hid_ctx;
    return -1;
}

void usb_ls_sniffer_stop(void) {}

int usb_ls_sniffer_restart(void)
{
    return -1;
}

void usb_ls_sniffer_set_raw_dump(bool enable)
{
    (void)enable;
}

void usb_ls_sniffer_set_require_ack(bool require_ack)
{
    (void)require_ack;
}

void usb_ls_sniffer_get_status(usb_ls_sniffer_status_t *out)
{
    (void)out;
}

#endif /* KEY_MATE_EVB_LS_SNIFFER */
