/* SPDX-License-Identifier: Apache-2.0 */
#include "ch390_bus.h"

#define CFG 5U
#define STATUS 6U
#define DATA 7U
#define TX_EN 1U
#define RX_EN 2U
#define TX_READY (1U << 1)
#define RX_READY (1U << 2)
#define FINISH (1U << 13)
#define CLEAR_STATUS ((1U << 13) | (1U << 14) | (1U << 16) | (1U << 17))

bool ch390_deadline_expired(uint32_t start, uint32_t now, uint32_t timeout)
{
    return (uint32_t)(now - start) >= timeout;
}

ch390_bus_result_t ch390_bus_transfer(ch390_bus_t *bus, uint8_t command,
                                      const uint8_t *tx, uint8_t *rx, size_t length)
{
    if (!bus || !bus->read || !bus->write || !bus->now_ms || !bus->select ||
        !bus->timeout_ms || length > CH390_BUS_MAX_TRANSFER ||
        (!tx && !rx && length))
        return CH390_BUS_INVALID_ARG;

    const size_t total = length + 1U;
    /* Keep bits 2..7 (tx/rx finish int enables, miso_o_fbsel, reserved) */
    uint32_t cfg = bus->read(bus->ctx, CFG) & 0x000000fcU;
    bus->write(bus->ctx, CFG, cfg);
    bus->write(bus->ctx, STATUS, CLEAR_STATUS);
    cfg |= (uint32_t)total << 8;
    if (rx) cfg |= (uint32_t)total << 20;
    bus->write(bus->ctx, CFG, cfg);
    bus->select(bus->ctx, true);
    bus->write(bus->ctx, CFG, cfg | TX_EN | (rx ? RX_EN : 0U));

    const uint32_t start = bus->now_ms(bus->ctx);
    size_t sent = 0, received = 0;
    uint32_t poll_count = 0;
    ch390_bus_result_t result = CH390_BUS_TIMEOUT;
    for (;;) {
        uint32_t status = bus->read(bus->ctx, STATUS);
        if (sent < total && (status & TX_READY)) {
            bus->write(bus->ctx, DATA, sent ? (tx ? tx[sent - 1] : 0U) : command);
            ++sent;
        }
        if (rx && received < total && (status & RX_READY)) {
            uint8_t byte = (uint8_t)bus->read(bus->ctx, DATA);
            if (received) rx[received - 1] = byte;
            ++received;
        }
        if (sent == total && (!rx || received == total) && (status & FINISH)) {
            result = CH390_BUS_OK;
            break;
        }
        /* Millisecond timeout only needs periodic sampling; calling now_ms()
         * for every transferred byte dominates the polling loop cost. */
        if (((++poll_count) & 0x3fU) == 0U &&
            ch390_deadline_expired(start, bus->now_ms(bus->ctx), bus->timeout_ms))
            break;
    }
    /* Also restore the controller on a stalled FIFO or completion timeout. */
    bus->write(bus->ctx, CFG, cfg & ~(TX_EN | RX_EN));
    bus->select(bus->ctx, false);
    bus->write(bus->ctx, STATUS, CLEAR_STATUS);
    return result;
}

ch390_rx_result_t ch390_rx_parse(const uint8_t header[4], uint16_t *length)
{
    if (!header || !length) return CH390_RX_INVALID_ARG;
    *length = (uint16_t)(header[2] | ((uint16_t)header[3] << 8));
    if (header[0] != CH390_RX_READY_FLAG) return CH390_RX_NOT_READY;
    if (*length < CH390_RX_MIN_LEN || *length > CH390_RX_MAX_LEN)
        return CH390_RX_BAD_LENGTH;
    if (header[1] & CH390_RX_STATUS_ERR_MASK) return CH390_RX_BAD_STATUS;
    return CH390_RX_OK;
}
