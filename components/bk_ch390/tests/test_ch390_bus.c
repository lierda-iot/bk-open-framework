/* SPDX-License-Identifier: Apache-2.0 */
#include "ch390_bus.h"
#include "../../../tests/host_check.h"
#include <string.h>

typedef struct {
    uint32_t cfg, time;
    uint8_t sent[1538];
    size_t count, received;
    bool selected, stall_tx, stall_rx, stall_finish;
    unsigned asserts, releases;
} fake_spi_t;

static uint32_t read_reg(void *ctx, unsigned reg)
{
    fake_spi_t *f = ctx;
    if (reg == 5) return f->cfg;
    if (reg == 7) return (uint8_t)(0xa0U + f->received++);
    CHECK(reg == 6);
    uint32_t status = f->stall_tx ? 0U : 2U;
    if (!f->stall_rx && f->count > f->received) status |= 4U;
    if (!f->stall_finish && f->count == ((f->cfg >> 8) & 0xfffU)) status |= 1U << 13;
    return status;
}

static void write_reg(void *ctx, unsigned reg, uint32_t value)
{
    fake_spi_t *f = ctx;
    if (reg == 5) f->cfg = value;
    else if (reg == 7) {
        CHECK(f->selected);
        CHECK(f->count < sizeof(f->sent));
        f->sent[f->count++] = (uint8_t)value;
    } else CHECK(reg == 6);
}

static uint32_t now_ms(void *ctx)
{
    return ((fake_spi_t *)ctx)->time++;
}

static void select_cs(void *ctx, bool active)
{
    fake_spi_t *f = ctx;
    CHECK(active != f->selected);
    f->selected = active;
    if (active) ++f->asserts; else ++f->releases;
}

static ch390_bus_t bus_for(fake_spi_t *f)
{
    ch390_bus_t bus = {f, read_reg, write_reg, now_ms, select_cs, 5000};
    return bus;
}

static void test_transfer(void)
{
    fake_spi_t f = {0};
    ch390_bus_t bus = bus_for(&f);
    const uint8_t payload[] = {0x12, 0x00, 0xff};
    CHECK(ch390_bus_transfer(&bus, 0xf8, payload, NULL, sizeof(payload)) == CH390_BUS_OK);
    CHECK(f.count == 4 && f.sent[0] == 0xf8);
    CHECK(memcmp(f.sent + 1, payload, sizeof(payload)) == 0);
    CHECK(!f.selected && !(f.cfg & 3U) && f.releases == 1);

    memset(&f, 0, sizeof(f));
    uint8_t rx[CH390_BUS_MAX_TRANSFER] = {0};
    CHECK(ch390_bus_transfer(&bus, 0x72, NULL, rx, sizeof(rx)) == CH390_BUS_OK);
    CHECK(f.sent[0] == 0x72 && f.count == sizeof(rx) + 1U && f.received == sizeof(rx) + 1U);
    CHECK(rx[0] == 0xa1 && rx[sizeof(rx) - 1U] == (uint8_t)(0xa0U + sizeof(rx)));
    CHECK(!f.selected && !(f.cfg & 3U));

    memset(&f, 0, sizeof(f));
    const uint8_t full_tx[] = {0x11, 0x22, 0x33};
    uint8_t full_rx[4] = {0};
    CHECK(ch390_bus_transfer(&bus, 0x72, full_tx, full_rx, sizeof(full_tx)) == CH390_BUS_OK);
    CHECK(f.sent[0] == 0x72 && f.count == 4 && f.received == 4);
    CHECK(full_rx[0] == 0xa1 && full_rx[1] == 0xa2 && full_rx[2] == 0xa3);
    CHECK(!f.selected && !(f.cfg & 3U) && f.asserts == f.releases);

    memset(&f, 0, sizeof(f));
    CHECK(ch390_bus_transfer(&bus, 0x00, NULL, NULL, 0) == CH390_BUS_OK);
    CHECK(f.count == 1 && f.sent[0] == 0x00 && f.received == 0);
    CHECK(!f.selected && !(f.cfg & 3U));

    /* TX/RX finish interrupt enables in CFG bits 2..3 are needed by hardware
     * to latch the finish status this polling backend waits on. */
    memset(&f, 0, sizeof(f));
    f.cfg = 0x0cU;
    const uint8_t finish_byte = 0x55;
    CHECK(ch390_bus_transfer(&bus, 0x00, &finish_byte, NULL, 1) == CH390_BUS_OK);
    CHECK((f.cfg & 0x0cU) == 0x0cU);

    memset(&f, 0, sizeof(f));
    f.time = UINT32_MAX - 2U;
    CHECK(ch390_bus_transfer(&bus, 0x00, NULL, rx, 2) == CH390_BUS_OK);
    CHECK(!f.selected && !(f.cfg & 3U));

    for (unsigned fault = 0; fault < 3; ++fault) {
        memset(&f, 0, sizeof(f));
        f.stall_tx = fault == 0;
        f.stall_rx = fault == 1;
        f.stall_finish = fault == 2;
        bus.timeout_ms = 10;
        CHECK(ch390_bus_transfer(&bus, 0, NULL, rx, 2) == CH390_BUS_TIMEOUT);
        CHECK(!f.selected && !(f.cfg & 3U) && f.asserts == f.releases);
        /* A fresh transaction must work after timeout cleanup. */
        memset(&f, 0, sizeof(f));
        CHECK(ch390_bus_transfer(&bus, 0, NULL, rx, 2) == CH390_BUS_OK);
    }
    bus.timeout_ms = 5000;

    unsigned assertions = f.asserts;
    CHECK(ch390_bus_transfer(&bus, 0, NULL, rx, 1537) == CH390_BUS_INVALID_ARG);
    CHECK(ch390_bus_transfer(&bus, 0, NULL, rx, CH390_BUS_MAX_TRANSFER + 1U) == CH390_BUS_INVALID_ARG);
    CHECK(f.asserts == assertions);
    CHECK(ch390_bus_transfer(NULL, 0, NULL, rx, 1) == CH390_BUS_INVALID_ARG);
    CHECK(ch390_bus_transfer(&bus, 0, NULL, NULL, 1) == CH390_BUS_INVALID_ARG);
    ch390_bus_t broken = bus;
    broken.write = NULL;
    CHECK(ch390_bus_transfer(&broken, 0, NULL, rx, 1) == CH390_BUS_INVALID_ARG);
    broken = bus;
    broken.timeout_ms = 0;
    CHECK(ch390_bus_transfer(&broken, 0, NULL, rx, 1) == CH390_BUS_INVALID_ARG);
    CHECK(f.asserts == assertions);
}

static void test_rx_parse(void)
{
    uint8_t hdr[4] = {1, 0, 64, 0};
    uint16_t length = 0;
    CHECK(ch390_rx_parse(NULL, &length) == CH390_RX_INVALID_ARG);
    CHECK(ch390_rx_parse(hdr, NULL) == CH390_RX_INVALID_ARG);
    CHECK(ch390_rx_parse(hdr, &length) == CH390_RX_OK && length == 64);

    hdr[0] = 0;
    CHECK(ch390_rx_parse(hdr, &length) == CH390_RX_NOT_READY && length == 64);
    hdr[0] = 1;

    hdr[1] = 0x40; /* MF: multicast/broadcast frame marker, not an error */
    CHECK(ch390_rx_parse(hdr, &length) == CH390_RX_OK && length == 64);
    hdr[1] = 0;

    for (unsigned bit = 0; bit < 8; ++bit) {
        hdr[1] = (uint8_t)(1U << bit);
        ch390_rx_result_t want = (CH390_RX_STATUS_ERR_MASK & (1U << bit))
                                     ? CH390_RX_BAD_STATUS
                                     : CH390_RX_OK;
        CHECK(ch390_rx_parse(hdr, &length) == want && length == 64);
    }
    hdr[1] = 0;

    hdr[2] = 17; hdr[3] = 0;
    CHECK(ch390_rx_parse(hdr, &length) == CH390_RX_BAD_LENGTH && length == 17);
    hdr[2] = 18; hdr[3] = 0;
    CHECK(ch390_rx_parse(hdr, &length) == CH390_RX_OK && length == 18);
    hdr[2] = 0; hdr[3] = 6;
    CHECK(ch390_rx_parse(hdr, &length) == CH390_RX_OK && length == 1536);
    hdr[2] = 1; hdr[3] = 6;
    CHECK(ch390_rx_parse(hdr, &length) == CH390_RX_BAD_LENGTH && length == 1537);
    hdr[2] = 0; hdr[3] = 0;
    CHECK(ch390_rx_parse(hdr, &length) == CH390_RX_BAD_LENGTH && length == 0);

    /* Not-ready takes precedence over a malformed length/status. */
    hdr[0] = 0; hdr[1] = 0xff;
    CHECK(ch390_rx_parse(hdr, &length) == CH390_RX_NOT_READY);
}

int main(void)
{
    test_transfer();
    test_rx_parse();
    CHECK(!ch390_deadline_expired(UINT32_MAX - 4U, 2, 8));
    CHECK(ch390_deadline_expired(UINT32_MAX - 4U, 3, 8));
    puts("PASS: CH390 transactions, timeout recovery and RX validation");
    return 0;
}
