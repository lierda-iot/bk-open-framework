/* SPDX-License-Identifier: Apache-2.0 */
#include "bk_private/bk_init.h"
#include <bk_private/bk_cli.h>
#include <components/bk_platform.h>
#include <components/log.h>
#include <components/system.h>
#include <modules/wifi.h>
#include <os/mem.h>
#include <os/os.h>

#include "bk_board.h"
#include "bk_esp_now_frame.h"

#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define TAG "espnow_probe"
#define LOGI(...) BK_LOGI(TAG, ##__VA_ARGS__)
#define LOGW(...) BK_LOGW(TAG, ##__VA_ARGS__)
#define LOGE(...) BK_LOGE(TAG, ##__VA_ARGS__)

#define PROBE_DEFAULT_CHANNEL 1U
#define PROBE_RX_QUEUE_DEPTH  16U
#define PROBE_PING_TIMEOUT_MS 500U
#define PROBE_DEDUP_SLOTS     8U
#define PROBE_DEDUP_WINDOW_MS 500U

typedef enum {
    PROBE_RX_OFF = 0,
    PROBE_RX_FILTER = 1,
    PROBE_RX_MONITOR = 2,
} probe_rx_mode_t;

typedef struct {
    uint8_t src_mac[BK_ESP_NOW_MAC_LEN];
    uint8_t dst_mac[BK_ESP_NOW_MAC_LEN];
    int32_t rssi;
    uint32_t rx_ms;
    uint16_t seq_num;
    uint16_t payload_len;
    uint8_t version;
    uint8_t payload[BK_ESP_NOW_MAX_DATA_LEN_V1 + 1U];
} probe_rx_item_t;

typedef struct {
    uint32_t tx_ok;
    uint32_t tx_fail;
    uint32_t rx_raw_total;
    uint32_t rx_action_total;
    uint32_t rx_protected_ccmp;
    uint32_t rx_unsupported_ver;
    uint32_t rx_dup;
    uint32_t rx_espnow_ok;
    uint32_t rx_queue_drop;
    uint32_t rx_echo_sent;
} probe_stats_t;

typedef struct {
    uint8_t src_mac[BK_ESP_NOW_MAC_LEN];
    uint8_t random_bytes[BK_ESP_NOW_RANDOM_LEN];
    uint16_t seq_num;
    uint32_t rx_ms;
    bool valid;
} probe_dedup_entry_t;

typedef struct {
    uint32_t expect_id;
    uint32_t send_ms;
    uint32_t rtt_ms;
    int32_t rssi;
    uint8_t expect_mac[BK_ESP_NOW_MAC_LEN];
    bool match_mac;
    bool received;
} probe_ping_state_t;

static uint8_t s_self_mac[BK_ESP_NOW_MAC_LEN];
static uint8_t s_channel = PROBE_DEFAULT_CHANNEL;
static uint16_t s_tx_seq = 1U;
static probe_rx_mode_t s_rx_mode = PROBE_RX_OFF;
static volatile bool s_sta_active = false;
static volatile bool s_echo_enabled = true;
static probe_stats_t s_stats;
static beken_queue_t s_rx_queue = NULL;
static beken_mutex_t s_tx_mutex = NULL;
static beken_mutex_t s_ping_mutex = NULL;
static beken_semaphore_t s_pong_sema = NULL;
static probe_ping_state_t s_ping;
static probe_dedup_entry_t s_dedup[PROBE_DEDUP_SLOTS];
static uint8_t s_dedup_next = 0U;

/* Called only from single Wi-Fi IPC RX callback context to suppress 802.11 MAC retries. */
static bool probe_is_duplicate_frame(const bk_esp_now_frame_view_t *view, uint32_t now_ms)
{
    for (uint8_t i = 0U; i < PROBE_DEDUP_SLOTS; i++) {
        if (!s_dedup[i].valid) {
            continue;
        }
        if ((now_ms - s_dedup[i].rx_ms) <= PROBE_DEDUP_WINDOW_MS &&
            s_dedup[i].seq_num == view->seq_num &&
            memcmp(s_dedup[i].src_mac, view->src_mac, BK_ESP_NOW_MAC_LEN) == 0 &&
            memcmp(s_dedup[i].random_bytes, view->random_bytes, BK_ESP_NOW_RANDOM_LEN) == 0) {
            return true;
        }
    }

    probe_dedup_entry_t *slot = &s_dedup[s_dedup_next];
    memcpy(slot->src_mac, view->src_mac, BK_ESP_NOW_MAC_LEN);
    memcpy(slot->random_bytes, view->random_bytes, BK_ESP_NOW_RANDOM_LEN);
    slot->seq_num = view->seq_num;
    slot->rx_ms = now_ms;
    slot->valid = true;
    s_dedup_next = (uint8_t)((s_dedup_next + 1U) % PROBE_DEDUP_SLOTS);
    return false;
}

static inline void stat_inc(uint32_t *counter)
{
    __atomic_fetch_add(counter, 1U, __ATOMIC_RELAXED);
}

static inline uint32_t stat_get(const uint32_t *counter)
{
    return __atomic_load_n(counter, __ATOMIC_RELAXED);
}

static const char *rx_mode_name(probe_rx_mode_t mode)
{
    switch (mode) {
    case PROBE_RX_FILTER:  return "filter";
    case PROBE_RX_MONITOR: return "monitor";
    default:               return "off";
    }
}

static bk_err_t probe_set_channel(uint8_t ch)
{
    if (ch < 1U || ch > 13U) {
        return BK_ERR_INVALID_ARG;
    }
    wifi_channel_t chan = {
        .primary = ch,
        .second = 0,
    };
    bk_err_t ret = bk_wifi_monitor_set_channel(&chan);
    if (ret == BK_OK) {
        s_channel = ch;
    } else {
        LOGW("bk_wifi_monitor_set_channel(%u) failed: %d\r\n", (unsigned)ch, ret);
    }
    return ret;
}

static bk_err_t probe_send_payload(const uint8_t dst_mac[BK_ESP_NOW_MAC_LEN],
                                   const uint8_t *payload,
                                   size_t payload_len)
{
    if (s_tx_mutex != NULL) {
        (void)rtos_lock_mutex(&s_tx_mutex);
    }

    bk_esp_now_frame_params_t params;
    bk_esp_now_frame_params_init(&params);
    memcpy(params.dst_mac, dst_mac, BK_ESP_NOW_MAC_LEN);
    memcpy(params.src_mac, s_self_mac, BK_ESP_NOW_MAC_LEN);
    params.seq_num = s_tx_seq++;
    uint32_t r = (uint32_t)bk_rand() ^ (rtos_get_time() * 2654435761U);
    params.random_bytes[0] = (uint8_t)(r & 0xFFU);
    params.random_bytes[1] = (uint8_t)((r >> 8U) & 0xFFU);
    params.random_bytes[2] = (uint8_t)((r >> 16U) & 0xFFU);
    params.random_bytes[3] = (uint8_t)((r >> 24U) & 0xFFU);
    params.payload = payload;
    params.payload_len = payload_len;

    uint8_t frame[BK_ESP_NOW_MAX_FRAME_LEN_V1];
    size_t frame_len = 0U;
    bk_of_err_t enc = bk_esp_now_frame_build(&params, frame, sizeof(frame), &frame_len);
    if (enc != BK_OK) {
        stat_inc(&s_stats.tx_fail);
        if (s_tx_mutex != NULL) {
            (void)rtos_unlock_mutex(&s_tx_mutex);
        }
        return enc;
    }

    bk_err_t ret = bk_wifi_send_raw(frame, (int)frame_len);
    if (ret == BK_OK) {
        stat_inc(&s_stats.tx_ok);
    } else {
        stat_inc(&s_stats.tx_fail);
    }

    if (s_tx_mutex != NULL) {
        (void)rtos_unlock_mutex(&s_tx_mutex);
    }
    return ret;
}

/* Called in Wi-Fi driver IPC context: filter fast, copy to heap item, push pointer to queue. */
static bk_err_t on_wifi_frame(const uint8_t *frame, uint32_t len, const wifi_frame_info_t *info)
{
    stat_inc(&s_stats.rx_raw_total);
    if (frame == NULL || len < BK_ESP_NOW_MAC_HDR_LEN) {
        return BK_OK;
    }
    if (frame[0] != BK_ESP_NOW_FC0_ACTION) {
        return BK_OK;
    }
    stat_inc(&s_stats.rx_action_total);

    bk_esp_now_frame_view_t view;
    bk_of_err_t parse_ret = bk_esp_now_frame_parse(frame, len, NULL, &view);
    if (parse_ret == BK_ERR_NOT_SUPPORTED) {
        if ((frame[1] & BK_ESP_NOW_FC1_PROTECTED) != 0U) {
            stat_inc(&s_stats.rx_protected_ccmp);
        } else {
            stat_inc(&s_stats.rx_unsupported_ver);
        }
        return BK_OK;
    }
    if (parse_ret != BK_OK) {
        return BK_OK;
    }

    /* Ignore frames transmitted by ourselves (if echoed locally). */
    if (memcmp(view.src_mac, s_self_mac, BK_ESP_NOW_MAC_LEN) == 0) {
        return BK_OK;
    }
    /* Accept broadcast or frames addressed to our STA MAC. */
    if (!bk_esp_now_mac_is_broadcast(view.dst_mac) &&
        memcmp(view.dst_mac, s_self_mac, BK_ESP_NOW_MAC_LEN) != 0) {
        return BK_OK;
    }

    const uint32_t now_ms = rtos_get_time();
    if (probe_is_duplicate_frame(&view, now_ms)) {
        stat_inc(&s_stats.rx_dup);
        return BK_OK;
    }

    stat_inc(&s_stats.rx_espnow_ok);
    if (s_rx_queue == NULL) {
        return BK_OK;
    }

    probe_rx_item_t *item = (probe_rx_item_t *)os_zalloc(sizeof(probe_rx_item_t));
    if (item == NULL) {
        stat_inc(&s_stats.rx_queue_drop);
        return BK_OK;
    }

    memcpy(item->src_mac, view.src_mac, BK_ESP_NOW_MAC_LEN);
    memcpy(item->dst_mac, view.dst_mac, BK_ESP_NOW_MAC_LEN);
    item->rssi = (info != NULL) ? (int32_t)info->rssi : 0;
    item->rx_ms = now_ms;
    item->seq_num = view.seq_num;
    item->version = view.version;
    item->payload_len = (uint16_t)view.payload_len;
    if (view.payload_len > 0U && view.payload != NULL) {
        memcpy(item->payload, view.payload, view.payload_len);
    }
    item->payload[view.payload_len] = '\0';

    if (rtos_push_to_queue(&s_rx_queue, &item, 0) != BK_OK) {
        os_free(item);
        stat_inc(&s_stats.rx_queue_drop);
    }
    return BK_OK;
}

static bk_err_t probe_set_rx_mode(probe_rx_mode_t mode)
{
    bk_err_t ret = BK_OK;

    /* Teardown previous RX path: unregister callback before disabling hardware path. */
    if (s_rx_mode == PROBE_RX_FILTER) {
        wifi_filter_config_t zero_cfg = {0};
        (void)bk_wifi_filter_register_cb(NULL);
        (void)bk_wifi_filter_set_config(&zero_cfg);
    } else if (s_rx_mode == PROBE_RX_MONITOR) {
        (void)bk_wifi_monitor_register_cb(NULL);
        (void)bk_wifi_monitor_stop();
    }
    s_rx_mode = PROBE_RX_OFF;

    if (mode == PROBE_RX_FILTER) {
        ret = bk_wifi_filter_register_cb(on_wifi_frame);
        if (ret != BK_OK) {
            LOGE("bk_wifi_filter_register_cb failed: %d\r\n", ret);
            return ret;
        }
        wifi_filter_config_t cfg = {0};
        cfg.rx_action = 1;
        ret = bk_wifi_filter_set_config(&cfg);
        if (ret != BK_OK) {
            LOGE("bk_wifi_filter_set_config(rx_action=1) failed: %d\r\n", ret);
            (void)bk_wifi_filter_register_cb(NULL);
            return ret;
        }
        s_rx_mode = PROBE_RX_FILTER;
        if (!s_sta_active) {
            (void)probe_set_channel(s_channel);
            LOGW("filter mode without active STA/monitor VIF: raw TX requires STA or monitor mode\r\n");
        }
    } else if (mode == PROBE_RX_MONITOR) {
        ret = bk_wifi_monitor_register_cb(on_wifi_frame);
        if (ret != BK_OK) {
            LOGE("bk_wifi_monitor_register_cb failed: %d\r\n", ret);
            return ret;
        }
        ret = bk_wifi_monitor_start();
        if (ret != BK_OK) {
            LOGE("bk_wifi_monitor_start failed: %d\r\n", ret);
            (void)bk_wifi_monitor_register_cb(NULL);
            return ret;
        }
        s_rx_mode = PROBE_RX_MONITOR;
        /* Apply target channel after monitor VIF is opened. */
        ret = probe_set_channel(s_channel);
        if (ret != BK_OK) {
            LOGW("monitor started but set channel %u failed: %d\r\n", (unsigned)s_channel, ret);
        }
    }

    LOGI("rx_mode=%s ch=%u hw_ch=%d\r\n",
         rx_mode_name(s_rx_mode), (unsigned)s_channel, (int)bk_wifi_get_channel());
    return BK_OK;
}

static void rx_worker_task(void *arg)
{
    (void)arg;
    for (;;) {
        probe_rx_item_t *item = NULL;
        if (rtos_pop_from_queue(&s_rx_queue, &item, BEKEN_WAIT_FOREVER) != BK_OK || item == NULL) {
            continue;
        }

        char src_str[18] = {0};
        char dst_str[18] = {0};
        (void)bk_esp_now_mac_format(item->src_mac, src_str, sizeof(src_str));
        (void)bk_esp_now_mac_format(item->dst_mac, dst_str, sizeof(dst_str));

        bool printable = true;
        for (uint16_t i = 0U; i < item->payload_len; i++) {
            if (item->payload[i] < 0x20U || item->payload[i] > 0x7EU) {
                printable = false;
                break;
            }
        }

        if (printable) {
            LOGI("[RX] src=%s dst=%s rssi=%d seq=%u ver=%u len=%u text=\"%s\"\r\n",
                 src_str, dst_str, (int)item->rssi, (unsigned)item->seq_num,
                 (unsigned)item->version, (unsigned)item->payload_len,
                 (const char *)item->payload);
        } else {
            char hex_preview[20] = {0};
            uint16_t preview_len = (item->payload_len < 4U) ? item->payload_len : 4U;
            size_t pos = 0U;
            for (uint16_t i = 0U; i < preview_len && pos + 3U < sizeof(hex_preview); i++) {
                int w = snprintf(&hex_preview[pos], sizeof(hex_preview) - pos,
                                 (i == 0U) ? "%02x" : " %02x", item->payload[i]);
                if (w > 0) {
                    pos += (size_t)w;
                }
            }
            LOGI("[RX] src=%s dst=%s rssi=%d seq=%u ver=%u len=%u hex=%s%s\r\n",
                 src_str, dst_str, (int)item->rssi, (unsigned)item->seq_num,
                 (unsigned)item->version, (unsigned)item->payload_len,
                 hex_preview, (item->payload_len > 4U) ? "..." : "");
        }

        /* Handle incoming PONG for active ping transaction */
        if (item->payload_len > 5U && memcmp(item->payload, "PONG:", 5U) == 0) {
            const char *id_str = (const char *)&item->payload[5];
            char *endptr = NULL;
            unsigned long parsed = strtoul(id_str, &endptr, 10);
            if (endptr != id_str && *endptr == '\0' && parsed > 0UL) {
                bool signal_pong = false;
                if (s_ping_mutex != NULL) {
                    (void)rtos_lock_mutex(&s_ping_mutex);
                }
                if (s_ping.expect_id != 0U && !s_ping.received &&
                    (uint32_t)parsed == s_ping.expect_id &&
                    (!s_ping.match_mac ||
                     memcmp(item->src_mac, s_ping.expect_mac, BK_ESP_NOW_MAC_LEN) == 0)) {
                    s_ping.rtt_ms = (item->rx_ms >= s_ping.send_ms)
                                        ? (item->rx_ms - s_ping.send_ms)
                                        : 0U;
                    s_ping.rssi = item->rssi;
                    s_ping.received = true;
                    signal_pong = true;
                }
                if (s_ping_mutex != NULL) {
                    (void)rtos_unlock_mutex(&s_ping_mutex);
                }
                if (signal_pong && s_pong_sema != NULL) {
                    (void)rtos_set_semaphore(&s_pong_sema);
                }
            }
        }

        /* Auto echo: "PING:<tag>" -> unicast "PONG:<tag>" */
        if (s_echo_enabled && item->payload_len >= 5U &&
            memcmp(item->payload, "PING:", 5U) == 0) {
            uint8_t reply[BK_ESP_NOW_MAX_DATA_LEN_V1];
            memcpy(reply, item->payload, item->payload_len);
            reply[1] = 'O'; /* PING: -> PONG: */
            bk_err_t tx_ret = probe_send_payload(item->src_mac, reply, item->payload_len);
            if (tx_ret == BK_OK) {
                stat_inc(&s_stats.rx_echo_sent);
            } else {
                LOGW("echo PONG to %s failed: %d\r\n", src_str, tx_ret);
            }
        }

        os_free(item);
    }
}

/* ---------------- CLI commands ---------------- */

static void cmd_espnow_info(char *buf, int len, int argc, char **argv)
{
    (void)buf;
    (void)len;
    (void)argc;
    (void)argv;
    char mac_str[18] = {0};
    (void)bk_esp_now_mac_format(s_self_mac, mac_str, sizeof(mac_str));
    int hw_ch = (int)bk_wifi_get_channel();
    LOGI("mac=%s ch=%u(hw=%d) rx_mode=%s sta=%s echo=%s\r\n",
         mac_str, (unsigned)s_channel, hw_ch, rx_mode_name(s_rx_mode),
         s_sta_active ? "on" : "off", s_echo_enabled ? "on" : "off");
    LOGI("stats: tx_ok=%lu tx_fail=%lu rx_raw=%lu rx_action=%lu rx_ccmp=%lu rx_badver=%lu rx_dup=%lu rx_espnow=%lu rx_drop=%lu echo=%lu\r\n",
         (unsigned long)stat_get(&s_stats.tx_ok),
         (unsigned long)stat_get(&s_stats.tx_fail),
         (unsigned long)stat_get(&s_stats.rx_raw_total),
         (unsigned long)stat_get(&s_stats.rx_action_total),
         (unsigned long)stat_get(&s_stats.rx_protected_ccmp),
         (unsigned long)stat_get(&s_stats.rx_unsupported_ver),
         (unsigned long)stat_get(&s_stats.rx_dup),
         (unsigned long)stat_get(&s_stats.rx_espnow_ok),
         (unsigned long)stat_get(&s_stats.rx_queue_drop),
         (unsigned long)stat_get(&s_stats.rx_echo_sent));
}

static void cmd_espnow_ch(char *buf, int len, int argc, char **argv)
{
    (void)buf;
    (void)len;
    if (argc < 2) {
        LOGI("usage: espnow_ch <1..13>\r\n");
        return;
    }
    char *endptr = NULL;
    long ch = strtol(argv[1], &endptr, 10);
    if (endptr == argv[1] || *endptr != '\0' || ch < 1L || ch > 13L) {
        LOGE("invalid channel: %s (expected 1..13)\r\n", argv[1]);
        return;
    }
    bk_err_t ret = probe_set_channel((uint8_t)ch);
    LOGI("set channel %ld -> ret=%d (hw=%d)\r\n", ch, ret, (int)bk_wifi_get_channel());
}

static void cmd_espnow_rx(char *buf, int len, int argc, char **argv)
{
    (void)buf;
    (void)len;
    if (argc < 2) {
        LOGI("usage: espnow_rx <filter|monitor|off>\r\n");
        return;
    }
    if (strcmp(argv[1], "filter") == 0) {
        (void)probe_set_rx_mode(PROBE_RX_FILTER);
    } else if (strcmp(argv[1], "monitor") == 0) {
        (void)probe_set_rx_mode(PROBE_RX_MONITOR);
    } else if (strcmp(argv[1], "off") == 0) {
        (void)probe_set_rx_mode(PROBE_RX_OFF);
    } else {
        LOGE("unknown rx mode: %s (expected filter|monitor|off)\r\n", argv[1]);
    }
}

static void cmd_espnow_tx(char *buf, int len, int argc, char **argv)
{
    (void)buf;
    (void)len;
    if (argc < 3) {
        LOGI("usage: espnow_tx <broadcast|aa:bb:cc:dd:ee:ff> <text...>\r\n");
        return;
    }
    uint8_t dst[BK_ESP_NOW_MAC_LEN];
    if (bk_esp_now_mac_parse(argv[1], dst) != BK_OK) {
        LOGE("invalid dst mac: %s\r\n", argv[1]);
        return;
    }

    uint8_t msg[BK_ESP_NOW_MAX_DATA_LEN_V1 + 1U];
    size_t msg_len = 0U;
    for (int i = 2; i < argc; i++) {
        size_t part_len = strlen(argv[i]);
        size_t need = part_len + ((i > 2) ? 1U : 0U);
        if (msg_len + need > BK_ESP_NOW_MAX_DATA_LEN_V1) {
            LOGE("payload exceeds ESP-NOW v1 max %u bytes\r\n",
                 (unsigned)BK_ESP_NOW_MAX_DATA_LEN_V1);
            return;
        }
        if (i > 2) {
            msg[msg_len++] = ' ';
        }
        memcpy(&msg[msg_len], argv[i], part_len);
        msg_len += part_len;
    }

    bk_err_t ret = probe_send_payload(dst, msg, msg_len);
    LOGI("tx dst=%s len=%u ret=%d(%s)\r\n",
         argv[1], (unsigned)msg_len, ret, bk_of_err_to_name(ret));
}

static void cmd_espnow_ping(char *buf, int len, int argc, char **argv)
{
    (void)buf;
    (void)len;
    if (argc < 2) {
        LOGI("usage: espnow_ping <broadcast|aa:bb:cc:dd:ee:ff> [1..100]\r\n");
        return;
    }
    uint8_t dst[BK_ESP_NOW_MAC_LEN];
    if (bk_esp_now_mac_parse(argv[1], dst) != BK_OK) {
        LOGE("invalid dst mac: %s\r\n", argv[1]);
        return;
    }

    uint32_t count = 5U;
    if (argc >= 3) {
        char *endptr = NULL;
        unsigned long parsed = strtoul(argv[2], &endptr, 10);
        if (endptr == argv[2] || *endptr != '\0' || parsed == 0UL || parsed > 100UL) {
            LOGE("invalid count: %s (expected 1..100)\r\n", argv[2]);
            return;
        }
        count = (uint32_t)parsed;
    }

    const bool match_mac = !bk_esp_now_mac_is_broadcast(dst);
    uint32_t ok_cnt = 0U;
    uint32_t rtt_sum = 0U;
    uint32_t rtt_min = 0xFFFFFFFFU;
    uint32_t rtt_max = 0U;

    for (uint32_t i = 1U; i <= count; i++) {
        char payload[32];
        int n = snprintf(payload, sizeof(payload), "PING:%lu", (unsigned long)i);

        /* Drain any stale semaphore token before arming this round. */
        if (s_pong_sema != NULL) {
            while (rtos_get_semaphore(&s_pong_sema, 0) == BK_OK) {
            }
        }

        if (s_ping_mutex != NULL) {
            (void)rtos_lock_mutex(&s_ping_mutex);
        }
        s_ping.expect_id = i;
        s_ping.send_ms = rtos_get_time();
        s_ping.rtt_ms = 0U;
        s_ping.rssi = 0;
        memcpy(s_ping.expect_mac, dst, BK_ESP_NOW_MAC_LEN);
        s_ping.match_mac = match_mac;
        s_ping.received = false;
        if (s_ping_mutex != NULL) {
            (void)rtos_unlock_mutex(&s_ping_mutex);
        }

        bk_err_t ret = probe_send_payload(dst, (const uint8_t *)payload, (size_t)n);
        if (ret != BK_OK) {
            if (s_ping_mutex != NULL) {
                (void)rtos_lock_mutex(&s_ping_mutex);
                s_ping.expect_id = 0U;
                (void)rtos_unlock_mutex(&s_ping_mutex);
            }
            LOGW("ping %lu send failed: %d\r\n", (unsigned long)i, ret);
            continue;
        }

        if (s_pong_sema != NULL) {
            (void)rtos_get_semaphore(&s_pong_sema, PROBE_PING_TIMEOUT_MS);
        } else {
            rtos_delay_milliseconds(PROBE_PING_TIMEOUT_MS);
        }

        bool got = false;
        uint32_t rtt = 0U;
        int32_t rssi = 0;
        if (s_ping_mutex != NULL) {
            (void)rtos_lock_mutex(&s_ping_mutex);
        }
        got = s_ping.received;
        rtt = s_ping.rtt_ms;
        rssi = s_ping.rssi;
        s_ping.expect_id = 0U;
        if (s_ping_mutex != NULL) {
            (void)rtos_unlock_mutex(&s_ping_mutex);
        }

        if (got) {
            ok_cnt++;
            rtt_sum += rtt;
            if (rtt < rtt_min) {
                rtt_min = rtt;
            }
            if (rtt > rtt_max) {
                rtt_max = rtt;
            }
            LOGI("ping %lu: PONG rtt=%lums rssi=%d\r\n",
                 (unsigned long)i, (unsigned long)rtt, (int)rssi);
        } else {
            LOGW("ping %lu: timeout\r\n", (unsigned long)i);
        }
        rtos_delay_milliseconds(100);
    }

    if (ok_cnt > 0U) {
        LOGI("PING summary: sent=%lu recv=%lu loss=%lu%% rtt_ms(min/avg/max)=%lu/%lu/%lu\r\n",
             (unsigned long)count, (unsigned long)ok_cnt,
             (unsigned long)(((count - ok_cnt) * 100U) / count),
             (unsigned long)rtt_min, (unsigned long)(rtt_sum / ok_cnt), (unsigned long)rtt_max);
    } else {
        LOGW("PING summary: sent=%lu recv=0 loss=100%%\r\n", (unsigned long)count);
    }
}

static void cmd_espnow_echo(char *buf, int len, int argc, char **argv)
{
    (void)buf;
    (void)len;
    if (argc < 2) {
        LOGI("echo=%s (usage: espnow_echo <on|off>)\r\n", s_echo_enabled ? "on" : "off");
        return;
    }
    if (strcmp(argv[1], "on") == 0) {
        s_echo_enabled = true;
    } else if (strcmp(argv[1], "off") == 0) {
        s_echo_enabled = false;
    } else {
        LOGE("invalid echo arg: %s (expected on|off)\r\n", argv[1]);
        return;
    }
    LOGI("echo=%s\r\n", s_echo_enabled ? "on" : "off");
}

static void cmd_espnow_sta(char *buf, int len, int argc, char **argv)
{
    (void)buf;
    (void)len;
    if (argc < 2) {
        LOGI("usage: espnow_sta <ssid> [password]\r\n");
        return;
    }

    /* Switch out of exclusive monitor mode before starting STA coexistence. */
    if (s_rx_mode == PROBE_RX_MONITOR) {
        LOGI("switching rx_mode monitor -> filter for STA coexistence\r\n");
        (void)probe_set_rx_mode(PROBE_RX_FILTER);
    }

    wifi_sta_config_t cfg = WIFI_DEFAULT_STA_CONFIG();
    snprintf(cfg.ssid, sizeof(cfg.ssid), "%s", argv[1]);
    snprintf(cfg.password, sizeof(cfg.password), "%s", (argc >= 3) ? argv[2] : "");

    bk_err_t ret = bk_wifi_sta_set_config(&cfg);
    if (ret == BK_OK) {
        ret = bk_wifi_sta_start();
    }
    if (ret == BK_OK) {
        s_sta_active = true;
        (void)bk_wifi_sta_pm_disable();
        if (s_rx_mode != PROBE_RX_FILTER) {
            (void)probe_set_rx_mode(PROBE_RX_FILTER);
        }
    }
    LOGI("sta connect ssid=\"%s\" ret=%d (run espnow_info after connected to check AP hw channel)\r\n",
         cfg.ssid, ret);
}

static void cmd_espnow_sta_stop(char *buf, int len, int argc, char **argv)
{
    (void)buf;
    (void)len;
    (void)argc;
    (void)argv;
    bk_err_t ret = bk_wifi_sta_stop();
    if (ret == BK_OK) {
        s_sta_active = false;
    }
    LOGI("sta stop ret=%d (switch to 'espnow_rx monitor' if testing without STA)\r\n", ret);
}

static const struct cli_command s_probe_cmds[] = {
    {"espnow_info", "show MAC, channel, rx mode and ESP-NOW stats", cmd_espnow_info},
    {"espnow_ch", "set Wi-Fi channel: espnow_ch <1..13>", cmd_espnow_ch},
    {"espnow_rx", "set RX mode: espnow_rx <filter|monitor|off>", cmd_espnow_rx},
    {"espnow_tx", "send ESP-NOW v1 frame: espnow_tx <broadcast|mac> <text...>", cmd_espnow_tx},
    {"espnow_ping", "ping ESP32/BK peer: espnow_ping <broadcast|mac> [1..100]", cmd_espnow_ping},
    {"espnow_echo", "toggle PING->PONG auto echo: espnow_echo <on|off>", cmd_espnow_echo},
    {"espnow_sta", "connect STA for coexist test: espnow_sta <ssid> [pwd]", cmd_espnow_sta},
    {"espnow_sta_stop", "stop STA connection", cmd_espnow_sta_stop},
};

static void probe_init_task(void *arg)
{
    (void)arg;
    bk_err_t ret = bk_board_init(BK_BOARD_PROFILE_MINIMAL);
    if (ret != BK_OK) {
        LOGE("bk_board_init failed: %d\r\n", ret);
        goto out;
    }

    if (rtos_init_mutex(&s_tx_mutex) != BK_OK ||
        rtos_init_mutex(&s_ping_mutex) != BK_OK ||
        rtos_init_semaphore(&s_pong_sema, 1) != BK_OK) {
        LOGE("init sync primitives failed\r\n");
        goto out;
    }

    if (rtos_init_queue(&s_rx_queue, "espnow_rxq", sizeof(probe_rx_item_t *),
                        PROBE_RX_QUEUE_DEPTH) != BK_OK) {
        LOGE("rtos_init_queue failed\r\n");
        goto out;
    }

    beken_thread_t rx_thread = NULL;
    if (rtos_create_thread(&rx_thread, BEKEN_DEFAULT_WORKER_PRIORITY, "espnow_rx",
                           (beken_thread_function_t)rx_worker_task, 4096, NULL) != BK_OK) {
        LOGE("create espnow_rx thread failed\r\n");
        goto out;
    }

    ret = bk_wifi_sta_get_mac(s_self_mac);
    if (ret != BK_OK) {
        LOGW("bk_wifi_sta_get_mac ret=%d\r\n", ret);
    }

    (void)cli_register_commands(s_probe_cmds, sizeof(s_probe_cmds) / sizeof(s_probe_cmds[0]));

    /* Default to monitor mode when STA is not started so monitor VIF is active for raw TX/RX. */
    ret = probe_set_rx_mode(PROBE_RX_MONITOR);

    char mac_str[18] = {0};
    (void)bk_esp_now_mac_format(s_self_mac, mac_str, sizeof(mac_str));
    if (ret == BK_OK) {
        LOGI("PASS: example esp_now_probe ready (mac=%s ch=%u rx=%s)\r\n",
             mac_str, (unsigned)s_channel, rx_mode_name(s_rx_mode));
    } else {
        LOGE("FAIL: example esp_now_probe rx init failed (ret=%d)\r\n", ret);
    }

out:
    rtos_delete_thread(NULL);
}

int main(void)
{
    bk_init();

    beken_thread_t thread = NULL;
    if (rtos_create_thread(&thread, BEKEN_DEFAULT_WORKER_PRIORITY, "espnow_probe",
                           (beken_thread_function_t)probe_init_task, 8192, NULL) != BK_OK) {
        LOGE("create espnow_probe task failed\r\n");
        return -1;
    }
    return 0;
}
