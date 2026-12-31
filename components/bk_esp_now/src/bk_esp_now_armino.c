/* SPDX-License-Identifier: Apache-2.0 */
#include "bk_esp_now.h"

#if BK_OF_TARGET_ARMINO

#include <modules/wifi.h>
#include <os/mem.h>
#include <os/os.h>
#include <string.h>

#define ARMINO_ESPNOW_RX_QUEUE_DEPTH 16U

typedef struct {
    int32_t rssi;
    uint16_t raw_len;
    uint8_t raw[BK_ESP_NOW_MAX_FRAME_LEN_V1];
} armino_rx_item_t;

typedef struct {
    bk_esp_now_t *owner;
    bk_esp_now_rx_mode_t rx_mode;
    beken_queue_t rx_queue;
    beken_thread_t rx_thread;
    beken_semaphore_t done_sem;
    volatile bool stopping;
} armino_espnow_ctx_t;

/* Wi-Fi driver RX callbacks carry no user context; track the single active Armino instance. */
static armino_espnow_ctx_t *volatile s_active_ctx = NULL;

static bk_err_t armino_on_wifi_frame(const uint8_t *frame, uint32_t len, const wifi_frame_info_t *info)
{
    armino_espnow_ctx_t *ctx = s_active_ctx;
    if (ctx == NULL || ctx->stopping || frame == NULL || len < BK_ESP_NOW_MAC_HDR_LEN) {
        return BK_OK;
    }
    if (frame[0] != BK_ESP_NOW_FC0_ACTION || len > BK_ESP_NOW_MAX_FRAME_LEN_V1) {
        return BK_OK;
    }
    if (ctx->rx_queue == NULL) {
        return BK_OK;
    }

    armino_rx_item_t *item = (armino_rx_item_t *)os_malloc(sizeof(*item));
    if (item == NULL) {
        bk_esp_now_note_rx_queue_drop(ctx->owner);
        return BK_OK;
    }
    item->rssi = (info != NULL) ? (int32_t)info->rssi : 0;
    item->raw_len = (uint16_t)len;
    memcpy(item->raw, frame, len);

    if (rtos_push_to_queue(&ctx->rx_queue, &item, 0) != BK_OK) {
        os_free(item);
        bk_esp_now_note_rx_queue_drop(ctx->owner);
    }
    return BK_OK;
}

static void armino_rx_worker(beken_thread_arg_t arg)
{
    armino_espnow_ctx_t *ctx = (armino_espnow_ctx_t *)arg;
    for (;;) {
        armino_rx_item_t *item = NULL;
        if (rtos_pop_from_queue(&ctx->rx_queue, &item, BEKEN_WAIT_FOREVER) != BK_OK) {
            if (ctx->stopping) {
                break;
            }
            continue;
        }
        if (item == NULL) {
            break;
        }
        if (!ctx->stopping) {
            (void)bk_esp_now_rx_input(ctx->owner, item->raw, item->raw_len, item->rssi);
        }
        os_free(item);
    }
    (void)rtos_set_semaphore(&ctx->done_sem);
    rtos_delete_thread(NULL);
}

static bk_err_t armino_send_raw(void *raw_ctx, const uint8_t *frame, size_t len)
{
    (void)raw_ctx;
    if (frame == NULL || len == 0U || len > BK_ESP_NOW_MAX_FRAME_LEN_V1) {
        return BK_ERR_INVALID_ARG;
    }
    return bk_wifi_send_raw((uint8_t *)frame, (int)len);
}

static bk_err_t armino_set_channel(void *raw_ctx, uint8_t channel)
{
    (void)raw_ctx;
    wifi_channel_t chan = {
        .primary = channel,
        .second = 0,
    };
    return bk_wifi_monitor_set_channel(&chan);
}

static bk_err_t armino_set_rx_mode(void *raw_ctx, bk_esp_now_rx_mode_t mode)
{
    armino_espnow_ctx_t *ctx = (armino_espnow_ctx_t *)raw_ctx;
    if (ctx == NULL) {
        return BK_ERR_INVALID_ARG;
    }

    if (ctx->rx_mode == BK_ESP_NOW_RX_FILTER) {
        wifi_filter_config_t zero_cfg = {0};
        (void)bk_wifi_filter_register_cb(NULL);
        (void)bk_wifi_filter_set_config(&zero_cfg);
    } else if (ctx->rx_mode == BK_ESP_NOW_RX_MONITOR) {
        (void)bk_wifi_monitor_register_cb(NULL);
        (void)bk_wifi_monitor_stop();
    }
    ctx->rx_mode = BK_ESP_NOW_RX_OFF;

    if (mode == BK_ESP_NOW_RX_FILTER) {
        bk_err_t ret = bk_wifi_filter_register_cb(armino_on_wifi_frame);
        if (ret != BK_OK) {
            return ret;
        }
        wifi_filter_config_t cfg = {0};
        cfg.rx_action = 1;
        ret = bk_wifi_filter_set_config(&cfg);
        if (ret != BK_OK) {
            (void)bk_wifi_filter_register_cb(NULL);
            return ret;
        }
        ctx->rx_mode = BK_ESP_NOW_RX_FILTER;
    } else if (mode == BK_ESP_NOW_RX_MONITOR) {
        bk_err_t ret = bk_wifi_monitor_register_cb(armino_on_wifi_frame);
        if (ret != BK_OK) {
            return ret;
        }
        ret = bk_wifi_monitor_start();
        if (ret != BK_OK) {
            (void)bk_wifi_monitor_register_cb(NULL);
            return ret;
        }
        ctx->rx_mode = BK_ESP_NOW_RX_MONITOR;
    }
    return BK_OK;
}

static bk_err_t armino_get_self_mac(void *raw_ctx, uint8_t out_mac[BK_ESP_NOW_MAC_LEN])
{
    (void)raw_ctx;
    return bk_wifi_sta_get_mac(out_mac);
}

bk_err_t bk_esp_now_platform_attach(bk_esp_now_t *handle,
                                    bk_esp_now_transport_t *out_transport,
                                    void **out_platform_ctx)
{
    if (handle == NULL || out_transport == NULL || out_platform_ctx == NULL) {
        return BK_ERR_INVALID_ARG;
    }
    if (s_active_ctx != NULL) {
        return BK_ERR_INVALID_STATE;
    }

    armino_espnow_ctx_t *ctx = (armino_espnow_ctx_t *)os_zalloc(sizeof(*ctx));
    if (ctx == NULL) {
        return BK_ERR_NO_MEM;
    }
    ctx->owner = handle;

    if (rtos_init_semaphore(&ctx->done_sem, 1) != BK_OK) {
        os_free(ctx);
        return BK_ERR_NO_MEM;
    }
    if (rtos_init_queue(&ctx->rx_queue, "bk_espnow_rxq", sizeof(armino_rx_item_t *),
                        ARMINO_ESPNOW_RX_QUEUE_DEPTH) != BK_OK) {
        (void)rtos_deinit_semaphore(&ctx->done_sem);
        os_free(ctx);
        return BK_ERR_NO_MEM;
    }
    if (rtos_create_thread(&ctx->rx_thread, BEKEN_DEFAULT_WORKER_PRIORITY, "bk_espnow_rx",
                           armino_rx_worker, 4096U, (beken_thread_arg_t)ctx) != BK_OK) {
        (void)rtos_deinit_queue(&ctx->rx_queue);
        (void)rtos_deinit_semaphore(&ctx->done_sem);
        os_free(ctx);
        return BK_ERR_NO_MEM;
    }

    s_active_ctx = ctx;
    out_transport->send_raw = armino_send_raw;
    out_transport->set_channel = armino_set_channel;
    out_transport->set_rx_mode = armino_set_rx_mode;
    out_transport->get_self_mac = armino_get_self_mac;
    out_transport->ctx = ctx;
    *out_platform_ctx = ctx;
    return BK_OK;
}

void bk_esp_now_platform_detach(void *platform_ctx)
{
    armino_espnow_ctx_t *ctx = (armino_espnow_ctx_t *)platform_ctx;
    if (ctx == NULL) {
        return;
    }
    ctx->stopping = true;
    (void)armino_set_rx_mode(ctx, BK_ESP_NOW_RX_OFF);
    if (s_active_ctx == ctx) {
        s_active_ctx = NULL;
    }

    armino_rx_item_t *sentinel = NULL;
    (void)rtos_push_to_queue(&ctx->rx_queue, &sentinel, BEKEN_WAIT_FOREVER);
    (void)rtos_get_semaphore(&ctx->done_sem, BEKEN_NEVER_TIMEOUT);

    /* Drain any leftover queued items */
    armino_rx_item_t *leftover = NULL;
    while (rtos_pop_from_queue(&ctx->rx_queue, &leftover, 0) == BK_OK) {
        if (leftover != NULL) {
            os_free(leftover);
        }
    }

    (void)rtos_deinit_queue(&ctx->rx_queue);
    (void)rtos_deinit_semaphore(&ctx->done_sem);
    os_free(ctx);
}

#endif /* BK_OF_TARGET_ARMINO */
