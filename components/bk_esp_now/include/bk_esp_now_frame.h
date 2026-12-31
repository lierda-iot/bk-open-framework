/* SPDX-License-Identifier: Apache-2.0 */
#ifndef BK_ESP_NOW_FRAME_H
#define BK_ESP_NOW_FRAME_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "bk_err.h"

#ifdef __cplusplus
extern "C" {
#endif

#define BK_ESP_NOW_MAC_LEN            6U
#define BK_ESP_NOW_OUI_LEN            3U
#define BK_ESP_NOW_RANDOM_LEN         4U
#define BK_ESP_NOW_MAC_HDR_LEN        24U
#define BK_ESP_NOW_ACTION_HDR_LEN     8U  /* Category(1) + OUI(3) + Random(4) */
#define BK_ESP_NOW_VENDOR_IE_HDR_LEN  7U  /* EID(1) + Len(1) + OUI(3) + Type(1) + Ver(1) */
#define BK_ESP_NOW_FRAME_OVERHEAD     (BK_ESP_NOW_MAC_HDR_LEN + BK_ESP_NOW_ACTION_HDR_LEN + BK_ESP_NOW_VENDOR_IE_HDR_LEN) /* 39 bytes */
#define BK_ESP_NOW_MAX_DATA_LEN_V1    250U
#define BK_ESP_NOW_MAX_FRAME_LEN_V1   (BK_ESP_NOW_FRAME_OVERHEAD + BK_ESP_NOW_MAX_DATA_LEN_V1) /* 289 bytes */

#define BK_ESP_NOW_FC0_ACTION         0xD0U /* Version 0, Type 0 (Mgmt), Subtype 0x0D (Action) */
#define BK_ESP_NOW_FC1_PROTECTED      0x40U
#define BK_ESP_NOW_CATEGORY_VENDOR    0x7FU
#define BK_ESP_NOW_EID_VENDOR         0xDDU
#define BK_ESP_NOW_VENDOR_TYPE        0x04U
#define BK_ESP_NOW_VERSION_V1         0x01U
#define BK_ESP_NOW_VERSION_V2         0x02U

/* Default Espressif OUI (18:FE:34) for wire interoperability with ESP32/ESP8266. */
#define BK_ESP_NOW_DEFAULT_OUI_0      0x18U
#define BK_ESP_NOW_DEFAULT_OUI_1      0xFEU
#define BK_ESP_NOW_DEFAULT_OUI_2      0x34U

typedef struct {
    uint8_t dst_mac[BK_ESP_NOW_MAC_LEN];
    uint8_t src_mac[BK_ESP_NOW_MAC_LEN];
    uint8_t bssid[BK_ESP_NOW_MAC_LEN];
    uint8_t oui[BK_ESP_NOW_OUI_LEN];
    uint8_t random_bytes[BK_ESP_NOW_RANDOM_LEN];
    uint16_t seq_num;       /* 12-bit 802.11 sequence number (0..4095) */
    uint8_t version;        /* Protocol version (default 1 for ESP-NOW v1) */
    const uint8_t *payload;
    size_t payload_len;
} bk_esp_now_frame_params_t;

typedef struct {
    uint8_t dst_mac[BK_ESP_NOW_MAC_LEN];
    uint8_t src_mac[BK_ESP_NOW_MAC_LEN];
    uint8_t bssid[BK_ESP_NOW_MAC_LEN];
    uint8_t oui[BK_ESP_NOW_OUI_LEN];
    uint8_t random_bytes[BK_ESP_NOW_RANDOM_LEN];
    uint16_t seq_num;
    uint8_t version;
    const uint8_t *payload; /* Points inside the input frame buffer */
    size_t payload_len;
} bk_esp_now_frame_view_t;

/**
 * @brief Populate default ESP-NOW v1 frame parameters (Espressif OUI, broadcast BSSID, version 1).
 */
void bk_esp_now_frame_params_init(bk_esp_now_frame_params_t *params);

/**
 * @brief Build an IEEE 802.11 Vendor-Specific Action Frame wire-compatible with ESP-NOW v1.
 *
 * Frame layout (no trailing 4-byte FCS; Wi-Fi MAC hardware appends FCS):
 *   [0..23]  802.11 MAC Header (FC=0xD0,0x00, Dur=0, Addr1=dst, Addr2=src, Addr3=bssid, SeqCtrl)
 *   [24]     Category = 0x7F
 *   [25..27] OUI (default 18:FE:34)
 *   [28..31] Random Values (4 bytes)
 *   [32]     Element ID = 0xDD
 *   [33]     Length = 5 + payload_len
 *   [34..36] OUI (default 18:FE:34)
 *   [37]     Type = 0x04
 *   [38]     Version = 0x01
 *   [39..]   Payload (0..250 bytes)
 */
bk_of_err_t bk_esp_now_frame_build(const bk_esp_now_frame_params_t *params,
                                   uint8_t *out_buf,
                                   size_t out_cap,
                                   size_t *out_len);

/**
 * @brief Parse and validate an IEEE 802.11 ESP-NOW Vendor-Specific Action Frame.
 *
 * @param expected_oui Optional 3-byte OUI filter; pass NULL to enforce default 18:FE:34.
 * @return BK_OK on match;
 *         BK_ERR_NOT_SUPPORTED if the frame is 802.11 MAC-layer protected (CCMP),
 *         a multi-IE ESP-NOW v2 fragmented frame (>250B), or an unknown version;
 *         BK_ERR_NOT_FOUND if the frame is not an ESP-NOW Action frame matching expected_oui;
 *         BK_ERR_CORRUPTED if an ESP-NOW header is truncated or length-mismatched;
 *         BK_ERR_INVALID_ARG on NULL pointers.
 */
bk_of_err_t bk_esp_now_frame_parse(const uint8_t *frame,
                                   size_t frame_len,
                                   const uint8_t expected_oui[BK_ESP_NOW_OUI_LEN],
                                   bk_esp_now_frame_view_t *out_view);

/**
 * @brief Check whether a 6-byte MAC address is the broadcast address FF:FF:FF:FF:FF:FF.
 */
bool bk_esp_now_mac_is_broadcast(const uint8_t mac[BK_ESP_NOW_MAC_LEN]);

/**
 * @brief Parse a MAC string ("aa:bb:cc:dd:ee:ff" or "broadcast") into 6 bytes.
 */
bk_of_err_t bk_esp_now_mac_parse(const char *str, uint8_t out_mac[BK_ESP_NOW_MAC_LEN]);

/**
 * @brief Format a 6-byte MAC address as "aa:bb:cc:dd:ee:ff" (requires out_cap >= 18).
 */
bk_of_err_t bk_esp_now_mac_format(const uint8_t mac[BK_ESP_NOW_MAC_LEN],
                                  char *out_str,
                                  size_t out_cap);

#ifdef __cplusplus
}
#endif

#endif /* BK_ESP_NOW_FRAME_H */
