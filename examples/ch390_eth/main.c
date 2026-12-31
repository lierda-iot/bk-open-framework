/* SPDX-License-Identifier: Apache-2.0 */
#include "bk_board.h"
#include "ch390_bus.h"
#include "../../tests/host_check.h"
#include <stdio.h>

int main(void)
{
    CHECK(bk_board_init(BK_BOARD_PROFILE_MINIMAL) == BK_OK);
    const uint8_t frame_header[4] = {1, 0, 64, 0};
    uint16_t length = 0;
    CHECK(ch390_rx_parse(frame_header, &length) == CH390_RX_OK);
    CHECK(length == 64);
    const uint8_t bad_header[4] = {1, 0, 255, 255};
    CHECK(ch390_rx_parse(bad_header, &length) == CH390_RX_BAD_LENGTH);
    /* Broadcast/multicast frames (DHCP/ARP) carry RSR_MF (0x40), not an error. */
    const uint8_t mcast_header[4] = {1, 0x40, 64, 0};
    CHECK(ch390_rx_parse(mcast_header, &length) == CH390_RX_OK);
    const uint8_t bad_status[4] = {1, 2, 64, 0};
    CHECK(ch390_rx_parse(bad_status, &length) == CH390_RX_BAD_STATUS);
    const uint8_t not_ready[4] = {0, 0, 0, 0};
    CHECK(ch390_rx_parse(not_ready, &length) == CH390_RX_NOT_READY);
    bk_board_deinit();
    puts("PASS: example ch390_eth host frame validation (no hardware simulation)");
    return 0;
}
