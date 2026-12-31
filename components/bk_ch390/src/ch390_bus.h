/* SPDX-License-Identifier: Apache-2.0 */
#pragma once
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#define CH390_RX_HDR_LEN            4U
#define CH390_RX_CRC_LEN            4U
#define CH390_RX_MIN_LEN            18U   /* 14-byte Ethernet header + 4-byte FCS */
#define CH390_RX_MAX_LEN            1536U
#define CH390_BUS_MAX_TRANSFER      1536U
#define CH390_TX_MAX_FRAME_LEN      1518U
#define CH390_RX_READY_FLAG         0x01U
/* RSR error bits: FOE|CE|AE|PLE|RWTO|LCS|RF. Bit6 (MF, multicast frame) is
 * informational only: broadcast/multicast frames (DHCP, ARP) set it. */
#define CH390_RX_STATUS_ERR_MASK    0xBFU

typedef enum {
    CH390_BUS_OK = 0,
    CH390_BUS_TIMEOUT,
    CH390_BUS_INVALID_ARG,
} ch390_bus_result_t;

typedef enum {
    CH390_RX_OK = 0,
    CH390_RX_NOT_READY,
    CH390_RX_BAD_LENGTH,
    CH390_RX_BAD_STATUS,
    CH390_RX_INVALID_ARG,
} ch390_rx_result_t;

typedef struct {
    void *ctx;
    uint32_t (*read)(void *ctx, unsigned reg);
    void (*write)(void *ctx, unsigned reg, uint32_t value);
    uint32_t (*now_ms)(void *ctx);
    void (*select)(void *ctx, bool active);
    uint32_t timeout_ms;
} ch390_bus_t;

/* Caller serializes all transactions. Reads discard the command-byte reply. */
ch390_bus_result_t ch390_bus_transfer(ch390_bus_t *bus, uint8_t command,
                                      const uint8_t *tx, uint8_t *rx, size_t length);
ch390_rx_result_t ch390_rx_parse(const uint8_t header[4], uint16_t *length);
bool ch390_deadline_expired(uint32_t start, uint32_t now, uint32_t timeout);
