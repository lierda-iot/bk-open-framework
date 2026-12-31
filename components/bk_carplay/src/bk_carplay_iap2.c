/* SPDX-License-Identifier: GPL-3.0-or-later */
/*
 * Pure C11 iAP2 Link Layer + Control Session Message (CSM) client.
 * Adapted from CarPlay-Tab5 (main/vendor/iap2_core.c, main/iap2_client.cpp).
 */
#include "bk_carplay_iap2.h"
#include "bk_carplay_airplay.h"
#include "bk_port_mem.h"
#include "bk_port_os.h"

#include <stdio.h>
#include <string.h>

#if defined(CONFIG_USBH_APPLE_CARPLAY) && CONFIG_USBH_APPLE_CARPLAY
#include <components/log.h>
#define IAP2_TAG "cp_iap2"
#define IAP2_LOGI(...) BK_LOGI(IAP2_TAG, ##__VA_ARGS__)
#define IAP2_LOGW(...) BK_LOGW(IAP2_TAG, ##__VA_ARGS__)
#define IAP2_LOGE(...) BK_LOGE(IAP2_TAG, ##__VA_ARGS__)
#else
#define IAP2_LOGI(...) do { } while (0)
#define IAP2_LOGW(...) do { } while (0)
#define IAP2_LOGE(...) do { } while (0)
#endif

#define IAP2_LINK_HEADER_BYTES      9U
#define IAP2_LINK_CHECKSUM_BYTES    1U
#define IAP2_MAX_LINK_FRAME_BYTES   2048U
#define IAP2_MAX_CSM_FRAME_BYTES    2048U
#define IAP2_MAX_CSM_BODY_BYTES     (IAP2_MAX_CSM_FRAME_BYTES - 6U)
#define IAP2_CONTROL_SESSION_ID     10U
#define IAP2_INITIAL_SEQUENCE       99U
#define IAP2_CTRL_SYN               0x80U
#define IAP2_CTRL_ACK               0x40U
#define IAP2_CTRL_EAK               0x20U
#define IAP2_CTRL_RST               0x10U
#define IAP2_MARKER_RESEND_MS       1000U
#define IAP2_SYNC_RESEND_MS         500U
#define IAP2_RETRANSMIT_MS          4000U
#define IAP2_MAX_RETRANSMISSIONS    4U
#define IAP2_PENDING_CSM_DEPTH      6U

static const uint8_t k_iap2_marker[6] = { 0xFF, 0x55, 0x02, 0x00, 0xEE, 0x10 };

typedef struct {
    uint16_t msg_id;
    uint16_t body_len;
    bk_cp_iap2_acked_cb_t acked_cb;
    void *acked_ctx;
    uint8_t body[IAP2_MAX_CSM_BODY_BYTES];
} pending_csm_t;

struct bk_cp_iap2_core {
    bk_cp_iap2_tx_cb_t tx_cb;
    bk_cp_iap2_msg_cb_t msg_cb;
    bk_cp_iap2_state_cb_t state_cb;
    void *ctx;
    bk_cp_iap2_state_t state;
    uint8_t rx[IAP2_MAX_LINK_FRAME_BYTES];
    size_t rx_len;
    uint8_t csm_rx[IAP2_MAX_CSM_FRAME_BYTES];
    size_t csm_rx_len;
    uint8_t retransmit[IAP2_MAX_LINK_FRAME_BYTES];
    size_t retransmit_len;
    uint16_t peer_max_length;
    uint8_t peer_max_outgoing;
    uint8_t sent_seq;
    uint8_t last_rx_seq;
    uint8_t waiting_seq;
    uint16_t waiting_msg_id;
    bk_cp_iap2_acked_cb_t waiting_acked_cb;
    void *waiting_acked_ctx;
    uint8_t retries;
    bool peer_sync_rx;
    bool waiting_ack;
    uint64_t marker_deadline_ms;
    uint64_t sync_deadline_ms;
    uint64_t tx_deadline_ms;
    uint32_t rx_frames;
    uint32_t bad_frames;
    pending_csm_t pending[IAP2_PENDING_CSM_DEPTH];
    size_t pending_head;
    size_t pending_count;
};

static uint16_t rd_be16(const uint8_t *p)
{
    return (uint16_t)(((uint16_t)p[0] << 8) | p[1]);
}

static void wr_be16(uint8_t *p, uint16_t v)
{
    p[0] = (uint8_t)(v >> 8);
    p[1] = (uint8_t)(v & 0xFFU);
}

static uint8_t csum_calc(const uint8_t *p, size_t n)
{
    uint8_t sum = 0U;
    for (size_t i = 0U; i < n; ++i) {
        sum = (uint8_t)(sum + p[i]);
    }
    return (uint8_t)(0U - sum);
}

static bool csum_ok(const uint8_t *p, size_t n)
{
    uint8_t sum = 0U;
    for (size_t i = 0U; i < n; ++i) {
        sum = (uint8_t)(sum + p[i]);
    }
    return sum == 0U;
}

static void set_state(bk_cp_iap2_core_t *c, bk_cp_iap2_state_t st, const char *reason)
{
    if (c->state == st) {
        return;
    }
    c->state = st;
    if (c->state_cb != NULL) {
        c->state_cb(st, reason, c->ctx);
    }
}

static void link_fail(bk_cp_iap2_core_t *c, const char *reason)
{
    if (c->state == BK_CP_IAP2_DEAD) {
        return;
    }
    c->marker_deadline_ms = 0U;
    c->sync_deadline_ms = 0U;
    c->tx_deadline_ms = 0U;
    c->waiting_ack = false;
    c->waiting_acked_cb = NULL;
    c->waiting_acked_ctx = NULL;
    c->pending_head = 0U;
    c->pending_count = 0U;
    c->retransmit_len = 0U;
    c->rx_len = 0U;
    c->csm_rx_len = 0U;
    IAP2_LOGW("link=dead reason=%s\r\n", reason ? reason : "closed");
    set_state(c, BK_CP_IAP2_DEAD, reason);
}

static bool link_tx(bk_cp_iap2_core_t *c, const uint8_t *p, size_t n)
{
    return (c->tx_cb != NULL) && c->tx_cb(p, n, c->ctx);
}

static bool build_link_frame(bk_cp_iap2_core_t *c,
                             const uint8_t *payload,
                             size_t payload_len,
                             uint8_t ctrl,
                             uint8_t seq,
                             uint8_t sess_id,
                             uint8_t *out,
                             size_t out_cap,
                             size_t *out_len)
{
    size_t total = IAP2_LINK_HEADER_BYTES;
    if (payload != NULL) {
        total += payload_len + IAP2_LINK_CHECKSUM_BYTES;
    }
    if (total > IAP2_MAX_LINK_FRAME_BYTES || total > out_cap) {
        return false;
    }
    out[0] = 0xFFU;
    out[1] = 0x5AU;
    wr_be16(out + 2U, (uint16_t)total);
    out[4] = ctrl;
    out[5] = seq;
    out[6] = c->last_rx_seq;
    out[7] = sess_id;
    out[8] = csum_calc(out, IAP2_LINK_HEADER_BYTES - 1U);
    if (payload != NULL) {
        if (payload_len > 0U) {
            memcpy(out + IAP2_LINK_HEADER_BYTES, payload, payload_len);
        }
        out[total - 1U] = csum_calc(payload, payload_len);
    }
    *out_len = total;
    return true;
}

static bool send_link_frame(bk_cp_iap2_core_t *c,
                            const uint8_t *payload,
                            size_t payload_len,
                            uint8_t ctrl,
                            uint8_t seq,
                            uint8_t sess_id)
{
    uint8_t frame[IAP2_MAX_LINK_FRAME_BYTES];
    size_t flen = 0U;
    if (!build_link_frame(c, payload, payload_len, ctrl, seq, sess_id, frame, sizeof(frame), &flen)) {
        return false;
    }
    return link_tx(c, frame, flen);
}

static bool send_sync(bk_cp_iap2_core_t *c)
{
    uint8_t payload[19] = {
        1, 1, /* link version 1, max outgoing 1 */
        0, 0, /* max length filled below */
        0x0F, 0xA0, /* retransmit 4000ms */
        0x01, 0xF4, /* ack timeout 500ms */
        IAP2_MAX_RETRANSMISSIONS, 1,
        10, 0, 1, /* control session */
        11, 2, 1, /* EA session */
        12, 1, 2, /* file transfer */
    };
    wr_be16(payload + 2U, IAP2_MAX_LINK_FRAME_BYTES);
    return send_link_frame(c, payload, sizeof(payload), IAP2_CTRL_SYN, IAP2_INITIAL_SEQUENCE, 0U);
}

static bool send_ack(bk_cp_iap2_core_t *c)
{
    return send_link_frame(c, NULL, 0U, IAP2_CTRL_ACK, c->sent_seq, 0U);
}

static bool send_pending_csm(bk_cp_iap2_core_t *c, uint64_t now_ms);

static void retransmit_waiting(bk_cp_iap2_core_t *c, uint64_t now_ms)
{
    if (!c->waiting_ack || c->retransmit_len == 0U) {
        return;
    }
    if (c->retries >= IAP2_MAX_RETRANSMISSIONS) {
        link_fail(c, "link_ack_timeout");
        return;
    }
    c->retries++;
    c->tx_deadline_ms = now_ms + IAP2_RETRANSMIT_MS;
    if (!link_tx(c, c->retransmit, c->retransmit_len)) {
        link_fail(c, "retransmit_failed");
    }
}

static void csm_consume(bk_cp_iap2_core_t *c, const uint8_t *bytes, size_t len)
{
    size_t off = 0U;
    while (off < len && c->state != BK_CP_IAP2_DEAD) {
        if (c->csm_rx_len == sizeof(c->csm_rx)) {
            link_fail(c, "csm_rx_full");
            return;
        }
        size_t room = sizeof(c->csm_rx) - c->csm_rx_len;
        size_t take = (len - off < room) ? (len - off) : room;
        memcpy(c->csm_rx + c->csm_rx_len, bytes + off, take);
        c->csm_rx_len += take;
        off += take;

        while (c->csm_rx_len >= 2U) {
            if (c->csm_rx[0] != 0x40U || c->csm_rx[1] != 0x40U) {
                memmove(c->csm_rx, c->csm_rx + 1U, --c->csm_rx_len);
                c->bad_frames++;
                continue;
            }
            if (c->csm_rx_len < 6U) {
                break;
            }
            uint16_t flen = rd_be16(c->csm_rx + 2U);
            if (flen < 6U || flen > sizeof(c->csm_rx)) {
                memmove(c->csm_rx, c->csm_rx + 1U, --c->csm_rx_len);
                c->bad_frames++;
                continue;
            }
            if (c->csm_rx_len < flen) {
                break;
            }
            uint16_t msg_id = rd_be16(c->csm_rx + 4U);
            c->rx_frames++;
            if (c->msg_cb != NULL) {
                c->msg_cb(msg_id, c->csm_rx + 6U, (size_t)flen - 6U, c->ctx);
            }
            if (c->state != BK_CP_IAP2_READY) {
                return;
            }
            c->csm_rx_len -= flen;
            if (c->csm_rx_len > 0U) {
                memmove(c->csm_rx, c->csm_rx + flen, c->csm_rx_len);
            }
        }
    }
}

static void handle_link_frame(bk_cp_iap2_core_t *c, const uint8_t *f, size_t flen, uint64_t now_ms)
{
    uint8_t ctrl = f[4];
    uint8_t seq = f[5];
    uint8_t ack = f[6];
    uint8_t sess = f[7];
    bool has_payload = flen > IAP2_LINK_HEADER_BYTES;
    const uint8_t *payload = has_payload ? (f + IAP2_LINK_HEADER_BYTES) : NULL;
    size_t plen = has_payload ? (flen - IAP2_LINK_HEADER_BYTES - 1U) : 0U;

    if ((ctrl & IAP2_CTRL_RST) != 0U) {
        link_fail(c, "peer_rst");
        return;
    }
    if ((ctrl & IAP2_CTRL_SYN) != 0U) {
        if (c->state != BK_CP_IAP2_NEGOTIATING || plen < 10U || payload[0] != 1U) {
            c->bad_frames++;
            return;
        }
        c->peer_max_outgoing = payload[1];
        c->peer_max_length = rd_be16(payload + 2U);
        c->peer_sync_rx = true;
        c->last_rx_seq = seq;
        if (c->peer_max_outgoing == 0U || c->peer_max_length <= 10U) {
            link_fail(c, "peer_limits_invalid");
            return;
        }
        if (!send_ack(c)) {
            link_fail(c, "sync_ack_failed");
            return;
        }
    }
    if ((ctrl & IAP2_CTRL_ACK) != 0U) {
        if (c->state == BK_CP_IAP2_NEGOTIATING && c->peer_sync_rx && ack == IAP2_INITIAL_SEQUENCE) {
            c->sync_deadline_ms = 0U;
            c->sent_seq = IAP2_INITIAL_SEQUENCE;
            set_state(c, BK_CP_IAP2_READY, "link_synchronized");
        } else if (c->waiting_ack && ack == c->waiting_seq) {
            c->waiting_ack = false;
            c->tx_deadline_ms = 0U;
            c->retries = 0U;
            bk_cp_iap2_acked_cb_t cb = c->waiting_acked_cb;
            uint16_t mid = c->waiting_msg_id;
            void *cb_ctx = c->waiting_acked_ctx;
            c->waiting_acked_cb = NULL;
            c->waiting_acked_ctx = NULL;
            c->waiting_msg_id = 0U;
            if (cb != NULL) {
                cb(mid, cb_ctx);
            }
            (void)send_pending_csm(c, now_ms);
        }
    }
    if ((ctrl & IAP2_CTRL_EAK) != 0U && has_payload && c->state == BK_CP_IAP2_READY) {
        for (size_t i = 0U; i < plen; ++i) {
            if (payload[i] == c->waiting_seq) {
                retransmit_waiting(c, now_ms);
                break;
            }
        }
    }
    if (has_payload && ctrl == IAP2_CTRL_ACK && c->state == BK_CP_IAP2_READY) {
        uint8_t dist = (uint8_t)(seq - c->last_rx_seq);
        if (dist == 1U) {
            c->last_rx_seq = seq;
            if (sess == IAP2_CONTROL_SESSION_ID) {
                csm_consume(c, payload, plen);
            }
        }
        if (c->state == BK_CP_IAP2_READY && !send_ack(c)) {
            link_fail(c, "data_ack_failed");
        }
    }
}

static bool parse_link_frames(bk_cp_iap2_core_t *c, uint64_t now_ms)
{
    bool progressed = false;
    while (c->state != BK_CP_IAP2_DEAD) {
        while (c->rx_len >= 2U && (c->rx[0] != 0xFFU || c->rx[1] != 0x5AU)) {
            memmove(c->rx, c->rx + 1U, --c->rx_len);
            c->bad_frames++;
            progressed = true;
        }
        if (c->rx_len < IAP2_LINK_HEADER_BYTES) {
            break;
        }
        uint16_t flen = rd_be16(c->rx + 2U);
        if (flen < IAP2_LINK_HEADER_BYTES || flen > sizeof(c->rx)) {
            memmove(c->rx, c->rx + 1U, --c->rx_len);
            c->bad_frames++;
            progressed = true;
            continue;
        }
        if (c->rx_len < flen) {
            break;
        }
        if (!csum_ok(c->rx, IAP2_LINK_HEADER_BYTES) ||
            (flen > IAP2_LINK_HEADER_BYTES &&
             !csum_ok(c->rx + IAP2_LINK_HEADER_BYTES, (size_t)flen - IAP2_LINK_HEADER_BYTES))) {
            memmove(c->rx, c->rx + flen, c->rx_len - flen);
            c->rx_len -= flen;
            c->bad_frames++;
            progressed = true;
            continue;
        }
        handle_link_frame(c, c->rx, flen, now_ms);
        if (c->state == BK_CP_IAP2_DEAD || c->state == BK_CP_IAP2_IDLE) {
            return true;
        }
        memmove(c->rx, c->rx + flen, c->rx_len - flen);
        c->rx_len -= flen;
        progressed = true;
    }
    return progressed;
}

bk_cp_iap2_core_t *bk_cp_iap2_core_create(bk_cp_iap2_tx_cb_t tx_cb,
                                          bk_cp_iap2_msg_cb_t msg_cb,
                                          bk_cp_iap2_state_cb_t state_cb,
                                          void *ctx)
{
    if (tx_cb == NULL) {
        return NULL;
    }
    bk_cp_iap2_core_t *c = (bk_cp_iap2_core_t *)bk_port_calloc(1U, sizeof(*c), BK_MEM_CAP_PSRAM, "cp_iap2");
    if (c == NULL) {
        return NULL;
    }
    c->tx_cb = tx_cb;
    c->msg_cb = msg_cb;
    c->state_cb = state_cb;
    c->ctx = ctx;
    c->state = BK_CP_IAP2_IDLE;
    c->sent_seq = IAP2_INITIAL_SEQUENCE;
    return c;
}

void bk_cp_iap2_core_destroy(bk_cp_iap2_core_t *core)
{
    if (core != NULL) {
        bk_port_free(core);
    }
}

bool bk_cp_iap2_core_start(bk_cp_iap2_core_t *core, uint64_t now_ms)
{
    if (core == NULL || core->state != BK_CP_IAP2_IDLE) {
        return false;
    }
    set_state(core, BK_CP_IAP2_WAIT_MARKER, "transport_connected");
    if (!link_tx(core, k_iap2_marker, sizeof(k_iap2_marker))) {
        link_fail(core, "marker_tx_failed");
        return false;
    }
    core->marker_deadline_ms = now_ms + IAP2_MARKER_RESEND_MS;
    return true;
}

void bk_cp_iap2_core_feed(bk_cp_iap2_core_t *core, const uint8_t *bytes, size_t len, uint64_t now_ms)
{
    if (core == NULL || bytes == NULL || len == 0U ||
        core->state == BK_CP_IAP2_DEAD || core->state == BK_CP_IAP2_IDLE) {
        return;
    }
    size_t off = 0U;
    while (off < len && core->state != BK_CP_IAP2_DEAD) {
        if (core->rx_len == sizeof(core->rx)) {
            if (!parse_link_frames(core, now_ms)) {
                link_fail(core, "rx_full");
                return;
            }
        }
        size_t room = sizeof(core->rx) - core->rx_len;
        size_t take = (len - off < room) ? (len - off) : room;
        memcpy(core->rx + core->rx_len, bytes + off, take);
        core->rx_len += take;
        off += take;

        if (core->state == BK_CP_IAP2_WAIT_MARKER) {
            if (core->rx_len < sizeof(k_iap2_marker)) {
                continue;
            }
            if (memcmp(core->rx, k_iap2_marker, sizeof(k_iap2_marker)) != 0) {
                link_fail(core, "marker_invalid");
                return;
            }
            memmove(core->rx, core->rx + sizeof(k_iap2_marker), core->rx_len - sizeof(k_iap2_marker));
            core->rx_len -= sizeof(k_iap2_marker);
            core->marker_deadline_ms = 0U;
            set_state(core, BK_CP_IAP2_NEGOTIATING, "peer_marker_ok");
            if (!send_sync(core)) {
                link_fail(core, "sync_tx_failed");
                return;
            }
            core->sync_deadline_ms = now_ms + IAP2_SYNC_RESEND_MS;
        }
        (void)parse_link_frames(core, now_ms);
    }
}

void bk_cp_iap2_core_advance_time(bk_cp_iap2_core_t *core, uint64_t now_ms)
{
    if (core == NULL || core->state == BK_CP_IAP2_DEAD) {
        return;
    }
    if (core->state == BK_CP_IAP2_WAIT_MARKER && now_ms >= core->marker_deadline_ms) {
        core->marker_deadline_ms = now_ms + IAP2_MARKER_RESEND_MS;
        (void)link_tx(core, k_iap2_marker, sizeof(k_iap2_marker));
    }
    if (core->state == BK_CP_IAP2_NEGOTIATING && now_ms >= core->sync_deadline_ms) {
        core->sync_deadline_ms = now_ms + IAP2_SYNC_RESEND_MS;
        if (!send_sync(core)) {
            link_fail(core, "sync_retry_failed");
        }
    }
    if (core->state == BK_CP_IAP2_READY && core->waiting_ack && now_ms >= core->tx_deadline_ms) {
        retransmit_waiting(core, now_ms);
    }
}

bool bk_cp_iap2_core_send_csm(bk_cp_iap2_core_t *core,
                              uint16_t msg_id,
                              const uint8_t *body,
                              size_t body_len,
                              bk_cp_iap2_acked_cb_t acked_cb,
                              void *acked_ctx,
                              uint64_t now_ms)
{
    if (core == NULL || (body == NULL && body_len > 0U) ||
        core->state != BK_CP_IAP2_READY || body_len > IAP2_MAX_CSM_BODY_BYTES) {
        return false;
    }
    if (core->waiting_ack) {
        if (core->pending_count >= IAP2_PENDING_CSM_DEPTH) {
            return false;
        }
        size_t tail = (core->pending_head + core->pending_count) % IAP2_PENDING_CSM_DEPTH;
        pending_csm_t *p = &core->pending[tail];
        p->msg_id = msg_id;
        p->body_len = (uint16_t)body_len;
        p->acked_cb = acked_cb;
        p->acked_ctx = acked_ctx;
        if (body_len > 0U) {
            memcpy(p->body, body, body_len);
        }
        core->pending_count++;
        return true;
    }

    size_t csm_len = body_len + 6U;
    size_t peer_lim = (size_t)core->peer_max_length - IAP2_LINK_HEADER_BYTES - 1U;
    if (csm_len > peer_lim || csm_len + IAP2_LINK_HEADER_BYTES + 1U > sizeof(core->retransmit)) {
        return false;
    }

    uint8_t csm[IAP2_MAX_CSM_FRAME_BYTES];
    csm[0] = 0x40U;
    csm[1] = 0x40U;
    wr_be16(csm + 2U, (uint16_t)csm_len);
    wr_be16(csm + 4U, msg_id);
    if (body_len > 0U) {
        memcpy(csm + 6U, body, body_len);
    }

    core->sent_seq = (uint8_t)(core->sent_seq + 1U);
    size_t link_len = 0U;
    if (!build_link_frame(core, csm, csm_len, IAP2_CTRL_ACK, core->sent_seq,
                          IAP2_CONTROL_SESSION_ID, core->retransmit, sizeof(core->retransmit), &link_len)) {
        return false;
    }
    if (!link_tx(core, core->retransmit, link_len)) {
        link_fail(core, "csm_tx_failed");
        return false;
    }
    core->retransmit_len = link_len;
    core->waiting_seq = core->sent_seq;
    core->waiting_msg_id = msg_id;
    core->waiting_acked_cb = acked_cb;
    core->waiting_acked_ctx = acked_ctx;
    core->waiting_ack = true;
    core->retries = 0U;
    core->tx_deadline_ms = now_ms + IAP2_RETRANSMIT_MS;
    return true;
}

static bool send_pending_csm(bk_cp_iap2_core_t *c, uint64_t now_ms)
{
    if (c == NULL || c->waiting_ack || c->pending_count == 0U || c->state != BK_CP_IAP2_READY) {
        return false;
    }
    pending_csm_t p = c->pending[c->pending_head];
    c->pending_head = (c->pending_head + 1U) % IAP2_PENDING_CSM_DEPTH;
    c->pending_count--;
    return bk_cp_iap2_core_send_csm(c, p.msg_id, p.body, p.body_len, p.acked_cb, p.acked_ctx, now_ms);
}

bk_cp_iap2_state_t bk_cp_iap2_core_state(const bk_cp_iap2_core_t *core)
{
    return core ? core->state : BK_CP_IAP2_DEAD;
}

uint32_t bk_cp_iap2_core_rx_frames(const bk_cp_iap2_core_t *core)
{
    return core ? core->rx_frames : 0U;
}

uint32_t bk_cp_iap2_core_bad_frames(const bk_cp_iap2_core_t *core)
{
    return core ? core->bad_frames : 0U;
}

/* ---- TLV Parameter Helpers ---- */

void bk_cp_iap2_body_init(bk_cp_iap2_body_t *b, uint8_t *buf, size_t cap)
{
    b->buf = buf;
    b->cap = cap;
    b->len = 0U;
    b->ok = (buf != NULL && cap > 0U);
}

bool bk_cp_iap2_body_add(bk_cp_iap2_body_t *b, uint16_t id, const void *data, size_t len)
{
    if (!b->ok || len > 65531U || b->cap - b->len < 4U || len > b->cap - b->len - 4U ||
        (data == NULL && len > 0U)) {
        b->ok = false;
        return false;
    }
    wr_be16(b->buf + b->len, (uint16_t)(len + 4U));
    wr_be16(b->buf + b->len + 2U, id);
    if (len > 0U) {
        memcpy(b->buf + b->len + 4U, data, len);
    }
    b->len += len + 4U;
    return true;
}

bool bk_cp_iap2_body_text(bk_cp_iap2_body_t *b, uint16_t id, const char *s)
{
    if (s == NULL) {
        b->ok = false;
        return false;
    }
    return bk_cp_iap2_body_add(b, id, s, strlen(s) + 1U);
}

bool bk_cp_iap2_body_u8(bk_cp_iap2_body_t *b, uint16_t id, uint8_t v)
{
    return bk_cp_iap2_body_add(b, id, &v, 1U);
}

bool bk_cp_iap2_body_u16(bk_cp_iap2_body_t *b, uint16_t id, uint16_t v)
{
    uint8_t p[2];
    wr_be16(p, v);
    return bk_cp_iap2_body_add(b, id, p, 2U);
}

bool bk_cp_iap2_body_u32(bk_cp_iap2_body_t *b, uint16_t id, uint32_t v)
{
    uint8_t p[4];
    wr_be16(p, (uint16_t)(v >> 16));
    wr_be16(p + 2U, (uint16_t)(v & 0xFFFFU));
    return bk_cp_iap2_body_add(b, id, p, 4U);
}

bool bk_cp_iap2_body_u16_list(bk_cp_iap2_body_t *b, uint16_t id, const uint16_t *vals, size_t count)
{
    if (count > 32U || (vals == NULL && count > 0U)) {
        b->ok = false;
        return false;
    }
    uint8_t packed[64];
    for (size_t i = 0U; i < count; ++i) {
        wr_be16(packed + i * 2U, vals[i]);
    }
    return bk_cp_iap2_body_add(b, id, packed, count * 2U);
}

bool bk_cp_iap2_find_param_zero(const uint8_t *body, size_t len, bk_cp_iap2_param_t *out)
{
    if (out == NULL || (body == NULL && len > 0U)) {
        return false;
    }
    bool found = false;
    size_t pos = 0U;
    while (pos < len) {
        if (len - pos < 4U) {
            return false;
        }
        size_t plen = rd_be16(body + pos);
        if (plen < 4U || plen > len - pos) {
            return false;
        }
        uint16_t pid = rd_be16(body + pos + 2U);
        if (pid == 0U) {
            if (found) {
                return false;
            }
            found = true;
            out->id = 0U;
            out->data = body + pos + 4U;
            out->len = plen - 4U;
        }
        pos += plen;
    }
    return found;
}

/* ---- High-Level iAP2 Control Client ---- */

typedef struct {
    const bk_cp_iap2_transport_t *tp;
    const bk_cp_iap2_client_cfg_t *cfg;
    bk_cp_iap2_core_t *core;
    bool stopped;
    bool identity_sent;
    bool identified;
    bool cert_sent;
    bool sig_pending;
    bool sig_acked;
    bool authenticated;
    bool availability_pending;
    bool session_started;
    uint64_t deadline_ms;
} iap2_client_t;

static void client_emit(iap2_client_t *cl, bk_cp_iap2_evt_t evt, const char *detail)
{
    if (cl->cfg->on_event != NULL) {
        cl->cfg->on_event(evt, cl->cfg->generation, detail, cl->cfg->event_ctx);
    }
}

static bool client_tx_cb(const uint8_t *p, size_t n, void *ctx)
{
    iap2_client_t *cl = (iap2_client_t *)ctx;
    return cl->tp->write(cl->tp->ctx, p, n);
}

static void client_state_cb(bk_cp_iap2_state_t st, const char *reason, void *ctx)
{
    iap2_client_t *cl = (iap2_client_t *)ctx;
    (void)reason;
    IAP2_LOGI("LINK_STATE=%u reason=%s\r\n", (unsigned)st, reason ? reason : "");
    if (st == BK_CP_IAP2_READY) {
        cl->deadline_ms = bk_port_get_time_ms() + 30000U;
        IAP2_LOGI("IAP2_LINK_READY\r\n");
        client_emit(cl, BK_CP_IAP2_EVT_LINK_READY, "IAP2_LINK_READY");
    } else if (st == BK_CP_IAP2_DEAD) {
        cl->stopped = true;
    }
}

static void client_sig_acked_cb(uint16_t msg_id, void *ctx)
{
    iap2_client_t *cl = (iap2_client_t *)ctx;
    if (msg_id == 0xAA03U && cl->sig_pending) {
        cl->sig_acked = true;
        IAP2_LOGI("MFI_SIGNATURE_ACKED\r\n");
    }
}

static void client_send_identity(iap2_client_t *cl)
{
    if (cl->cfg->ncm_interface < 0) {
        IAP2_LOGE("NCM interface index unknown\r\n");
        cl->stopped = true;
        return;
    }
    uint8_t buf[512];
    bk_cp_iap2_body_t b;
    bk_cp_iap2_body_init(&b, buf, sizeof(buf));
    const char *ser = (cl->cfg->serial_number && cl->cfg->serial_number[0]) ? cl->cfg->serial_number : "BK7259000001";
    bk_cp_iap2_body_text(&b, 0U, "BK7259 CarPlay");
    bk_cp_iap2_body_text(&b, 1U, "BK7259_QFN128B");
    bk_cp_iap2_body_text(&b, 2U, "Beken Open Framework");
    bk_cp_iap2_body_text(&b, 3U, ser);
    bk_cp_iap2_body_text(&b, 4U, "0.2");
    bk_cp_iap2_body_text(&b, 5U, "EVB_V1");

    static const uint16_t k_sent[] = {
        0xAA01, 0xAA03, 0x5000, 0x5002, 0x5200, 0x5203,
        0xAE00, 0xAE02, 0x4157, 0x4159, 0x4154, 0x4156, 0xAE03, 0x4301
    };
    static const uint16_t k_recv[] = {
        0xAA00, 0xAA02, 0xAA04, 0xAA05, 0x5001, 0x5201,
        0x5202, 0xAE01, 0x4158, 0x4155, 0x4300
    };
    bk_cp_iap2_body_u16_list(&b, 6U, k_sent, sizeof(k_sent) / sizeof(k_sent[0]));
    bk_cp_iap2_body_u16_list(&b, 7U, k_recv, sizeof(k_recv) / sizeof(k_recv[0]));
    bk_cp_iap2_body_u8(&b, 8U, 2U);
    bk_cp_iap2_body_u16(&b, 9U, 20U);
    bk_cp_iap2_body_text(&b, 12U, "en");
    bk_cp_iap2_body_text(&b, 13U, "en");

    uint8_t usb_buf[96];
    bk_cp_iap2_body_t usb;
    bk_cp_iap2_body_init(&usb, usb_buf, sizeof(usb_buf));
    bk_cp_iap2_body_u16(&usb, 0U, 0U);
    bk_cp_iap2_body_text(&usb, 1U, "USBHostTransport");
    bk_cp_iap2_body_add(&usb, 2U, NULL, 0U);
    bk_cp_iap2_body_u8(&usb, 3U, (uint8_t)cl->cfg->ncm_interface);
    bk_cp_iap2_body_add(&usb, 4U, NULL, 0U);
    bk_cp_iap2_body_add(&b, 16U, usb.buf, usb.len);

    uint8_t rt_buf[64];
    bk_cp_iap2_body_t rt;
    bk_cp_iap2_body_init(&rt, rt_buf, sizeof(rt_buf));
    bk_cp_iap2_body_u16(&rt, 0U, 42U);
    bk_cp_iap2_body_text(&rt, 1U, "RouteGuidance");
    bk_cp_iap2_body_u16(&rt, 2U, 64U);
    bk_cp_iap2_body_u16(&rt, 4U, 64U);
    bk_cp_iap2_body_u16(&rt, 6U, 8U);
    bk_cp_iap2_body_add(&b, 30U, rt.buf, rt.len);

    if (b.ok && bk_cp_iap2_core_send_csm(cl->core, 0x1D01U, b.buf, b.len, NULL, NULL, bk_port_get_time_ms())) {
        cl->identity_sent = true;
        IAP2_LOGI("IDENTIFICATION_SENT bytes=%u ncm_if=%d\r\n", (unsigned)b.len, cl->cfg->ncm_interface);
    } else {
        cl->stopped = true;
    }
}

static void client_handle_cert_req(iap2_client_t *cl)
{
    const bk_cp_auth_provider_t *ap = cl->cfg->auth_provider;
    if (ap == NULL || ap->get_certificate == NULL) {
        IAP2_LOGW("AUTH_MISSING: phone requested MFi cert (0xaa00), no auth provider bound\r\n");
        client_emit(cl, BK_CP_IAP2_EVT_AUTH_MISSING, "auth_provider_unbound");
        cl->stopped = true;
        return;
    }
    uint8_t *cert = (uint8_t *)bk_port_malloc(1536U, BK_MEM_CAP_PSRAM, "cp_mfi_c");
    uint8_t *pkt = (uint8_t *)bk_port_malloc(1544U, BK_MEM_CAP_PSRAM, "cp_mfi_p");
    if (cert == NULL || pkt == NULL) {
        if (cert) bk_port_free(cert);
        if (pkt) bk_port_free(pkt);
        cl->stopped = true;
        return;
    }
    size_t cert_len = 0U;
    bk_err_t err = ap->get_certificate(ap->ctx, cert, 1536U, &cert_len);
    if (err != BK_OK || cert_len == 0U || cert_len > 1536U) {
        IAP2_LOGW("AUTH_MISSING: auth provider returned err=%d len=%u\r\n", (int)err, (unsigned)cert_len);
        client_emit(cl, BK_CP_IAP2_EVT_AUTH_MISSING, "cert_unavailable");
        cl->stopped = true;
    } else {
        bk_cp_iap2_body_t b;
        bk_cp_iap2_body_init(&b, pkt, 1544U);
        bk_cp_iap2_body_add(&b, 0U, cert, cert_len);
        if (b.ok && bk_cp_iap2_core_send_csm(cl->core, 0xAA01U, b.buf, b.len, NULL, NULL, bk_port_get_time_ms())) {
            cl->cert_sent = true;
            IAP2_LOGI("MFI_CERTIFICATE_SENT bytes=%u\r\n", (unsigned)cert_len);
        } else {
            cl->stopped = true;
        }
    }
    bk_port_free(cert);
    bk_port_free(pkt);
}

static void client_handle_challenge(iap2_client_t *cl, const uint8_t *body, size_t len)
{
    const bk_cp_auth_provider_t *ap = cl->cfg->auth_provider;
    bk_cp_iap2_param_t p;
    if (ap == NULL || ap->sign_challenge == NULL || !cl->cert_sent || cl->sig_pending ||
        !bk_cp_iap2_find_param_zero(body, len, &p) || p.len != 32U) {
        IAP2_LOGE("Invalid authentication challenge\r\n");
        cl->stopped = true;
        return;
    }
    uint8_t sig[128];
    size_t sig_len = 0U;
    bk_err_t err = ap->sign_challenge(ap->ctx, p.data, p.len, sig, sizeof(sig), &sig_len);
    if (err != BK_OK || sig_len == 0U || sig_len > sizeof(sig)) {
        IAP2_LOGE("Challenge signing failed err=%d\r\n", (int)err);
        cl->stopped = true;
        return;
    }
    uint8_t pkt[140];
    bk_cp_iap2_body_t b;
    bk_cp_iap2_body_init(&b, pkt, sizeof(pkt));
    bk_cp_iap2_body_add(&b, 0U, sig, sig_len);
    cl->sig_pending = true;
    if (b.ok && bk_cp_iap2_core_send_csm(cl->core, 0xAA03U, b.buf, b.len,
                                         client_sig_acked_cb, cl, bk_port_get_time_ms())) {
        IAP2_LOGI("MFI_SIGNATURE_SENT bytes=%u\r\n", (unsigned)sig_len);
    } else {
        cl->stopped = true;
    }
}

static void client_start_acked_cb(uint16_t msg_id, void *ctx)
{
    (void)msg_id;
    IAP2_LOGI("CARPLAY_START_SESSION_ACKED by phone\r\n");
    if (ctx != NULL) {
        client_emit((iap2_client_t *)ctx, BK_CP_IAP2_EVT_SESSION_STARTED, "CARPLAY_START_SESSION_ACKED");
    }
}

static void client_send_power_ready(iap2_client_t *cl)
{
    uint8_t pwr[16];
    bk_cp_iap2_body_t pb;
    bk_cp_iap2_body_init(&pb, pwr, sizeof(pwr));
    bk_cp_iap2_body_u16(&pb, 0U, 0U);
    bk_cp_iap2_body_u8(&pb, 1U, 0U);
    (void)bk_cp_iap2_core_send_csm(cl->core, 0xAE03U, pb.buf, pb.len, NULL, NULL, bk_port_get_time_ms());
}

static void client_msg_cb(uint16_t msg_id, const uint8_t *body, size_t len, void *ctx)
{
    iap2_client_t *cl = (iap2_client_t *)ctx;
    if (cl->stopped) {
        return;
    }
    IAP2_LOGI("CSM_RX id=0x%04x bytes=%u\r\n", (unsigned)msg_id, (unsigned)len);
    switch (msg_id) {
    case 0x1D00U:
        client_send_identity(cl);
        break;
    case 0x1D02U:
        if (!cl->identity_sent) {
            cl->stopped = true;
            break;
        }
        cl->identified = true;
        cl->deadline_ms = bk_port_get_time_ms() + 30000U;
        IAP2_LOGI("IAP2_IDENTIFIED\r\n");
        client_emit(cl, BK_CP_IAP2_EVT_IDENTIFIED, "IAP2_IDENTIFIED");
        if (cl->authenticated) {
            client_send_power_ready(cl);
        }
        break;
    case 0x1D03U:
        IAP2_LOGE("IDENTIFICATION_REJECTED bytes=%u\r\n", (unsigned)len);
        cl->stopped = true;
        break;
    case 0xAA00U:
        client_handle_cert_req(cl);
        break;
    case 0xAA02U:
        client_handle_challenge(cl, body, len);
        break;
    case 0xAA04U:
        IAP2_LOGE("IAP2_AUTH_REJECTED by phone\r\n");
        client_emit(cl, BK_CP_IAP2_EVT_AUTH_REJECTED, "phone_rejected_auth");
        cl->stopped = true;
        break;
    case 0xAA05U:
        if (!cl->cert_sent || !cl->sig_pending || !cl->sig_acked || cl->authenticated) {
            cl->stopped = true;
            break;
        }
        cl->authenticated = true;
        cl->deadline_ms = bk_port_get_time_ms() + 30000U;
        IAP2_LOGI("IAP2_AUTHENTICATED\r\n");
        client_emit(cl, BK_CP_IAP2_EVT_AUTHENTICATED, "IAP2_AUTHENTICATED");
        if (cl->identified) {
            client_send_power_ready(cl);
        }
        break;
    case 0x4300U:
        IAP2_LOGI("CARPLAY_AVAILABILITY received! len=%u\r\n", (unsigned)len);
        if (len > 0U) {
            char hex[128];
            size_t pos = 0U;
            size_t show = (len < 40U) ? len : 40U;
            for (size_t i = 0U; i < show && pos + 3U < sizeof(hex); ++i) {
                pos += (size_t)snprintf(hex + pos, sizeof(hex) - pos, "%02x", body[i]);
            }
            IAP2_LOGI("CARPLAY_AVAIL_HEX: %s\r\n", hex);
        }
        cl->availability_pending = true;
        client_emit(cl, BK_CP_IAP2_EVT_CARPLAY_AVAILABLE, "CARPLAY_AVAILABILITY");
        break;
    case 0x5001U:
    case 0x5201U:
    case 0x5202U:
    case 0xAE01U:
    case 0x4158U:
    case 0x4155U:
        break;
    default:
        IAP2_LOGW("Unhandled CSM id=0x%04x\r\n", (unsigned)msg_id);
        break;
    }
}

void bk_cp_iap2_client_run(const bk_cp_iap2_transport_t *transport,
                           const bk_cp_iap2_client_cfg_t *cfg)
{
    if (transport == NULL || transport->read == NULL || transport->write == NULL || cfg == NULL) {
        return;
    }
    iap2_client_t cl;
    memset(&cl, 0, sizeof(cl));
    cl.tp = transport;
    cl.cfg = cfg;
    cl.core = bk_cp_iap2_core_create(client_tx_cb, client_msg_cb, client_state_cb, &cl);
    if (cl.core == NULL) {
        IAP2_LOGE("iap2_core allocation failed\r\n");
        return;
    }

    uint8_t *rx = (uint8_t *)bk_port_malloc(2048U, BK_MEM_CAP_PSRAM, "cp_iap2_rx");
    if (rx == NULL) {
        bk_cp_iap2_core_destroy(cl.core);
        return;
    }

    cl.deadline_ms = bk_port_get_time_ms() + 30000U;
    (void)bk_cp_iap2_core_start(cl.core, bk_port_get_time_ms());

    while (!cl.stopped && (transport->is_alive == NULL || transport->is_alive(transport->ctx))) {
        int n = transport->read(transport->ctx, rx, 2048U, 50U);
        if (n < 0) {
            IAP2_LOGW("iAP2 transport closed\r\n");
            break;
        }
        uint64_t now = bk_port_get_time_ms();
        if (n > 0) {
            bk_cp_iap2_core_feed(cl.core, rx, (size_t)n, now);
        }
        bk_cp_iap2_core_advance_time(cl.core, now);
        if (cl.availability_pending && cl.identified && cl.authenticated) {
            /* Hold the control-stage deadline open while we wait for preferred
             * NCM IPv6 / AirPlay bind — otherwise a slow DAD can expire the
             * 30s timer before 0x4301 is sent and auto-cast never starts. */
            cl.deadline_ms = now + 15000U;
            bk_cp_airplay_status_t ast;
            bk_cp_airplay_get_status(&ast);
            /* Require a real preferred link-local (get_status leaves empty if not). */
            if (ast.ipv6_addr[0] != '\0' &&
                !(ast.ipv6_addr[0] == ':' && ast.ipv6_addr[1] == ':' &&
                  ast.ipv6_addr[2] == '\0')) {
                uint16_t running_port = 0U;
                /* RTSP bind runs on cp_ap_boot — never block this iAP2 loop. */
                if (!bk_cp_airplay_full_is_running(&running_port) || running_port == 0U) {
                    bk_cp_airplay_full_request_start();
                } else {
                    char dev_id[32] = "16:E6:80:D3:3F:FA";
                    char pubkey[80] = {0};
                    char srcver[32] = "950.7.1";
                    uint16_t port = 0U;
                    /* Server already up: full_start only fills identity/port. */
                    if (bk_cp_airplay_full_start(dev_id, sizeof(dev_id),
                                                 pubkey, sizeof(pubkey),
                                                 srcver, sizeof(srcver),
                                                 &port) == BK_OK && port > 0U) {
                        uint8_t body_buf[384];
                        uint8_t wired_buf[96];
                        bk_cp_iap2_body_t body, wired;
                        bk_cp_iap2_body_init(&wired, wired_buf, sizeof(wired_buf));
                        bk_cp_iap2_body_text(&wired, 0U, ast.ipv6_addr);
                        bk_cp_iap2_body_init(&body, body_buf, sizeof(body_buf));
                        bk_cp_iap2_body_add(&body, 0U, wired.buf, wired.len);
                        bk_cp_iap2_body_u32(&body, 2U, port);
                        bk_cp_iap2_body_text(&body, 3U, dev_id);
                        bk_cp_iap2_body_text(&body, 4U, pubkey);
                        bk_cp_iap2_body_text(&body, 5U, srcver);
                        /* Arm accept before 0x4301 so the phone's SYN is not dropped. */
                        if (bk_cp_airplay_full_start_accept() != BK_OK) {
                            IAP2_LOGW("AirPlay RTSP accept task failed to start\r\n");
                        }
                        if (body.ok && bk_cp_iap2_core_send_csm(cl.core, 0x4301U, body.buf, body.len, client_start_acked_cb, &cl, now)) {
                            cl.session_started = true;
                            cl.availability_pending = false;
                            cl.deadline_ms = 0U;
                            IAP2_LOGI("CARPLAY_START_SESSION (0x4301) sent! len=%u IPv6=%s port=%u dev=%s pk=%.16s..\r\n",
                                      (unsigned)body.len, ast.ipv6_addr, (unsigned)port, dev_id, pubkey);
                        }
                        /* If CSM send failed, keep availability_pending for retry. */
                    }
                }
            }
        }
        if (cl.deadline_ms != 0U && now > cl.deadline_ms) {
            IAP2_LOGW("iAP2 control stage timeout\r\n");
            break;
        }
        bk_port_sleep_ms(2U);
    }

    IAP2_LOGI("IAP2_END identified=%d authenticated=%d rx=%u bad=%u\r\n",
              cl.identified ? 1 : 0,
              cl.authenticated ? 1 : 0,
              (unsigned)bk_cp_iap2_core_rx_frames(cl.core),
              (unsigned)bk_cp_iap2_core_bad_frames(cl.core));
    client_emit(&cl, BK_CP_IAP2_EVT_STOPPED, "IAP2_END");
    /* AirPlay lifetime follows USB/NCM, not the iAP2 control-loop return.
     * Stopping here tears down an in-progress RTSP/screen session. */

    bk_port_free(rx);
    bk_cp_iap2_core_destroy(cl.core);
}
