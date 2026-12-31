/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "../../../tests/host_check.h"
#include <stdio.h>
#include <string.h>

#include "bk_carplay.h"
#include "bk_carplay_airplay.h"
#include "bk_carplay_iap2.h"
#include "bk_carplay_lockdown.h"
#include "bk_carplay_usbmux.h"

/* Synthetic Apple iPhone CarPlay USB config descriptor containing:
 * - Config descriptor (bConfigurationValue=4)
 * - Interface 1 alt 0: USBMUX (0xFF/0xFE/0x02), Bulk IN 0x81 (512), Bulk OUT 0x02 (512)
 * - Interface 2 alt 0: CDC-NCM Control (0x02/0x0D), Union(2->3), Eth(iMAC=7), Int IN 0x83 (16)
 * - Interface 3 alt 0: CDC-Data (0x0A/0x00/0x01), 0 endpoints
 * - Interface 3 alt 1: CDC-Data (0x0A/0x00/0x01), Bulk IN 0x84 (512), Bulk OUT 0x05 (512)
 */
static const uint8_t k_apple_carplay_cfg[] = {
    /* Config Descriptor (9) */
    9, 0x02, 85, 0, 3, 4, 0, 0xC0, 250,
    /* USBMUX Interface (9) + 2 Bulk EPs (14) */
    9, 0x04, 1, 0, 2, 0xFF, 0xFE, 0x02, 0,
    7, 0x05, 0x81, 0x02, 0x00, 0x02, 0,
    7, 0x05, 0x02, 0x02, 0x00, 0x02, 0,
    /* CDC-NCM Control Interface (9) + Union (5) + Ethernet (13) + Int EP (7) */
    9, 0x04, 2, 0, 1, 0x02, 0x0D, 0x00, 0,
    5, 0x24, 0x06, 2, 3,
    13, 0x24, 0x0F, 7, 0, 0, 0, 0, 0xEA, 0x05, 0, 0, 0,
    7, 0x05, 0x83, 0x03, 16, 0, 1,
    /* CDC-Data Alt 0 (9) */
    9, 0x04, 3, 0, 0, 0x0A, 0x00, 0x01, 0,
    /* CDC-Data Alt 1 (9) + 2 Bulk EPs (14) */
    9, 0x04, 3, 1, 2, 0x0A, 0x00, 0x01, 0,
    7, 0x05, 0x84, 0x02, 0x00, 0x02, 0,
    7, 0x05, 0x05, 0x02, 0x00, 0x02, 0,
};

typedef struct {
    size_t count;
    size_t last_len;
    uint8_t last_frame[1514];
} ntb_capture_t;

static bool capture_ntb_frame(const uint8_t *frame, size_t len, void *ctx)
{
    ntb_capture_t *cap = (ntb_capture_t *)ctx;
    cap->count++;
    cap->last_len = len;
    if (len <= sizeof(cap->last_frame)) {
        memcpy(cap->last_frame, frame, len);
    }
    return true;
}

static bk_cp_auth_status_t mock_auth_status(void *ctx)
{
    return *(bk_cp_auth_status_t *)ctx;
}

static bk_err_t mock_get_cert(void *ctx, uint8_t *out, size_t cap, size_t *out_len)
{
    (void)ctx;
    if (cap < 4U) {
        return BK_ERR_NO_MEM;
    }
    out[0] = 0x30; out[1] = 0x82; out[2] = 0x01; out[3] = 0x00;
    *out_len = 4U;
    return BK_OK;
}

static bk_err_t mock_sign(void *ctx, const uint8_t *ch, size_t ch_len,
                          uint8_t *sig, size_t sig_cap, size_t *sig_len)
{
    (void)ctx; (void)ch; (void)ch_len;
    if (sig_cap < 8U) {
        return BK_ERR_NO_MEM;
    }
    memset(sig, 0xA5, 8U);
    *sig_len = 8U;
    return BK_OK;
}

static void test_usb_descriptor_scan(void)
{
    bk_cp_usb_endpoints_t eps;
    CHECK(bk_cp_usb_scan_config(k_apple_carplay_cfg, sizeof(k_apple_carplay_cfg), &eps));
    CHECK(eps.config_value == 4U);
    CHECK(eps.has_usbmux);
    CHECK(eps.usbmux.intf == 1U);
    CHECK(eps.usbmux.ep_in == 0x81U && eps.usbmux.in_mps == 512U);
    CHECK(eps.usbmux.ep_out == 0x02U && eps.usbmux.out_mps == 512U);
    CHECK(eps.has_ncm);
    CHECK(eps.ncm.control_intf == 2U);
    CHECK(eps.ncm.data_intf == 3U && eps.ncm.data_alt == 1U);
    CHECK(eps.ncm.ep_notify == 0x83U && eps.ncm.notify_mps == 16U);
    CHECK(eps.ncm.ep_in == 0x84U && eps.ncm.in_mps == 512U);
    CHECK(eps.ncm.ep_out == 0x05U && eps.ncm.out_mps == 512U);
    CHECK(eps.ncm.mac_string_idx == 7U);

    /* Truncated / empty config must fail */
    CHECK(!bk_cp_usb_scan_config(k_apple_carplay_cfg, 9U, &eps));

    /* Dual-NCM Apple Config 6: intf 3 (Int EP) + intf 5 (0 EPs). Prefer INT-EP
     * for Identity/ncm_if so it matches the NCM that carries RTSP on device. */
    static const uint8_t k_apple_dual_ncm_cfg[] = {
        9, 0x02, 134, 0, 5, 6, 0, 0xC0, 250,
        /* USBMUX IF 1 */
        9, 0x04, 1, 0, 2, 0xFF, 0xFE, 0x02, 0,
        7, 0x05, 0x85, 0x02, 0x00, 0x02, 0,
        7, 0x05, 0x04, 0x02, 0x00, 0x02, 0,
        /* Tether NCM IF 3 (1 Int EP) + Data IF 4 */
        9, 0x04, 3, 0, 1, 0x02, 0x0D, 0x00, 0,
        5, 0x24, 0x06, 3, 4,
        13, 0x24, 0x0F, 8, 0, 0, 0, 0, 0xEA, 0x05, 0, 0, 0,
        7, 0x05, 0x87, 0x03, 16, 0, 11,
        9, 0x04, 4, 1, 2, 0x0A, 0x00, 0x01, 0,
        7, 0x05, 0x88, 0x02, 0x00, 0x02, 0,
        7, 0x05, 0x06, 0x02, 0x00, 0x02, 0,
        /* CarPlay NCM IF 5 (0 EPs) + Data IF 6 */
        9, 0x04, 5, 0, 0, 0x02, 0x0D, 0x00, 0,
        5, 0x24, 0x06, 5, 6,
        13, 0x24, 0x0F, 9, 0, 0, 0, 0, 0xEA, 0x05, 0, 0, 0,
        9, 0x04, 6, 1, 2, 0x0A, 0x00, 0x01, 0,
        7, 0x05, 0x89, 0x02, 0x00, 0x02, 0,
        7, 0x05, 0x07, 0x02, 0x00, 0x02, 0,
    };
    CHECK(bk_cp_usb_scan_config(k_apple_dual_ncm_cfg, sizeof(k_apple_dual_ncm_cfg), &eps));
    CHECK(eps.config_value == 6U);
    CHECK(eps.ncm.control_intf == 3U);
    CHECK(eps.ncm.data_intf == 4U && eps.ncm.data_alt == 1U);
    CHECK(eps.ncm.ep_notify == 0x87U);
    CHECK(eps.ncm.ep_in == 0x88U && eps.ncm.ep_out == 0x06U);
}

static void test_ntb16_roundtrip_and_bounds(void)
{
    uint8_t eth[64];
    for (size_t i = 0; i < sizeof(eth); ++i) {
        eth[i] = (uint8_t)(i ^ 0x5AU);
    }
    /* EtherType IPv6 0x86DD */
    eth[12] = 0x86U;
    eth[13] = 0xDDU;

    uint8_t ntb[512];
    size_t wire = bk_cp_ntb16_build(ntb, sizeof(ntb), eth, sizeof(eth), 42U, 512U);
    CHECK(wire == sizeof(eth) + 28U);

    ntb_capture_t cap;
    memset(&cap, 0, sizeof(cap));
    CHECK(bk_cp_ntb16_parse(ntb, wire, capture_ntb_frame, &cap));
    CHECK(cap.count == 1U);
    CHECK(cap.last_len == sizeof(eth));
    CHECK(memcmp(cap.last_frame, eth, sizeof(eth)) == 0);

    /* Exact MPS multiple adds 1 pad byte and still parses cleanly */
    uint8_t eth_mps[484]; /* 484 + 28 = 512 */
    memset(eth_mps, 0x33, sizeof(eth_mps));
    uint8_t ntb_mps[600];
    size_t wire_mps = bk_cp_ntb16_build(ntb_mps, sizeof(ntb_mps), eth_mps, sizeof(eth_mps), 43U, 512U);
    CHECK(wire_mps == 513U);
    memset(&cap, 0, sizeof(cap));
    CHECK(bk_cp_ntb16_parse(ntb_mps, wire_mps, capture_ntb_frame, &cap));
    CHECK(cap.count == 1U && cap.last_len == 484U);

    /* Corrupt signature must be rejected */
    ntb[0] = 0x00U;
    CHECK(!bk_cp_ntb16_parse(ntb, wire, capture_ntb_frame, &cap));

    /* NCM1 (datagram CRC signature) is what the firmware walk already accepts. */
    uint8_t ncm1[512];
    size_t ncm1_wire = bk_cp_ntb16_build(ncm1, sizeof(ncm1), eth, sizeof(eth), 44U, 512U);
    CHECK(ncm1_wire > 16U && ncm1[15] == (uint8_t)'0');
    ncm1[15] = (uint8_t)'1';
    memset(&cap, 0, sizeof(cap));
    CHECK(bk_cp_ntb16_parse(ncm1, ncm1_wire, capture_ntb_frame, &cap));
    CHECK(cap.count == 1U && cap.last_len == sizeof(eth));

    /* Datagram overlapping the NDP table is rejected. */
    uint8_t overlap[512];
    size_t overlap_wire = bk_cp_ntb16_build(overlap, sizeof(overlap), eth, sizeof(eth), 45U, 512U);
    overlap[20] = 12U;
    overlap[21] = 0U;
    CHECK(!bk_cp_ntb16_parse(overlap, overlap_wire, capture_ntb_frame, &cap));
}

static void test_hx8399c_display_and_touch(void)
{
    bk_cp_config_t cfg;
    bk_carplay_config_default_hx8399c(&cfg);

    bk_cp_viewport_t vp;
    CHECK(bk_cp_display_compute_viewport(&cfg.display, &vp));
    /* 1080x1920 rotated 90 deg -> 1920x1080 logical; 1280x720 is exact 16:9 -> full 1920x1080! */
    CHECK(vp.logical_w == 1920U && vp.logical_h == 1080U);
    CHECK(vp.content_w == 1920U && vp.content_h == 1080U);
    CHECK(vp.offset_x == 0U && vp.offset_y == 0U);

    bk_cp_psram_budget_t budget;
    /* Compressed ARGB8888 DEC_HV pool (matches video_hw VHW_FB_COUNT=3):
     * stride-aligned width 1088 * 1920 = 2,088,960 B per FB.
     * Stream budget is the queue cap plus the decode pop buffer, both
     * allocated from the coded slab. */
    bk_cp_display_estimate_psram(&cfg.display, 3U, BK_CP_VIDEO_STREAM_BUDGET_BYTES, &budget);
    CHECK(budget.display_fb_bytes == 1088U * 1920U);
    CHECK(budget.display_total_bytes == 3U * 1088U * 1920U);
    CHECK(budget.stream_queue_bytes == BK_CP_VIDEO_QUEUE_MAX_BYTES + BK_CP_VIDEO_POP_CAP_BYTES);
    CHECK(BK_CP_VIDEO_QUEUE_MAX_BYTES == (2U * 1024U * 1024U));
    CHECK(BK_CP_VIDEO_POP_CAP_BYTES == (512U * 1024U));
    CHECK(budget.fits_16mb_psram);

    /* Touch mapping: 90 deg CW means physical (1079, 0) -> logical (0, 0) -> stream (0, 0) */
    bool dragging = false;
    bk_cp_touch_point_t pt;
    CHECK(bk_cp_display_map_touch(&cfg.display, 1079U, 0U, true, &dragging, &pt));
    CHECK(dragging && pt.active && pt.x == 0U && pt.y == 0U);

    /* Physical (0, 1919) -> logical (1919, 1079) -> stream (stream_w - 1, stream_h - 1) */
    CHECK(bk_cp_display_map_touch(&cfg.display, 0U, 1919U, true, &dragging, &pt));
    CHECK(dragging && pt.active &&
           pt.x == (cfg.display.stream_w - 1U) &&
           pt.y == (cfg.display.stream_h - 1U));

    /* Release clears dragging */
    CHECK(bk_cp_display_map_touch(&cfg.display, 0U, 1919U, false, &dragging, &pt));
    CHECK(!dragging && !pt.active);
}

static void test_video_queue_and_pcm(void)
{
    bk_cp_video_queue_t *q = bk_cp_video_queue_create(3U, 1024U);
    CHECK(q != NULL);

    uint8_t p_frame[100];
    uint8_t idr_frame[200];
    memset(p_frame, 0x11, sizeof(p_frame));
    memset(idr_frame, 0x22, sizeof(idr_frame));

    /* Initially waiting for IDR: P-frame dropped */
    CHECK(!bk_cp_video_queue_push(q, p_frame, sizeof(p_frame), 1000U, false));
    CHECK(bk_cp_video_queue_push(q, idr_frame, sizeof(idr_frame), 2000U, true));
    CHECK(bk_cp_video_queue_push(q, p_frame, sizeof(p_frame), 3000U, false));

    uint8_t out[256];
    size_t out_len = 0;
    uint64_t pts = 0;
    bool is_idr = false;
    CHECK(bk_cp_video_queue_pop(q, out, sizeof(out), &out_len, &pts, &is_idr));
    CHECK(out_len == sizeof(idr_frame) && pts == 2000U && is_idr);

    /* Oversized AU pop drops head cleanly instead of deadlocking, and triggers waiting_idr */
    uint8_t tiny[16];
    CHECK(!bk_cp_video_queue_pop(q, tiny, sizeof(tiny), &out_len, &pts, &is_idr));
    bk_cp_video_queue_stats_t vqs;
    bk_cp_video_queue_get_stats(q, &vqs);
    CHECK(vqs.queued_frames == 0U && vqs.waiting_idr);

    /* Zero-copy owned pop transfers buffer ownership and updates queue stats */
    CHECK(bk_cp_video_queue_push(q, idr_frame, sizeof(idr_frame), 4000U, true));
    uint8_t *owned_buf = NULL;
    CHECK(bk_cp_video_queue_pop_owned(q, &owned_buf, &out_len, &pts, &is_idr));
    CHECK(owned_buf != NULL && out_len == sizeof(idr_frame) && pts == 4000U && is_idr);
    CHECK(memcmp(owned_buf, idr_frame, sizeof(idr_frame)) == 0);
    bk_cp_video_queue_free_owned(owned_buf);
    CHECK(!bk_cp_video_queue_pop_owned(q, &owned_buf, &out_len, &pts, &is_idr));
    bk_cp_video_queue_get_stats(q, &vqs);
    CHECK(vqs.queued_frames == 0U && vqs.queued_bytes == 0U && vqs.popped == 2U);
    bk_cp_video_queue_destroy(q);

    /* PCM ring & ducking mixer */
    uint8_t storage[64];
    bk_cp_pcm_ring_t ring;
    CHECK(bk_cp_pcm_ring_init(&ring, storage, sizeof(storage)));
    uint8_t samples[16];
    memset(samples, 0x7F, sizeof(samples));
    CHECK(bk_cp_pcm_ring_write(&ring, samples, sizeof(samples)) == 16U);

    uint8_t rd[32];
    size_t got = bk_cp_pcm_ring_read_or_silence(&ring, rd, sizeof(rd));
    CHECK(got == 16U && ring.underruns == 1U);
    for (size_t i = 16U; i < 32U; ++i) {
        CHECK(rd[i] == 0U);
    }

    int16_t music[2] = { 20000, -20000 };
    int16_t nav[2]   = { 25000, -25000 };
    int16_t mixed[2] = { 0, 0 };
    /* 0.25x ducking (64/256): 5000 + 25000 = 30000 */
    bk_cp_pcm_mix_s16(mixed, music, nav, 2U, 64U);
    CHECK(mixed[0] == 30000 && mixed[1] == -30000);
}

static void test_session_fsm_and_auth_provider(void)
{
    bk_cp_config_t cfg;
    bk_carplay_config_default_hx8399c(&cfg);
    bk_carplay_t *cp = NULL;
    CHECK(bk_carplay_create(&cfg, &cp) == BK_OK);

    /* Non-Apple VID rejected */
    uint32_t gen = 0;
    CHECK(bk_carplay_on_usb_attach(cp, 0x1234U, 0x5678U, NULL, 0U, &gen) == BK_ERR_NOT_SUPPORTED);

    /* Apple attach with valid CarPlay config -> USBMUX state */
    CHECK(bk_carplay_on_usb_attach(cp, BK_CARPLAY_APPLE_VID, 0x12A8U,
                                    k_apple_carplay_cfg, sizeof(k_apple_carplay_cfg), &gen) == BK_OK);
    CHECK(gen == 1U);

    /* Invalid out-of-order jump (USBMUX -> STREAMING) must be rejected */
    CHECK(bk_carplay_advance_state(cp, gen, BK_CP_STATE_STREAMING) == BK_ERR_INVALID_STATE);

    /* Without auth provider, advancing to IAP2_AUTH must fail with BK_ERR_NOT_FOUND */
    CHECK(bk_carplay_advance_state(cp, gen, BK_CP_STATE_LOCKDOWN) == BK_OK);
    CHECK(bk_carplay_advance_state(cp, gen, BK_CP_STATE_IAP2_AUTH) == BK_ERR_NOT_FOUND);

    /* Bind external auth provider -> READY -> ACCEPTED -> STREAMING */
    bk_cp_auth_status_t mock_st = BK_CP_AUTH_READY;
    bk_cp_auth_provider_t prov = {
        .name = "test_provider",
        .ctx = &mock_st,
        .get_status = mock_auth_status,
        .get_certificate = mock_get_cert,
        .sign_challenge = mock_sign,
    };
    CHECK(bk_carplay_set_auth_provider(cp, &prov) == BK_OK);
    CHECK(bk_carplay_advance_state(cp, gen, BK_CP_STATE_IAP2_AUTH) == BK_OK);
    /* A late worker must not paint ACCEPTED onto the current generation. */
    CHECK(bk_carplay_report_auth_result(cp, gen + 5U, true) == BK_ERR_INVALID_STATE);
    CHECK(bk_carplay_get_auth_status(cp) == BK_CP_AUTH_READY);
    CHECK(bk_carplay_report_auth_result(cp, gen, true) == BK_OK);
    CHECK(bk_carplay_advance_state(cp, gen, BK_CP_STATE_SESSION) == BK_OK);
    CHECK(bk_carplay_advance_state(cp, gen, BK_CP_STATE_STREAMING) == BK_OK);

    /* Stale generation event ignored */
    CHECK(bk_carplay_report_fault(cp, gen + 99U) == BK_ERR_INVALID_STATE);
    bk_cp_status_t st;
    CHECK(bk_carplay_get_status(cp, &st) == BK_OK);
    CHECK(st.state == BK_CP_STATE_STREAMING);
    CHECK(st.stale_events_ignored == 2U);
    CHECK(bk_carplay_report_fault(cp, gen) == BK_OK);
    CHECK(bk_carplay_get_status(cp, &st) == BK_OK);
    CHECK(st.state == BK_CP_STATE_FAULT);

    CHECK(bk_carplay_on_usb_detach(cp) == BK_OK);
    bk_carplay_destroy(cp);
}

typedef struct {
    uint32_t tx_count;
    bool ready_called;
    bool lockdown_ok;
} mock_mux_t;

static bool mock_mux_tx(const uint8_t *data, size_t len, void *ctx)
{
    (void)data; (void)len;
    ((mock_mux_t *)ctx)->tx_count++;
    return true;
}

static void mock_mux_ready(bool ok, void *ctx)
{
    mock_mux_t *m = (mock_mux_t *)ctx;
    m->ready_called = true;
    m->lockdown_ok = ok;
}

static void test_usbmux_worker_claim(void)
{
    uint32_t slot = 7U;
    uint32_t live = 7U;
    CHECK(!bk_cp_usbmux_worker_claim(&slot, &live, true));
    CHECK(slot == 7U && live == 7U);

    CHECK(bk_cp_usbmux_worker_claim(&slot, &live, false));
    CHECK(slot == 8U && live == 8U);
    bk_cp_usbmux_worker_release(&live, 7U);
    CHECK(live == 8U);
    bk_cp_usbmux_worker_release(&live, 8U);
    CHECK(live == 0U);

    slot = UINT32_MAX;
    CHECK(bk_cp_usbmux_worker_claim(&slot, &live, false));
    CHECK(slot == 1U && live == 1U);
    CHECK(!bk_cp_usbmux_worker_claim(NULL, &live, false));
}

static void test_usbmux_lockdown_handshake(void)
{
    uint8_t rx_buf[2048];
    mock_mux_t mock;
    memset(&mock, 0, sizeof(mock));
    bk_cp_usbmux_t mux;
    bk_cp_usbmux_init(&mux, rx_buf, sizeof(rx_buf), mock_mux_tx, mock_mux_ready, &mock);

    CHECK(bk_cp_usbmux_start(&mux));
    CHECK(mock.tx_count == 1U);

    /* Feed Version 2 reply (20 bytes) */
    uint8_t ver_reply[20] = { 0,0,0,0, 0,0,0,20, 0,0,0,2, 0,0,0,0, 0,0,0,0 };
    CHECK(bk_cp_usbmux_feed(&mux, ver_reply, sizeof(ver_reply)));
    CHECK(mux.version_ok);
    /* Sent setup=7 + TCP SYN */
    CHECK(mock.tx_count == 3U);

    /* Feed TCP SYN+ACK from port 62078 -> port 1 with ack=1 */
    uint8_t synack[36];
    memset(synack, 0, sizeof(synack));
    synack[3] = 6U; synack[7] = 36U;
    synack[8] = 0xFA; synack[9] = 0xCE; synack[10] = 0xFA; synack[11] = 0xCE;
    synack[16] = 0xF2; synack[17] = 0x7E; /* 62078 */
    synack[19] = 1U;                      /* dst port 1 */
    synack[23] = 100U;                    /* seq = 100 */
    synack[27] = 1U;                      /* ack = 1 */
    synack[28] = 0x50U; synack[29] = 0x12U; /* SYN+ACK */
    CHECK(bk_cp_usbmux_feed(&mux, synack, sizeof(synack)));
    CHECK(mux.tcp_connected && mux.query_sent);

    /* Feed Lockdown QueryType XML reply containing com.apple.mobile.lockdown */
    static const char k_reply[] = "<plist><dict><key>Type</key><string>com.apple.mobile.lockdown</string></dict></plist>";
    const size_t rlen = sizeof(k_reply) - 1U;
    uint8_t data_pkt[36 + 4 + sizeof(k_reply)];
    memset(data_pkt, 0, sizeof(data_pkt));
    uint32_t flen = (uint32_t)(36U + 4U + rlen);
    data_pkt[3] = 6U; data_pkt[6] = (uint8_t)(flen >> 8); data_pkt[7] = (uint8_t)(flen & 0xFFU);
    data_pkt[8] = 0xFA; data_pkt[9] = 0xCE; data_pkt[10] = 0xFA; data_pkt[11] = 0xCE;
    data_pkt[16] = 0xF2; data_pkt[17] = 0x7E;
    data_pkt[19] = 1U;
    data_pkt[23] = 101U; /* seq = 101 */
    data_pkt[28] = 0x50U; data_pkt[29] = 0x10U; /* ACK */
    data_pkt[39] = (uint8_t)rlen;
    memcpy(data_pkt + 40U, k_reply, rlen);
    CHECK(bk_cp_usbmux_feed(&mux, data_pkt, flen));
    CHECK(mux.query_complete && mux.lockdown_verified && mock.ready_called && mock.lockdown_ok);
}

typedef struct {
    bool connected;
    bool closed;
    uint16_t last_port;
    size_t rx_len;
    uint8_t rx_data[64];
} mock_tcp_evt_t;

static void mock_tcp_cb(uint16_t local_port,
                        bk_cp_usbmux_tcp_evt_t evt,
                        const uint8_t *data,
                        size_t len,
                        void *ctx)
{
    mock_tcp_evt_t *m = (mock_tcp_evt_t *)ctx;
    m->last_port = local_port;
    if (evt == BK_CP_USBMUX_TCP_CONNECTED) {
        m->connected = true;
    } else if (evt == BK_CP_USBMUX_TCP_CLOSED) {
        m->closed = true;
    } else if (evt == BK_CP_USBMUX_TCP_DATA && data != NULL && len <= sizeof(m->rx_data)) {
        memcpy(m->rx_data, data, len);
        m->rx_len = len;
    }
}

static void test_usbmux_multichannel_tcp(void)
{
    uint8_t rx_buf[2048];
    mock_mux_t mock;
    mock_tcp_evt_t tcp_evt;
    memset(&mock, 0, sizeof(mock));
    memset(&tcp_evt, 0, sizeof(tcp_evt));

    bk_cp_usbmux_t mux;
    bk_cp_usbmux_init(&mux, rx_buf, sizeof(rx_buf), mock_mux_tx, mock_mux_ready, &mock);
    bk_cp_usbmux_set_tcp_cb(&mux, mock_tcp_cb, &tcp_evt);
    CHECK(bk_cp_usbmux_start(&mux));

    /* Feed Version 2 reply */
    uint8_t ver_reply[20] = { 0,0,0,0, 0,0,0,20, 0,0,0,2, 0,0,0,0, 0,0,0,0 };
    CHECK(bk_cp_usbmux_feed(&mux, ver_reply, sizeof(ver_reply)));

    /* Open second channel to remote port 50000 */
    uint16_t lport = 0U;
    CHECK(bk_cp_usbmux_tcp_open(&mux, 50000U, &lport));
    CHECK(lport == 2U);

    /* Feed SYN+ACK from 50000 -> 2 */
    uint8_t pkt[64];
    memset(pkt, 0, sizeof(pkt));
    pkt[3] = 6U; pkt[7] = 36U;
    pkt[8] = 0xFA; pkt[9] = 0xCE; pkt[10] = 0xFA; pkt[11] = 0xCE;
    pkt[16] = (uint8_t)(50000U >> 8); pkt[17] = (uint8_t)(50000U & 0xFFU);
    pkt[18] = 0U; pkt[19] = (uint8_t)lport;
    pkt[23] = 50U; /* seq = 50 */
    pkt[27] = 1U;  /* ack = 1 */
    pkt[28] = 0x50U; pkt[29] = 0x12U; /* SYN+ACK */
    CHECK(bk_cp_usbmux_feed(&mux, pkt, 36U));
    CHECK(tcp_evt.connected && tcp_evt.last_port == 2U);

    /* Send payload on channel 2 */
    const uint8_t tx_msg[] = { 'H', 'I' };
    CHECK(bk_cp_usbmux_tcp_send(&mux, lport, tx_msg, sizeof(tx_msg)));

    /* Feed DATA + FIN from 50000 -> 2 */
    memset(pkt, 0, sizeof(pkt));
    pkt[3] = 6U; pkt[7] = 40U;
    pkt[8] = 0xFA; pkt[9] = 0xCE; pkt[10] = 0xFA; pkt[11] = 0xCE;
    pkt[16] = (uint8_t)(50000U >> 8); pkt[17] = (uint8_t)(50000U & 0xFFU);
    pkt[19] = (uint8_t)lport;
    pkt[23] = 51U; /* seq = 51 */
    pkt[28] = 0x50U; pkt[29] = 0x11U; /* FIN+ACK */
    pkt[36] = 'O'; pkt[37] = 'K'; pkt[38] = '!'; pkt[39] = '\n';
    CHECK(bk_cp_usbmux_feed(&mux, pkt, 40U));
    CHECK(tcp_evt.rx_len == 4U && memcmp(tcp_evt.rx_data, "OK!\n", 4U) == 0);
    CHECK(tcp_evt.closed);

    bk_cp_usbmux_tcp_close(&mux, lport);
}

static void test_diag_rtsp_idle(void)
{
    CHECK(!bk_cp_diag_rtsp_idle(1000U, 1500U, 1000U));
    CHECK(bk_cp_diag_rtsp_idle(1000U, 2000U, 1000U));
    CHECK(!bk_cp_diag_rtsp_idle(1000U, 5000U, 0U));
}

static void test_airplay_boot_claim(void)
{
    uint32_t running = 0U;
    CHECK(bk_cp_boot_claim(&running));
    CHECK(running == 1U);
    CHECK(!bk_cp_boot_claim(&running));
    CHECK(!bk_cp_boot_stop_allowed(running));
    bk_cp_boot_release(&running);
    CHECK(running == 0U);
    CHECK(bk_cp_boot_stop_allowed(running));
    CHECK(!bk_cp_boot_claim(NULL));
    CHECK(!bk_cp_boot_stop_allowed(1U));
}

static void test_pair_save_refuses_only_valid_slot(void)
{
    CHECK(!bk_cp_pair_save_may_erase(1U, true));
    CHECK(bk_cp_pair_save_may_erase(1U, false));
    CHECK(bk_cp_pair_save_may_erase(2U, true));
    CHECK(!bk_cp_pair_save_may_erase(0U, false));
}

static void test_lockdown_gate_keeps_queued_generation(void)
{
    uint32_t word = 0U;
    CHECK(bk_cp_ld_gate_start(&word, 3U));
    CHECK(bk_cp_ld_gate_busy(word));
    CHECK(!bk_cp_ld_gate_start(&word, 9U));
    CHECK(!bk_cp_ld_gate_start(&word, 10U));
    CHECK(bk_cp_ld_gate_take(&word, 3U) == 10U);
    CHECK(bk_cp_ld_gate_busy(word));
    CHECK(bk_cp_ld_gate_take(&word, 10U) == 0U);
    CHECK(!bk_cp_ld_gate_busy(word));
    CHECK(bk_cp_ld_gate_start(&word, 4U));
    bk_cp_ld_gate_abandon(&word);
    CHECK(!bk_cp_ld_gate_busy(word));
    CHECK(!bk_cp_ld_gate_start(NULL, 1U));
}

static void test_lockdown_xml_and_pair_record(void)
{
    const char *xml =
        "<plist version=\"1.0\"><dict>"
        "<key>EnableSessionSSL</key>\n  <true/>"
        "<key>Port</key><integer>49152</integer>"
        "<key>Type</key><string>com.apple.mobile.lockdown</string>"
        "</dict></plist>";
    bool ssl = false;
    CHECK(bk_cp_plist_get_bool(xml, "EnableSessionSSL", &ssl) && ssl);
    uint16_t port = 0U;
    CHECK(bk_cp_plist_get_uint16(xml, "Port", &port) && port == 49152U);
    char type_str[64];
    CHECK(bk_cp_plist_get_text(xml, "Type", "string", type_str, sizeof(type_str)));
    CHECK(strcmp(type_str, "com.apple.mobile.lockdown") == 0);
    char err[64];
    CHECK(!bk_cp_plist_get_error(xml, err, sizeof(err)));

    const char *err_xml = "<plist><dict><key>Error</key><string>PairingDialogResponsePending</string></dict></plist>";
    CHECK(bk_cp_plist_get_error(err_xml, err, sizeof(err)));
    CHECK(strcmp(err, "PairingDialogResponsePending") == 0);

    bk_cp_pair_record_t rec;
    memset(&rec, 0, sizeof(rec));
    CHECK(!bk_cp_pair_record_valid(&rec));
    rec.magic = BK_CP_PAIR_RECORD_MAGIC;
    uint8_t r1[16] = {1,2,3,4,5,6,7,8,9,10,11,12,13,14,15,16};
    bk_cp_uuid_v4_from_bytes(r1, rec.host_id);
    bk_cp_uuid_v4_from_bytes(r1, rec.buid);
    strcpy(rec.root_key, "KEY");
    strcpy(rec.root_cert, "CERT");
    CHECK(bk_cp_pair_record_valid(&rec));

    uint8_t hash[32];
    memset(hash, 0xAB, sizeof(hash));
    char skey[16];
    bk_cp_pair_record_storage_key(hash, skey);
    CHECK(strcmp(skey, "pababababababab") == 0);
}

typedef struct {
    uint32_t tx_count;
    uint16_t last_msg_id;
    size_t last_msg_len;
    bk_cp_iap2_state_t last_state;
} mock_iap2_t;

static bool mock_iap2_tx(const uint8_t *p, size_t n, void *ctx)
{
    (void)p; (void)n;
    ((mock_iap2_t *)ctx)->tx_count++;
    return true;
}

static void mock_iap2_msg(uint16_t id, const uint8_t *body, size_t len, void *ctx)
{
    (void)body;
    mock_iap2_t *m = (mock_iap2_t *)ctx;
    m->last_msg_id = id;
    m->last_msg_len = len;
}

static void mock_iap2_state(bk_cp_iap2_state_t st, const char *reason, void *ctx)
{
    (void)reason;
    ((mock_iap2_t *)ctx)->last_state = st;
}

static uint8_t iap2_csum(const uint8_t *p, size_t n)
{
    uint8_t s = 0U;
    for (size_t i = 0U; i < n; ++i) s = (uint8_t)(s + p[i]);
    return (uint8_t)(0U - s);
}

static void test_iap2_link_and_tlv(void)
{
    /* Test TLV builder + param zero parser */
    uint8_t tlv[64];
    bk_cp_iap2_body_t b;
    bk_cp_iap2_body_init(&b, tlv, sizeof(tlv));
    uint8_t digest[32];
    memset(digest, 0x3C, sizeof(digest));
    CHECK(bk_cp_iap2_body_add(&b, 0U, digest, sizeof(digest)));
    CHECK(b.ok && b.len == 36U);

    bk_cp_iap2_param_t p;
    CHECK(bk_cp_iap2_find_param_zero(b.buf, b.len, &p));
    CHECK(p.id == 0U && p.len == 32U && p.data[0] == 0x3CU);

    /* Test iAP2 link handshake: marker -> SYNC+ACK -> CSM 0xAA00 */
    mock_iap2_t m;
    memset(&m, 0, sizeof(m));
    bk_cp_iap2_core_t *core = bk_cp_iap2_core_create(mock_iap2_tx, mock_iap2_msg, mock_iap2_state, &m);
    CHECK(core != NULL);
    CHECK(bk_cp_iap2_core_start(core, 100U));
    CHECK(m.last_state == BK_CP_IAP2_WAIT_MARKER && m.tx_count == 1U);

    const uint8_t marker[6] = { 0xFF, 0x55, 0x02, 0x00, 0xEE, 0x10 };
    bk_cp_iap2_core_feed(core, marker, sizeof(marker), 110U);
    CHECK(m.last_state == BK_CP_IAP2_NEGOTIATING);

    /* Peer SYNC+ACK frame (seq=10, ack=99) */
    uint8_t sync_f[20];
    uint8_t sync_pay[10] = { 1, 4, 0x04, 0x00, 0x0F, 0xA0, 0x01, 0xF4, 4, 1 };
    sync_f[0] = 0xFF; sync_f[1] = 0x5A; sync_f[2] = 0; sync_f[3] = 20;
    sync_f[4] = 0xC0; /* SYN|ACK */
    sync_f[5] = 10; sync_f[6] = 99; sync_f[7] = 0;
    sync_f[8] = iap2_csum(sync_f, 8);
    memcpy(sync_f + 9, sync_pay, sizeof(sync_pay));
    sync_f[19] = iap2_csum(sync_pay, sizeof(sync_pay));
    bk_cp_iap2_core_feed(core, sync_f, sizeof(sync_f), 120U);
    CHECK(m.last_state == BK_CP_IAP2_READY);

    /* Peer CSM 0xAA00 (RequestAuthenticationCertificate) on seq=11, session=10 */
    uint8_t csm_pay[6] = { 0x40, 0x40, 0x00, 0x06, 0xAA, 0x00 };
    uint8_t csm_f[16];
    csm_f[0] = 0xFF; csm_f[1] = 0x5A; csm_f[2] = 0; csm_f[3] = 16;
    csm_f[4] = 0x40; /* ACK */
    csm_f[5] = 11; csm_f[6] = 99; csm_f[7] = 10;
    csm_f[8] = iap2_csum(csm_f, 8);
    memcpy(csm_f + 9, csm_pay, sizeof(csm_pay));
    csm_f[15] = iap2_csum(csm_pay, sizeof(csm_pay));
    bk_cp_iap2_core_feed(core, csm_f, sizeof(csm_f), 130U);
    CHECK(m.last_msg_id == 0xAA00U && m.last_msg_len == 0U);
    CHECK(bk_cp_iap2_core_rx_frames(core) == 1U && bk_cp_iap2_core_bad_frames(core) == 0U);

    bk_cp_iap2_core_destroy(core);
}

static void test_airplay_rtsp_and_hid_touch(void)
{
    uint8_t desc[128];
    size_t dlen = 0U;
    CHECK(bk_cp_hid_build_touch_descriptor(1280U, 720U, desc, sizeof(desc), &dlen));
    CHECK(dlen == BK_CP_HID_TOUCH_DESCRIPTOR_BYTES);
    CHECK(desc[0] == 0x05U && desc[1] == 0x0DU && desc[dlen - 1U] == 0xC0U);

    bk_cp_config_t cfg;
    bk_carplay_config_default_hx8399c(&cfg);
    uint16_t cx = 0U, cy = 0U;
    uint8_t rep[BK_CP_HID_TOUCH_REPORT_BYTES];
    CHECK(bk_cp_hid_from_panel_touch(&cfg.display, true, 540U, 960U, &cx, &cy, rep));
    uint16_t mid_x = (uint16_t)(cfg.display.stream_w / 2U);
    uint16_t mid_y = (uint16_t)(cfg.display.stream_h / 2U);
    CHECK(cx >= (uint16_t)(mid_x - 1U) && cx <= mid_x &&
           cy >= (uint16_t)(mid_y - 1U) && cy <= mid_y);
    CHECK(rep[0] == 0U && rep[1] == 1U && rep[6] == 1U);
    CHECK((uint16_t)(rep[2] | ((uint16_t)rep[3] << 8)) == cx);
    CHECK((uint16_t)(rep[4] | ((uint16_t)rep[5] << 8)) == cy);

    const char *raw =
        "POST /feedback RTSP/1.0\r\n"
        "CSeq: 7\r\n"
        "Content-Length: 4\r\n\r\n"
        "ABCD";
    bk_cp_rtsp_req_t req;
    CHECK(bk_cp_rtsp_parse_request((const uint8_t *)raw, strlen(raw) - 2U, &req) == 0);
    CHECK(bk_cp_rtsp_parse_request((const uint8_t *)raw, strlen(raw), &req) == 1);
    CHECK(strcmp(req.method, "POST") == 0 && strcmp(req.uri, "/feedback") == 0);
    CHECK(req.cseq == 7U && req.content_length == 4U && req.total_len == strlen(raw));

    char resp[256];
    size_t rlen = bk_cp_rtsp_format_response(resp, sizeof(resp), 200, "OK", 7U, NULL, 0U);
    CHECK(rlen > 0U && strstr(resp, "RTSP/1.0 200 OK\r\nCSeq: 7\r\n") != NULL);
}

static uint32_t g_iap2_seen_gen;
static int g_iap2_events;

static void on_iap2_test_event(bk_cp_iap2_evt_t evt, uint32_t generation, const char *detail, void *ctx)
{
    (void)evt;
    (void)detail;
    (void)ctx;
    g_iap2_events++;
    g_iap2_seen_gen = generation;
}

static bool iap2_test_write(void *ctx, const uint8_t *data, size_t len)
{
    (void)ctx;
    (void)data;
    (void)len;
    return true;
}

static int iap2_test_read(void *ctx, uint8_t *out, size_t cap, uint32_t timeout_ms)
{
    (void)ctx;
    (void)out;
    (void)cap;
    (void)timeout_ms;
    return -1;
}

static void test_iap2_event_carries_cfg_generation(void)
{
    g_iap2_events = 0;
    g_iap2_seen_gen = 0U;
    bk_cp_iap2_transport_t tp = {
        .write = iap2_test_write,
        .read = iap2_test_read,
        .is_alive = NULL,
    };
    bk_cp_iap2_client_cfg_t cfg = {
        .ncm_interface = 3,
        .serial_number = "test",
        .generation = 42U,
        .on_event = on_iap2_test_event,
    };
    bk_cp_iap2_client_run(&tp, &cfg);
    CHECK(g_iap2_events > 0);
    CHECK(g_iap2_seen_gen == 42U);
}

int main(void)
{
    test_usb_descriptor_scan();
    test_ntb16_roundtrip_and_bounds();
    test_hx8399c_display_and_touch();
    test_video_queue_and_pcm();
    test_session_fsm_and_auth_provider();
    test_usbmux_worker_claim();
    test_usbmux_lockdown_handshake();
    test_usbmux_multichannel_tcp();
    test_diag_rtsp_idle();
    test_airplay_boot_claim();
    test_pair_save_refuses_only_valid_slot();
    test_lockdown_gate_keeps_queued_generation();
    test_lockdown_xml_and_pair_record();
    test_iap2_link_and_tlv();
    test_iap2_event_carries_cfg_generation();
    test_airplay_rtsp_and_hid_touch();
    printf("test_bk_carplay: ALL PASS\n");
    return 0;
}
