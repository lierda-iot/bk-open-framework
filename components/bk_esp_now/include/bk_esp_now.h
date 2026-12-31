/* SPDX-License-Identifier: Apache-2.0 */
#ifndef BK_OPEN_FRAMEWORK_BK_ESP_NOW_H
#define BK_OPEN_FRAMEWORK_BK_ESP_NOW_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "bk_err.h"
#include "bk_esp_now_frame.h"

#ifdef __cplusplus
extern "C" {
#endif

#define BK_ESP_NOW_MAX_PEERS         20U
#define BK_ESP_NOW_DEDUP_SLOTS       8U
#define BK_ESP_NOW_DEDUP_WINDOW_MS   500U
#define BK_ESP_NOW_DEFAULT_CHANNEL   1U

typedef struct bk_esp_now bk_esp_now_t;

typedef enum {
    BK_ESP_NOW_RX_OFF = 0,
    BK_ESP_NOW_RX_FILTER = 1,
    BK_ESP_NOW_RX_MONITOR = 2,
} bk_esp_now_rx_mode_t;

typedef enum {
    BK_ESP_NOW_SEND_SUCCESS = 0,
    BK_ESP_NOW_SEND_FAIL = 1,
} bk_esp_now_send_status_t;

typedef struct {
    uint8_t peer_addr[BK_ESP_NOW_MAC_LEN];
    uint8_t channel; /* 0 = follow current channel, or 1..13 */
    bool encrypt;    /* shortcut: CCMP encryption not yet implemented; true returns BK_ERR_NOT_SUPPORTED */
    void *priv;      /* Optional caller metadata */
} bk_esp_now_peer_info_t;

typedef struct {
    size_t total_num;
    size_t encrypt_num;
} bk_esp_now_peer_num_t;

typedef struct {
    uint8_t src_addr[BK_ESP_NOW_MAC_LEN];
    uint8_t dst_addr[BK_ESP_NOW_MAC_LEN];
    int32_t rssi;
    uint16_t seq_num;
    uint8_t version;
    uint64_t rx_time_ms;
} bk_esp_now_recv_info_t;

typedef struct {
    uint32_t tx_ok;
    uint32_t tx_fail;
    uint32_t rx_raw_total;
    uint32_t rx_action_total;
    uint32_t rx_protected_ccmp;
    uint32_t rx_unsupported_ver;
    uint32_t rx_dup;
    uint32_t rx_unpaired_drop;
    uint32_t rx_espnow_ok;
    uint32_t rx_queue_drop;
} bk_esp_now_stats_t;

typedef void (*bk_esp_now_recv_cb_t)(const bk_esp_now_recv_info_t *info,
                                     const uint8_t *data,
                                     size_t len,
                                     void *user_ctx);

typedef void (*bk_esp_now_send_cb_t)(const uint8_t mac_addr[BK_ESP_NOW_MAC_LEN],
                                     bk_esp_now_send_status_t status,
                                     void *user_ctx);

/* Optional custom PHY/link transport. Leave send_raw=NULL on Armino to bind the built-in Wi-Fi backend. */
typedef struct {
    bk_err_t (*send_raw)(void *ctx, const uint8_t *frame, size_t len);
    bk_err_t (*set_channel)(void *ctx, uint8_t channel);
    bk_err_t (*set_rx_mode)(void *ctx, bk_esp_now_rx_mode_t mode);
    bk_err_t (*get_self_mac)(void *ctx, uint8_t out_mac[BK_ESP_NOW_MAC_LEN]);
    void *ctx;
} bk_esp_now_transport_t;

typedef struct {
    uint8_t self_mac[BK_ESP_NOW_MAC_LEN]; /* Used when transport.get_self_mac is NULL */
    uint8_t oui[BK_ESP_NOW_OUI_LEN];      /* Default 18:FE:34 (Espressif OUI) */
    uint8_t channel;                      /* Initial channel (1..13, default 1) */
    bk_esp_now_rx_mode_t rx_mode;         /* Initial RX mode (default BK_ESP_NOW_RX_OFF) */
    bool require_peer_for_send;           /* Enforce peer registration before send (default true) */
    bool accept_unpaired;                 /* Deliver frames from unpaired sources (default true) */
    bk_esp_now_transport_t transport;     /* Optional transport override (e.g. host loopback test) */
} bk_esp_now_config_t;

void bk_esp_now_config_init(bk_esp_now_config_t *cfg);

bk_err_t bk_esp_now_create(const bk_esp_now_config_t *cfg, bk_esp_now_t **out_handle);
void bk_esp_now_destroy(bk_esp_now_t *handle);

bk_err_t bk_esp_now_get_self_mac(bk_esp_now_t *handle, uint8_t out_mac[BK_ESP_NOW_MAC_LEN]);
bk_err_t bk_esp_now_set_channel(bk_esp_now_t *handle, uint8_t channel);
uint8_t bk_esp_now_get_channel(bk_esp_now_t *handle);
bk_err_t bk_esp_now_set_rx_mode(bk_esp_now_t *handle, bk_esp_now_rx_mode_t mode);
bk_esp_now_rx_mode_t bk_esp_now_get_rx_mode(bk_esp_now_t *handle);

/* Peer pairing table management */
bk_err_t bk_esp_now_add_peer(bk_esp_now_t *handle, const bk_esp_now_peer_info_t *peer);
bk_err_t bk_esp_now_mod_peer(bk_esp_now_t *handle, const bk_esp_now_peer_info_t *peer);
bk_err_t bk_esp_now_del_peer(bk_esp_now_t *handle, const uint8_t peer_addr[BK_ESP_NOW_MAC_LEN]);
bk_err_t bk_esp_now_get_peer(bk_esp_now_t *handle,
                             const uint8_t peer_addr[BK_ESP_NOW_MAC_LEN],
                             bk_esp_now_peer_info_t *out_peer);
bool bk_esp_now_is_peer_exist(bk_esp_now_t *handle, const uint8_t peer_addr[BK_ESP_NOW_MAC_LEN]);
bk_err_t bk_esp_now_get_peer_num(bk_esp_now_t *handle, bk_esp_now_peer_num_t *out_num);
bk_err_t bk_esp_now_list_peers(bk_esp_now_t *handle,
                               bk_esp_now_peer_info_t *out_peers,
                               size_t max_peers,
                               size_t *out_count);

/* TX/RX callbacks & frame dispatch */
bk_err_t bk_esp_now_register_recv_cb(bk_esp_now_t *handle, bk_esp_now_recv_cb_t cb, void *user_ctx);
bk_err_t bk_esp_now_register_send_cb(bk_esp_now_t *handle, bk_esp_now_send_cb_t cb, void *user_ctx);

/**
 * @brief Send an ESP-NOW v1 payload.
 *
 * When peer_addr is NULL, transmits to all registered peers in the pairing table.
 * When peer_addr is non-NULL and require_peer_for_send is enabled, the peer must
 * have been added via bk_esp_now_add_peer() first (including broadcast FF:..:FF).
 */
bk_err_t bk_esp_now_send(bk_esp_now_t *handle,
                         const uint8_t peer_addr[BK_ESP_NOW_MAC_LEN],
                         const uint8_t *data,
                         size_t len);

/**
 * @brief Feed an incoming raw 802.11 management frame into the ESP-NOW receiver.
 *
 * Invoked automatically by the Armino Wi-Fi backend, or directly in host tests.
 */
bk_err_t bk_esp_now_rx_input(bk_esp_now_t *handle,
                             const uint8_t *raw_frame,
                             size_t raw_len,
                             int32_t rssi);

bk_err_t bk_esp_now_get_stats(bk_esp_now_t *handle, bk_esp_now_stats_t *out_stats);
bk_err_t bk_esp_now_reset_stats(bk_esp_now_t *handle);

/* Internal platform backend hooks (implemented by bk_esp_now_armino.c on Armino targets) */
bk_err_t bk_esp_now_platform_attach(bk_esp_now_t *handle,
                                    bk_esp_now_transport_t *out_transport,
                                    void **out_platform_ctx);
void bk_esp_now_platform_detach(void *platform_ctx);
void bk_esp_now_note_rx_queue_drop(bk_esp_now_t *handle);

#ifdef __cplusplus
}
#endif

#endif /* BK_OPEN_FRAMEWORK_BK_ESP_NOW_H */
