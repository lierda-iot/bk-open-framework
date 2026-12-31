/* SPDX-License-Identifier: Apache-2.0 */
#include "bk_esp_now.h"

#include <assert.h>
#include <stdio.h>
#include <string.h>

typedef struct {
    bk_esp_now_t *peer_node;
    int32_t sim_rssi;
    uint32_t tx_calls;
    uint8_t last_frame[BK_ESP_NOW_MAX_FRAME_LEN_V1];
    size_t last_frame_len;
    bool fail_next;
} sim_air_t;

static bk_err_t sim_send_raw(void *ctx, const uint8_t *frame, size_t len)
{
    sim_air_t *air = (sim_air_t *)ctx;
    air->tx_calls++;
    if (air->fail_next) {
        air->fail_next = false;
        return BK_ERR_IO;
    }
    memcpy(air->last_frame, frame, len);
    air->last_frame_len = len;
    if (air->peer_node != NULL) {
        (void)bk_esp_now_rx_input(air->peer_node, frame, len, air->sim_rssi);
    }
    return BK_OK;
}

typedef struct {
    uint32_t rx_count;
    uint8_t last_src[6];
    uint8_t last_dst[6];
    int32_t last_rssi;
    uint8_t last_payload[BK_ESP_NOW_MAX_DATA_LEN_V1 + 1U];
    size_t last_len;
    uint32_t tx_ok_cb;
    uint32_t tx_fail_cb;
    uint8_t last_tx_mac[6];
} node_capture_t;

static void on_recv(const bk_esp_now_recv_info_t *info,
                    const uint8_t *data,
                    size_t len,
                    void *user_ctx)
{
    node_capture_t *cap = (node_capture_t *)user_ctx;
    cap->rx_count++;
    memcpy(cap->last_src, info->src_addr, 6U);
    memcpy(cap->last_dst, info->dst_addr, 6U);
    cap->last_rssi = info->rssi;
    cap->last_len = len;
    if (len > 0U && data != NULL) {
        memcpy(cap->last_payload, data, len);
    }
    cap->last_payload[len] = '\0';
}

static void on_send(const uint8_t mac_addr[6], bk_esp_now_send_status_t status, void *user_ctx)
{
    node_capture_t *cap = (node_capture_t *)user_ctx;
    memcpy(cap->last_tx_mac, mac_addr, 6U);
    if (status == BK_ESP_NOW_SEND_SUCCESS) {
        cap->tx_ok_cb++;
    } else {
        cap->tx_fail_cb++;
    }
}

static void test_peer_table_crud_and_capacity(void)
{
    bk_esp_now_config_t cfg;
    bk_esp_now_config_init(&cfg);
    cfg.self_mac[0] = 0xC8;
    cfg.self_mac[5] = 0x01;

    bk_esp_now_t *h = NULL;
    assert(bk_esp_now_create(&cfg, &h) == BK_OK);

    /* Reject encrypted peer (not implemented) and zero MAC */
    bk_esp_now_peer_info_t bad = {0};
    assert(bk_esp_now_add_peer(h, &bad) == BK_ERR_INVALID_ARG);
    bad.peer_addr[0] = 0x24;
    bad.encrypt = true;
    assert(bk_esp_now_add_peer(h, &bad) == BK_ERR_NOT_SUPPORTED);

    /* Fill table to BK_ESP_NOW_MAX_PEERS */
    for (size_t i = 0U; i < BK_ESP_NOW_MAX_PEERS; i++) {
        bk_esp_now_peer_info_t p = {0};
        p.peer_addr[0] = 0x24;
        p.peer_addr[5] = (uint8_t)(i + 1U);
        p.channel = (uint8_t)((i % 13U) + 1U);
        assert(bk_esp_now_add_peer(h, &p) == BK_OK);
    }

    /* Duplicate and overflow rejected */
    bk_esp_now_peer_info_t dup = {.peer_addr = {0x24, 0, 0, 0, 0, 1}, .channel = 6};
    assert(bk_esp_now_add_peer(h, &dup) == BK_ERR_INVALID_STATE);
    bk_esp_now_peer_info_t extra = {.peer_addr = {0x24, 0, 0, 0, 0, 0xFF}, .channel = 1};
    assert(bk_esp_now_add_peer(h, &extra) == BK_ERR_NO_MEM);

    bk_esp_now_peer_num_t num = {0};
    assert(bk_esp_now_get_peer_num(h, &num) == BK_OK);
    assert(num.total_num == BK_ESP_NOW_MAX_PEERS && num.encrypt_num == 0U);

    /* Modify & query peer */
    dup.channel = 11U;
    assert(bk_esp_now_mod_peer(h, &dup) == BK_OK);
    bk_esp_now_peer_info_t got = {0};
    assert(bk_esp_now_get_peer(h, dup.peer_addr, &got) == BK_OK);
    assert(got.channel == 11U);
    assert(bk_esp_now_is_peer_exist(h, dup.peer_addr));

    /* Delete & re-add */
    assert(bk_esp_now_del_peer(h, dup.peer_addr) == BK_OK);
    assert(!bk_esp_now_is_peer_exist(h, dup.peer_addr));
    assert(bk_esp_now_del_peer(h, dup.peer_addr) == BK_ERR_NOT_FOUND);
    assert(bk_esp_now_add_peer(h, &extra) == BK_OK);

    bk_esp_now_peer_info_t listed[BK_ESP_NOW_MAX_PEERS];
    size_t count = 0U;
    assert(bk_esp_now_list_peers(h, listed, BK_ESP_NOW_MAX_PEERS, &count) == BK_OK);
    assert(count == BK_ESP_NOW_MAX_PEERS);

    bk_esp_now_destroy(h);
}

static void test_two_node_tx_rx_dedup_and_pairing_filter(void)
{
    const uint8_t mac_a[6] = {0xC8, 0x47, 0x8C, 0x10, 0x20, 0x30};
    const uint8_t mac_b[6] = {0x24, 0x6F, 0x28, 0xAA, 0xBB, 0xCC};
    const uint8_t bcast[6] = {0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF};

    sim_air_t air_a2b = {.sim_rssi = -42};
    sim_air_t air_b2a = {.sim_rssi = -48};
    node_capture_t cap_a = {0};
    node_capture_t cap_b = {0};

    bk_esp_now_config_t cfg_a;
    bk_esp_now_config_init(&cfg_a);
    memcpy(cfg_a.self_mac, mac_a, 6U);
    cfg_a.transport.send_raw = sim_send_raw;
    cfg_a.transport.ctx = &air_a2b;

    bk_esp_now_config_t cfg_b;
    bk_esp_now_config_init(&cfg_b);
    memcpy(cfg_b.self_mac, mac_b, 6U);
    cfg_b.accept_unpaired = false; /* Node B only accepts paired peers */
    cfg_b.transport.send_raw = sim_send_raw;
    cfg_b.transport.ctx = &air_b2a;

    bk_esp_now_t *node_a = NULL;
    bk_esp_now_t *node_b = NULL;
    assert(bk_esp_now_create(&cfg_a, &node_a) == BK_OK);
    assert(bk_esp_now_create(&cfg_b, &node_b) == BK_OK);
    air_a2b.peer_node = node_b;
    air_b2a.peer_node = node_a;

    assert(bk_esp_now_register_recv_cb(node_a, on_recv, &cap_a) == BK_OK);
    assert(bk_esp_now_register_send_cb(node_a, on_send, &cap_a) == BK_OK);
    assert(bk_esp_now_register_recv_cb(node_b, on_recv, &cap_b) == BK_OK);
    assert(bk_esp_now_register_send_cb(node_b, on_send, &cap_b) == BK_OK);

    /* Sending to unregistered peer fails with BK_ERR_NOT_FOUND */
    assert(bk_esp_now_send(node_a, mac_b, (const uint8_t *)"hi", 2U) == BK_ERR_NOT_FOUND);
    /* Multicast with 0 peers fails with BK_ERR_NOT_FOUND */
    assert(bk_esp_now_send(node_a, NULL, (const uint8_t *)"hi", 2U) == BK_ERR_NOT_FOUND);

    /* Add peer B on A, but A is NOT yet paired on B -> B drops unpaired frame */
    bk_esp_now_peer_info_t peer_b = {.channel = 6U};
    memcpy(peer_b.peer_addr, mac_b, 6U);
    assert(bk_esp_now_add_peer(node_a, &peer_b) == BK_OK);
    assert(bk_esp_now_send(node_a, mac_b, (const uint8_t *)"unpaired", 8U) == BK_OK);
    assert(cap_a.tx_ok_cb == 1U);
    assert(cap_b.rx_count == 0U);
    bk_esp_now_stats_t sb = {0};
    assert(bk_esp_now_get_stats(node_b, &sb) == BK_OK);
    assert(sb.rx_unpaired_drop == 1U);

    /* Pair A on B, then send unicast A -> B */
    bk_esp_now_peer_info_t peer_a = {.channel = 6U};
    memcpy(peer_a.peer_addr, mac_a, 6U);
    assert(bk_esp_now_add_peer(node_b, &peer_a) == BK_OK);

    assert(bk_esp_now_send(node_a, mac_b, (const uint8_t *)"PING:42", 7U) == BK_OK);
    assert(cap_b.rx_count == 1U);
    assert(cap_b.last_rssi == -42);
    assert(memcmp(cap_b.last_src, mac_a, 6U) == 0);
    assert(strcmp((const char *)cap_b.last_payload, "PING:42") == 0);

    /* Replay exact same air frame (802.11 MAC retry) -> deduplicated */
    assert(bk_esp_now_rx_input(node_b, air_a2b.last_frame, air_a2b.last_frame_len, -42) == BK_OK);
    assert(cap_b.rx_count == 1U);
    assert(bk_esp_now_get_stats(node_b, &sb) == BK_OK);
    assert(sb.rx_dup == 1U);

    /* Add broadcast peer on A and send multicast (peer_addr == NULL) to both B and broadcast */
    bk_esp_now_peer_info_t peer_bc = {0};
    memcpy(peer_bc.peer_addr, bcast, 6U);
    assert(bk_esp_now_add_peer(node_a, &peer_bc) == BK_OK);
    assert(bk_esp_now_send(node_a, NULL, (const uint8_t *)"ALL", 3U) == BK_OK);
    assert(cap_a.tx_ok_cb == 4U); /* 1 unpaired + 1 PING + 2 multicast */
    assert(cap_b.rx_count == 3U); /* 1 PING + unicast ALL + broadcast ALL */

    /* TX failure triggers send_cb with BK_ESP_NOW_SEND_FAIL and increments tx_fail */
    air_b2a.fail_next = true;
    assert(bk_esp_now_send(node_b, mac_a, (const uint8_t *)"PONG:42", 7U) == BK_ERR_IO);
    assert(cap_b.tx_fail_cb == 1U);
    assert(bk_esp_now_send(node_b, mac_a, (const uint8_t *)"PONG:42", 7U) == BK_OK);
    assert(cap_b.tx_ok_cb == 1U);
    assert(cap_a.rx_count == 1U);
    assert(strcmp((const char *)cap_a.last_payload, "PONG:42") == 0);

    bk_esp_now_destroy(node_a);
    bk_esp_now_destroy(node_b);
}

int main(void)
{
    test_peer_table_crud_and_capacity();
    test_two_node_tx_rx_dedup_and_pairing_filter();
    printf("PASS: test_bk_esp_now\n");
    return 0;
}
