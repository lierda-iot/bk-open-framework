/* SPDX-License-Identifier: Apache-2.0 */
/*
 * CH390D SPI Ethernet driver for BK Open Framework.
 */
#include "common/bk_include.h"

#include <string.h>
#include <os/os.h>
#include <os/mem.h>
#include <driver/spi.h>
#include <driver/gpio.h>
#include <driver/hal/hal_spi_types.h>
#include <driver/hal/hal_gpio_types.h>
#include "gpio_driver.h"
#include "sys_driver.h"

extern void bk_task_wdt_feed(void);

#include "lwip/opt.h"
#include "lwip/def.h"
#include "lwip/mem.h"
#include "lwip/pbuf.h"
#include "lwip/sys.h"
#include "lwip/tcpip.h"
#include "lwip/netifapi.h"
#include "lwip/dhcp.h"
#include "netif/etharp.h"
#ifdef CONFIG_IPV6
#include "lwip/ethip6.h"
#endif

#include "ch390_regs.h"
#include "bk_ch390.h"
#include "ch390_bus.h"

#if !CONFIG_SOC_BK7239N
#error "CH390 polling backend currently supports BK7239N only"
#endif

#define TAG "ch390"

/* SPI controller registers used by the polling transaction backend */
#define CH390_SPI_REG_BASE       SOC_SPI_REG_BASE
#define CH390_SPI_CFG_REG        (*(volatile uint32_t *)(CH390_SPI_REG_BASE + 0x05U * 4U))
#define CH390_SPI_CTRL_REG       (*(volatile uint32_t *)(CH390_SPI_REG_BASE + 4U * 4U))
#define CH390_SPI_CTRL_IRQ_MASK  0xf0U

#define BK_LOGI_LN(tag, format, ...) BK_LOGI(tag, "[%s:%d] " format, __func__, __LINE__, ##__VA_ARGS__)
#define CH390_LOG_INTERVAL_MS 1000U


#define CH390_SPI_PORT   ((spi_id_t)s_config.spi_id)
#define CH390_INT_PIN    ((gpio_id_t)s_config.int_gpio)
#define CH390_RST_PIN    ((gpio_id_t)s_config.rst_gpio)
#define CH390_RX_TASK_STACK  (4096)
#define CH390_RX_TASK_PRIO   (4)

/* Private state */
static struct netif s_ch390_netif;
static beken_semaphore_t s_rx_sem;
static beken_mutex_t s_spi_mutex;
static beken_thread_t s_rx_task;
static uint8_t s_mac_addr[6];
static volatile bool s_running;
static volatile bool s_link_up;
static volatile bool s_initialized;
static bool s_spi_ready, s_netif_added, s_gpio_ready;
static beken_semaphore_t s_exit_sem;
static bk_ch390_config_t s_config;
static volatile bk_err_t s_io_error;
static volatile uint32_t s_io_error_count;
static volatile uint32_t s_rx_drop_count;
static volatile uint32_t s_tx_drop_count;
static volatile uint32_t s_rx_packet_count;
static volatile uint32_t s_tx_packet_count;
static volatile uint32_t s_irq_count;
static uint32_t s_rx_log_ms;
static uint32_t s_tx_log_ms;
static uint32_t s_link_log_ms;
static struct netif *s_previous_default;
static uint8_t s_tx_buffer[CH390_TX_MAX_FRAME_LEN];

/* --- SPI low-level --- */

/* CS pin manual control - BK SPI driver's auto CS releases between calls,
 * but CH390D requires CS held low for entire read transaction */
#define CH390_CS_PIN  ((gpio_id_t)s_config.cs_gpio)

static bool ch390_log_allowed(uint32_t *last_ms)
{
    uint32_t now = rtos_get_time();
    if (*last_ms == 0U || ch390_deadline_expired(*last_ms, now, CH390_LOG_INTERVAL_MS)) {
        *last_ms = now ? now : 1U;
        return true;
    }
    return false;
}

static void ch390_record_io_error(bk_err_t error, uint8_t command,
                                  size_t length, const char *reason)
{
    if (s_io_error != BK_OK) return;
    s_io_error = error;
    s_io_error_count++;
    BK_LOGE(TAG, "SPI error cmd=0x%02x len=%u: %s (%d); latching I/O fault\n",
            command, (unsigned)length, reason, error);
}

static bk_err_t ch390_cs_init(void)
{
    /* Manual CS must remain asserted over the whole command and payload. */
    bk_err_t ret = gpio_dev_unmap(CH390_CS_PIN);
    if (ret != BK_OK) return ret;
    gpio_config_t cs_cfg = {0};
    cs_cfg.io_mode = GPIO_OUTPUT_ENABLE;
    cs_cfg.pull_mode = GPIO_PULL_UP_EN;
    ret = bk_gpio_set_config(CH390_CS_PIN, &cs_cfg);
    if (ret != BK_OK) return ret;
    return bk_gpio_set_output_high(CH390_CS_PIN);
}

static inline void ch390_cs_low(void)
{
    bk_gpio_set_output_low(CH390_CS_PIN);
}

static inline void ch390_cs_high(void)
{
    bk_gpio_set_output_high(CH390_CS_PIN);
}

/* --- Bus backend --- */

static uint32_t bus_read(void *ctx, unsigned reg)
{
    (void)ctx;
    return *(volatile uint32_t *)(CH390_SPI_REG_BASE + reg * 4U);
}

static void bus_write(void *ctx, unsigned reg, uint32_t value)
{
    (void)ctx;
    *(volatile uint32_t *)(CH390_SPI_REG_BASE + reg * 4U) = value;
}

static uint32_t bus_now(void *ctx)
{
    (void)ctx;
    return rtos_get_time();
}

static void bus_select(void *ctx, bool active)
{
    (void)ctx;
    if (active) ch390_cs_low(); else ch390_cs_high();
}

static ch390_bus_t s_bus = {NULL, bus_read, bus_write, bus_now, bus_select, 20};

static bk_err_t ch390_hw_reset(void)
{
    gpio_config_t rst_cfg = {0};
    rst_cfg.io_mode = GPIO_OUTPUT_ENABLE;
    rst_cfg.pull_mode = GPIO_PULL_UP_EN;
    bk_err_t ret = gpio_dev_unmap(CH390_RST_PIN);
    if (ret != BK_OK) return ret;
    ret = bk_gpio_set_config(CH390_RST_PIN, &rst_cfg);
    if (ret != BK_OK) return ret;
    ret = bk_gpio_set_output_low(CH390_RST_PIN);
    if (ret != BK_OK) return ret;
    rtos_delay_milliseconds(50);
    ret = bk_gpio_set_output_high(CH390_RST_PIN);
    if (ret != BK_OK) return ret;
    rtos_delay_milliseconds(50);
    return BK_OK;
}

static bk_err_t ch390_spi_init(void)
{
    spi_config_t cfg = {0};
    cfg.role = SPI_ROLE_MASTER;
    cfg.bit_width = SPI_BIT_WIDTH_8BITS;
    cfg.polarity = SPI_POLARITY_LOW;
    cfg.phase = SPI_PHASE_1ST_EDGE;
    cfg.wire_mode = SPI_4WIRE_MODE;
    cfg.baud_rate = s_config.clock_hz;
    cfg.bit_order = SPI_MSB_FIRST;
    /* This backend polls exclusively; do not allocate application DMA channels. */

    bk_err_t ret = bk_spi_driver_init();
    if (ret != BK_OK) {
        BK_LOGE(TAG, "spi_driver_init failed: %d\n", ret);
        return ret;
    }

    ret = bk_spi_init(CH390_SPI_PORT, &cfg);
    if (ret != BK_OK)
        return ret;

    s_spi_ready = true;
    /* Finish-int bits must stay set for the hardware to latch TX/RX finish
     * status, so mask the SPI interrupt at the system controller instead of
     * clearing those bits. The SDK SPI ISR would otherwise clear the flags
     * before this polling backend observes them. */
    CH390_SPI_CTRL_REG &= ~CH390_SPI_CTRL_IRQ_MASK;
    sys_drv_int_disable(SPI_INTERRUPT_CTRL_BIT);

    /* Take over CS pin from SPI peripheral to manual GPIO control */
    return ch390_cs_init();
}

/* The first failing transaction latches an error until reinitialization. */
static void ch390_transfer(uint8_t command, const uint8_t *tx, uint8_t *rx, size_t length)
{
    if (s_io_error != BK_OK) return;
    ch390_bus_result_t result = ch390_bus_transfer(&s_bus, command, tx, rx, length);
    if (result != CH390_BUS_OK) {
        bk_err_t error = result == CH390_BUS_TIMEOUT ? BK_ERR_TIMEOUT : BK_FAIL;
        ch390_record_io_error(error, command, length,
                              result == CH390_BUS_TIMEOUT ? "transfer timeout" : "invalid transfer");
    }
}

static uint8_t ch390_reg_read(uint8_t reg)
{
    uint8_t val = 0;
    ch390_transfer(CH390_SPI_RD | reg, NULL, &val, 1);
    return val;
}

/* Polling-based register write (2 bytes, fast) */
static void ch390_reg_write(uint8_t reg, uint8_t val)
{
    ch390_transfer(CH390_SPI_WR | reg, &val, NULL, 1);
}

/* Polling-based FIFO read (RX doesn't need DMA optimization) */
static void ch390_fifo_read(uint8_t *buf, uint16_t len)
{
    ch390_transfer(CH390_SPI_RD_BURST, NULL, buf, len);
}

/* --- Chip operations --- */

static bk_err_t ch390_reset(void)
{
    ch390_reg_write(CH390_NCR, NCR_RST);
    rtos_delay_milliseconds(10);

    int retry = 100;
    while (retry--) {
        uint8_t ncr = ch390_reg_read(CH390_NCR);
        if (s_io_error != BK_OK) return s_io_error;
        if (!(ncr & NCR_RST)) {
            /* CH390H/D: PHY is powered down after software reset.
             * Write GPR=0x00 to power on the internal PHY. */
            ch390_reg_write(CH390_GPR, 0x00);
            rtos_delay_milliseconds(20);
            return s_io_error;
        }
        rtos_delay_milliseconds(1);
    }
    BK_LOGE(TAG, "reset timeout\n");
    return BK_FAIL;
}

static bk_err_t ch390_verify_id(void)
{
    uint8_t pid_h = ch390_reg_read(CH390_PIDH);
    uint8_t pid_l = ch390_reg_read(CH390_PIDL);
    if (s_io_error != BK_OK) return s_io_error;
    if (pid_h != CH390_CHIP_ID) {
        BK_LOGE(TAG, "unexpected PID 0x%02x%02x\n", pid_h, pid_l);
        return BK_FAIL;
    }
    return BK_OK;
}

static bool ch390_mac_is_valid(const uint8_t mac[6])
{
    bool all_zero = true;
    bool all_ff = true;
    for (size_t i = 0; i < 6U; ++i) {
        if (mac[i] != 0x00U) all_zero = false;
        if (mac[i] != 0xFFU) all_ff = false;
    }
    return !all_zero && !all_ff && !(mac[0] & 0x01U);
}

static bk_err_t ch390_read_mac(uint8_t *mac)
{
    for (int i = 0; i < 6; i++)
        mac[i] = ch390_reg_read(CH390_PAR + i);
    if (s_io_error != BK_OK) return s_io_error;
    if (!ch390_mac_is_valid(mac)) {
        BK_LOGE(TAG, "invalid MAC %02x:%02x:%02x:%02x:%02x:%02x\n",
                mac[0], mac[1], mac[2], mac[3], mac[4], mac[5]);
        return BK_FAIL;
    }
    return BK_OK;
}

/* --- TX / RX --- */

static err_t ch390_linkoutput(struct netif *netif, struct pbuf *p)
{
    (void)netif;
    uint16_t len = p->tot_len;
    if (len == 0U || len > CH390_TX_MAX_FRAME_LEN) return ERR_VAL;

    rtos_lock_mutex(&s_spi_mutex);
    if (!s_running || s_io_error != BK_OK) {
        rtos_unlock_mutex(&s_spi_mutex);
        return ERR_IF;
    }

    /* Wait for CH390 to accept previous TX (TCR_TXREQ clears when ready) */
    const uint32_t start = rtos_get_time();
    bool ready = false;
    unsigned spins = 0;
    do {
        uint8_t tcr = ch390_reg_read(CH390_TCR);
        if (s_io_error != BK_OK) {
            rtos_unlock_mutex(&s_spi_mutex);
            return ERR_IF;
        }
        if (!(tcr & TCR_TXREQ)) {
            ready = true;
            break;
        }
        /* Poll briefly first: short frames/ACKs finish in microseconds, so a
         * blind 1 ms sleep here caps TCP throughput. */
        if (++spins >= 16U)
            rtos_delay_milliseconds(1);
    } while (!ch390_deadline_expired(start, rtos_get_time(), 20));
    if (!ready) {
        ++s_tx_drop_count;
        ch390_reg_write(CH390_TCR, 0x00);
        ch390_reg_write(CH390_NSR, NSR_TX1END | NSR_TX2END);
        rtos_delay_milliseconds(1);
        if (s_io_error != BK_OK) {
            rtos_unlock_mutex(&s_spi_mutex);
            return ERR_IF;
        }
        uint8_t tcr = ch390_reg_read(CH390_TCR);
        if (s_io_error != BK_OK) {
            rtos_unlock_mutex(&s_spi_mutex);
            return ERR_IF;
        }
        if (!(tcr & TCR_TXREQ)) {
            if (ch390_log_allowed(&s_tx_log_ms))
                BK_LOGE(TAG, "TX completion timeout; controller recovered, packet dropped\n");
            rtos_unlock_mutex(&s_spi_mutex);
            return ERR_TIMEOUT;
        }
        ch390_record_io_error(BK_ERR_TIMEOUT, CH390_TCR, 0U,
                              "TX completion timeout; controller stuck");
        rtos_unlock_mutex(&s_spi_mutex);
        return ERR_TIMEOUT;
    }
    /* Clear any TX completion flags */
    ch390_reg_write(CH390_NSR, NSR_TX1END | NSR_TX2END);

    ch390_reg_write(CH390_TXPLL, len & 0xFF);
    ch390_reg_write(CH390_TXPLH, (len >> 8) & 0xFF);

    if (pbuf_copy_partial(p, s_tx_buffer, len, 0) != len) {
        ++s_tx_drop_count;
        rtos_unlock_mutex(&s_spi_mutex);
        return ERR_BUF;
    }
    ch390_transfer(CH390_SPI_WR_BURST, s_tx_buffer, NULL, len);
    ch390_reg_write(CH390_TCR, TCR_TXREQ);
    err_t result = ERR_OK;
    if (s_io_error != BK_OK) {
        ++s_tx_drop_count;
        result = ERR_IF;
    } else {
        ++s_tx_packet_count;
    }
    rtos_unlock_mutex(&s_spi_mutex);
    return result;
}

static void ch390_rx_drain(uint16_t length)
{
    uint8_t dummy[64];
    while (length > 0U && s_io_error == BK_OK) {
        uint16_t chunk = length > sizeof(dummy) ? (uint16_t)sizeof(dummy) : length;
        ch390_fifo_read(dummy, chunk);
        length = (uint16_t)(length - chunk);
    }
}

static struct pbuf *ch390_rx_one(void)
{
    uint8_t hdr[CH390_RX_HDR_LEN] = {0};
    ch390_fifo_read(hdr, CH390_RX_HDR_LEN);
    if (s_io_error != BK_OK) return NULL;
    uint16_t pkt_len = 0;
    ch390_rx_result_t rx_status = ch390_rx_parse(hdr, &pkt_len);
    if (rx_status == CH390_RX_NOT_READY || rx_status == CH390_RX_INVALID_ARG)
        return NULL;
    if (rx_status == CH390_RX_BAD_LENGTH) {
        ++s_rx_drop_count;
        if (ch390_log_allowed(&s_rx_log_ms))
            BK_LOGW(TAG, "drop RX frame: invalid header/len [%02x %02x %02x %02x]\n",
                    hdr[0], hdr[1], hdr[2], hdr[3]);
        ch390_reg_write(CH390_RCR, 0);
        rtos_delay_milliseconds(1);
        ch390_reg_write(CH390_RCR, RCR_RXEN | RCR_ALL | RCR_DIS_CRC | RCR_DIS_LONG);
        return NULL;
    }
    if (rx_status == CH390_RX_BAD_STATUS) {
        ++s_rx_drop_count;
        if (ch390_log_allowed(&s_rx_log_ms))
            BK_LOGW(TAG, "drop RX frame: status=0x%02x len=%u\n", hdr[1], pkt_len);
        ch390_rx_drain(pkt_len);
        return NULL;
    }

    struct pbuf *p = pbuf_alloc(PBUF_RAW, pkt_len, PBUF_RAM);
    if (p == NULL) {
        ++s_rx_drop_count;
        if (ch390_log_allowed(&s_rx_log_ms))
            BK_LOGE(TAG, "RX pbuf alloc failed, len=%u\n", pkt_len);
        ch390_rx_drain(pkt_len);
        return NULL;
    }

    uint16_t offset = 0;
    for (struct pbuf *q = p; q != NULL; q = q->next) {
        uint16_t to_read = q->len;
        if (offset + to_read > pkt_len)
            to_read = pkt_len - offset;
        ch390_fifo_read(q->payload, to_read);
        offset += to_read;
    }
    if (offset < pkt_len)
        ch390_rx_drain((uint16_t)(pkt_len - offset));

    if (s_io_error != BK_OK) {
        pbuf_free(p);
        return NULL;
    }
    pbuf_realloc(p, pkt_len - CH390_RX_CRC_LEN);
    ++s_rx_packet_count;
    return p;
}

/* --- RX task and interrupt --- */

static void ch390_int_isr(gpio_id_t id)
{
    (void)id;
    ++s_irq_count;
    if (s_rx_sem)
        rtos_set_semaphore(&s_rx_sem);
}

/* Write internal PHY register via EPCR/EPAR/EPDR indirect access */
static void ch390_phy_write(uint8_t phy_reg, uint16_t val)
{
    ch390_reg_write(CH390_EPAR, (0x01 << 6) | (phy_reg & 0x1F));
    ch390_reg_write(CH390_EPDRL, val & 0xFF);
    ch390_reg_write(CH390_EPDRH, (val >> 8) & 0xFF);
    /* EPCR: start write, PHY select */
    ch390_reg_write(CH390_EPCR, 0x0A);  /* ERPRW=1, EPOS=1 (PHY) */
    rtos_delay_milliseconds(1);
    int retry = 100;
    while (retry--) {
        if (s_io_error != BK_OK) return;
        if (!(ch390_reg_read(CH390_EPCR) & 0x01))
            break;
        rtos_delay_milliseconds(1);
    }
    if (retry < 0)
        ch390_record_io_error(BK_ERR_TIMEOUT, CH390_EPCR, 0U, "PHY write timeout");
    ch390_reg_write(CH390_EPCR, 0x00);
}

static void ch390_rx_task_entry(void *arg)
{
    struct netif *netif = (struct netif *)arg;

    while (s_running) {
        rtos_get_semaphore(&s_rx_sem, 100);
        if (!s_running) break;
        bk_task_wdt_feed();
        rtos_lock_mutex(&s_spi_mutex);
        uint8_t isr = 0;
        bool link = false;
        bool link_known = false;
        if (s_io_error == BK_OK) {
            isr = ch390_reg_read(CH390_ISR) & ISR_ALL;
            ch390_reg_write(CH390_ISR, isr);
            if (s_io_error == BK_OK) {
                uint8_t nsr = ch390_reg_read(CH390_NSR);
                if (s_io_error == BK_OK) {
                    link = (nsr & NSR_LINKST) != 0;
                    link_known = true;
                }
            }
        }
        rtos_unlock_mutex(&s_spi_mutex);
        if (link_known && link != s_link_up) {
            err_t err = link ? netifapi_netif_set_link_up(netif)
                             : netifapi_netif_set_link_down(netif);
            if (err == ERR_OK) {
                s_link_up = link;
                BK_LOGI(TAG, "link %s\n", link ? "up" : "down");
            } else if (ch390_log_allowed(&s_link_log_ms)) {
                BK_LOGE(TAG, "netif link %s update failed: %d\n",
                        link ? "up" : "down", err);
            }
        }
        /* Bound each drain pass and never enter lwIP with the hardware lock. */
        unsigned count;
        for (count = 0; count < 16U && s_running; ++count) {
            rtos_lock_mutex(&s_spi_mutex);
            (void)ch390_reg_read(CH390_MRCMDX);
            uint8_t ready = ch390_reg_read(CH390_MRCMDX);
            struct pbuf *p = NULL;
            if (ready == CH390_RX_READY_FLAG && s_io_error == BK_OK)
                p = ch390_rx_one();
            bool failed = s_io_error != BK_OK;
            rtos_unlock_mutex(&s_spi_mutex);
            if (p && netif->input(p, netif) != ERR_OK) pbuf_free(p);
            if (failed || ready != CH390_RX_READY_FLAG) break;
        }
        if (count == 16U && s_running) {
            rtos_set_semaphore(&s_rx_sem);
            rtos_delay_milliseconds(1);
        }
        rtos_lock_mutex(&s_spi_mutex);
        if (isr & ISR_ROS) {
            /* FIFO overflow drops frames that never reach ch390_rx_one();
             * account for them and rate-limit the log (a 115200-baud line
             * takes ~2.6 ms and would otherwise deepen the RX stall). */
            ++s_rx_drop_count;
            if (ch390_log_allowed(&s_rx_log_ms))
                BK_LOGW(TAG, "RX FIFO overflow\n");
            ch390_reg_write(CH390_RCR, 0);
            rtos_delay_milliseconds(1);
            ch390_reg_write(CH390_RCR, RCR_RXEN | RCR_ALL | RCR_DIS_CRC | RCR_DIS_LONG);
        }

        rtos_unlock_mutex(&s_spi_mutex);
    }

    rtos_set_semaphore(&s_exit_sem);
    rtos_delete_thread(NULL);
}

/* --- netif status callback --- */

static void ch390_netif_status_cb(struct netif *netif)
{
    if (netif_is_up(netif) && netif->ip_addr.addr != 0) {
        BK_LOGI(TAG, "IP: %s (DHCP address ready)\n", ip4addr_ntoa(netif_ip4_addr(netif)));
    }
}

/* --- netif init callback --- */

static err_t ch390_netif_init(struct netif *netif)
{
    netif->name[0] = 'e';
    netif->name[1] = 't';
    netif->hwaddr_len = 6;
    os_memcpy(netif->hwaddr, s_mac_addr, 6);
    netif->mtu = 1500;
    netif->flags = NETIF_FLAG_BROADCAST | NETIF_FLAG_ETHARP | NETIF_FLAG_ETHERNET;
#if LWIP_IGMP
    netif->flags |= NETIF_FLAG_IGMP;
#endif
    netif->output = etharp_output;
#ifdef CONFIG_IPV6
    netif->output_ip6 = ethip6_output;
#endif
    netif->linkoutput = ch390_linkoutput;
    return ERR_OK;
}

/* --- Public API --- */

bk_err_t bk_ch390_init(const bk_ch390_config_t *config)
{
    bk_err_t ret;
    if (!config || config->spi_id != 0 || config->cs_gpio < 0 ||
        config->int_gpio < 0 || config->rst_gpio < 0 ||
        config->cs_gpio >= SOC_GPIO_NUM || config->int_gpio >= SOC_GPIO_NUM ||
        config->rst_gpio >= SOC_GPIO_NUM ||
        config->cs_gpio == config->int_gpio || config->cs_gpio == config->rst_gpio ||
        config->int_gpio == config->rst_gpio || !config->clock_hz ||
        config->clock_hz > 40000000U)
        return BK_ERR_INVALID_ARG;
    if (s_initialized || s_spi_mutex || s_spi_ready) return BK_ERR_INVALID_STATE;
    s_config = *config;
    s_io_error = BK_OK;
    s_io_error_count = 0;
    s_rx_drop_count = 0;
    s_tx_drop_count = 0;
    s_rx_packet_count = 0;
    s_tx_packet_count = 0;
    s_irq_count = 0;
    s_rx_log_ms = 0;
    s_tx_log_ms = 0;
    s_link_log_ms = 0;
    s_link_up = false;
    os_memset(&s_ch390_netif, 0, sizeof(s_ch390_netif));
    os_memset(s_mac_addr, 0, sizeof(s_mac_addr));
    ret = rtos_init_mutex(&s_spi_mutex);
    if (ret != BK_OK) return ret;
    ret = rtos_init_semaphore(&s_rx_sem, 1);
    if (ret != BK_OK) goto fail;
    ret = rtos_init_semaphore(&s_exit_sem, 1);
    if (ret != BK_OK) goto fail;
    BK_LOGI_LN(TAG, "===================ch390 init build at %s %s==========\n", __DATE__, __TIME__);
    /* Hardware reset CH390D via RST pin */
    ret = ch390_hw_reset();
    if (ret != BK_OK) goto fail;

    ret = ch390_spi_init();
    if (ret != BK_OK) {
        BK_LOGE(TAG, "SPI init failed: %d\n", ret);
        goto fail;
    }

    ret = ch390_reset();
    if (ret != BK_OK) goto fail;

    ret = ch390_verify_id();
    if (ret != BK_OK) goto fail;

    ret = ch390_read_mac(s_mac_addr);
    if (ret != BK_OK) {
        BK_LOGE(TAG, "MAC validation failed\n");
        goto fail;
    }
    BK_LOGI_LN(TAG, "MAC: %02x:%02x:%02x:%02x:%02x:%02x\n",
             s_mac_addr[0], s_mac_addr[1], s_mac_addr[2],
             s_mac_addr[3], s_mac_addr[4], s_mac_addr[5]);

    /* Setup default registers */
    ch390_reg_write(CH390_NCR, 0x00);
    ch390_reg_write(CH390_WCR, WCR_WAKEUP_DISABLE);
    ch390_reg_write(CH390_TCR, 0x00);
    ch390_reg_write(CH390_RCR, RCR_DIS_CRC);  /* initially RX disabled, discard CRC errors */
    ch390_reg_write(CH390_TCR2, TCR2_RETRY_LATE_COLLISION);
    ch390_reg_write(CH390_TCSCR, TCSCR_IP_TCP_UDP_CHECKSUM);
    ch390_reg_write(CH390_RCSCSR, RCSCSR_CHECKSUM_DISABLE);
    ch390_reg_write(CH390_RLENCR, RLENCR_LIMIT_1536);
    ch390_reg_write(CH390_NSR, NSR_CLEAR_WAKEUP_TX);

    /* Restart auto-negotiation */
    ch390_phy_write(0x04, 0x01E1);  /* ANAR: 10/100 half/full + 802.3 */
    ch390_phy_write(0x00, 0x1200);  /* BMCR: autoneg enable + restart */
    rtos_delay_milliseconds(2000);

    ch390_reg_write(CH390_RCR, RCR_RXEN | RCR_ALL | RCR_DIS_CRC | RCR_DIS_LONG);
    /* INT pin config: push-pull, active high */
    ch390_reg_write(CH390_INTCR, INTCR_PUSH_PULL_ACTIVE_HIGH);
    ch390_reg_write(CH390_INTCKCR, INTCKCR_CLOCK_OUTPUT_DISABLE);
    ch390_reg_write(CH390_ISR, ISR_ALL);
    ch390_reg_write(CH390_IMR, IMR_DEFAULT);
    ret = s_io_error;
    if (ret != BK_OK) goto fail;

    /* Configure INT GPIO - active high, rising edge */
    gpio_config_t gpio_cfg = {0};
    gpio_cfg.io_mode = GPIO_INPUT_ENABLE;
    gpio_cfg.pull_mode = GPIO_PULL_DOWN_EN;
    ret = gpio_dev_unmap(CH390_INT_PIN);
    if (ret != BK_OK) goto fail;
    ret = bk_gpio_set_config(CH390_INT_PIN, &gpio_cfg);
    if (ret != BK_OK) goto fail;
    ret = bk_gpio_register_isr(CH390_INT_PIN, ch390_int_isr);
    if (ret != BK_OK) goto fail;
    s_gpio_ready = true;
    ret = bk_gpio_set_interrupt_type(CH390_INT_PIN, GPIO_INT_TYPE_RISING_EDGE);
    if (ret != BK_OK) goto fail;
    ret = bk_gpio_enable_interrupt(CH390_INT_PIN);
    if (ret != BK_OK) goto fail;

    ip4_addr_t ipaddr = {0}, netmask = {0}, gw = {0};
    ret = netifapi_netif_add(&s_ch390_netif, &ipaddr, &netmask, &gw,
                            NULL, ch390_netif_init, tcpip_input);
    if (ret != ERR_OK) goto fail;
    s_netif_added = true;
    LOCK_TCPIP_CORE();
    netif_set_status_callback(&s_ch390_netif, ch390_netif_status_cb);
    s_previous_default = netif_default;
    if (s_config.default_route) netif_set_default(&s_ch390_netif);
    UNLOCK_TCPIP_CORE();
    ret = netifapi_netif_set_up(&s_ch390_netif);
    if (ret != ERR_OK) goto fail;
    s_running = true;
    ret = netifapi_dhcp_start(&s_ch390_netif);
    if (ret != ERR_OK) goto fail;

    ret = rtos_create_thread(&s_rx_task, CH390_RX_TASK_PRIO,
                             "ch390_rx", ch390_rx_task_entry,
                             CH390_RX_TASK_STACK, &s_ch390_netif);
    if (ret != BK_OK) {
        BK_LOGE(TAG, "create rx task failed\n");
        goto fail;
    }
    s_initialized = true;
    BK_LOGI_LN(TAG, "initialized, waiting for link...\n");
    return BK_OK;
fail:
    if (bk_ch390_deinit() != BK_OK)
        BK_LOGE(TAG, "cleanup incomplete; retry deinit before init\n");
    return ret;
}

bk_err_t bk_ch390_deinit(void)
{
    s_running = false;
    if (s_gpio_ready) {
        bk_gpio_disable_interrupt(CH390_INT_PIN);
        bk_gpio_unregister_isr(CH390_INT_PIN);
        s_gpio_ready = false;
    }
    if (s_rx_sem)
        rtos_set_semaphore(&s_rx_sem);

    if (s_rx_task) {
        if (rtos_get_semaphore(&s_exit_sem, 3000) != BK_OK)
            return BK_ERR_TIMEOUT; /* Retain resources if the worker is still using them. */
        s_rx_task = NULL;
    }
    if (s_netif_added) {
        LOCK_TCPIP_CORE();
        netif_set_status_callback(&s_ch390_netif, NULL);
        dhcp_stop(&s_ch390_netif);
        dhcp_cleanup(&s_ch390_netif);
        netif_set_down(&s_ch390_netif);
        if (netif_default == &s_ch390_netif) {
            struct netif *restore = NULL;
            for (struct netif *n = netif_list; n; n = n->next)
                if (n == s_previous_default) restore = n;
            netif_set_default(restore);
        }
        netif_remove(&s_ch390_netif);
        UNLOCK_TCPIP_CORE();
        s_netif_added = false;
        s_previous_default = NULL;
    }
    if (s_spi_ready) {
        rtos_lock_mutex(&s_spi_mutex);
        ch390_reg_write(CH390_RCR, 0);
        ch390_reg_write(CH390_IMR, 0);
        ch390_cs_high();
        bk_spi_deinit(CH390_SPI_PORT);
        rtos_unlock_mutex(&s_spi_mutex);
        s_spi_ready = false;
    }

    if (s_rx_sem) {
        rtos_deinit_semaphore(&s_rx_sem);
        s_rx_sem = NULL;
    }
    if (s_exit_sem) {
        rtos_deinit_semaphore(&s_exit_sem);
        s_exit_sem = NULL;
    }
    if (s_spi_mutex) {
        rtos_deinit_mutex(&s_spi_mutex);
        s_spi_mutex = NULL;
    }
    s_initialized = false;
    s_link_up = false;

    BK_LOGI_LN(TAG, "deinitialized\n");
    return BK_OK;
}

bool bk_ch390_is_link_up(void)
{
    return s_initialized && s_link_up;
}

bk_err_t bk_ch390_get_status(bk_ch390_status_t *status)
{
    if (!status) return BK_ERR_NULL_PARAM;
    status->initialized = s_initialized;
    status->link_up = s_initialized && s_link_up;
    status->io_error = s_io_error;
    status->io_error_count = s_io_error_count;
    status->rx_drop_count = s_rx_drop_count;
    status->tx_drop_count = s_tx_drop_count;
    status->rx_packet_count = s_rx_packet_count;
    status->tx_packet_count = s_tx_packet_count;
    status->irq_count = s_irq_count;
    return BK_OK;
}

bk_err_t bk_ch390_get_mac(uint8_t *mac)
{
    if (!mac) return BK_ERR_NULL_PARAM;
    if (!s_initialized) return BK_ERR_INVALID_STATE;
    os_memcpy(mac, s_mac_addr, 6);
    return BK_OK;
}
