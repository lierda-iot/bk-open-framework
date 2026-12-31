/* SPDX-License-Identifier: Apache-2.0 */
#ifndef BK_OPEN_FRAMEWORK_BK_NET_MGMT_H
#define BK_OPEN_FRAMEWORK_BK_NET_MGMT_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include "bk_core_event.h"
#include "bk_err.h"

#ifdef __cplusplus
extern "C" {
#endif

#define BK_EVENT_FAMILY_NET_MGMT        120

#define BK_NET_MGMT_DEFAULT_PROBE_HOST  "223.5.5.5"
#define BK_NET_MGMT_DEFAULT_PROBE_PORT  80U
#define BK_NET_MGMT_DEFAULT_PROBE_HOST2 "114.114.114.114"
#define BK_NET_MGMT_DEFAULT_PROBE_PORT2 53U
#define BK_NET_MGMT_DEFAULT_CAPTIVE_IP  "192.0.2.1"
#define BK_NET_MGMT_DEFAULT_DNS1        "223.5.5.5"
#define BK_NET_MGMT_DEFAULT_DNS2        "114.114.114.114"

typedef enum {
    BK_NET_MGMT_IF_NONE = -1,
    BK_NET_MGMT_IF_WIFI = 0,
    BK_NET_MGMT_IF_4G   = 1,
    BK_NET_MGMT_IF_MAX  = 2,
} bk_net_mgmt_if_t;

typedef enum {
    BK_NET_MGMT_LINK_UP = 1,
    BK_NET_MGMT_LINK_DOWN = 2,
} bk_net_mgmt_link_event_t;

typedef enum {
    BK_NET_MGMT_EVT_ACTIVE_CHANGED = 1,
    BK_NET_MGMT_EVT_READY_CHANGED = 2,
    BK_NET_MGMT_EVT_QUALITY_REPORT = 3,
} bk_net_mgmt_event_id_t;

typedef enum {
    BK_NET_MGMT_GRADE_F = 0,
    BK_NET_MGMT_GRADE_D,
    BK_NET_MGMT_GRADE_C,
    BK_NET_MGMT_GRADE_B,
    BK_NET_MGMT_GRADE_A,
    BK_NET_MGMT_GRADE_A_PLUS,
} bk_net_mgmt_grade_t;

typedef struct {
    bk_net_mgmt_if_t iface;
    int rssi_dbm;            /* Wi-Fi RSSI in dBm, or -127 if unavailable */
    uint32_t avg_rtt_ms;     /* Average ICMP RTT in ms */
    uint8_t loss_pct;        /* Packet loss percentage 0..100 */
    bool tcp_ok;             /* TCP reachability probe passed */
    int score;               /* 0..200 */
    bk_net_mgmt_grade_t grade;
} bk_net_mgmt_quality_t;

typedef struct {
    bk_net_mgmt_if_t active_if;
    bk_net_mgmt_if_t previous_if;
    bool ready;
    bool if_connected[BK_NET_MGMT_IF_MAX];
    bool if_reachable[BK_NET_MGMT_IF_MAX];
    bk_net_mgmt_quality_t last_quality;
} bk_net_mgmt_status_t;

typedef void (*bk_net_mgmt_switch_cb_t)(bk_net_mgmt_if_t new_if,
                                        bk_net_mgmt_if_t old_if,
                                        void *user_ctx);

typedef void (*bk_net_mgmt_quality_cb_t)(const bk_net_mgmt_quality_t *quality,
                                         void *user_ctx);

/**
 * @brief Platform / probe backend operations (injectable for Host unit tests).
 *
 * Leave `cfg->ops == NULL` on Armino targets to use the built-in BK7259/BK7258
 * lwIP + bk_net_diag + bk_wifi backend automatically.
 */
typedef struct {
    bool (*has_ip)(bk_net_mgmt_if_t iface, void *ctx);
    bool (*probe_tcp)(bk_net_mgmt_if_t iface,
                      const char *host,
                      uint16_t port,
                      uint32_t timeout_ms,
                      void *ctx);
    bk_err_t (*probe_ping)(bk_net_mgmt_if_t iface,
                           const char *host,
                           uint8_t count,
                           uint32_t timeout_ms,
                           volatile bool *cancel_flag,
                           uint32_t *out_avg_rtt_ms,
                           uint8_t *out_loss_pct,
                           void *ctx);
    int (*get_rssi)(bk_net_mgmt_if_t iface, void *ctx);
    bk_err_t (*set_default_netif)(bk_net_mgmt_if_t iface, void *ctx);
    bk_err_t (*apply_dns)(bk_net_mgmt_if_t iface,
                          const char *primary_dns,
                          const char *secondary_dns,
                          void *ctx);
    uint64_t (*now_ms)(void *ctx);
    void *ctx;
} bk_net_mgmt_ops_t;

typedef struct {
    bk_event_loop_handle_t event_loop;      /* Optional bk_core_event loop */
    bk_net_mgmt_switch_cb_t switch_cb;      /* Optional default-if switch callback */
    void *switch_ctx;
    bk_net_mgmt_quality_cb_t quality_cb;    /* Optional periodic quality callback */
    void *quality_ctx;
    const bk_net_mgmt_ops_t *ops;           /* NULL -> Armino default backend */

    const char *probe_host;                 /* NULL -> "223.5.5.5" */
    uint16_t probe_port;                    /* 0    -> 80 */
    const char *probe_backup_host;          /* NULL -> "114.114.114.114" */
    uint16_t probe_backup_port;             /* 0    -> 53 */
    const char *ping_host;                  /* NULL -> probe_host */
    uint8_t ping_count;                     /* 0    -> 4 */
    uint32_t probe_timeout_ms;              /* 0    -> 1000 ms */

    bool enable_captive_portal_check;       /* Default false (avoids 1s wait per check) */
    const char *captive_test_ip;            /* NULL -> "192.0.2.1" */

    const char *dns_primary;                /* NULL -> "223.5.5.5"; "" -> keep interface DHCP DNS */
    const char *dns_secondary;              /* NULL -> "114.114.114.114"; "" -> skip secondary */

    uint32_t check_interval_ms;             /* 0 -> 10000 ms */
    uint32_t probe_cooldown_ms;             /* 0 -> 3000 ms */
    uint32_t min_switch_interval_ms;        /* 0 -> 5000 ms */
    int poor_score_threshold;               /* 0 -> 80 (out of 200) */
    uint8_t poor_consecutive_limit;         /* 0 -> 2 consecutive poor checks */

    bool wifi_priority;                     /* true: prefer Wi-Fi over 4G & auto failback */
    uint32_t wifi_probe_interval_ms;        /* 0 -> 20000 ms (when Wi-Fi connected) */
    uint32_t wifi_fallback_probe_ms;        /* 0 -> 180000 ms (when Wi-Fi disconnected) */

    bool start_worker;                      /* true: spawn background monitor thread */
    size_t worker_stack_size;               /* 0 -> 6144 bytes */
    bool auto_subscribe_wifi_events;        /* Armino only: auto-hook Wi-Fi/netif events */
} bk_net_mgmt_config_t;

typedef struct bk_net_mgmt *bk_net_mgmt_handle_t;

/**
 * @brief Populate `cfg` with sensible production defaults.
 */
void bk_net_mgmt_config_default(bk_net_mgmt_config_t *cfg);

/* Pure deterministic scoring helpers (no I/O, Host unit-tested). */
int bk_net_mgmt_calc_score(bk_net_mgmt_if_t iface,
                           int rssi_dbm,
                           uint32_t avg_rtt_ms,
                           uint8_t loss_pct,
                           bool tcp_ok);
bk_net_mgmt_grade_t bk_net_mgmt_score_to_grade(int score);
const char *bk_net_mgmt_grade_name(bk_net_mgmt_grade_t grade);
const char *bk_net_mgmt_if_name(bk_net_mgmt_if_t iface);

/* Lifecycle */
bk_err_t bk_net_mgmt_create(const bk_net_mgmt_config_t *cfg,
                            bk_net_mgmt_handle_t *out_mgr);
void bk_net_mgmt_destroy(bk_net_mgmt_handle_t mgr);

/* Runtime callbacks & events */
bk_err_t bk_net_mgmt_set_switch_cb(bk_net_mgmt_handle_t mgr,
                                   bk_net_mgmt_switch_cb_t cb,
                                   void *user_ctx);
bk_err_t bk_net_mgmt_notify_link(bk_net_mgmt_handle_t mgr,
                                 bk_net_mgmt_if_t iface,
                                 bk_net_mgmt_link_event_t evt);

/**
 * @brief Run one synchronous evaluation / event-drain step.
 *
 * Useful both internally by the background worker and directly by deterministic
 * Host unit tests when `start_worker == false`.
 */
bk_err_t bk_net_mgmt_step(bk_net_mgmt_handle_t mgr);

/* Non-blocking status queries */
bk_net_mgmt_if_t bk_net_mgmt_get_active_if(bk_net_mgmt_handle_t mgr);
bool bk_net_mgmt_is_ready(bk_net_mgmt_handle_t mgr);
bk_err_t bk_net_mgmt_get_status(bk_net_mgmt_handle_t mgr,
                                bk_net_mgmt_status_t *out_status);

/*
 * Armino lwIP netif registration helpers (safe no-ops returning BK_ERR_NOT_SUPPORTED
 * on Host builds). Pass `struct netif *` as `lwip_netif` (e.g. net_get_sta_handle(),
 * &g_cdc_ecm_netif, or bk_uart_nic_netif_get_lwip_netif(nic)).
 */
bk_err_t bk_net_mgmt_armino_register_netif(bk_net_mgmt_if_t iface, void *lwip_netif);
bk_err_t bk_net_mgmt_armino_unregister_netif(bk_net_mgmt_if_t iface);
const bk_net_mgmt_ops_t *bk_net_mgmt_armino_get_ops(void);

#ifdef __cplusplus
}
#endif

#endif /* BK_OPEN_FRAMEWORK_BK_NET_MGMT_H */
