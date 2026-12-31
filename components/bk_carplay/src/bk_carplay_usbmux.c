/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "bk_carplay_usbmux.h"

#include <string.h>

static uint16_t rd_be16(const uint8_t *p)
{
    return (uint16_t)(((uint16_t)p[0] << 8) | p[1]);
}

static uint32_t rd_be32(const uint8_t *p)
{
    return ((uint32_t)p[0] << 24) | ((uint32_t)p[1] << 16) |
           ((uint32_t)p[2] << 8) | (uint32_t)p[3];
}

static void wr_be16(uint8_t *p, uint16_t v)
{
    p[0] = (uint8_t)(v >> 8);
    p[1] = (uint8_t)(v & 0xFFU);
}

static void wr_be32(uint8_t *p, uint32_t v)
{
    p[0] = (uint8_t)(v >> 24);
    p[1] = (uint8_t)((v >> 16) & 0xFFU);
    p[2] = (uint8_t)((v >> 8) & 0xFFU);
    p[3] = (uint8_t)(v & 0xFFU);
}

size_t bk_cp_usbmux_build_version_req(uint8_t out[20])
{
    memset(out, 0, 20U);
    wr_be32(out + 0, 0U);  /* protocol = 0 (version) */
    wr_be32(out + 4, 20U); /* length = 20 */
    wr_be32(out + 8, 2U);  /* major = 2 */
    wr_be32(out + 12, 0U); /* minor = 0 */
    wr_be32(out + 16, 0U); /* reserved */
    return 20U;
}

static bool send_raw(bk_cp_usbmux_t *mux, const uint8_t *data, size_t len)
{
    if (mux->failed || mux->tx_fn == NULL) {
        return false;
    }
    if (!mux->tx_fn(data, len, mux->user_ctx)) {
        mux->failed = true;
        return false;
    }
    mux->tx_frames++;
    return true;
}

static bool send_mux_frame(bk_cp_usbmux_t *mux, uint32_t protocol,
                           const uint8_t *payload, size_t payload_len)
{
    uint8_t pkt[1024];
    if (payload_len > sizeof(pkt) - 16U) {
        mux->failed = true;
        return false;
    }
    wr_be32(pkt + 0, protocol);
    wr_be32(pkt + 4, (uint32_t)(payload_len + 16U));
    wr_be32(pkt + 8, BK_CP_USBMUX_MAGIC);
    wr_be16(pkt + 12, mux->mux_seq++);
    wr_be16(pkt + 14, mux->mux_ack);
    if (payload_len > 0U && payload != NULL) {
        memcpy(pkt + 16U, payload, payload_len);
    }
    return send_raw(mux, pkt, payload_len + 16U);
}

static bool send_tcp_ports(bk_cp_usbmux_t *mux,
                           uint16_t local_port,
                           uint16_t remote_port,
                           uint32_t *io_seq,
                           uint32_t ack,
                           uint8_t flags,
                           const uint8_t *payload,
                           size_t payload_len)
{
    uint8_t seg[960];
    if (payload_len > sizeof(seg) - 20U) {
        mux->failed = true;
        return false;
    }
    memset(seg, 0, 20U);
    wr_be16(seg + 0, local_port);
    wr_be16(seg + 2, remote_port);
    wr_be32(seg + 4, *io_seq);
    wr_be32(seg + 8, ack);
    seg[12] = 0x50U; /* data offset = 5 (20 bytes) */
    seg[13] = flags;
    wr_be16(seg + 14, 512U); /* window */
    if (payload_len > 0U && payload != NULL) {
        memcpy(seg + 20U, payload, payload_len);
    }
    if (!send_mux_frame(mux, 6U, seg, payload_len + 20U)) {
        return false;
    }
    *io_seq += (uint32_t)payload_len + ((flags & 0x02U) ? 1U : 0U) + ((flags & 0x01U) ? 1U : 0U);
    return true;
}

static bool send_probe_tcp(bk_cp_usbmux_t *mux, uint8_t flags,
                           const uint8_t *payload, size_t payload_len)
{
    return send_tcp_ports(mux, 1U, BK_CP_USBMUX_LOCKDOWN_PORT,
                          &mux->tcp_seq, mux->tcp_ack, flags, payload, payload_len);
}

static bool send_lockdown_query_type(bk_cp_usbmux_t *mux)
{
    static const char k_xml[] =
        "<?xml version=\"1.0\" encoding=\"UTF-8\"?>"
        "<!DOCTYPE plist PUBLIC \"-//Apple//DTD PLIST 1.0//EN\" "
        "\"http://www.apple.com/DTDs/PropertyList-1.0.dtd\">"
        "<plist version=\"1.0\"><dict>"
        "<key>Label</key><string>BK7259_CarPlay</string>"
        "<key>Request</key><string>QueryType</string>"
        "</dict></plist>";
    const size_t xml_len = sizeof(k_xml) - 1U;
    uint8_t payload[sizeof(k_xml) + 4U];
    wr_be32(payload, (uint32_t)xml_len);
    memcpy(payload + 4U, k_xml, xml_len);
    mux->query_sent = true;
    /* iOS USBMUX uses ACK-only (0x10) data packets for Lockdown transport. */
    return send_probe_tcp(mux, 0x10U, payload, xml_len + 4U);
}

static bool append_lockdown_reply(bk_cp_usbmux_t *mux, const uint8_t *data, size_t len)
{
    size_t pos = 0;
    while (pos < len && mux->reply_hdr_used < 4U) {
        mux->reply_hdr[mux->reply_hdr_used++] = data[pos++];
        if (mux->reply_hdr_used == 4U) {
            mux->reply_expected = rd_be32(mux->reply_hdr);
            if (mux->reply_expected == 0U || mux->reply_expected >= sizeof(mux->reply_body)) {
                mux->failed = true;
                return false;
            }
        }
    }
    if (mux->reply_hdr_used == 4U && pos < len) {
        size_t avail = len - pos;
        size_t rem = (size_t)mux->reply_expected - mux->reply_body_used;
        size_t take = (avail < rem) ? avail : rem;
        memcpy(mux->reply_body + mux->reply_body_used, data + pos, take);
        mux->reply_body_used += take;
        mux->reply_body[mux->reply_body_used] = '\0';
        if (mux->reply_body_used == (size_t)mux->reply_expected) {
            mux->query_complete = true;
            mux->lockdown_verified = (strstr(mux->reply_body, "com.apple.mobile.lockdown") != NULL);
            /* Close probe connection cleanly with FIN+ACK so phone does not reset later. */
            (void)send_probe_tcp(mux, 0x11U, NULL, 0U);
            if (mux->ready_fn != NULL) {
                mux->ready_fn(mux->lockdown_verified, mux->user_ctx);
            }
        }
    }
    return true;
}

static bk_cp_usbmux_chan_t *find_channel(bk_cp_usbmux_t *mux, uint16_t local_port)
{
    for (size_t i = 0; i < BK_CP_USBMUX_MAX_CHANNELS; ++i) {
        if (mux->channels[i].in_use && mux->channels[i].local_port == local_port) {
            return &mux->channels[i];
        }
    }
    return NULL;
}

static void handle_channel_tcp(bk_cp_usbmux_t *mux,
                               bk_cp_usbmux_chan_t *ch,
                               uint32_t seq,
                               uint32_t ack,
                               uint8_t flags,
                               const uint8_t *payload,
                               size_t payload_len)
{
    if ((flags & 0x04U) != 0U) { /* RST */
        if (!ch->closed) {
            ch->closed = true;
            if (mux->tcp_cb != NULL) {
                mux->tcp_cb(ch->local_port, BK_CP_USBMUX_TCP_CLOSED, NULL, 0U, mux->tcp_cb_ctx);
            }
        }
        return;
    }

    if ((flags & 0x12U) == 0x12U) { /* SYN+ACK */
        if (ch->closed || ch->established || payload_len != 0U || ack != ch->tcp_seq) {
            return;
        }
        ch->tcp_ack = seq + 1U;
        if (send_tcp_ports(mux, ch->local_port, ch->remote_port,
                           &ch->tcp_seq, ch->tcp_ack, 0x10U, NULL, 0U)) {
            ch->established = true;
            if (mux->tcp_cb != NULL) {
                mux->tcp_cb(ch->local_port, BK_CP_USBMUX_TCP_CONNECTED, NULL, 0U, mux->tcp_cb_ctx);
            }
        }
        return;
    }

    if (ch->closed || !ch->established) {
        return;
    }

    if (payload_len > 0U) {
        if (seq != ch->tcp_ack) {
            (void)send_tcp_ports(mux, ch->local_port, ch->remote_port,
                                 &ch->tcp_seq, ch->tcp_ack, 0x10U, NULL, 0U);
            return;
        }
        ch->tcp_ack += (uint32_t)payload_len;
        (void)send_tcp_ports(mux, ch->local_port, ch->remote_port,
                             &ch->tcp_seq, ch->tcp_ack, 0x10U, NULL, 0U);
        if (mux->tcp_cb != NULL) {
            mux->tcp_cb(ch->local_port, BK_CP_USBMUX_TCP_DATA, payload, payload_len, mux->tcp_cb_ctx);
        }
    }

    if ((flags & 0x01U) != 0U) { /* FIN */
        if (seq + (uint32_t)payload_len == ch->tcp_ack) {
            ch->tcp_ack++;
            (void)send_tcp_ports(mux, ch->local_port, ch->remote_port,
                                 &ch->tcp_seq, ch->tcp_ack, 0x10U, NULL, 0U);
            ch->closed = true;
            if (mux->tcp_cb != NULL) {
                mux->tcp_cb(ch->local_port, BK_CP_USBMUX_TCP_CLOSED, NULL, 0U, mux->tcp_cb_ctx);
            }
        }
    }
}

static void handle_frame(bk_cp_usbmux_t *mux, const uint8_t *p, size_t n)
{
    mux->rx_frames++;
    uint32_t protocol = rd_be32(p);

    if (!mux->version_ok) {
        if (protocol != 0U || n != 20U || rd_be32(p + 8U) != 2U) {
            mux->failed = true;
            return;
        }
        mux->version_ok = true;
        mux->optional_padding = true;
        uint8_t setup = 7U;
        if (!send_mux_frame(mux, 2U, &setup, 1U)) {
            return;
        }
        (void)send_probe_tcp(mux, 0x02U, NULL, 0U); /* TCP SYN to 62078 */
        return;
    }

    mux->mux_ack = rd_be16(p + 12U);
    if (protocol != 6U) {
        return;
    }
    if (n < 36U) {
        mux->failed = true;
        return;
    }

    const uint8_t *t = p + 16U;
    size_t th = (size_t)(t[12] >> 4) * 4U;
    if (th < 20U || th > n - 16U) {
        mux->failed = true;
        return;
    }

    uint16_t src_port = rd_be16(t + 0U);
    uint16_t dst_port = rd_be16(t + 2U);
    uint32_t seq = rd_be32(t + 4U);
    uint32_t ack = rd_be32(t + 8U);
    uint8_t flags = t[13];
    size_t bytes = n - 16U - th;

    mux->optional_padding = (n == 36U && flags == 0x12U && rd_be32(p + 8U) == BK_CP_USBMUX_REPLY_MAGIC);

    /* Multi-channel sockets (local_port >= 2) */
    if (dst_port >= 2U) {
        bk_cp_usbmux_chan_t *ch = find_channel(mux, dst_port);
        if (ch != NULL && ch->remote_port == src_port) {
            handle_channel_tcp(mux, ch, seq, ack, flags, t + th, bytes);
        }
        return;
    }

    /* Built-in probe socket (local_port == 1 -> remote_port == 62078) */
    if (dst_port != 1U || src_port != BK_CP_USBMUX_LOCKDOWN_PORT) {
        return;
    }

    if ((flags & 0x04U) != 0U) { /* RST */
        if (mux->query_complete) {
            mux->tcp_connected = false;
            return;
        }
        mux->failed = true;
        return;
    }

    if ((flags & 0x02U) != 0U) { /* SYN+ACK */
        if (mux->tcp_connected || (flags & 0x10U) == 0U || ack != mux->tcp_seq) {
            mux->failed = true;
            return;
        }
        mux->tcp_ack = seq + 1U;
        mux->tcp_connected = true;
        if (send_probe_tcp(mux, 0x10U, NULL, 0U)) {
            (void)send_lockdown_query_type(mux);
        }
    } else if (bytes > 0U) {
        if (!mux->tcp_connected || seq != mux->tcp_ack) {
            (void)send_probe_tcp(mux, 0x10U, NULL, 0U);
            return;
        }
        mux->tcp_ack += (uint32_t)bytes;
        (void)send_probe_tcp(mux, 0x10U, NULL, 0U);
        if (!mux->query_complete) {
            (void)append_lockdown_reply(mux, t + th, bytes);
        }
    }

    if ((flags & 0x01U) != 0U) { /* FIN */
        if (seq + (uint32_t)bytes == mux->tcp_ack) {
            mux->tcp_ack++;
            (void)send_probe_tcp(mux, 0x10U, NULL, 0U);
        }
    }
}

void bk_cp_usbmux_init(bk_cp_usbmux_t *mux,
                       uint8_t *rx_buf,
                       size_t rx_cap,
                       bk_cp_usbmux_tx_fn_t tx_fn,
                       bk_cp_usbmux_ready_fn_t ready_fn,
                       void *user_ctx)
{
    if (mux == NULL) {
        return;
    }
    memset(mux, 0, sizeof(*mux));
    mux->rx_buf = rx_buf;
    mux->rx_cap = rx_cap;
    mux->tx_fn = tx_fn;
    mux->ready_fn = ready_fn;
    mux->user_ctx = user_ctx;
    mux->next_local_port = 2U;
}

void bk_cp_usbmux_set_tcp_cb(bk_cp_usbmux_t *mux,
                             bk_cp_usbmux_tcp_cb_t cb,
                             void *ctx)
{
    if (mux == NULL) {
        return;
    }
    mux->tcp_cb = cb;
    mux->tcp_cb_ctx = ctx;
}

bool bk_cp_usbmux_start(bk_cp_usbmux_t *mux)
{
    if (mux == NULL || mux->rx_buf == NULL || mux->rx_cap < 64U) {
        return false;
    }
    uint8_t ver[20];
    size_t n = bk_cp_usbmux_build_version_req(ver);
    return send_raw(mux, ver, n);
}

bool bk_cp_usbmux_tcp_open(bk_cp_usbmux_t *mux,
                           uint16_t remote_port,
                           uint16_t *out_local_port)
{
    if (mux == NULL || !mux->version_ok || mux->failed || remote_port == 0U || out_local_port == NULL) {
        return false;
    }
    bk_cp_usbmux_chan_t *slot = NULL;
    for (size_t i = 0; i < BK_CP_USBMUX_MAX_CHANNELS; ++i) {
        if (!mux->channels[i].in_use) {
            slot = &mux->channels[i];
            break;
        }
    }
    if (slot == NULL) {
        return false;
    }
    uint16_t lport = mux->next_local_port++;
    if (mux->next_local_port < 2U) {
        mux->next_local_port = 2U;
    }
    memset(slot, 0, sizeof(*slot));
    slot->in_use = true;
    slot->local_port = lport;
    slot->remote_port = remote_port;
    if (!send_tcp_ports(mux, slot->local_port, slot->remote_port,
                        &slot->tcp_seq, slot->tcp_ack, 0x02U, NULL, 0U)) {
        slot->in_use = false;
        return false;
    }
    *out_local_port = lport;
    return true;
}

bool bk_cp_usbmux_tcp_send(bk_cp_usbmux_t *mux,
                           uint16_t local_port,
                           const uint8_t *data,
                           size_t len)
{
    if (mux == NULL || mux->failed || (data == NULL && len > 0U)) {
        return false;
    }
    bk_cp_usbmux_chan_t *ch = find_channel(mux, local_port);
    if (ch == NULL || ch->closed || !ch->established) {
        return false;
    }
    size_t pos = 0U;
    while (pos < len) {
        size_t chunk = len - pos;
        if (chunk > BK_CP_USBMUX_MAX_TCP_CHUNK) {
            chunk = BK_CP_USBMUX_MAX_TCP_CHUNK;
        }
        if (!send_tcp_ports(mux, ch->local_port, ch->remote_port,
                            &ch->tcp_seq, ch->tcp_ack, 0x10U, data + pos, chunk)) {
            ch->closed = true;
            return false;
        }
        pos += chunk;
    }
    return true;
}

void bk_cp_usbmux_tcp_close(bk_cp_usbmux_t *mux, uint16_t local_port)
{
    if (mux == NULL) {
        return;
    }
    bk_cp_usbmux_chan_t *ch = find_channel(mux, local_port);
    if (ch == NULL) {
        return;
    }
    if (ch->established && !ch->closed && !mux->failed) {
        (void)send_tcp_ports(mux, ch->local_port, ch->remote_port,
                             &ch->tcp_seq, ch->tcp_ack, 0x11U, NULL, 0U);
    }
    ch->closed = true;
    ch->in_use = false;
}

bool bk_cp_usbmux_feed(bk_cp_usbmux_t *mux, const uint8_t *data, size_t len)
{
    if (mux == NULL || data == NULL || len == 0U || mux->failed) {
        return false;
    }
    if (len > mux->rx_cap || mux->rx_used > mux->rx_cap - len) {
        mux->failed = true;
        return false;
    }
    memcpy(mux->rx_buf + mux->rx_used, data, len);
    mux->rx_used += len;

    while (mux->rx_used >= 16U && !mux->failed) {
        uint32_t flen = rd_be32(mux->rx_buf + 4U);
        if (flen < 16U || flen > mux->rx_cap) {
            /* Handle bounded 4-byte iOS reply padding observed after Version 2 / SYN-ACK. */
            if (mux->optional_padding && rd_be32(mux->rx_buf) != 6U) {
                if (mux->rx_used < 40U) {
                    return true;
                }
                uint32_t next_len = rd_be32(mux->rx_buf + 8U);
                size_t th = (size_t)(mux->rx_buf[32] >> 4) * 4U;
                if (rd_be32(mux->rx_buf + 4U) == 6U &&
                    next_len >= 36U && next_len <= mux->rx_cap &&
                    rd_be32(mux->rx_buf + 12U) == BK_CP_USBMUX_REPLY_MAGIC &&
                    th >= 20U && th <= next_len - 16U) {
                    memmove(mux->rx_buf, mux->rx_buf + 4U, mux->rx_used - 4U);
                    mux->rx_used -= 4U;
                    mux->optional_padding = false;
                    continue;
                }
            }
            mux->failed = true;
            return false;
        }
        if (mux->rx_used < flen) {
            return true;
        }
        mux->optional_padding = false;
        handle_frame(mux, mux->rx_buf, flen);
        memmove(mux->rx_buf, mux->rx_buf + flen, mux->rx_used - flen);
        mux->rx_used -= flen;
    }
    return !mux->failed;
}

bool bk_cp_usbmux_worker_claim(uint32_t *slot_gen, uint32_t *live_gen, bool worker_still_running)
{
    if (slot_gen == NULL || live_gen == NULL || worker_still_running) {
        return false;
    }
    uint32_t next = *slot_gen + 1U;
    if (next == 0U) {
        next = 1U;
    }
    *slot_gen = next;
    __atomic_store_n(live_gen, next, __ATOMIC_RELEASE);
    return true;
}

bool bk_cp_usbmux_worker_release(uint32_t *live_gen, uint32_t my_gen)
{
    if (live_gen == NULL || my_gen == 0U) {
        return false;
    }
    uint32_t expected = my_gen;
    return __atomic_compare_exchange_n(live_gen, &expected, 0U, false,
                                       __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE);
}
