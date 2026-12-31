/* SPDX-License-Identifier: Apache-2.0 */
/*
 * bk_idk provisioning port: ble_boarding (GATT + notify transport) + bk_wifi
 * station + EasyFlash credential storage.
 *
 * This file owns everything the core does not: the advertisement payload, the
 * 5-byte provisioning notify frame, station connect/reconnect, disconnect
 * classification, credential persistence and the CLI diagnostics.
 */
#include "prov_port.h"

#include <stdio.h>
#include <string.h>

#include <components/event.h>
#include <components/log.h>
#include <components/netif_types.h>
#include <modules/wifi.h>
#include <modules/wifi_types.h>

#include "bk_ef.h"
#include "ble_boarding.h"
#include "components/bluetooth/bk_dm_bluetooth.h"

#if !((defined(CONFIG_AT) && CONFIG_AT) || (defined(CONFIG_AT_CMD) && CONFIG_AT_CMD))
#error "prov_port_boarding.c requires CONFIG_AT=y or CONFIG_AT_CMD=y for ble_boarding"
#endif

#if !(defined(CONFIG_BLE) && CONFIG_BLE) || !(defined(CONFIG_BTDM_5_2) && CONFIG_BTDM_5_2)
#error "prov_port_boarding.c requires CONFIG_BLE=y and CONFIG_BTDM_5_2=y for ble_boarding"
#endif

#define TAG "ex_ble_prov"
#define LOGI(...) BK_LOGI(TAG, ##__VA_ARGS__)
#define LOGE(...) BK_LOGE(TAG, ##__VA_ARGS__)

#define PROV_EF_KEY "wifi_prov_cred"

static ble_boarding_info_t s_info;
static prov_event_cb_t s_on_event = NULL;
static void *s_event_ctx = NULL;

static prov_cred_t s_cred; /* credential used by the current connection attempt */
static bool s_cred_saved;  /* s_cred is already stored in EasyFlash */
static bool s_inited = false;
static bool s_adv_started = false;
static bool s_sta_started = false;
static bool s_stopping = false; /* set while our own bk_wifi_sta_stop() is running */

static uint32_t s_got_ip_count = 0;
static uint32_t s_save_attempts = 0;
static int s_last_ef_err = -999;
static char s_last_ip[PROV_IPV4_STR_MAX] = "0.0.0.0";

static void emit_event(const prov_event_t *evt)
{
    if (s_on_event != NULL) {
        s_on_event(evt, s_event_ctx);
    }
}

/* ---- EasyFlash credential storage -------------------------------------- */

static bool load_cred_from_ef(prov_cred_t *out)
{
    if (out == NULL) {
        return false;
    }
    memset(out, 0, sizeof(*out));
    int got = bk_get_env_enhance(PROV_EF_KEY, out, (int)sizeof(*out));
    if (got != (int)sizeof(*out)) {
        LOGI("EasyFlash no saved cred (got=%d expected=%u)\r\n", got, (unsigned)sizeof(*out));
        memset(out, 0, sizeof(*out));
        return false;
    }
    out->ssid[BK_NET_MAX_SSID_LEN] = '\0';
    out->psk[BK_NET_MAX_PSK_LEN] = '\0';
    return (out->ssid[0] != '\0');
}

static bool save_cred_to_ef(const prov_cred_t *cred)
{
    if (cred == NULL || cred->ssid[0] == '\0') {
        return false;
    }
    s_save_attempts++;
    EfErrCode err = bk_set_env_enhance(PROV_EF_KEY, cred, (int)sizeof(*cred));
    s_last_ef_err = (int)err;
    if (err != EF_NO_ERR) {
        LOGE("EasyFlash save failed err=%d\r\n", (int)err);
        return false;
    }
    LOGI("EasyFlash saved credential ssid=%s bytes=%u\r\n",
         cred->ssid, (unsigned)sizeof(*cred));
    return true;
}

static void clear_cred_in_ef(void)
{
    EfErrCode err = ef_del_env(PROV_EF_KEY);
    s_last_ef_err = (int)err;
    if (err != EF_NO_ERR) {
        LOGE("EasyFlash delete failed err=%d\r\n", (int)err);
    }
}

/* Persist only when the connected credential is new (not restored from EF). */
static void persist_cred_if_needed(void)
{
    if (s_cred.ssid[0] == '\0' || s_cred_saved) {
        return;
    }
    if (save_cred_to_ef(&s_cred)) {
        s_cred_saved = true;
    }
}

/* ---- Provisioning notify frame ----------------------------------------- */
/*
 * Protocol shared with the phone app and the AVDK component:
 *   [op_lo, op_hi, status, len_lo, len_hi, payload...]
 * Success: op=BOARDING_OP_STATION_START, status=0, payload=IPv4 string.
 * Failure: op=BOARDING_OP_STATION_START, status=1, no payload.
 */
static void send_result(bool ok, const char *ip)
{
    const uint16_t op = (uint16_t)BOARDING_OP_STATION_START;
    uint8_t frame[5U + PROV_IPV4_STR_MAX];
    uint16_t plen = 0;

    if (ok && ip != NULL) {
        size_t n = strlen(ip);
        if (n > (size_t)(PROV_IPV4_STR_MAX - 1U)) {
            n = (size_t)(PROV_IPV4_STR_MAX - 1U);
        }
        plen = (uint16_t)n;
    }
    frame[0] = (uint8_t)(op & 0xFFU);
    frame[1] = (uint8_t)(op >> 8);
    frame[2] = ok ? 0U : 1U;
    frame[3] = (uint8_t)(plen & 0xFFU);
    frame[4] = (uint8_t)(plen >> 8);
    if (plen > 0U) {
        memcpy(&frame[5], ip, plen);
    }
    if (ble_boarding_notify(frame, (uint16_t)(5U + plen)) != BK_OK) {
        LOGE("BLE result notify failed (peer not connected?)\r\n");
    }
}

/* ---- Advertisement ------------------------------------------------------ */

static void start_ble_boarding_adv(void)
{
    if (!s_inited) {
        LOGE("ble_boarding not initialized\r\n");
        return;
    }
    if (s_adv_started) {
        LOGI("ble_boarding advertising already started\r\n");
        return;
    }

    uint8_t mac[6] = {0};
    (void)bk_bluetooth_get_address(mac);
    if ((mac[0] | mac[1] | mac[2]) == 0U) {
        /* Fall back to the Wi-Fi MAC if the BLE address is unavailable. */
        (void)bk_wifi_sta_get_mac(mac);
    }
    char name[10];
    int name_len = snprintf(name, sizeof(name), "bk_%02X%02X%02X", mac[0], mac[1], mac[2]);
    if (name_len < 0) {
        name_len = 0;
    } else if (name_len > (int)(sizeof(name) - 1U)) {
        name_len = (int)(sizeof(name) - 1U);
    }

    uint8_t adv[31];
    uint16_t idx = 0;
    /* Flags: LE General Discoverable, BR/EDR Not Supported */
    adv[idx++] = 2;
    adv[idx++] = 0x01;
    adv[idx++] = 0x06;
    /* Complete Local Name */
    adv[idx++] = (uint8_t)(name_len + 1);
    adv[idx++] = 0x09;
    memcpy(&adv[idx], name, (size_t)name_len);
    idx = (uint16_t)(idx + name_len);
    /* 16-bit Service Data: 0xFE01 */
    adv[idx++] = 3;
    adv[idx++] = 0x16;
    adv[idx++] = 0x01;
    adv[idx++] = 0xFE;
    /* Manufacturer Specific Data: Beken 0x05F0 */
    adv[idx++] = 3;
    adv[idx++] = 0xFF;
    adv[idx++] = 0xF0;
    adv[idx++] = 0x05;

    int ret = ble_boarding_adv_start(adv, idx);
    if (ret == BK_OK) {
        s_adv_started = true;
        LOGI("ble_boarding adv started name=%s\r\n", name);
    } else {
        LOGE("ble_boarding_adv_start failed ret=%d\r\n", ret);
    }
}

/* ---- Station connection ------------------------------------------------ */

static bk_err_t connect_sta_with_cred(const prov_cred_t *cred)
{
    if (cred == NULL || cred->ssid[0] == '\0') {
        return BK_ERR_INVALID_ARG;
    }
    wifi_sta_config_t sta_cfg;
    memset(&sta_cfg, 0, sizeof(sta_cfg));
    strncpy(sta_cfg.ssid, cred->ssid, sizeof(sta_cfg.ssid) - 1U);
    strncpy(sta_cfg.password, cred->psk, sizeof(sta_cfg.password) - 1U);
    sta_cfg.security = WIFI_SECURITY_AUTO;
    /* Bounded retries; bk_net owns the long-term backoff policy. */
    sta_cfg.auto_reconnect_count = 5;
    sta_cfg.auto_reconnect_timeout = 0;
    sta_cfg.disable_auto_reconnect_after_disconnect = true;

    /* Re-configuring while the old STA instance is still up would let the SDK
     * emit a disconnect for the previous network; stop it explicitly first and
     * mark it as self-initiated (s_stopping) so the port ignores that event. */
    if (s_sta_started) {
        s_stopping = true;
        (void)bk_wifi_sta_stop();
        s_stopping = false;
        s_sta_started = false;
    }

    bk_err_t ret = bk_wifi_sta_set_config(&sta_cfg);
    if (ret != BK_OK) {
        LOGE("bk_wifi_sta_set_config failed ret=%d\r\n", ret);
        return ret;
    }
    ret = bk_wifi_sta_start();
    if (ret != BK_OK) {
        LOGE("bk_wifi_sta_start failed ret=%d\r\n", ret);
        return ret;
    }
    s_sta_started = true;
    LOGI("STA connecting ssid=%s\r\n", cred->ssid);
    return BK_OK;
}

/* ---- BLE boarding opcodes ---------------------------------------------- */

static void on_ble_boarding_op(uint16_t opcode, uint16_t length, uint8_t *data)
{
    (void)length;
    (void)data;
    LOGI("ble_boarding op=0x%04X\r\n", opcode);

    if (opcode == BOARDING_OP_STATION_START) {
        if (s_info.ssid_value == NULL ||
            s_info.ssid_length == 0U ||
            s_info.ssid_length > BK_NET_MAX_SSID_LEN) {
            LOGE("invalid SSID length=%u\r\n", (unsigned)s_info.ssid_length);
            send_result(false, NULL);
            return;
        }
        if (s_info.password_length != 0U &&
            (s_info.password_length < 8U ||
             s_info.password_length > BK_NET_MAX_PSK_LEN)) {
            LOGE("invalid password length=%u\r\n", (unsigned)s_info.password_length);
            send_result(false, NULL);
            return;
        }

        prov_event_t evt;
        memset(&evt, 0, sizeof(evt));
        evt.type = PROV_EVT_CREDENTIAL;
        memcpy(evt.u.cred.ssid, s_info.ssid_value, s_info.ssid_length);
        evt.u.cred.ssid[s_info.ssid_length] = '\0';
        if (s_info.password_value != NULL && s_info.password_length > 0U) {
            memcpy(evt.u.cred.psk, s_info.password_value, s_info.password_length);
            evt.u.cred.psk[s_info.password_length] = '\0';
        }
        emit_event(&evt);
    } else if (opcode == BOARDING_OP_BLE_DISABLE) {
        LOGI("BLE disable requested (keeping coexistence stack active)\r\n");
        send_result(true, NULL);
    }
}

/* ---- Wi-Fi / netif events ---------------------------------------------- */

static bool is_auth_failure_reason(int reason)
{
    switch (reason) {
    case WIFI_REASON_WRONG_PASSWORD:
    case WIFI_REASON_SECURITY_LEVEL_NOT_MATCH:
    case WIFI_REASON_4WAY_HANDSHAKE_TIMEOUT:
    case WIFI_REASON_MICHAEL_MIC_FAILURE:
    case WIFI_REASON_IEEE_802_1X_AUTH_FAILED:
        return true;
    default:
        return false;
    }
}

static void emit_link_down(prov_down_reason_t reason)
{
    prov_event_t evt;
    memset(&evt, 0, sizeof(evt));
    evt.type = PROV_EVT_LINK_DOWN;
    evt.u.link_down.reason = reason;
    emit_event(&evt);
}

static bk_err_t on_wifi_event(void *arg, event_module_t event_module, int event_id, void *event_data)
{
    (void)arg;
    (void)event_module;
    if (event_id == EVENT_WIFI_STA_CONNECTED) {
        LOGI("Wi-Fi STA connected\r\n");
    } else if (event_id == EVENT_WIFI_STA_DISCONNECTED) {
        const wifi_event_sta_disconnected_t *disc = (const wifi_event_sta_disconnected_t *)event_data;
        int reason = disc ? disc->disconnect_reason : 0;
        bool local = disc ? disc->local_generated : false;
        LOGI("Wi-Fi STA disconnected reason=%d local=%d\r\n", reason, (int)local);
        if (s_stopping || reason == WIFI_REASON_DISCONNECT_BY_APP) {
            LOGI("local disconnect ignored\r\n");
            return BK_OK;
        }
        /*
         * The SDK runs a bounded auto-reconnect internally (auto_reconnect_count=5)
         * and, when it gives up on a wrong password, reports the final disconnect with
         * reason=WIFI_REASON_WRONG_PASSWORD(258) but local_generated=true
         * ("skip auto-reconnect status update for wrong password"). Classify auth
         * failures before the local flag, otherwise the failure is never surfaced to
         * the phone and bk_net stays in CONNECTING forever.
         */
        if (is_auth_failure_reason(reason)) {
            LOGI("auth failure reason=%d, reporting to core\r\n", reason);
            emit_link_down(PROV_DOWN_AUTH);
            return BK_OK;
        }
        /*
         * Do not drop non-auth disconnects just because local_generated is set:
         * when the AP powers off the SDK reports reason=1 (unspecified) with
         * local_generated=true as well. Only s_stopping (erase / re-configure) and
         * DISCONNECT_BY_APP are self-initiated; everything else is a real link loss
         * that must reach bk_net so its backoff/retry path can run.
         */
        if (local) {
            LOGI("local_generated reason=%d treated as link loss\r\n", reason);
        }
        emit_link_down(PROV_DOWN_LOST);
    }
    return BK_OK;
}

static bk_err_t on_netif_event(void *arg, event_module_t event_module, int event_id, void *event_data)
{
    (void)arg;
    (void)event_module;
    if (event_id == EVENT_NETIF_GOT_IP4) {
        const netif_event_got_ip4_t *ip_evt = (const netif_event_got_ip4_t *)event_data;
        const char *ip_str = (ip_evt != NULL) ? ip_evt->ip : "";
        prov_event_t evt;

        s_got_ip_count++;
        strncpy(s_last_ip, ip_str, sizeof(s_last_ip) - 1U);
        s_last_ip[sizeof(s_last_ip) - 1U] = '\0';
        LOGI("Wi-Fi STA got ip=%s\r\n", ip_str);

        memset(&evt, 0, sizeof(evt));
        evt.type = PROV_EVT_LINK_UP;
        strncpy(evt.u.link_up.ip, ip_str, sizeof(evt.u.link_up.ip) - 1U);
        emit_event(&evt);
    } else if (event_id == EVENT_NETIF_DHCP_TIMEOUT) {
        LOGE("Wi-Fi STA DHCP timeout\r\n");
        send_result(false, NULL);
        emit_link_down(PROV_DOWN_LOST);
    }
    return BK_OK;
}

/* ---- Port operations ---------------------------------------------------- */

static bk_err_t boarding_init(prov_event_cb_t on_event, void *ctx)
{
    s_on_event = on_event;
    s_event_ctx = ctx;

    bk_err_t ret = bk_event_register_cb(EVENT_MOD_WIFI, EVENT_WIFI_STA_CONNECTED, on_wifi_event, NULL);
    if (ret == BK_OK) {
        ret = bk_event_register_cb(EVENT_MOD_WIFI, EVENT_WIFI_STA_DISCONNECTED, on_wifi_event, NULL);
    }
    if (ret == BK_OK) {
        ret = bk_event_register_cb(EVENT_MOD_NETIF, EVENT_NETIF_GOT_IP4, on_netif_event, NULL);
    }
    if (ret == BK_OK) {
        ret = bk_event_register_cb(EVENT_MOD_NETIF, EVENT_NETIF_DHCP_TIMEOUT, on_netif_event, NULL);
    }
    if (ret != BK_OK) {
        LOGE("event callback registration failed ret=%d\r\n", ret);
        return ret;
    }

    memset(&s_info, 0, sizeof(s_info));
    s_info.cb = on_ble_boarding_op;
    if (ble_boarding_init(&s_info) != BK_OK) {
        LOGE("ble_boarding_init failed\r\n");
        return BK_FAIL;
    }
    s_inited = true;
    return BK_OK;
}

static bk_err_t boarding_start(void)
{
    if (!s_inited) {
        LOGE("ble_boarding not initialized\r\n");
        return BK_ERR_INVALID_STATE;
    }
    start_ble_boarding_adv();
    if (!s_adv_started) {
        return BK_FAIL;
    }
    prov_event_t evt;
    memset(&evt, 0, sizeof(evt));
    evt.type = PROV_EVT_SESSION_STARTED;
    emit_event(&evt);
    return BK_OK;
}

static bk_err_t boarding_resume(void)
{
    prov_cred_t cred;
    if (load_cred_from_ef(&cred)) {
        prov_event_t evt;
        s_cred = cred;
        s_cred_saved = true;
        LOGI("loaded saved credential ssid=%s, auto-reconnecting\r\n", cred.ssid);
        memset(&evt, 0, sizeof(evt));
        evt.type = PROV_EVT_CREDENTIAL;
        evt.u.cred = cred;
        emit_event(&evt);
        return BK_OK;
    }
    return boarding_start();
}

static bk_err_t boarding_apply_credential(const prov_cred_t *cred)
{
    if (cred == NULL || cred->ssid[0] == '\0') {
        return BK_ERR_INVALID_ARG;
    }
    if (memcmp(&s_cred, cred, sizeof(*cred)) != 0) {
        s_cred = *cred;
        s_cred_saved = false;
    }
    return connect_sta_with_cred(cred);
}

static bk_err_t boarding_report(bool ok, const char *ip)
{
    send_result(ok, ip);
    if (ok) {
        /* Persist only after a successful bind; report() runs in the core task. */
        persist_cred_if_needed();
    }
    return BK_OK;
}

static bk_err_t boarding_erase(void)
{
    clear_cred_in_ef();
    memset(&s_cred, 0, sizeof(s_cred));
    s_cred_saved = false;
    if (s_sta_started) {
        s_stopping = true;
        (void)bk_wifi_sta_stop();
        s_stopping = false;
        s_sta_started = false;
    }
    /* The controller stops advertising on link-up; allow re-arming after erase. */
    s_adv_started = false;
    return BK_OK;
}

static int boarding_describe(char *buf, size_t len)
{
    wifi_link_status_t st;
    prov_cred_t ef_probe;
    int ef_got;

    memset(&st, 0, sizeof(st));
    (void)bk_wifi_sta_get_link_status(&st);
    memset(&ef_probe, 0, sizeof(ef_probe));
    ef_got = bk_get_env_enhance(PROV_EF_KEY, &ef_probe, (int)sizeof(ef_probe));
    if (buf == NULL || len == 0U) {
        return 0;
    }
    return snprintf(buf, len,
                    "board: saved_cred=%d link_state=%d adv=%d ip=%s got_ip=%u save_try=%u ef_err=%d ef_got=%d",
                    (int)s_cred_saved, (int)st.state, (int)s_adv_started, s_last_ip,
                    (unsigned)s_got_ip_count, (unsigned)s_save_attempts, s_last_ef_err, ef_got);
}

const prov_port_t g_prov_port = {
    .name = "bk_idk-ble_boarding",
    .init = boarding_init,
    .resume = boarding_resume,
    .start = boarding_start,
    .apply_credential = boarding_apply_credential,
    .report = boarding_report,
    .erase = boarding_erase,
    .describe = boarding_describe,
};
