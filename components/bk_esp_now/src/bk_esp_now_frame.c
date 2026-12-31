/* SPDX-License-Identifier: Apache-2.0 */
#include "bk_esp_now_frame.h"

#include <stdio.h>
#include <string.h>

static const uint8_t k_default_oui[BK_ESP_NOW_OUI_LEN] = {
    BK_ESP_NOW_DEFAULT_OUI_0,
    BK_ESP_NOW_DEFAULT_OUI_1,
    BK_ESP_NOW_DEFAULT_OUI_2,
};

static const uint8_t k_broadcast_mac[BK_ESP_NOW_MAC_LEN] = {
    0xFFU, 0xFFU, 0xFFU, 0xFFU, 0xFFU, 0xFFU,
};

void bk_esp_now_frame_params_init(bk_esp_now_frame_params_t *params)
{
    if (params == NULL) {
        return;
    }
    memset(params, 0, sizeof(*params));
    memcpy(params->dst_mac, k_broadcast_mac, BK_ESP_NOW_MAC_LEN);
    memcpy(params->bssid, k_broadcast_mac, BK_ESP_NOW_MAC_LEN);
    memcpy(params->oui, k_default_oui, BK_ESP_NOW_OUI_LEN);
    params->version = BK_ESP_NOW_VERSION_V1;
}

bk_of_err_t bk_esp_now_frame_build(const bk_esp_now_frame_params_t *params,
                                   uint8_t *out_buf,
                                   size_t out_cap,
                                   size_t *out_len)
{
    if (params == NULL || out_buf == NULL || out_len == NULL) {
        return BK_ERR_INVALID_ARG;
    }
    if (params->payload_len > 0U && params->payload == NULL) {
        return BK_ERR_INVALID_ARG;
    }
    if (params->payload_len > BK_ESP_NOW_MAX_DATA_LEN_V1) {
        return BK_ERR_PAYLOAD_TOO_LARGE;
    }

    const size_t total_len = BK_ESP_NOW_FRAME_OVERHEAD + params->payload_len;
    if (out_cap < total_len) {
        return BK_ERR_NO_MEM;
    }

    if (params->version > 0x1FU) {
        return BK_ERR_INVALID_ARG;
    }
    const uint8_t ver = (params->version == 0U) ? BK_ESP_NOW_VERSION_V1 : params->version;
    const uint16_t seq_ctrl = (uint16_t)((params->seq_num & 0x0FFFU) << 4U);

    /* 802.11 Management Action MAC header (24 bytes) */
    out_buf[0] = BK_ESP_NOW_FC0_ACTION;
    out_buf[1] = 0x00U; /* ToDS=0, FromDS=0, Protected=0 */
    out_buf[2] = 0x00U; /* Duration LSB */
    out_buf[3] = 0x00U; /* Duration MSB */
    memcpy(&out_buf[4], params->dst_mac, BK_ESP_NOW_MAC_LEN);
    memcpy(&out_buf[10], params->src_mac, BK_ESP_NOW_MAC_LEN);
    memcpy(&out_buf[16], params->bssid, BK_ESP_NOW_MAC_LEN);
    out_buf[22] = (uint8_t)(seq_ctrl & 0xFFU);
    out_buf[23] = (uint8_t)((seq_ctrl >> 8U) & 0xFFU);

    /* Action Header (8 bytes) */
    out_buf[24] = BK_ESP_NOW_CATEGORY_VENDOR;
    memcpy(&out_buf[25], params->oui, BK_ESP_NOW_OUI_LEN);
    memcpy(&out_buf[28], params->random_bytes, BK_ESP_NOW_RANDOM_LEN);

    /* Vendor-Specific Content IE (7 + payload_len bytes) */
    out_buf[32] = BK_ESP_NOW_EID_VENDOR;
    out_buf[33] = (uint8_t)(5U + params->payload_len); /* OUI(3) + Type(1) + Ver(1) + Body */
    memcpy(&out_buf[34], params->oui, BK_ESP_NOW_OUI_LEN);
    out_buf[37] = BK_ESP_NOW_VENDOR_TYPE;
    out_buf[38] = ver;

    if (params->payload_len > 0U) {
        memcpy(&out_buf[39], params->payload, params->payload_len);
    }

    *out_len = total_len;
    return BK_OK;
}

bk_of_err_t bk_esp_now_frame_parse(const uint8_t *frame,
                                   size_t frame_len,
                                   const uint8_t expected_oui[BK_ESP_NOW_OUI_LEN],
                                   bk_esp_now_frame_view_t *out_view)
{
    if (frame == NULL || out_view == NULL) {
        return BK_ERR_INVALID_ARG;
    }
    if (frame_len < BK_ESP_NOW_MAC_HDR_LEN) {
        return BK_ERR_NOT_FOUND;
    }

    /* Check IEEE 802.11 Frame Control: Version 0, Type Mgmt (0), Subtype Action (0x0D). */
    if (frame[0] != BK_ESP_NOW_FC0_ACTION) {
        return BK_ERR_NOT_FOUND;
    }
    if ((frame[1] & BK_ESP_NOW_FC1_PROTECTED) != 0U) {
        return BK_ERR_NOT_SUPPORTED;
    }
    if (frame_len < BK_ESP_NOW_FRAME_OVERHEAD) {
        return BK_ERR_CORRUPTED;
    }

    const uint8_t *oui = (expected_oui != NULL) ? expected_oui : k_default_oui;

    /* Category + Action OUI */
    if (frame[24] != BK_ESP_NOW_CATEGORY_VENDOR ||
        memcmp(&frame[25], oui, BK_ESP_NOW_OUI_LEN) != 0) {
        return BK_ERR_NOT_FOUND;
    }

    /* Vendor Specific Content IE header */
    if (frame[32] != BK_ESP_NOW_EID_VENDOR) {
        return BK_ERR_CORRUPTED;
    }

    const size_t ie_len = (size_t)frame[33];
    if (ie_len < 5U) {
        return BK_ERR_CORRUPTED;
    }
    /* Allow optional trailing 4-byte FCS if driver did not strip it. */
    if (34U + ie_len > frame_len) {
        return BK_ERR_CORRUPTED;
    }
    if (memcmp(&frame[34], oui, BK_ESP_NOW_OUI_LEN) != 0 ||
        frame[37] != BK_ESP_NOW_VENDOR_TYPE) {
        return BK_ERR_NOT_FOUND;
    }

    const uint8_t ver = (uint8_t)(frame[38] & 0x1FU);
    if (ver == 0U) {
        return BK_ERR_CORRUPTED;
    }
    /* Support ESP-NOW v1 and single-IE ESP-NOW v2 frames (ESP-IDF 5.x/6.x emits ver=2 even for <=250B). */
    if (ver != BK_ESP_NOW_VERSION_V1 && ver != BK_ESP_NOW_VERSION_V2) {
        return BK_ERR_NOT_SUPPORTED;
    }
    /* Reject multi-IE ESP-NOW v2 fragmented frames (>250B) instead of silently truncating. */
    const size_t ie_end = 34U + ie_len;
    if (ver == BK_ESP_NOW_VERSION_V2 && ie_end + 4U < frame_len && frame[ie_end] == BK_ESP_NOW_EID_VENDOR) {
        return BK_ERR_NOT_SUPPORTED;
    }

    const size_t payload_len = ie_len - 5U;
    if (payload_len > BK_ESP_NOW_MAX_DATA_LEN_V1) {
        return BK_ERR_CORRUPTED;
    }

    memset(out_view, 0, sizeof(*out_view));
    memcpy(out_view->dst_mac, &frame[4], BK_ESP_NOW_MAC_LEN);
    memcpy(out_view->src_mac, &frame[10], BK_ESP_NOW_MAC_LEN);
    memcpy(out_view->bssid, &frame[16], BK_ESP_NOW_MAC_LEN);
    memcpy(out_view->oui, &frame[25], BK_ESP_NOW_OUI_LEN);
    memcpy(out_view->random_bytes, &frame[28], BK_ESP_NOW_RANDOM_LEN);
    out_view->seq_num = (uint16_t)(((uint16_t)frame[22] | ((uint16_t)frame[23] << 8U)) >> 4U);
    out_view->version = ver;
    out_view->payload = (payload_len > 0U) ? &frame[39] : NULL;
    out_view->payload_len = payload_len;
    return BK_OK;
}

bool bk_esp_now_mac_is_broadcast(const uint8_t mac[BK_ESP_NOW_MAC_LEN])
{
    if (mac == NULL) {
        return false;
    }
    return memcmp(mac, k_broadcast_mac, BK_ESP_NOW_MAC_LEN) == 0;
}

static int parse_hex_nibble(char c)
{
    if (c >= '0' && c <= '9') {
        return c - '0';
    }
    if (c >= 'a' && c <= 'f') {
        return 10 + (c - 'a');
    }
    if (c >= 'A' && c <= 'F') {
        return 10 + (c - 'A');
    }
    return -1;
}

bk_of_err_t bk_esp_now_mac_parse(const char *str, uint8_t out_mac[BK_ESP_NOW_MAC_LEN])
{
    if (str == NULL || out_mac == NULL) {
        return BK_ERR_INVALID_ARG;
    }
    if (strcmp(str, "broadcast") == 0 || strcmp(str, "bc") == 0) {
        memcpy(out_mac, k_broadcast_mac, BK_ESP_NOW_MAC_LEN);
        return BK_OK;
    }
    if (strlen(str) != 17U) {
        return BK_ERR_INVALID_ARG;
    }

    uint8_t tmp[BK_ESP_NOW_MAC_LEN];
    char sep = '\0';
    for (size_t i = 0U; i < BK_ESP_NOW_MAC_LEN; i++) {
        const size_t pos = i * 3U;
        const int hi = parse_hex_nibble(str[pos]);
        const int lo = parse_hex_nibble(str[pos + 1U]);
        if (hi < 0 || lo < 0) {
            return BK_ERR_INVALID_ARG;
        }
        if (i + 1U < BK_ESP_NOW_MAC_LEN) {
            const char c = str[pos + 2U];
            if (c != ':' && c != '-') {
                return BK_ERR_INVALID_ARG;
            }
            if (sep == '\0') {
                sep = c;
            } else if (c != sep) {
                return BK_ERR_INVALID_ARG;
            }
        }
        tmp[i] = (uint8_t)((hi << 4) | lo);
    }

    memcpy(out_mac, tmp, BK_ESP_NOW_MAC_LEN);
    return BK_OK;
}

bk_of_err_t bk_esp_now_mac_format(const uint8_t mac[BK_ESP_NOW_MAC_LEN],
                                  char *out_str,
                                  size_t out_cap)
{
    if (mac == NULL || out_str == NULL || out_cap < 18U) {
        return BK_ERR_INVALID_ARG;
    }
    const int n = snprintf(out_str, out_cap, "%02x:%02x:%02x:%02x:%02x:%02x",
                           mac[0], mac[1], mac[2], mac[3], mac[4], mac[5]);
    return (n == 17) ? BK_OK : BK_ERR_IO;
}
