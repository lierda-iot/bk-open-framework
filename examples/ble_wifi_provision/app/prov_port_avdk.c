/* SPDX-License-Identifier: Apache-2.0 */
/*
 * AVDK provisioning port: the SDK's bk_network_provisioning component hosts
 * the BLE session, the station connection and credential persistence. This
 * port only translates its status callbacks into normalized core events.
 */
#include "prov_port.h"

#include <stdio.h>
#include <string.h>

#include <components/system.h>
#include <os/os.h>
#include <components/log.h>
#include <components/event.h>
#include <components/netif.h>
#include <modules/wifi.h>
#include "bk_private/bk_init.h"
#include "bk_network_provisioning.h"

#if !(defined(CONFIG_BK_NETWORK_PROVISIONING) && CONFIG_BK_NETWORK_PROVISIONING)
#error "prov_port_avdk.c requires CONFIG_BK_NETWORK_PROVISIONING=y"
#endif

#if defined(CONFIG_BK_NETWORK_PROVISIONING_BLE_EXAMPLE) && CONFIG_BK_NETWORK_PROVISIONING_BLE_EXAMPLE
/* BOARDING_OP_STATION_START from ble_boarding.h (not on this target's include path) */
#define AVDK_MSG_STATION_START 1U
extern void demo_network_provisioning_status_cb(bk_network_provisioning_status_t status, void *user_data);
extern void ble_msg_handle_demo_cb(ble_prov_msg_t *msg);
extern int cli_network_provisioning_init(void);
#endif

#define TAG "ex_ble_prov"
#define LOGI(...) BK_LOGI(TAG, ##__VA_ARGS__)
#define LOGE(...) BK_LOGE(TAG, ##__VA_ARGS__)

static prov_event_cb_t s_on_event = NULL;
static void *s_event_ctx = NULL;

/* True between the first RUNNING of a provisioning session and the link
 * coming up / an auto-reconnect session starting. Auth-class disconnects are
 * only classified as PROV_DOWN_AUTH while a provisioning session is active. */
static volatile bool s_prov_session = false;

/* Set by the Wi-Fi disconnect listener when it already emitted
 * PROV_DOWN_AUTH for the current event; on_prov_status(FAILED) then skips
 * emitting a duplicate PROV_DOWN_LOST for the same disconnect. */
static bool s_auth_down_pending = false;

/* A credential accepted after an auth failure is reported by the SDK as
 * RECONNECT_SUCCEED, and the demo status callback only notifies the peer on
 * SUCCEED. In that case the port sends the success frame itself (see
 * avdk_report()). */
static bool s_notify_success = false;

static void emit_event(const prov_event_t *evt)
{
    if (s_on_event != NULL) {
        s_on_event(evt, s_event_ctx);
    }
}

static bool is_auth_reason(int reason)
{
    switch (reason) {
    case WIFI_REASON_WRONG_PASSWORD:
    case WIFI_REASON_4WAY_HANDSHAKE_TIMEOUT:
    case WIFI_REASON_MICHAEL_MIC_FAILURE:
    case WIFI_REASON_IEEE_802_1X_AUTH_FAILED:
        return true;
    default:
        return false;
    }
}

/*
 * Registered with EVENT_ID_ALL so it runs before the SDK component's own
 * Wi-Fi handler (registered later during bk_network_provisioning_init()).
 * The SDK only reports an undifferentiated FAILED status, so the raw
 * disconnect reason is classified here, before the SDK's handler calls
 * on_prov_status(FAILED).
 */
static bk_err_t on_wifi_event(void *arg, event_module_t event_module, int event_id, void *event_data)
{
    (void)arg;
    (void)event_module;

    if (event_id != EVENT_WIFI_STA_DISCONNECTED || event_data == NULL) {
        return BK_OK;
    }

    const wifi_event_sta_disconnected_t *disc = (const wifi_event_sta_disconnected_t *)event_data;
    s_auth_down_pending = false;
    if (!s_prov_session || !is_auth_reason(disc->disconnect_reason)) {
        return BK_OK;
    }

    s_auth_down_pending = true;
    LOGI("auth failure reason=%d, reporting to core\r\n", disc->disconnect_reason);

    prov_event_t evt;
    memset(&evt, 0, sizeof(evt));
    evt.type = PROV_EVT_LINK_DOWN;
    evt.u.link_down.reason = PROV_DOWN_AUTH;
    emit_event(&evt);
    return BK_OK;
}

static void on_prov_status(bk_network_provisioning_status_t status, void *user_data)
{
#if defined(CONFIG_BK_NETWORK_PROVISIONING_BLE_EXAMPLE) && CONFIG_BK_NETWORK_PROVISIONING_BLE_EXAMPLE
    demo_network_provisioning_status_cb(status, user_data);
#else
    (void)user_data;
#endif
    LOGI("bk_network_provisioning status=%d\r\n", (int)status);

    prov_event_t evt;
    memset(&evt, 0, sizeof(evt));
    bool from_ble_session = s_prov_session;

    switch (status) {
    case BK_NETWORK_PROVISIONING_STATUS_RUNNING:
        s_prov_session = true;
        evt.type = PROV_EVT_SESSION_STARTED;
        emit_event(&evt);
        break;

    case BK_NETWORK_PROVISIONING_STATUS_SUCCEED:
    case BK_NETWORK_PROVISIONING_STATUS_RECONNECT_SUCCEED: {
        /* user_data carries the netif_if that bound IPv4. */
        netif_if_t netif_idx = (netif_if_t)(uintptr_t)user_data;
        netif_ip4_config_t ip4;
        /* The demo callback notified the peer on SUCCEED only; an accepted
         * credential after an auth failure surfaces as RECONNECT_SUCCEED. */
        s_notify_success = (status == BK_NETWORK_PROVISIONING_STATUS_RECONNECT_SUCCEED) &&
                           from_ble_session;
        s_prov_session = false;
        memset(&ip4, 0, sizeof(ip4));
        evt.type = PROV_EVT_LINK_UP;
        if (bk_netif_get_ip4_config(netif_idx, &ip4) == BK_OK && ip4.ip[0] != '\0') {
            strncpy(evt.u.link_up.ip, ip4.ip, sizeof(evt.u.link_up.ip) - 1U);
        } else {
            LOGE("netif %d ip query failed\r\n", (int)netif_idx);
        }
        emit_event(&evt);
        break;
    }

    case BK_NETWORK_PROVISIONING_STATUS_FAILED:
    case BK_NETWORK_PROVISIONING_STATUS_RECONNECT_FAILED:
        /* Keep the session flag: after a rejected credential the peer may
         * submit a new one without an explicit re-provisioning start. */
        if (s_auth_down_pending) {
            s_auth_down_pending = false;
            break; /* already reported as PROV_DOWN_AUTH by on_wifi_event() */
        }
        if (status == BK_NETWORK_PROVISIONING_STATUS_RECONNECT_FAILED) {
            s_prov_session = false;
        }
        evt.type = PROV_EVT_LINK_DOWN;
        evt.u.link_down.reason = PROV_DOWN_LOST;
        emit_event(&evt);
        break;

    case BK_NETWORK_PROVISIONING_STATUS_RECONNECTING:
        /* Boot/auto reconnect: transient failures (e.g. 4-way timeout) must
         * stay PROV_DOWN_LOST and be retried by the SDK, not classify as auth. */
        s_prov_session = false;
        break;

    case BK_NETWORK_PROVISIONING_STATUS_IDLE:
    default:
        break;
    }
}

static bk_err_t avdk_report(bool ok, const char *ip_or_null)
{
    if (ok) {
#if defined(CONFIG_BK_BLE_PROVISIONING) && CONFIG_BK_BLE_PROVISIONING
        if (s_notify_success && ip_or_null != NULL) {
            /* Same success frame the SDK demo sends on SUCCEED: opcode
             * 0x0001 (BOARDING_OP_STATION_START), status=0 (BK_OK), IPv4
             * string payload. */
            bk_ble_provisioning_event_notify_with_data(0x0001, 0, (char *)ip_or_null,
                                                       (uint16_t)strlen(ip_or_null));
            LOGI("success frame sent to peer ip=%s\r\n", ip_or_null);
        }
#endif
        s_notify_success = false;
        return BK_OK;
    }
#if defined(CONFIG_BK_BLE_PROVISIONING) && CONFIG_BK_BLE_PROVISIONING
    /* Same 5-byte failure frame the bk_idk backend sends: opcode 0x0001
     * (BOARDING_OP_STATION_START), status=1 (failure), no payload. The SDK
     * demo component ignores FAILED status and sends nothing itself. */
    bk_ble_provisioning_event_notify(0x0001, 1);
    LOGI("failure frame sent to peer\r\n");
#endif
    return BK_OK;
}

static bk_err_t avdk_on_auth_failure(void)
{
    /* The SDK's Wi-Fi event handler calls bk_wifi_sta_connect() on every
     * disconnect, retrying a rejected credential forever. Stopping the STA
     * cancels that loop while keeping the BLE link up so the phone can write
     * another credential; the patched ble_boarding re-arms advertising once
     * the phone drops the link. */
    LOGI("auth failure: stopping STA retry\r\n");
    bk_err_t rc = bk_wifi_sta_stop();
    if (rc != BK_OK) {
        LOGE("bk_wifi_sta_stop failed rc=%d\r\n", rc);
    }
    return rc;
}

#if defined(CONFIG_BK_NETWORK_PROVISIONING_BLE_EXAMPLE) && CONFIG_BK_NETWORK_PROVISIONING_BLE_EXAMPLE
/*
 * A credential submitted while the station is already online does not raise
 * RUNNING again: the SDK stops the station and reconnects directly. Mark a
 * provisioning session here so a rejected credential is still classified as
 * PROV_DOWN_AUTH by on_wifi_event().
 */
static void avdk_msg_handle(ble_prov_msg_t *msg)
{
    if (msg != NULL && msg->event == AVDK_MSG_STATION_START) {
        s_auth_down_pending = false;
        s_prov_session = true;
    }
    ble_msg_handle_demo_cb(msg);
}
#endif

static bk_err_t avdk_init(prov_event_cb_t on_event, void *ctx)
{
    s_on_event = on_event;
    s_event_ctx = ctx;

    bk_err_t err = bk_register_network_provisioning_status_cb(on_prov_status);
    if (err != BK_OK) {
        LOGE("register provisioning status cb failed ret=%d\r\n", err);
        return err;
    }

    /* Must be registered before bk_network_provisioning_init() so it sees
     * disconnect events ahead of the SDK component's own handler. */
    err = bk_event_register_cb(EVENT_MOD_WIFI, EVENT_ID_ALL, on_wifi_event, NULL);
    if (err != BK_OK) {
        LOGE("register wifi event cb failed ret=%d\r\n", err);
        return err;
    }

#if defined(CONFIG_BK_NETWORK_PROVISIONING_BLE_EXAMPLE) && CONFIG_BK_NETWORK_PROVISIONING_BLE_EXAMPLE
    bk_ble_provisioning_set_msg_handle_cb(avdk_msg_handle);
    (void)cli_network_provisioning_init();
#endif

    err = bk_network_provisioning_init(BK_NETWORK_PROVISIONING_TYPE_BLE);
    if (err != BK_OK) {
        LOGE("bk_network_provisioning_init failed ret=%d\r\n", err);
        return err;
    }
    return BK_OK;
}

static bk_err_t avdk_resume(void)
{
    /* bk_network_provisioning_init() already restored the saved network or
     * entered provisioning, reporting through on_prov_status(). */
    return BK_OK;
}

static bk_err_t avdk_start(void)
{
    return bk_network_provisioning_start(BK_NETWORK_PROVISIONING_TYPE_BLE);
}

static bk_err_t avdk_erase(void)
{
    s_prov_session = false;
    s_auth_down_pending = false;
    s_notify_success = false;
    erase_network_auto_reconnect_info();
    return BK_OK;
}

static int avdk_describe(char *buf, size_t len)
{
    if (buf == NULL || len == 0U) {
        return 0;
    }
    return snprintf(buf, len, "board: prov_type=%d", (int)bk_network_provisioning_get_type());
}

const prov_port_t g_prov_port = {
    .name = "avdk-bk_network_provisioning",
    .init = avdk_init,
    .resume = avdk_resume,
    .start = avdk_start,
    .apply_credential = NULL, /* SDK never emits PROV_EVT_CREDENTIAL */
    .report = avdk_report,    /* failure frame; success is sent by the SDK demo */
    .on_auth_failure = avdk_on_auth_failure,
    .erase = avdk_erase,
    .describe = avdk_describe,
};
