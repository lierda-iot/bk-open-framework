/* SPDX-License-Identifier: Apache-2.0 */
#include "bk_esp_now.h"

#include <assert.h>
#include <stdio.h>
#include <string.h>

typedef struct {
    bk_esp_now_t *remote;
    int32_t rssi;
} host_link_t;

static bk_err_t host_link_send(void *ctx, const uint8_t *frame, size_t len)
{
    host_link_t *link = (host_link_t *)ctx;
    return bk_esp_now_rx_input(link->remote, frame, len, link->rssi);
}

static void on_esp32_rx(const bk_esp_now_recv_info_t *info,
                        const uint8_t *data,
                        size_t len,
                        void *user_ctx)
{
    bk_esp_now_t *esp32 = (bk_esp_now_t *)user_ctx;
    if (len == 6U && memcmp(data, "PING:1", 6U) == 0) {
        assert(bk_esp_now_send(esp32, info->src_addr, (const uint8_t *)"PONG:1", 6U) == BK_OK);
    }
}

static void on_bk_rx(const bk_esp_now_recv_info_t *info,
                     const uint8_t *data,
                     size_t len,
                     void *user_ctx)
{
    bool *got_pong = (bool *)user_ctx;
    (void)info;
    if (len == 6U && memcmp(data, "PONG:1", 6U) == 0) {
        *got_pong = true;
    }
}

/* Host simulation: verify paired bidirectional BK <-> ESP32 ESP-NOW v1 PING/PONG flow. */
int main(void)
{
    const uint8_t bk_mac[6] = {0xC8, 0x47, 0x8C, 0x10, 0x20, 0x30};
    const uint8_t esp32_mac[6] = {0x24, 0x6F, 0x28, 0xAA, 0xBB, 0xCC};

    host_link_t bk_to_esp = {.rssi = -38};
    host_link_t esp_to_bk = {.rssi = -41};

    bk_esp_now_config_t bk_cfg;
    bk_esp_now_config_init(&bk_cfg);
    memcpy(bk_cfg.self_mac, bk_mac, 6U);
    bk_cfg.transport.send_raw = host_link_send;
    bk_cfg.transport.ctx = &bk_to_esp;

    bk_esp_now_config_t esp_cfg;
    bk_esp_now_config_init(&esp_cfg);
    memcpy(esp_cfg.self_mac, esp32_mac, 6U);
    esp_cfg.transport.send_raw = host_link_send;
    esp_cfg.transport.ctx = &esp_to_bk;

    bk_esp_now_t *bk_node = NULL;
    bk_esp_now_t *esp_node = NULL;
    assert(bk_esp_now_create(&bk_cfg, &bk_node) == BK_OK);
    assert(bk_esp_now_create(&esp_cfg, &esp_node) == BK_OK);
    bk_to_esp.remote = esp_node;
    esp_to_bk.remote = bk_node;

    bk_esp_now_peer_info_t p_esp = {.channel = 1U};
    memcpy(p_esp.peer_addr, esp32_mac, 6U);
    assert(bk_esp_now_add_peer(bk_node, &p_esp) == BK_OK);

    bk_esp_now_peer_info_t p_bk = {.channel = 1U};
    memcpy(p_bk.peer_addr, bk_mac, 6U);
    assert(bk_esp_now_add_peer(esp_node, &p_bk) == BK_OK);

    bool got_pong = false;
    assert(bk_esp_now_register_recv_cb(esp_node, on_esp32_rx, esp_node) == BK_OK);
    assert(bk_esp_now_register_recv_cb(bk_node, on_bk_rx, &got_pong) == BK_OK);

    assert(bk_esp_now_send(bk_node, esp32_mac, (const uint8_t *)"PING:1", 6U) == BK_OK);
    assert(got_pong);

    bk_esp_now_stats_t stats = {0};
    assert(bk_esp_now_get_stats(bk_node, &stats) == BK_OK);
    assert(stats.tx_ok == 1U && stats.rx_espnow_ok == 1U);

    bk_esp_now_destroy(bk_node);
    bk_esp_now_destroy(esp_node);

    printf("PASS: example esp_now_probe host simulation (paired PING/PONG ok)\n");
    return 0;
}
