/* SPDX-License-Identifier: Apache-2.0 */
#include "bk_esp_now_frame.h"

#include <assert.h>
#include <stdio.h>
#include <string.h>

static void test_build_and_parse_golden_vector(void)
{
    /* Golden vector matching real ESP32 Wireshark capture layout:
     * MAC HDR (24B) + 7F 18 FE 34 <4B random> DD <5+N> 18 FE 34 04 01 <payload> */
    static const uint8_t expected[] = {
        /* 802.11 MAC Header */
        0xD0, 0x00,             /* Frame Control: Action, ToDS=0, FromDS=0 */
        0x00, 0x00,             /* Duration */
        0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, /* DA: broadcast */
        0xC8, 0x47, 0x8C, 0x11, 0x22, 0x33, /* SA: BK7259 */
        0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, /* BSSID: broadcast */
        0xA0, 0x02,             /* SeqCtrl: seq=0x002A (42) << 4 */
        /* Action Header */
        0x7F,                   /* Category: Vendor-Specific */
        0x18, 0xFE, 0x34,       /* Espressif OUI */
        0x17, 0x71, 0x47, 0x8C, /* 4-byte Random */
        /* Vendor Specific Content IE */
        0xDD,                   /* Element ID: Vendor Specific */
        0x0A,                   /* Length: 5 + 5 = 10 */
        0x18, 0xFE, 0x34,       /* OUI */
        0x04,                   /* Type: ESP-NOW */
        0x01,                   /* Version: 1 */
        'H', 'E', 'L', 'L', 'O',/* Payload: "HELLO" */
    };

    bk_esp_now_frame_params_t params;
    bk_esp_now_frame_params_init(&params);
    const uint8_t src[6] = {0xC8, 0x47, 0x8C, 0x11, 0x22, 0x33};
    const uint8_t rnd[4] = {0x17, 0x71, 0x47, 0x8C};
    const uint8_t payload[5] = {'H', 'E', 'L', 'L', 'O'};
    memcpy(params.src_mac, src, 6);
    memcpy(params.random_bytes, rnd, 4);
    params.seq_num = 42;
    params.payload = payload;
    params.payload_len = sizeof(payload);

    uint8_t buf[BK_ESP_NOW_MAX_FRAME_LEN_V1];
    size_t out_len = 0;
    assert(bk_esp_now_frame_build(&params, buf, sizeof(buf), &out_len) == BK_OK);
    assert(out_len == sizeof(expected));
    assert(memcmp(buf, expected, sizeof(expected)) == 0);

    bk_esp_now_frame_view_t view;
    assert(bk_esp_now_frame_parse(buf, out_len, NULL, &view) == BK_OK);
    assert(bk_esp_now_mac_is_broadcast(view.dst_mac));
    assert(memcmp(view.src_mac, src, 6) == 0);
    assert(memcmp(view.random_bytes, rnd, 4) == 0);
    assert(view.seq_num == 42);
    assert(view.version == 1);
    assert(view.payload_len == 5);
    assert(memcmp(view.payload, "HELLO", 5) == 0);

    /* Trailing 4-byte FCS appended by Wi-Fi hardware must still parse cleanly. */
    uint8_t buf_with_fcs[sizeof(expected) + 4];
    memcpy(buf_with_fcs, expected, sizeof(expected));
    memset(buf_with_fcs + sizeof(expected), 0xAA, 4);
    assert(bk_esp_now_frame_parse(buf_with_fcs, sizeof(buf_with_fcs), NULL, &view) == BK_OK);
    assert(view.payload_len == 5);
    assert(memcmp(view.payload, "HELLO", 5) == 0);
}

static void test_boundary_payload_sizes(void)
{
    bk_esp_now_frame_params_t params;
    bk_esp_now_frame_params_init(&params);

    /* 0-byte payload */
    uint8_t buf[BK_ESP_NOW_MAX_FRAME_LEN_V1];
    size_t out_len = 0;
    params.payload = NULL;
    params.payload_len = 0;
    assert(bk_esp_now_frame_build(&params, buf, sizeof(buf), &out_len) == BK_OK);
    assert(out_len == BK_ESP_NOW_FRAME_OVERHEAD);
    bk_esp_now_frame_view_t view;
    assert(bk_esp_now_frame_parse(buf, out_len, NULL, &view) == BK_OK);
    assert(view.payload == NULL && view.payload_len == 0);

    /* Max v1 payload: 250 bytes -> IE length = 255 (0xFF), frame = 289 bytes */
    uint8_t big[BK_ESP_NOW_MAX_DATA_LEN_V1];
    for (size_t i = 0; i < sizeof(big); i++) {
        big[i] = (uint8_t)(i & 0xFFU);
    }
    params.payload = big;
    params.payload_len = sizeof(big);
    assert(bk_esp_now_frame_build(&params, buf, sizeof(buf), &out_len) == BK_OK);
    assert(out_len == BK_ESP_NOW_MAX_FRAME_LEN_V1);
    assert(buf[33] == 0xFFU);
    assert(bk_esp_now_frame_parse(buf, out_len, NULL, &view) == BK_OK);
    assert(view.payload_len == BK_ESP_NOW_MAX_DATA_LEN_V1);
    assert(memcmp(view.payload, big, sizeof(big)) == 0);

    /* Over-limit payload (251 bytes) rejected */
    params.payload_len = BK_ESP_NOW_MAX_DATA_LEN_V1 + 1U;
    assert(bk_esp_now_frame_build(&params, buf, sizeof(buf), &out_len) == BK_ERR_PAYLOAD_TOO_LARGE);

    /* Small output buffer rejected */
    params.payload_len = 10U;
    assert(bk_esp_now_frame_build(&params, buf, BK_ESP_NOW_FRAME_OVERHEAD + 9U, &out_len) == BK_ERR_NO_MEM);
}

static void test_negative_and_malformed_frames(void)
{
    bk_esp_now_frame_params_t params;
    bk_esp_now_frame_params_init(&params);
    const uint8_t payload[4] = {1, 2, 3, 4};
    params.payload = payload;
    params.payload_len = sizeof(payload);

    uint8_t valid[BK_ESP_NOW_MAX_FRAME_LEN_V1];
    size_t valid_len = 0;
    assert(bk_esp_now_frame_build(&params, valid, sizeof(valid), &valid_len) == BK_OK);

    bk_esp_now_frame_view_t view;

    /* Non-Action management frame (Beacon 0x80) */
    uint8_t tmp[BK_ESP_NOW_MAX_FRAME_LEN_V1];
    memcpy(tmp, valid, valid_len);
    tmp[0] = 0x80;
    assert(bk_esp_now_frame_parse(tmp, valid_len, NULL, &view) == BK_ERR_NOT_FOUND);

    /* Protected (CCMP) Action frame */
    memcpy(tmp, valid, valid_len);
    tmp[1] = BK_ESP_NOW_FC1_PROTECTED;
    assert(bk_esp_now_frame_parse(tmp, valid_len, NULL, &view) == BK_ERR_NOT_SUPPORTED);

    /* Different OUI */
    memcpy(tmp, valid, valid_len);
    tmp[25] = 0xAA;
    assert(bk_esp_now_frame_parse(tmp, valid_len, NULL, &view) == BK_ERR_NOT_FOUND);

    /* Wrong Vendor Type */
    memcpy(tmp, valid, valid_len);
    tmp[37] = 0x05;
    assert(bk_esp_now_frame_parse(tmp, valid_len, NULL, &view) == BK_ERR_NOT_FOUND);

    /* Truncated payload relative to IE length */
    assert(bk_esp_now_frame_parse(valid, valid_len - 1U, NULL, &view) == BK_ERR_CORRUPTED);

    /* IE length < 5 */
    memcpy(tmp, valid, valid_len);
    tmp[33] = 4;
    assert(bk_esp_now_frame_parse(tmp, valid_len, NULL, &view) == BK_ERR_CORRUPTED);

    /* Version == 0 invalid */
    memcpy(tmp, valid, valid_len);
    tmp[38] = 0x00;
    assert(bk_esp_now_frame_parse(tmp, valid_len, NULL, &view) == BK_ERR_CORRUPTED);

    /* Version == 2 single-IE short frame (ESP-IDF 5.x/6.x) must parse cleanly */
    memcpy(tmp, valid, valid_len);
    tmp[38] = BK_ESP_NOW_VERSION_V2;
    assert(bk_esp_now_frame_parse(tmp, valid_len, NULL, &view) == BK_OK);
    assert(view.version == BK_ESP_NOW_VERSION_V2);
    assert(view.payload_len == sizeof(payload) && memcmp(view.payload, payload, sizeof(payload)) == 0);

    /* Version == 2 multi-IE fragmented frame must be rejected rather than silently truncated */
    uint8_t multi_ie[BK_ESP_NOW_MAX_FRAME_LEN_V1 + 16U];
    memcpy(multi_ie, tmp, valid_len);
    multi_ie[valid_len] = BK_ESP_NOW_EID_VENDOR;
    multi_ie[valid_len + 1U] = 6U;
    memset(&multi_ie[valid_len + 2U], 0x55, 6U);
    assert(bk_esp_now_frame_parse(multi_ie, valid_len + 8U, NULL, &view) == BK_ERR_NOT_SUPPORTED);

    /* Unknown version (3) rejected */
    tmp[38] = 0x03;
    assert(bk_esp_now_frame_parse(tmp, valid_len, NULL, &view) == BK_ERR_NOT_SUPPORTED);

    /* Out-of-range version (> 5-bit field) rejected at build time */
    params.version = 0x20;
    assert(bk_esp_now_frame_build(&params, tmp, sizeof(tmp), &valid_len) == BK_ERR_INVALID_ARG);
    params.version = BK_ESP_NOW_VERSION_V1;
}

static void test_mac_helpers(void)
{
    uint8_t mac[6] = {0};
    char fmt[18] = {0};

    assert(bk_esp_now_mac_parse("broadcast", mac) == BK_OK);
    assert(bk_esp_now_mac_is_broadcast(mac));

    assert(bk_esp_now_mac_parse("AA:bb:CC:12:34:56", mac) == BK_OK);
    assert(!bk_esp_now_mac_is_broadcast(mac));
    assert(bk_esp_now_mac_format(mac, fmt, sizeof(fmt)) == BK_OK);
    assert(strcmp(fmt, "aa:bb:cc:12:34:56") == 0);

    assert(bk_esp_now_mac_parse("AA-bb-CC-12-34-56", mac) == BK_OK);
    assert(bk_esp_now_mac_parse("aa:bb-cc:dd:ee:ff", mac) == BK_ERR_INVALID_ARG);
    assert(bk_esp_now_mac_parse("invalid-mac", mac) == BK_ERR_INVALID_ARG);
    assert(bk_esp_now_mac_parse("gg:00:00:00:00:00", mac) == BK_ERR_INVALID_ARG);
    assert(bk_esp_now_mac_format(mac, fmt, 17U) == BK_ERR_INVALID_ARG);
}

int main(void)
{
    test_build_and_parse_golden_vector();
    test_boundary_payload_sizes();
    test_negative_and_malformed_frames();
    test_mac_helpers();
    printf("PASS: test_bk_esp_now_frame\n");
    return 0;
}
