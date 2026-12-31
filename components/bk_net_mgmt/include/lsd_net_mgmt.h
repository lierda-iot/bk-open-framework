/* SPDX-License-Identifier: Apache-2.0 */
/*
 * Optional thin compatibility shim for legacy ESP32 apps calling lsd_net_mgmt.h.
 * Backed by native bk_net_mgmt (does not bundle ESP32 USB/4G drivers).
 */
#ifndef BK_OPEN_FRAMEWORK_LSD_NET_MGMT_COMPAT_H
#define BK_OPEN_FRAMEWORK_LSD_NET_MGMT_COMPAT_H

#include <stdbool.h>
#include <stdint.h>
#include "bk_net_mgmt.h"

#if defined(__has_include)
#if __has_include("esp_err.h")
#include "esp_err.h"
#endif
#endif

#ifndef ESP_OK
typedef bk_of_err_t esp_err_t;
#define ESP_OK   BK_OK
#define ESP_FAIL (-1)
#endif

#ifdef __cplusplus
extern "C" {
#endif

typedef enum {
    LSD_NET_NONE = -1,
    LSD_IF_WIFI = 0,
    LSD_IF_4G   = 1,
} lsd_net_if_t;

typedef enum {
    NET_WIFI_EVENT_CONNECTED = 1,
    NET_WIFI_EVENT_DISCONNECTED,
    NET_4G_EVENT_CONNECTED,
    NET_4G_EVENT_DISCONNECTED,
} net_event_type_t;

typedef void (*lsd_net_switch_cb_t)(lsd_net_if_t new_if);

/**
 * @brief Optional pre-init configuration hook (e.g. inject ops/config before
 *        lsd_network_mgmt_init(), useful for Host tests or custom DNS/targets).
 */
void lsd_net_mgmt_set_init_config(const bk_net_mgmt_config_t *cfg);

esp_err_t lsd_network_mgmt_init(bool enable_4g);
void lsd_network_mgmt_deinit(void);
void lsd_net_register_switch_cb(lsd_net_switch_cb_t cb);
lsd_net_if_t lsd_netif_get(void);
bool lsd_network_is_ready(void);
esp_err_t lsd_net_send_event(net_event_type_t type);

#ifdef __cplusplus
}
#endif

#endif /* BK_OPEN_FRAMEWORK_LSD_NET_MGMT_COMPAT_H */
