/* SPDX-License-Identifier: Apache-2.0 */
#pragma once

#include <stdbool.h>
#include <stdint.h>
#include "bk_err.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct {
    int spi_id;
    int cs_gpio;
    int int_gpio;
    int rst_gpio;
    uint32_t clock_hz;
    bool default_route;
} bk_ch390_config_t;

typedef struct {
    bool initialized;
    bool link_up;
    bk_err_t io_error;
    uint32_t io_error_count;
    uint32_t rx_drop_count;
    uint32_t tx_drop_count;
    uint32_t rx_packet_count;
    uint32_t tx_packet_count;
    uint32_t irq_count;
} bk_ch390_status_t;

/**
 * @brief Initialize CH390 SPI Ethernet driver and register LwIP netif.
 *        Call net_ipv4stack_init() first. After success, the interface is up
 *        and DHCP has started; link and IP readiness are asynchronous.
 *        The MAC address read from the chip is validated as a unicast,
 *        non-zero/non-broadcast address before the netif is added.
 *        Current hardware backend: BK7239N SPI0 with SDK default bus mux.
 *
 * @return BK_OK on success, error code otherwise
 */
bk_err_t bk_ch390_init(const bk_ch390_config_t *config);

/* Init/deinit must be serialized by the application, from a worker thread
 * (never the TCP/IP thread). Queries are safe during ordinary packet traffic;
 * stop query callers before deinit. SPI0 is owned exclusively while active. */

/**
 * @brief Deinitialize CH390 driver, remove netif, release SPI.
 *
 * @return BK_OK on success
 */
bk_err_t bk_ch390_deinit(void);

/**
 * @brief Get current link status.
 *
 * @return true if link is up
 */
bool bk_ch390_is_link_up(void);

/**
 * @brief Query driver status and error counters without accessing hardware.
 *
 * @param status Output status buffer
 * @return BK_OK on success, BK_ERR_NULL_PARAM if status is NULL
 */
bk_err_t bk_ch390_get_status(bk_ch390_status_t *status);

/**
 * @brief Get MAC address read from chip.
 *
 * @param mac Output buffer, must be at least 6 bytes
 * @return BK_OK on success
 */
bk_err_t bk_ch390_get_mac(uint8_t *mac);

#ifdef __cplusplus
}
#endif
