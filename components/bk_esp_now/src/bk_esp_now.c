/* SPDX-License-Identifier: Apache-2.0 */
#include "bk_esp_now.h"

#include "bk_port_mem.h"
#include "bk_port_os.h"

#include <limits.h>
#include <string.h>

typedef struct {
    bool in_use;
    bk_esp_now_peer_info_t info;
} peer_slot_t;

typedef struct {
    bool valid;
    uint8_t src_mac[BK_ESP_NOW_MAC_LEN];
    uint8_t random_bytes[BK_ESP_NOW_RANDOM_LEN];
    uint16_t seq_num;
    uint64_t rx_ms;
} dedup_slot_t;

struct bk_esp_now {
    bk_port_mutex_t lock;
    uint8_t self_mac[BK_ESP_NOW_MAC_LEN];
    uint8_t oui[BK_ESP_NOW_OUI_LEN];
    uint8_t channel;
    uint16_t tx_seq;
    bk_esp_now_rx_mode_t rx_mode;
    bool require_peer_for_send;
    bool accept_unpaired;

    bk_esp_now_transport_t transport;
    void *platform_ctx;

    peer_slot_t peers[BK_ESP_NOW_MAX_PEERS];
    dedup_slot_t dedup[BK_ESP_NOW_DEDUP_SLOTS];
    uint8_t dedup_next;

    bk_esp_now_recv_cb_t recv_cb;
    void *recv_ctx;
    bk_esp_now_send_cb_t send_cb;
    void *send_ctx;

    bk_esp_now_stats_t stats;
};

static bool mac_is_zero(const uint8_t mac[BK_ESP_NOW_MAC_LEN])
{
    for (size_t i = 0U; i < BK_ESP_NOW_MAC_LEN; i++) {
        if (mac[i] != 0U) {
            return false;
        }
    }
    return true;
}

static bool valid_channel_or_zero(uint8_t ch)
{
    return ch == 0U || (ch >= 1U && ch <= 13U);
}

static int find_peer_locked(const bk_esp_now_t *h, const uint8_t addr[BK_ESP_NOW_MAC_LEN])
{
    for (size_t i = 0U; i < BK_ESP_NOW_MAX_PEERS; i++) {
        if (h->peers[i].in_use &&
            memcmp(h->peers[i].info.peer_addr, addr, BK_ESP_NOW_MAC_LEN) == 0) {
            return (int)i;
        }
    }
    return -1;
}

static bool is_duplicate_locked(bk_esp_now_t *h,
                                const bk_esp_now_frame_view_t *view,
                                uint64_t now_ms)
{
    for (uint8_t i = 0U; i < BK_ESP_NOW_DEDUP_SLOTS; i++) {
        if (!h->dedup[i].valid) {
            continue;
        }
        if (now_ms >= h->dedup[i].rx_ms &&
            (now_ms - h->dedup[i].rx_ms) <= BK_ESP_NOW_DEDUP_WINDOW_MS &&
            h->dedup[i].seq_num == view->seq_num &&
            memcmp(h->dedup[i].src_mac, view->src_mac, BK_ESP_NOW_MAC_LEN) == 0 &&
            memcmp(h->dedup[i].random_bytes, view->random_bytes, BK_ESP_NOW_RANDOM_LEN) == 0) {
            return true;
        }
    }

    dedup_slot_t *slot = &h->dedup[h->dedup_next];
    slot->valid = true;
    memcpy(slot->src_mac, view->src_mac, BK_ESP_NOW_MAC_LEN);
    memcpy(slot->random_bytes, view->random_bytes, BK_ESP_NOW_RANDOM_LEN);
    slot->seq_num = view->seq_num;
    slot->rx_ms = now_ms;
    h->dedup_next = (uint8_t)((h->dedup_next + 1U) % BK_ESP_NOW_DEDUP_SLOTS);
    return false;
}

#if !BK_OF_TARGET_ARMINO
bk_err_t bk_esp_now_platform_attach(bk_esp_now_t *handle,
                                    bk_esp_now_transport_t *out_transport,
                                    void **out_platform_ctx)
{
    (void)handle;
    if (out_transport != NULL) {
        memset(out_transport, 0, sizeof(*out_transport));
    }
    if (out_platform_ctx != NULL) {
        *out_platform_ctx = NULL;
    }
    return BK_OK;
}

void bk_esp_now_platform_detach(void *platform_ctx)
{
    (void)platform_ctx;
}
#endif

void bk_esp_now_config_init(bk_esp_now_config_t *cfg)
{
    if (cfg == NULL) {
        return;
    }
    memset(cfg, 0, sizeof(*cfg));
    cfg->oui[0] = BK_ESP_NOW_DEFAULT_OUI_0;
    cfg->oui[1] = BK_ESP_NOW_DEFAULT_OUI_1;
    cfg->oui[2] = BK_ESP_NOW_DEFAULT_OUI_2;
    cfg->channel = BK_ESP_NOW_DEFAULT_CHANNEL;
    cfg->rx_mode = BK_ESP_NOW_RX_OFF;
    cfg->require_peer_for_send = true;
    cfg->accept_unpaired = true;
}

bk_err_t bk_esp_now_create(const bk_esp_now_config_t *cfg, bk_esp_now_t **out_handle)
{
    if (out_handle == NULL) {
        return BK_ERR_INVALID_ARG;
    }
    *out_handle = NULL;

    bk_esp_now_config_t local_cfg;
    if (cfg != NULL) {
        local_cfg = *cfg;
    } else {
        bk_esp_now_config_init(&local_cfg);
    }

    if (local_cfg.channel == 0U) {
        local_cfg.channel = BK_ESP_NOW_DEFAULT_CHANNEL;
    }
    if (local_cfg.channel > 13U) {
        return BK_ERR_INVALID_ARG;
    }

    bk_esp_now_t *h = (bk_esp_now_t *)bk_port_calloc(1U, sizeof(*h), BK_MEM_CAP_DEFAULT, "esp_now");
    if (h == NULL) {
        return BK_ERR_NO_MEM;
    }

    if (bk_port_mutex_create(false, &h->lock) != BK_OK) {
        bk_port_free(h);
        return BK_ERR_NO_MEM;
    }

    if (local_cfg.oui[0] == 0U && local_cfg.oui[1] == 0U && local_cfg.oui[2] == 0U) {
        h->oui[0] = BK_ESP_NOW_DEFAULT_OUI_0;
        h->oui[1] = BK_ESP_NOW_DEFAULT_OUI_1;
        h->oui[2] = BK_ESP_NOW_DEFAULT_OUI_2;
    } else {
        memcpy(h->oui, local_cfg.oui, BK_ESP_NOW_OUI_LEN);
    }

    memcpy(h->self_mac, local_cfg.self_mac, BK_ESP_NOW_MAC_LEN);
    h->channel = local_cfg.channel;
    h->tx_seq = 1U;
    h->rx_mode = BK_ESP_NOW_RX_OFF;
    h->require_peer_for_send = local_cfg.require_peer_for_send;
    h->accept_unpaired = local_cfg.accept_unpaired;

    if (local_cfg.transport.send_raw != NULL ||
        local_cfg.transport.set_channel != NULL ||
        local_cfg.transport.set_rx_mode != NULL ||
        local_cfg.transport.get_self_mac != NULL) {
        h->transport = local_cfg.transport;
    } else {
        bk_err_t perr = bk_esp_now_platform_attach(h, &h->transport, &h->platform_ctx);
        if (perr != BK_OK) {
            bk_port_mutex_destroy(h->lock);
            bk_port_free(h);
            return perr;
        }
    }

    if (h->transport.get_self_mac != NULL) {
        uint8_t mac[BK_ESP_NOW_MAC_LEN] = {0};
        if (h->transport.get_self_mac(h->transport.ctx, mac) == BK_OK && !mac_is_zero(mac)) {
            memcpy(h->self_mac, mac, BK_ESP_NOW_MAC_LEN);
        }
    }

    if (local_cfg.rx_mode != BK_ESP_NOW_RX_OFF) {
        bk_err_t rerr = bk_esp_now_set_rx_mode(h, local_cfg.rx_mode);
        if (rerr != BK_OK) {
            bk_esp_now_destroy(h);
            return rerr;
        }
    }

    if (h->transport.set_channel != NULL && local_cfg.rx_mode != BK_ESP_NOW_RX_OFF) {
        (void)bk_esp_now_set_channel(h, local_cfg.channel);
    }

    *out_handle = h;
    return BK_OK;
}

void bk_esp_now_destroy(bk_esp_now_t *handle)
{
    if (handle == NULL) {
        return;
    }
    if (handle->rx_mode != BK_ESP_NOW_RX_OFF) {
        (void)bk_esp_now_set_rx_mode(handle, BK_ESP_NOW_RX_OFF);
    }
    if (handle->platform_ctx != NULL) {
        bk_esp_now_platform_detach(handle->platform_ctx);
        handle->platform_ctx = NULL;
    }
    bk_port_mutex_destroy(handle->lock);
    bk_port_free(handle);
}

bk_err_t bk_esp_now_get_self_mac(bk_esp_now_t *handle, uint8_t out_mac[BK_ESP_NOW_MAC_LEN])
{
    if (handle == NULL || out_mac == NULL) {
        return BK_ERR_INVALID_ARG;
    }
    (void)bk_port_mutex_lock(handle->lock, UINT32_MAX);
    memcpy(out_mac, handle->self_mac, BK_ESP_NOW_MAC_LEN);
    (void)bk_port_mutex_unlock(handle->lock);
    return BK_OK;
}

bk_err_t bk_esp_now_set_channel(bk_esp_now_t *handle, uint8_t channel)
{
    if (handle == NULL || channel < 1U || channel > 13U) {
        return BK_ERR_INVALID_ARG;
    }

    bk_err_t (*fn)(void *, uint8_t) = NULL;
    void *ctx = NULL;
    (void)bk_port_mutex_lock(handle->lock, UINT32_MAX);
    fn = handle->transport.set_channel;
    ctx = handle->transport.ctx;
    (void)bk_port_mutex_unlock(handle->lock);

    if (fn != NULL) {
        bk_err_t ret = fn(ctx, channel);
        if (ret != BK_OK) {
            return ret;
        }
    }

    (void)bk_port_mutex_lock(handle->lock, UINT32_MAX);
    handle->channel = channel;
    (void)bk_port_mutex_unlock(handle->lock);
    return BK_OK;
}

uint8_t bk_esp_now_get_channel(bk_esp_now_t *handle)
{
    if (handle == NULL) {
        return 0U;
    }
    (void)bk_port_mutex_lock(handle->lock, UINT32_MAX);
    uint8_t ch = handle->channel;
    (void)bk_port_mutex_unlock(handle->lock);
    return ch;
}

bk_err_t bk_esp_now_set_rx_mode(bk_esp_now_t *handle, bk_esp_now_rx_mode_t mode)
{
    if (handle == NULL ||
        (mode != BK_ESP_NOW_RX_OFF && mode != BK_ESP_NOW_RX_FILTER && mode != BK_ESP_NOW_RX_MONITOR)) {
        return BK_ERR_INVALID_ARG;
    }

    bk_err_t (*fn)(void *, bk_esp_now_rx_mode_t) = NULL;
    void *ctx = NULL;
    (void)bk_port_mutex_lock(handle->lock, UINT32_MAX);
    fn = handle->transport.set_rx_mode;
    ctx = handle->transport.ctx;
    (void)bk_port_mutex_unlock(handle->lock);

    if (fn != NULL) {
        bk_err_t ret = fn(ctx, mode);
        if (ret != BK_OK) {
            return ret;
        }
    }

    (void)bk_port_mutex_lock(handle->lock, UINT32_MAX);
    handle->rx_mode = mode;
    (void)bk_port_mutex_unlock(handle->lock);
    return BK_OK;
}

bk_esp_now_rx_mode_t bk_esp_now_get_rx_mode(bk_esp_now_t *handle)
{
    if (handle == NULL) {
        return BK_ESP_NOW_RX_OFF;
    }
    (void)bk_port_mutex_lock(handle->lock, UINT32_MAX);
    bk_esp_now_rx_mode_t mode = handle->rx_mode;
    (void)bk_port_mutex_unlock(handle->lock);
    return mode;
}

bk_err_t bk_esp_now_add_peer(bk_esp_now_t *handle, const bk_esp_now_peer_info_t *peer)
{
    if (handle == NULL || peer == NULL || mac_is_zero(peer->peer_addr) ||
        !valid_channel_or_zero(peer->channel)) {
        return BK_ERR_INVALID_ARG;
    }
    if (peer->encrypt) {
        return BK_ERR_NOT_SUPPORTED;
    }

    (void)bk_port_mutex_lock(handle->lock, UINT32_MAX);
    if (find_peer_locked(handle, peer->peer_addr) >= 0) {
        (void)bk_port_mutex_unlock(handle->lock);
        return BK_ERR_INVALID_STATE;
    }

    for (size_t i = 0U; i < BK_ESP_NOW_MAX_PEERS; i++) {
        if (!handle->peers[i].in_use) {
            handle->peers[i].in_use = true;
            handle->peers[i].info = *peer;
            (void)bk_port_mutex_unlock(handle->lock);
            return BK_OK;
        }
    }
    (void)bk_port_mutex_unlock(handle->lock);
    return BK_ERR_NO_MEM;
}

bk_err_t bk_esp_now_mod_peer(bk_esp_now_t *handle, const bk_esp_now_peer_info_t *peer)
{
    if (handle == NULL || peer == NULL || mac_is_zero(peer->peer_addr) ||
        !valid_channel_or_zero(peer->channel)) {
        return BK_ERR_INVALID_ARG;
    }
    if (peer->encrypt) {
        return BK_ERR_NOT_SUPPORTED;
    }

    (void)bk_port_mutex_lock(handle->lock, UINT32_MAX);
    int idx = find_peer_locked(handle, peer->peer_addr);
    if (idx < 0) {
        (void)bk_port_mutex_unlock(handle->lock);
        return BK_ERR_NOT_FOUND;
    }
    handle->peers[idx].info = *peer;
    (void)bk_port_mutex_unlock(handle->lock);
    return BK_OK;
}

bk_err_t bk_esp_now_del_peer(bk_esp_now_t *handle, const uint8_t peer_addr[BK_ESP_NOW_MAC_LEN])
{
    if (handle == NULL || peer_addr == NULL) {
        return BK_ERR_INVALID_ARG;
    }

    (void)bk_port_mutex_lock(handle->lock, UINT32_MAX);
    int idx = find_peer_locked(handle, peer_addr);
    if (idx < 0) {
        (void)bk_port_mutex_unlock(handle->lock);
        return BK_ERR_NOT_FOUND;
    }
    memset(&handle->peers[idx], 0, sizeof(handle->peers[idx]));
    (void)bk_port_mutex_unlock(handle->lock);
    return BK_OK;
}

bk_err_t bk_esp_now_get_peer(bk_esp_now_t *handle,
                             const uint8_t peer_addr[BK_ESP_NOW_MAC_LEN],
                             bk_esp_now_peer_info_t *out_peer)
{
    if (handle == NULL || peer_addr == NULL || out_peer == NULL) {
        return BK_ERR_INVALID_ARG;
    }

    (void)bk_port_mutex_lock(handle->lock, UINT32_MAX);
    int idx = find_peer_locked(handle, peer_addr);
    if (idx < 0) {
        (void)bk_port_mutex_unlock(handle->lock);
        return BK_ERR_NOT_FOUND;
    }
    *out_peer = handle->peers[idx].info;
    (void)bk_port_mutex_unlock(handle->lock);
    return BK_OK;
}

bool bk_esp_now_is_peer_exist(bk_esp_now_t *handle, const uint8_t peer_addr[BK_ESP_NOW_MAC_LEN])
{
    if (handle == NULL || peer_addr == NULL) {
        return false;
    }
    (void)bk_port_mutex_lock(handle->lock, UINT32_MAX);
    bool exists = (find_peer_locked(handle, peer_addr) >= 0);
    (void)bk_port_mutex_unlock(handle->lock);
    return exists;
}

bk_err_t bk_esp_now_get_peer_num(bk_esp_now_t *handle, bk_esp_now_peer_num_t *out_num)
{
    if (handle == NULL || out_num == NULL) {
        return BK_ERR_INVALID_ARG;
    }
    size_t total = 0U;
    size_t enc = 0U;
    (void)bk_port_mutex_lock(handle->lock, UINT32_MAX);
    for (size_t i = 0U; i < BK_ESP_NOW_MAX_PEERS; i++) {
        if (handle->peers[i].in_use) {
            total++;
            if (handle->peers[i].info.encrypt) {
                enc++;
            }
        }
    }
    (void)bk_port_mutex_unlock(handle->lock);
    out_num->total_num = total;
    out_num->encrypt_num = enc;
    return BK_OK;
}

bk_err_t bk_esp_now_list_peers(bk_esp_now_t *handle,
                               bk_esp_now_peer_info_t *out_peers,
                               size_t max_peers,
                               size_t *out_count)
{
    if (handle == NULL || out_count == NULL || (max_peers > 0U && out_peers == NULL)) {
        return BK_ERR_INVALID_ARG;
    }
    size_t n = 0U;
    (void)bk_port_mutex_lock(handle->lock, UINT32_MAX);
    for (size_t i = 0U; i < BK_ESP_NOW_MAX_PEERS && n < max_peers; i++) {
        if (handle->peers[i].in_use) {
            out_peers[n++] = handle->peers[i].info;
        }
    }
    (void)bk_port_mutex_unlock(handle->lock);
    *out_count = n;
    return BK_OK;
}

bk_err_t bk_esp_now_register_recv_cb(bk_esp_now_t *handle, bk_esp_now_recv_cb_t cb, void *user_ctx)
{
    if (handle == NULL) {
        return BK_ERR_INVALID_ARG;
    }
    (void)bk_port_mutex_lock(handle->lock, UINT32_MAX);
    handle->recv_cb = cb;
    handle->recv_ctx = user_ctx;
    (void)bk_port_mutex_unlock(handle->lock);
    return BK_OK;
}

bk_err_t bk_esp_now_register_send_cb(bk_esp_now_t *handle, bk_esp_now_send_cb_t cb, void *user_ctx)
{
    if (handle == NULL) {
        return BK_ERR_INVALID_ARG;
    }
    (void)bk_port_mutex_lock(handle->lock, UINT32_MAX);
    handle->send_cb = cb;
    handle->send_ctx = user_ctx;
    (void)bk_port_mutex_unlock(handle->lock);
    return BK_OK;
}

static bk_err_t send_one_peer(bk_esp_now_t *h,
                              const uint8_t dst_mac[BK_ESP_NOW_MAC_LEN],
                              uint8_t peer_channel,
                              const uint8_t *data,
                              size_t len)
{
    bk_esp_now_frame_params_t params;
    bk_esp_now_frame_params_init(&params);

    bk_err_t (*send_fn)(void *, const uint8_t *, size_t) = NULL;
    bk_err_t (*ch_fn)(void *, uint8_t) = NULL;
    void *tctx = NULL;
    bk_esp_now_send_cb_t send_cb = NULL;
    void *send_ctx = NULL;
    uint8_t cur_channel = 0U;

    (void)bk_port_mutex_lock(h->lock, UINT32_MAX);
    memcpy(params.dst_mac, dst_mac, BK_ESP_NOW_MAC_LEN);
    memcpy(params.src_mac, h->self_mac, BK_ESP_NOW_MAC_LEN);
    memcpy(params.oui, h->oui, BK_ESP_NOW_OUI_LEN);
    params.seq_num = h->tx_seq++;
    h->tx_seq &= 0x0FFFU;
    send_fn = h->transport.send_raw;
    ch_fn = h->transport.set_channel;
    tctx = h->transport.ctx;
    send_cb = h->send_cb;
    send_ctx = h->send_ctx;
    cur_channel = h->channel;
    (void)bk_port_mutex_unlock(h->lock);

    if (send_fn == NULL) {
        (void)bk_port_mutex_lock(h->lock, UINT32_MAX);
        h->stats.tx_fail++;
        (void)bk_port_mutex_unlock(h->lock);
        if (send_cb != NULL) {
            send_cb(dst_mac, BK_ESP_NOW_SEND_FAIL, send_ctx);
        }
        return BK_ERR_NOT_SUPPORTED;
    }

    if (bk_port_get_random(params.random_bytes, BK_ESP_NOW_RANDOM_LEN) != BK_OK) {
        uint64_t t = bk_port_get_time_ms();
        params.random_bytes[0] = (uint8_t)(t & 0xFFU);
        params.random_bytes[1] = (uint8_t)((t >> 8U) & 0xFFU);
        params.random_bytes[2] = (uint8_t)((params.seq_num) & 0xFFU);
        params.random_bytes[3] = (uint8_t)((params.seq_num >> 8U) & 0xFFU);
    }
    params.payload = data;
    params.payload_len = len;

    uint8_t frame[BK_ESP_NOW_MAX_FRAME_LEN_V1];
    size_t frame_len = 0U;
    bk_of_err_t enc = bk_esp_now_frame_build(&params, frame, sizeof(frame), &frame_len);
    if (enc != BK_OK) {
        (void)bk_port_mutex_lock(h->lock, UINT32_MAX);
        h->stats.tx_fail++;
        (void)bk_port_mutex_unlock(h->lock);
        if (send_cb != NULL) {
            send_cb(dst_mac, BK_ESP_NOW_SEND_FAIL, send_ctx);
        }
        return enc;
    }

    if (peer_channel != 0U && peer_channel != cur_channel && ch_fn != NULL) {
        bk_err_t ch_ret = ch_fn(tctx, peer_channel);
        if (ch_ret == BK_OK) {
            (void)bk_port_mutex_lock(h->lock, UINT32_MAX);
            h->channel = peer_channel;
            (void)bk_port_mutex_unlock(h->lock);
        }
    }

    bk_err_t ret = send_fn(tctx, frame, frame_len);
    (void)bk_port_mutex_lock(h->lock, UINT32_MAX);
    if (ret == BK_OK) {
        h->stats.tx_ok++;
    } else {
        h->stats.tx_fail++;
    }
    (void)bk_port_mutex_unlock(h->lock);

    if (send_cb != NULL) {
        send_cb(dst_mac, (ret == BK_OK) ? BK_ESP_NOW_SEND_SUCCESS : BK_ESP_NOW_SEND_FAIL, send_ctx);
    }
    return ret;
}

bk_err_t bk_esp_now_send(bk_esp_now_t *handle,
                         const uint8_t peer_addr[BK_ESP_NOW_MAC_LEN],
                         const uint8_t *data,
                         size_t len)
{
    if (handle == NULL || len > BK_ESP_NOW_MAX_DATA_LEN_V1 || (len > 0U && data == NULL)) {
        return BK_ERR_INVALID_ARG;
    }

    if (peer_addr != NULL) {
        uint8_t peer_ch = 0U;
        (void)bk_port_mutex_lock(handle->lock, UINT32_MAX);
        int idx = find_peer_locked(handle, peer_addr);
        if (idx >= 0) {
            peer_ch = handle->peers[idx].info.channel;
        } else if (handle->require_peer_for_send) {
            (void)bk_port_mutex_unlock(handle->lock);
            return BK_ERR_NOT_FOUND;
        }
        (void)bk_port_mutex_unlock(handle->lock);
        return send_one_peer(handle, peer_addr, peer_ch, data, len);
    }

    /* peer_addr == NULL: multicast to every registered peer */
    bk_esp_now_peer_info_t targets[BK_ESP_NOW_MAX_PEERS];
    size_t count = 0U;
    (void)bk_port_mutex_lock(handle->lock, UINT32_MAX);
    for (size_t i = 0U; i < BK_ESP_NOW_MAX_PEERS; i++) {
        if (handle->peers[i].in_use) {
            targets[count++] = handle->peers[i].info;
        }
    }
    (void)bk_port_mutex_unlock(handle->lock);

    if (count == 0U) {
        return BK_ERR_NOT_FOUND;
    }

    bk_err_t first_err = BK_OK;
    for (size_t i = 0U; i < count; i++) {
        bk_err_t err = send_one_peer(handle, targets[i].peer_addr, targets[i].channel, data, len);
        if (err != BK_OK && first_err == BK_OK) {
            first_err = err;
        }
    }
    return first_err;
}

bk_err_t bk_esp_now_rx_input(bk_esp_now_t *handle,
                             const uint8_t *raw_frame,
                             size_t raw_len,
                             int32_t rssi)
{
    if (handle == NULL || raw_frame == NULL) {
        return BK_ERR_INVALID_ARG;
    }

    uint8_t oui[BK_ESP_NOW_OUI_LEN];
    uint8_t self_mac[BK_ESP_NOW_MAC_LEN];
    (void)bk_port_mutex_lock(handle->lock, UINT32_MAX);
    handle->stats.rx_raw_total++;
    memcpy(oui, handle->oui, BK_ESP_NOW_OUI_LEN);
    memcpy(self_mac, handle->self_mac, BK_ESP_NOW_MAC_LEN);
    (void)bk_port_mutex_unlock(handle->lock);

    if (raw_len < BK_ESP_NOW_MAC_HDR_LEN || raw_frame[0] != BK_ESP_NOW_FC0_ACTION) {
        return BK_OK;
    }

    (void)bk_port_mutex_lock(handle->lock, UINT32_MAX);
    handle->stats.rx_action_total++;
    (void)bk_port_mutex_unlock(handle->lock);

    bk_esp_now_frame_view_t view;
    bk_of_err_t parse_ret = bk_esp_now_frame_parse(raw_frame, raw_len, oui, &view);
    if (parse_ret == BK_ERR_NOT_SUPPORTED) {
        (void)bk_port_mutex_lock(handle->lock, UINT32_MAX);
        if ((raw_frame[1] & BK_ESP_NOW_FC1_PROTECTED) != 0U) {
            handle->stats.rx_protected_ccmp++;
        } else {
            handle->stats.rx_unsupported_ver++;
        }
        (void)bk_port_mutex_unlock(handle->lock);
        return BK_OK;
    }
    if (parse_ret != BK_OK) {
        return BK_OK;
    }

    /* Ignore frames originated by ourselves */
    if (!mac_is_zero(self_mac) &&
        memcmp(view.src_mac, self_mac, BK_ESP_NOW_MAC_LEN) == 0) {
        return BK_OK;
    }
    /* Accept broadcast or frames addressed to our MAC */
    if (!bk_esp_now_mac_is_broadcast(view.dst_mac) &&
        !mac_is_zero(self_mac) &&
        memcmp(view.dst_mac, self_mac, BK_ESP_NOW_MAC_LEN) != 0) {
        return BK_OK;
    }

    const uint64_t now_ms = bk_port_get_time_ms();
    bk_esp_now_recv_cb_t recv_cb = NULL;
    void *recv_ctx = NULL;

    (void)bk_port_mutex_lock(handle->lock, UINT32_MAX);
    if (!handle->accept_unpaired && find_peer_locked(handle, view.src_mac) < 0) {
        handle->stats.rx_unpaired_drop++;
        (void)bk_port_mutex_unlock(handle->lock);
        return BK_OK;
    }
    if (is_duplicate_locked(handle, &view, now_ms)) {
        handle->stats.rx_dup++;
        (void)bk_port_mutex_unlock(handle->lock);
        return BK_OK;
    }
    handle->stats.rx_espnow_ok++;
    recv_cb = handle->recv_cb;
    recv_ctx = handle->recv_ctx;
    (void)bk_port_mutex_unlock(handle->lock);

    if (recv_cb != NULL) {
        bk_esp_now_recv_info_t info;
        memset(&info, 0, sizeof(info));
        memcpy(info.src_addr, view.src_mac, BK_ESP_NOW_MAC_LEN);
        memcpy(info.dst_addr, view.dst_mac, BK_ESP_NOW_MAC_LEN);
        info.rssi = rssi;
        info.seq_num = view.seq_num;
        info.version = view.version;
        info.rx_time_ms = now_ms;
        recv_cb(&info, view.payload, view.payload_len, recv_ctx);
    }

    return BK_OK;
}

void bk_esp_now_note_rx_queue_drop(bk_esp_now_t *handle)
{
    if (handle == NULL) {
        return;
    }
    (void)bk_port_mutex_lock(handle->lock, UINT32_MAX);
    handle->stats.rx_queue_drop++;
    (void)bk_port_mutex_unlock(handle->lock);
}

bk_err_t bk_esp_now_get_stats(bk_esp_now_t *handle, bk_esp_now_stats_t *out_stats)
{
    if (handle == NULL || out_stats == NULL) {
        return BK_ERR_INVALID_ARG;
    }
    (void)bk_port_mutex_lock(handle->lock, UINT32_MAX);
    *out_stats = handle->stats;
    (void)bk_port_mutex_unlock(handle->lock);
    return BK_OK;
}

bk_err_t bk_esp_now_reset_stats(bk_esp_now_t *handle)
{
    if (handle == NULL) {
        return BK_ERR_INVALID_ARG;
    }
    (void)bk_port_mutex_lock(handle->lock, UINT32_MAX);
    memset(&handle->stats, 0, sizeof(handle->stats));
    (void)bk_port_mutex_unlock(handle->lock);
    return BK_OK;
}
