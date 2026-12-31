/* SPDX-License-Identifier: Apache-2.0 */
#include "bt_kbd_host.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <components/log.h>
#include <os/os.h>
#include "easyflash.h"

#include "components/bluetooth/bk_dm_bluetooth.h"
#include "components/bluetooth/bk_dm_gap_bt.h"
#include "components/bluetooth/bk_dm_l2cap.h"
#include "components/bluetooth/bk_dm_gap_ble.h"

#define TAG "km_bt"
#define LOGI(...) BK_LOGI(TAG, ##__VA_ARGS__)
#define LOGW(...) BK_LOGW(TAG, ##__VA_ARGS__)
#define LOGE(...) BK_LOGE(TAG, ##__VA_ARGS__)

#define BT_KBD_EF_BOND_KEY      "km_bt_bond"
#define BT_KBD_BOND_MAGIC       0x4B4D4254UL /* "KMBT" */
#define BT_KBD_BOND_VERSION     1U
#define BT_KBD_MAX_BLE_PROBE    16U
#define BT_KBD_AUTH_WINDOW_MS   60000U /* user-selected pairing window: allow ACL/L2CAP/SSP */

/* Bluetooth Classic HID Profile L2CAP PSMs (HID 1.1 Spec) */
#define BT_HID_PSM_CONTROL      0x0011U
#define BT_HID_PSM_INTERRUPT    0x0013U

/* Bluetooth HID Transaction Header (high nibble = trans type, low nibble = param) */
#define BT_HID_THDR_DATA_INPUT  0xA1U
#define BT_HID_THDR_DATA_OUTPUT 0xA2U
#define BT_HID_THDR_SET_REPORT_OUT 0x52U

typedef enum {
    L2_STATE_IDLE = 0,
    L2_STATE_ACL_CONNECTING,
    L2_STATE_INCOMING,        /* Keyboard-initiated ACL accepted; awaiting L2CAP 0x11 + 0x13 */
    L2_STATE_AUTH,
    L2_STATE_ENCRYPT,
    L2_STATE_CTRL_CONNECTING,
    L2_STATE_INTR_CONNECTING,
    L2_STATE_CONNECTED,
} l2_conn_state_t;

typedef struct {
    uint32_t magic;
    uint8_t  version;
    uint8_t  reserved[3];
    uint8_t  bda[6];
    uint8_t  link_key[16];
    char     name[BT_KBD_NAME_MAX_LEN];
    uint32_t checksum;
} bt_kbd_bond_blob_t;

typedef struct {
    uint8_t  bda[6];
    uint32_t cod;
    int8_t   rssi;
    char     name[BT_KBD_NAME_MAX_LEN];
} bt_scan_dev_t;

typedef struct {
    uint8_t bda[6];
    uint8_t addr_type;
    int8_t  rssi;
    bool    has_hid_uuid;
    bool    is_kbd_appear;
    char    name[BT_KBD_NAME_MAX_LEN];
} ble_probe_dev_t;

static bt_kbd_evt_cb_t s_evt_cb = NULL;
static volatile bool   s_inited = false;
static volatile bool   s_hidh_ready = false;
static volatile bool   s_bt_scanning = false;
static volatile bool   s_ble_scanning = false;
static volatile bool   s_ble_scan_pending = false;
static volatile uint16_t s_ble_scan_dur_10ms = 800U;
static volatile l2_conn_state_t s_conn_state = L2_STATE_IDLE;
static volatile bool   s_debug_dump = false;

static uint8_t         s_peer_bda[6] = {0};
static int             s_ctrl_fd = -1;
static int             s_intr_fd = -1;
static volatile bool   s_acl_up = false;
static volatile bool   s_incoming_acl = false;
static volatile uint32_t s_state_enter_ms = 0;
static volatile uint32_t s_acl_up_ms = 0;
static volatile uint32_t s_report_rx_count = 0;
static volatile uint16_t s_last_report_len = 0;
static volatile uint32_t s_last_report_ms = 0;

static bool            s_bonded = false;
static bt_kbd_bond_blob_t s_bond;
static uint8_t         s_auth_bda[6] = {0};
static volatile bool   s_auth_valid = false;
static volatile uint32_t s_auth_deadline_ms = 0;

static bt_scan_dev_t   s_bt_devs[BT_KBD_MAX_SCAN_DEVS];
static uint8_t         s_bt_dev_cnt = 0;

static ble_probe_dev_t s_ble_devs[BT_KBD_MAX_BLE_PROBE];
static uint8_t         s_ble_dev_cnt = 0;
static volatile uint32_t s_ble_adv_seen = 0;
static volatile uint32_t s_ble_hid_seen = 0;

static uint32_t calc_bond_checksum(const bt_kbd_bond_blob_t *b)
{
    const uint8_t *p = (const uint8_t *)b;
    size_t len = offsetof(bt_kbd_bond_blob_t, checksum);
    uint32_t h = 2166136261UL;
    for (size_t i = 0; i < len; ++i) {
        h ^= p[i];
        h *= 16777619UL;
    }
    return h;
}

static bool bda_is_zero(const uint8_t bda[6])
{
    for (int i = 0; i < 6; ++i) {
        if (bda[i] != 0U) {
            return false;
        }
    }
    return true;
}

/* Only a bonded keyboard, or one explicitly selected by the user via the scan
 * list within the pairing window, may establish an ACL / HID link and bond. */
static bool peer_is_authorized(const uint8_t bda[6])
{
    if (bda == NULL || bda_is_zero(bda)) {
        return false;
    }
    if (s_bonded && memcmp(s_bond.bda, bda, 6) == 0) {
        return true;
    }
    if (s_auth_valid && memcmp(s_auth_bda, bda, 6) == 0) {
        if ((int32_t)(s_auth_deadline_ms - (uint32_t)rtos_get_time()) > 0) {
            return true;
        }
        s_auth_valid = false;
    }
    return false;
}

static void bond_load_from_flash(void)
{
    bt_kbd_bond_blob_t tmp;
    size_t saved_len = 0;
    size_t got = ef_get_env_blob(BT_KBD_EF_BOND_KEY, &tmp, sizeof(tmp), &saved_len);
    if (got == sizeof(tmp) && saved_len == sizeof(tmp) &&
        tmp.magic == BT_KBD_BOND_MAGIC &&
        tmp.version == BT_KBD_BOND_VERSION &&
        tmp.checksum == calc_bond_checksum(&tmp) &&
        !bda_is_zero(tmp.bda)) {
        s_bond = tmp;
        s_bond.name[BT_KBD_NAME_MAX_LEN - 1U] = '\0';
        s_bonded = true;
        char mac[18];
        bt_kbd_format_bda(s_bond.bda, mac, sizeof(mac));
        LOGI("Loaded bonded BT keyboard: %s (%s)\r\n", mac, s_bond.name[0] ? s_bond.name : "unnamed");
    } else {
        memset(&s_bond, 0, sizeof(s_bond));
        s_bonded = false;
    }
}

static void bond_save_to_flash(const uint8_t bda[6], const uint8_t link_key[16], const char *name)
{
    char prev_name[BT_KBD_NAME_MAX_LEN] = {0};
    if (s_bonded && memcmp(s_bond.bda, bda, 6) == 0 && s_bond.name[0] != '\0') {
        (void)snprintf(prev_name, sizeof(prev_name), "%s", s_bond.name);
    }

    memset(&s_bond, 0, sizeof(s_bond));
    s_bond.magic = BT_KBD_BOND_MAGIC;
    s_bond.version = BT_KBD_BOND_VERSION;
    memcpy(s_bond.bda, bda, 6);
    memcpy(s_bond.link_key, link_key, 16);
    if (name && name[0] != '\0') {
        (void)snprintf(s_bond.name, sizeof(s_bond.name), "%s", name);
    } else if (prev_name[0] != '\0') {
        (void)snprintf(s_bond.name, sizeof(s_bond.name), "%s", prev_name);
    }
    s_bond.checksum = calc_bond_checksum(&s_bond);
    s_bonded = true;

    EfErrCode rc = ef_set_env_blob(BT_KBD_EF_BOND_KEY, &s_bond, sizeof(s_bond));
    char mac[18];
    bt_kbd_format_bda(bda, mac, sizeof(mac));
    if (rc == EF_NO_ERR) {
        LOGI("Saved BT link key to EasyFlash for %s\r\n", mac);
    } else {
        LOGE("Save BT link key failed rc=%d for %s\r\n", (int)rc, mac);
    }
}

static const char *find_cached_bt_name(const uint8_t bda[6])
{
    for (uint8_t i = 0; i < s_bt_dev_cnt; ++i) {
        if (memcmp(s_bt_devs[i].bda, bda, 6) == 0 && s_bt_devs[i].name[0] != '\0') {
            return s_bt_devs[i].name;
        }
    }
    return NULL;
}

static void emit_evt(const bt_kbd_evt_t *evt)
{
    if (s_evt_cb != NULL) {
        s_evt_cb(evt);
    }
}

void bt_kbd_format_bda(const uint8_t bda[6], char *buf, size_t buf_len)
{
    if (buf == NULL || buf_len == 0U) {
        return;
    }
    (void)snprintf(buf, buf_len, "%02X:%02X:%02X:%02X:%02X:%02X",
                   bda[5], bda[4], bda[3], bda[2], bda[1], bda[0]);
}

bool bt_kbd_parse_bda(const char *str, uint8_t out_bda[6])
{
    if (str == NULL || out_bda == NULL) {
        return false;
    }
    unsigned int b[6] = {0};
    if (sscanf(str, "%2x:%2x:%2x:%2x:%2x:%2x",
               &b[5], &b[4], &b[3], &b[2], &b[1], &b[0]) != 6) {
        return false;
    }
    for (int i = 0; i < 6; ++i) {
        if (b[i] > 0xFFU) {
            return false;
        }
        out_bda[i] = (uint8_t)b[i];
    }
    return true;
}

static void parse_eir_name(const uint8_t *eir, int eir_len, char *out_name, size_t out_len)
{
    int pos = 0;
    while (pos + 2 <= eir_len) {
        uint8_t field_len = eir[pos];
        if (field_len == 0U || pos + 1 + field_len > eir_len) {
            break;
        }
        uint8_t ad_type = eir[pos + 1];
        if (ad_type == BK_BT_EIR_TYPE_CMPL_LOCAL_NAME || ad_type == BK_BT_EIR_TYPE_SHORT_LOCAL_NAME) {
            size_t nlen = (size_t)(field_len - 1U);
            if (nlen >= out_len) {
                nlen = out_len - 1U;
            }
            memcpy(out_name, &eir[pos + 2], nlen);
            out_name[nlen] = '\0';
            if (ad_type == BK_BT_EIR_TYPE_CMPL_LOCAL_NAME) {
                return;
            }
        }
        pos += 1 + field_len;
    }
}

static void set_conn_state(l2_conn_state_t next)
{
    s_conn_state = next;
    s_state_enter_ms = (uint32_t)rtos_get_time();
}

static void ensure_page_scan_enabled(void)
{
    if (s_inited && !s_bt_scanning) {
        (void)bk_bt_gap_set_scan_mode(BK_BT_CONNECTABLE, BK_BT_NON_DISCOVERABLE);
    }
}

static void reset_l2cap_session(bool notify_disc)
{
    bool was_conn = (s_conn_state == L2_STATE_CONNECTED);
    s_ctrl_fd = -1;
    s_intr_fd = -1;
    s_acl_up = false;
    s_incoming_acl = false;
    set_conn_state(L2_STATE_IDLE);
    ensure_page_scan_enabled();
    if (notify_disc && was_conn) {
        bt_kbd_evt_t evt;
        memset(&evt, 0, sizeof(evt));
        evt.type = BT_KBD_EVT_DISCONNECTED;
        memcpy(evt.bda, s_peer_bda, 6);
        emit_evt(&evt);
    }
}

static void bt_gap_event_cb(bk_gap_bt_cb_event_t event, bk_bt_gap_cb_param_t *param)
{
    char mac[18];
    switch (event) {
        case BK_BT_GAP_DISC_STATE_CHANGED_EVT:
            s_bt_scanning = (param->disc_st_chg.state == BK_BT_GAP_DISCOVERY_STARTED);
            LOGI("Classic BT scan %s (found=%u)\r\n",
                 s_bt_scanning ? "STARTED" : "STOPPED", (unsigned)s_bt_dev_cnt);
            if (!s_bt_scanning) {
                bt_kbd_host_print_scan_results();
                if (s_conn_state == L2_STATE_IDLE) {
                    ensure_page_scan_enabled();
                }
            }
            {
                bt_kbd_evt_t evt;
                memset(&evt, 0, sizeof(evt));
                evt.type = BT_KBD_EVT_SCAN_UPDATE;
                emit_evt(&evt);
            }
            break;

        case BK_BT_GAP_DISC_RES_EVT: {
            uint32_t cod = 0;
            int8_t rssi = 0;
            char name[BT_KBD_NAME_MAX_LEN] = {0};

            for (int i = 0; i < param->disc_res.num_prop; ++i) {
                bk_bt_gap_dev_prop_t *p = &param->disc_res.prop[i];
                if (p->type == BK_BT_GAP_DEV_PROP_COD && p->len >= 3 && p->val != NULL) {
                    cod = *(uint32_t *)p->val;
                } else if (p->type == BK_BT_GAP_DEV_PROP_RSSI && p->len >= 1 && p->val != NULL) {
                    rssi = *(int8_t *)p->val;
                } else if (p->type == BK_BT_GAP_DEV_PROP_BDNAME && p->len > 0 && p->val != NULL) {
                    size_t nlen = (size_t)p->len;
                    if (nlen >= sizeof(name)) {
                        nlen = sizeof(name) - 1U;
                    }
                    memcpy(name, p->val, nlen);
                    name[nlen] = '\0';
                } else if (p->type == BK_BT_GAP_DEV_PROP_EIR && p->len > 0 && p->val != NULL && name[0] == '\0') {
                    parse_eir_name((const uint8_t *)p->val, p->len, name, sizeof(name));
                }
            }

            int slot = -1;
            for (uint8_t i = 0; i < s_bt_dev_cnt; ++i) {
                if (memcmp(s_bt_devs[i].bda, param->disc_res.bda, 6) == 0) {
                    slot = (int)i;
                    break;
                }
            }
            bool is_new = false;
            if (slot < 0 && s_bt_dev_cnt < BT_KBD_MAX_SCAN_DEVS) {
                slot = (int)s_bt_dev_cnt++;
                memset(&s_bt_devs[slot], 0, sizeof(s_bt_devs[slot]));
                memcpy(s_bt_devs[slot].bda, param->disc_res.bda, 6);
                is_new = true;
            }
            if (slot >= 0) {
                if (cod != 0U) {
                    s_bt_devs[slot].cod = cod;
                }
                if (rssi != 0) {
                    s_bt_devs[slot].rssi = rssi;
                }
                bool name_updated = false;
                if (name[0] != '\0' && strcmp(s_bt_devs[slot].name, name) != 0) {
                    (void)snprintf(s_bt_devs[slot].name, sizeof(s_bt_devs[slot].name), "%s", name);
                    name_updated = true;
                }
                if (is_new || name_updated) {
                    uint32_t major = (s_bt_devs[slot].cod & BK_BT_COD_MAJOR_DEV_BIT_MASK) >> BK_BT_COD_MAJOR_DEV_BIT_OFFSET;
                    bt_kbd_format_bda(s_bt_devs[slot].bda, mac, sizeof(mac));
                    LOGI("[BT #%d] %s rssi=%d cod=0x%06lx%s name=\"%s\"\r\n",
                         slot, mac, (int)s_bt_devs[slot].rssi,
                         (unsigned long)s_bt_devs[slot].cod,
                         (major == BK_BT_COD_MAJOR_DEV_PERIPHERAL) ? " [HID/PERIPH]" : "",
                         s_bt_devs[slot].name);
                    bt_kbd_evt_t evt;
                    memset(&evt, 0, sizeof(evt));
                    evt.type = BT_KBD_EVT_SCAN_UPDATE;
                    memcpy(evt.bda, s_bt_devs[slot].bda, 6);
                    emit_evt(&evt);
                }
            }
            break;
        }

        case BK_BT_GAP_KEY_NOTIF_EVT:
            bt_kbd_format_bda(param->key_notif.bda, mac, sizeof(mac));
            LOGI("==================================================\r\n");
            LOGI("SSP PASSKEY for %s : %06lu  (Type on keyboard + Enter)\r\n",
                 mac, (unsigned long)param->key_notif.passkey);
            LOGI("==================================================\r\n");
            {
                bt_kbd_evt_t evt;
                memset(&evt, 0, sizeof(evt));
                evt.type = BT_KBD_EVT_PASSKEY;
                memcpy(evt.bda, param->key_notif.bda, 6);
                evt.passkey = param->key_notif.passkey;
                emit_evt(&evt);
            }
            break;

        case BK_BT_GAP_CFM_REQ_EVT: {
            bt_kbd_format_bda(param->cfm_req.bda, mac, sizeof(mac));
            bool authorized = peer_is_authorized(param->cfm_req.bda);
            LOGI("SSP confirm req from %s num=%06lu -> %s\r\n",
                 mac, (unsigned long)param->cfm_req.num_val,
                 authorized ? "accept" : "reject (unauthorized)");
            (void)bk_bt_gap_ssp_confirm_reply(param->cfm_req.bda, authorized);
        } break;

        case BK_BT_GAP_PIN_REQ_EVT: {
            bt_kbd_format_bda(param->pin_req.bda, mac, sizeof(mac));
            bool authorized = peer_is_authorized(param->pin_req.bda);
            bk_bt_pin_code_t pin = {'0', '0', '0', '0'};
            LOGI("Legacy PIN req from %s -> %s\r\n", mac,
                 authorized ? "replying 0000" : "reject (unauthorized)");
            (void)bk_bt_gap_pin_reply(param->pin_req.bda, authorized, authorized ? 4U : 0U, pin);
            break;
        }

        case BK_BT_GAP_LINK_KEY_NOTIF_EVT: {
            bt_kbd_format_bda(param->link_key_notif.bda, mac, sizeof(mac));
            if (!peer_is_authorized(param->link_key_notif.bda)) {
                LOGW("Ignore link key from unauthorized %s\r\n", mac);
                break;
            }
            const char *name = find_cached_bt_name(param->link_key_notif.bda);
            bond_save_to_flash(param->link_key_notif.bda, param->link_key_notif.link_key, name);
            break;
        }

        case BK_BT_GAP_LINK_KEY_REQ_EVT: {
            bk_bt_linkkey_storage_t lk;
            memset(&lk, 0, sizeof(lk));
            lk.size = sizeof(lk);
            memcpy(lk.addr, param->link_key_req.bda, 6);
            bt_kbd_format_bda(param->link_key_req.bda, mac, sizeof(mac));
            if (s_bonded && memcmp(s_bond.bda, param->link_key_req.bda, 6) == 0) {
                memcpy(lk.link_key, s_bond.link_key, 16);
                LOGI("Link key HIT for %s\r\n", mac);
                (void)bk_bt_gap_linkkey_reply(1, &lk);
            } else {
                LOGI("Link key MISS for %s -> trigger pairing\r\n", mac);
                (void)bk_bt_gap_linkkey_reply(0, &lk);
            }
            break;
        }

        case BK_BT_GAP_CONNECTION_REQ_EVT:
            bt_kbd_format_bda(param->connection_req.bda, mac, sizeof(mac));
            if (param->connection_req.type == 1U) { /* ACL */
                bool is_bonded_peer = s_bonded && (memcmp(s_bond.bda, param->connection_req.bda, 6) == 0);
                bool is_authorized = peer_is_authorized(param->connection_req.bda);
                bool allow = (s_conn_state != L2_STATE_CONNECTED) &&
                             (is_bonded_peer || is_authorized);
                param->connection_req.accept = allow ? 1U : 0U;
                param->connection_req.reject_reason = BK_BT_STATUS_CONN_REJ_SECURITY_REASONS;
                if (allow) {
                    /* Yield to keyboard-initiated ACL to avoid simultaneous L2CAP 0x0011 collision */
                    s_ctrl_fd = -1;
                    s_intr_fd = -1;
                    s_incoming_acl = true;
                    memcpy(s_peer_bda, param->connection_req.bda, 6);
                    set_conn_state(L2_STATE_INCOMING);
                }
                LOGI("Incoming ACL req from %s cod=0x%06lx -> %s (bonded=%d authorized=%d)\r\n",
                     mac, (unsigned long)param->connection_req.cod.cod,
                     allow ? "ACCEPT" : "REJECT", is_bonded_peer ? 1 : 0, is_authorized ? 1 : 0);
            }
            break;

        case BK_BT_GAP_ACL_CONN_CMPL_STAT_EVT:
            bt_kbd_format_bda(param->acl_conn_cmpl_stat.bda, mac, sizeof(mac));
            LOGI("ACL connected %s stat=%d handle=0x%04x state=%d in=%d\r\n",
                 mac, (int)param->acl_conn_cmpl_stat.stat,
                 (unsigned)param->acl_conn_cmpl_stat.handle,
                 (int)s_conn_state, s_incoming_acl ? 1 : 0);
            if (param->acl_conn_cmpl_stat.stat == 0) {
                s_acl_up = true;
                s_acl_up_ms = (uint32_t)rtos_get_time();
                memcpy(s_peer_bda, param->acl_conn_cmpl_stat.bda, 6);
                if (s_conn_state == L2_STATE_ACL_CONNECTING && !s_incoming_acl) {
                    set_conn_state(L2_STATE_CTRL_CONNECTING);
                    LOGI("ACL up -> opening HID Control L2CAP (PSM 0x%04x)...\r\n", BT_HID_PSM_CONTROL);
                    bt_err_t rc = bk_bt_l2cap_connect(BK_BT_L2CAP_SEC_NONE, BT_HID_PSM_CONTROL, s_peer_bda);
                    if (rc != BK_OK) {
                        LOGE("L2CAP connect PSM 0x0011 failed rc=%d\r\n", (int)rc);
                        reset_l2cap_session(false);
                    }
                } else if (s_incoming_acl) {
                    /* Refresh state timestamp; keyboard opens 0x0011/0x0013 (poll fallback if idle) */
                    set_conn_state(L2_STATE_INCOMING);
                }
            } else {
                if (s_conn_state != L2_STATE_CONNECTED) {
                    LOGW("ACL connect failed stat=%d\r\n", (int)param->acl_conn_cmpl_stat.stat);
                    reset_l2cap_session(false);
                }
            }
            break;

        case BK_BT_GAP_AUTH_CMPL_EVT:
            bt_kbd_format_bda(param->auth_cmpl.bda, mac, sizeof(mac));
            LOGI("Auth complete %s stat=%d state=%d\r\n",
                 mac, (int)param->auth_cmpl.stat, (int)s_conn_state);
            if (param->auth_cmpl.stat == 0x06 && s_bonded &&
                memcmp(s_bond.bda, param->auth_cmpl.bda, 6) == 0) {
                LOGW("Stale link key (stat=6 PIN/Key Missing) for %s -> auto-clearing bond\r\n", mac);
                (void)bt_kbd_host_clear_bond();
            }
            if (s_conn_state == L2_STATE_AUTH &&
                memcmp(param->auth_cmpl.bda, s_peer_bda, 6) == 0) {
                if (param->auth_cmpl.stat == 0) {
                    s_conn_state = L2_STATE_ENCRYPT;
                    LOGI("Auth OK -> enabling link encryption...\r\n");
                    (void)bk_bt_gap_encryption_request(s_peer_bda);
                } else {
                    LOGW("Auth failed stat=%d\r\n", (int)param->auth_cmpl.stat);
                    reset_l2cap_session(false);
                }
            }
            break;

        case BK_BT_GAP_ENCRYPTION_CHANGE_EVT:
            bt_kbd_format_bda(param->encryption_change.bda, mac, sizeof(mac));
            LOGI("Encryption change %s stat=%d enc=%u state=%d\r\n",
                 mac, (int)param->encryption_change.status,
                 (unsigned)param->encryption_change.encrypted, (int)s_conn_state);
            if (s_conn_state == L2_STATE_ENCRYPT &&
                memcmp(param->encryption_change.bda, s_peer_bda, 6) == 0) {
                if (param->encryption_change.status == 0 && param->encryption_change.encrypted != 0U) {
                    s_conn_state = L2_STATE_CTRL_CONNECTING;
                    LOGI("Encrypted -> opening HID Control L2CAP (PSM 0x%04x)...\r\n", BT_HID_PSM_CONTROL);
                    bt_err_t rc = bk_bt_l2cap_connect(BK_BT_L2CAP_SEC_NONE, BT_HID_PSM_CONTROL, s_peer_bda);
                    if (rc != BK_OK) {
                        LOGE("L2CAP connect PSM 0x0011 failed rc=%d\r\n", (int)rc);
                        reset_l2cap_session(false);
                    }
                } else {
                    LOGW("Encryption failed\r\n");
                    reset_l2cap_session(false);
                }
            }
            break;

        case BK_BT_GAP_ACL_DISCONN_CMPL_STAT_EVT:
            bt_kbd_format_bda(param->acl_disconn_cmpl_stat.bda, mac, sizeof(mac));
            LOGI("ACL disconnected %s reason=0x%02x rx=%lu\r\n",
                 mac, (unsigned)param->acl_disconn_cmpl_stat.reason,
                 (unsigned long)s_report_rx_count);
            reset_l2cap_session(true);
            break;

        default:
            break;
    }
}

static void bt_l2cap_event_cb(bk_bt_l2cap_cb_event_t event, bk_bt_l2cap_cb_param_t *param)
{
    char mac[18];
    switch (event) {
        case BK_BT_L2CAP_INIT_EVT:
            s_hidh_ready = (param->init.status == BK_BT_L2CAP_SUCCESS);
            LOGI("L2CAP HIDH init status=%d\r\n", (int)param->init.status);
            if (s_hidh_ready) {
                /* Listen on HID Control & Interrupt PSMs so bonded keyboards can reconnect on wake */
                (void)bk_bt_l2cap_start_srv(BK_BT_L2CAP_SEC_NONE, BT_HID_PSM_CONTROL);
                (void)bk_bt_l2cap_start_srv(BK_BT_L2CAP_SEC_NONE, BT_HID_PSM_INTERRUPT);
            }
            break;

        case BK_BT_L2CAP_START_EVT:
            LOGI("L2CAP server started status=%d handle=%lu\r\n",
                 (int)param->start.status, (unsigned long)param->start.handle);
            break;

        case BK_BT_L2CAP_CL_INIT_EVT:
            if (param->cl_init.status != BK_BT_L2CAP_SUCCESS) {
                LOGW("L2CAP client init failed status=%d state=%d\r\n",
                     (int)param->cl_init.status, (int)s_conn_state);
                reset_l2cap_session(false);
            }
            break;

        case BK_BT_L2CAP_OPEN_EVT:
            bt_kbd_format_bda(param->open.rem_bda, mac, sizeof(mac));
            LOGI("L2CAP OPEN %s status=%d fd=%d mtu=%ld state=%d\r\n",
                 mac, (int)param->open.status, param->open.fd,
                 (long)param->open.tx_mtu, (int)s_conn_state);
            if (param->open.status != BK_BT_L2CAP_SUCCESS) {
                reset_l2cap_session(false);
                break;
            }
            if (!peer_is_authorized(param->open.rem_bda) ||
                bda_is_zero(s_peer_bda) ||
                memcmp(s_peer_bda, param->open.rem_bda, 6) != 0) {
                LOGE("L2CAP OPEN from unauthorized/mismatched %s -> closing fd=%d\r\n",
                     mac, param->open.fd);
                (void)bk_bt_l2cap_close(param->open.fd);
                reset_l2cap_session(false);
                break;
            }
            memcpy(s_peer_bda, param->open.rem_bda, 6);

            if (s_conn_state == L2_STATE_CTRL_CONNECTING) {
                s_ctrl_fd = param->open.fd;
                set_conn_state(L2_STATE_INTR_CONNECTING);
                LOGI("HID Control open (fd=%d) -> opening HID Interrupt L2CAP (PSM 0x%04x)...\r\n",
                     s_ctrl_fd, BT_HID_PSM_INTERRUPT);
                bt_err_t rc = bk_bt_l2cap_connect(BK_BT_L2CAP_SEC_NONE, BT_HID_PSM_INTERRUPT, s_peer_bda);
                if (rc != BK_OK) {
                    LOGE("L2CAP connect PSM 0x0013 failed rc=%d\r\n", (int)rc);
                    reset_l2cap_session(false);
                }
            } else if (s_conn_state == L2_STATE_INTR_CONNECTING) {
                s_intr_fd = param->open.fd;
                set_conn_state(L2_STATE_CONNECTED);
                s_report_rx_count = 0;
                s_last_report_len = 0;
                LOGI("HIDH READY! %s ctrl_fd=%d intr_fd=%d (press keys on keyboard)\r\n",
                     mac, s_ctrl_fd, s_intr_fd);
                bt_kbd_evt_t evt;
                memset(&evt, 0, sizeof(evt));
                evt.type = BT_KBD_EVT_CONNECTED;
                memcpy(evt.bda, s_peer_bda, 6);
                emit_evt(&evt);
            } else {
                /* Keyboard-initiated reconnect via our L2CAP servers: 1st = Control, 2nd = Interrupt */
                if (s_ctrl_fd < 0 || s_ctrl_fd == param->open.fd) {
                    s_ctrl_fd = param->open.fd;
                    set_conn_state(L2_STATE_INCOMING);
                    LOGI("Keyboard-initiated HID Control open (fd=%d)\r\n", s_ctrl_fd);
                } else if (s_intr_fd < 0 || s_intr_fd == param->open.fd) {
                    s_intr_fd = param->open.fd;
                    set_conn_state(L2_STATE_CONNECTED);
                    s_report_rx_count = 0;
                    s_last_report_len = 0;
                    LOGI("Keyboard-initiated HIDH READY! %s ctrl_fd=%d intr_fd=%d\r\n",
                         mac, s_ctrl_fd, s_intr_fd);
                    bt_kbd_evt_t evt;
                    memset(&evt, 0, sizeof(evt));
                    evt.type = BT_KBD_EVT_CONNECTED;
                    memcpy(evt.bda, s_peer_bda, 6);
                    emit_evt(&evt);
                }
            }
            break;

        case BK_BT_L2CAP_CLOSE_EVT:
            LOGI("L2CAP CLOSE fd=%d status=%d async=%d\r\n",
                 param->close.fd, (int)param->close.status, param->close.async ? 1 : 0);
            if (param->close.fd == s_intr_fd) {
                s_intr_fd = -1;
            }
            if (param->close.fd == s_ctrl_fd) {
                s_ctrl_fd = -1;
            }
            if (s_conn_state == L2_STATE_CONNECTED && (s_ctrl_fd < 0 || s_intr_fd < 0)) {
                /* Do not leave a half-open HID link hanging */
                if (s_intr_fd >= 0) {
                    (void)bk_bt_l2cap_close(s_intr_fd);
                }
                if (s_ctrl_fd >= 0) {
                    (void)bk_bt_l2cap_close(s_ctrl_fd);
                }
                reset_l2cap_session(true);
            } else if (s_ctrl_fd < 0 && s_intr_fd < 0) {
                reset_l2cap_session(true);
            }
            break;

        default:
            break;
    }
}

static void bt_l2cap_data_cb(int fd, void *data, uint16_t size)
{
    if (data == NULL || size == 0U) {
        return;
    }
    const uint8_t *buf = (const uint8_t *)data;
    /* Self-heal if keyboard opened Interrupt before Control on incoming reconnect */
    if (fd == s_ctrl_fd && buf[0] == BT_HID_THDR_DATA_INPUT && s_intr_fd >= 0) {
        LOGW("Detected HID INPUT (0xA1) on ctrl_fd=%d -> swapping with intr_fd=%d\r\n",
             s_ctrl_fd, s_intr_fd);
        int tmp = s_ctrl_fd;
        s_ctrl_fd = s_intr_fd;
        s_intr_fd = tmp;
    }
    if (fd == s_intr_fd) {
        s_report_rx_count++;
        s_last_report_len = size;
        s_last_report_ms = (uint32_t)rtos_get_time();

        /* Privacy guard: never log keystroke payloads unless explicitly opted in */
        if (s_debug_dump) {
            char hex[64] = {0};
            uint16_t n = size > 16U ? 16U : size;
            size_t pos = 0;
            for (uint16_t i = 0; i < n && pos + 3 < sizeof(hex); ++i) {
                pos += (size_t)snprintf(hex + pos, sizeof(hex) - pos, "%02X ", buf[i]);
            }
            LOGI("HID INTR RX #%lu fd=%d len=%u: %s\r\n",
                 (unsigned long)s_report_rx_count, fd, (unsigned)size, hex);
        }

        /* Strip 1-byte BT HID transaction header 0xA1 (DATA|INPUT) if present */
        const uint8_t *payload = buf;
        uint16_t payload_len = size;
        uint8_t rtype = 1U;
        if (buf[0] == BT_HID_THDR_DATA_INPUT && size > 1U) {
            payload = buf + 1;
            payload_len = (uint16_t)(size - 1U);
        }

        bt_kbd_evt_t evt;
        memset(&evt, 0, sizeof(evt));
        evt.type = BT_KBD_EVT_REPORT_RX;
        memcpy(evt.bda, s_peer_bda, 6);
        evt.data = payload;
        evt.data_len = payload_len;
        evt.report_type = rtype;
        emit_evt(&evt);
    } else if (fd == s_ctrl_fd && s_debug_dump) {
        LOGI("HID CTRL RX fd=%d len=%u hdr=0x%02x\r\n", fd, (unsigned)size, (unsigned)buf[0]);
    }
}

static void parse_ble_adv_fields(const uint8_t *adv, uint8_t adv_len,
                                 char *name, size_t name_len,
                                 bool *has_hid_uuid, bool *is_kbd_appear)
{
    uint8_t pos = 0;
    while (pos + 2U <= adv_len) {
        uint8_t flen = adv[pos];
        if (flen == 0U || (uint16_t)pos + 1U + flen > adv_len) {
            break;
        }
        uint8_t type = adv[pos + 1U];
        const uint8_t *val = &adv[pos + 2U];
        uint8_t vlen = (uint8_t)(flen - 1U);

        if ((type == 0x08U || type == 0x09U) && vlen > 0U && name[0] == '\0') {
            size_t copy = vlen;
            if (copy >= name_len) {
                copy = name_len - 1U;
            }
            memcpy(name, val, copy);
            name[copy] = '\0';
        } else if ((type == 0x02U || type == 0x03U) && vlen >= 2U) {
            for (uint8_t i = 0; i + 2U <= vlen; i += 2U) {
                uint16_t uuid16 = (uint16_t)val[i] | ((uint16_t)val[i + 1U] << 8);
                if (uuid16 == 0x1812U) {
                    *has_hid_uuid = true;
                }
            }
        } else if (type == 0x19U && vlen >= 2U) {
            uint16_t appear = (uint16_t)val[0] | ((uint16_t)val[1] << 8);
            if (appear == 0x03C1U || appear == 0x03C0U) {
                *is_kbd_appear = true;
            }
        }
        pos = (uint8_t)(pos + 1U + flen);
    }
}

static void ble_gap_event_cb(bk_ble_gap_cb_event_t event, bk_ble_gap_cb_param_t *param)
{
    switch (event) {
        case BK_BLE_GAP_EXT_SCAN_PARAMS_SET_COMPLETE_EVT:
            if (s_ble_scan_pending) {
                s_ble_scan_pending = false;
                if (param->scan_params_set.status == 0) {
                    ble_err_t rc = bk_ble_gap_start_scan(s_ble_scan_dur_10ms, 0);
                    if (rc != BK_OK) {
                        LOGE("bk_ble_gap_start_scan failed rc=%d\r\n", (int)rc);
                    }
                } else {
                    LOGE("BLE scan params set failed status=%d\r\n", (int)param->scan_params_set.status);
                }
            }
            break;

        case BK_BLE_GAP_EXT_SCAN_START_COMPLETE_EVT:
            s_ble_scanning = true;
            LOGI("BLE probe scan STARTED\r\n");
            break;

        case BK_BLE_GAP_EXT_SCAN_STOP_COMPLETE_EVT:
        case BK_BLE_GAP_SCAN_TIMEOUT_EVT:
            s_ble_scanning = false;
            LOGI("BLE probe scan STOPPED (adv=%lu hid=%lu uniq=%u)\r\n",
                 (unsigned long)s_ble_adv_seen, (unsigned long)s_ble_hid_seen,
                 (unsigned)s_ble_dev_cnt);
            break;

        case BK_BLE_GAP_EXT_ADV_REPORT_EVT: {
            const bk_ble_gap_ext_adv_reprot_t *r = &param->ext_adv_report.params;
            s_ble_adv_seen++;
            bool has_hid = false;
            bool is_kbd = false;
            char name[BT_KBD_NAME_MAX_LEN] = {0};
            parse_ble_adv_fields(r->adv_data, r->adv_data_len, name, sizeof(name), &has_hid, &is_kbd);
            if (has_hid || is_kbd) {
                s_ble_hid_seen++;
            }

            if (!has_hid && !is_kbd && name[0] == '\0') {
                break;
            }
            int slot = -1;
            for (uint8_t i = 0; i < s_ble_dev_cnt; ++i) {
                if (memcmp(s_ble_devs[i].bda, r->addr, 6) == 0) {
                    slot = (int)i;
                    break;
                }
            }
            bool should_log = false;
            if (slot < 0 && s_ble_dev_cnt < BT_KBD_MAX_BLE_PROBE) {
                slot = (int)s_ble_dev_cnt++;
                memset(&s_ble_devs[slot], 0, sizeof(s_ble_devs[slot]));
                memcpy(s_ble_devs[slot].bda, r->addr, 6);
                s_ble_devs[slot].addr_type = r->addr_type;
                should_log = true;
            }
            if (slot >= 0) {
                s_ble_devs[slot].rssi = r->rssi;
                if (has_hid && !s_ble_devs[slot].has_hid_uuid) {
                    s_ble_devs[slot].has_hid_uuid = true;
                    should_log = true;
                }
                if (is_kbd && !s_ble_devs[slot].is_kbd_appear) {
                    s_ble_devs[slot].is_kbd_appear = true;
                    should_log = true;
                }
                if (name[0] != '\0' && s_ble_devs[slot].name[0] == '\0') {
                    (void)snprintf(s_ble_devs[slot].name, sizeof(s_ble_devs[slot].name), "%s", name);
                    should_log = true;
                }
                if (should_log) {
                    char mac[18];
                    bt_kbd_format_bda(s_ble_devs[slot].bda, mac, sizeof(mac));
                    LOGI("[BLE #%d] %s type=%u rssi=%d%s%s name=\"%s\"\r\n",
                         slot, mac, (unsigned)s_ble_devs[slot].addr_type,
                         (int)s_ble_devs[slot].rssi,
                         s_ble_devs[slot].has_hid_uuid ? " [HID 0x1812]" : "",
                         s_ble_devs[slot].is_kbd_appear ? " [KBD]" : "",
                         s_ble_devs[slot].name);
                }
            }
            break;
        }

        default:
            break;
    }
}

int bt_kbd_host_init(bt_kbd_evt_cb_t cb)
{
    if (s_inited) {
        s_evt_cb = cb;
        return 0;
    }

    s_evt_cb = cb;
    bond_load_from_flash();

    bt_err_t rc = bk_bluetooth_init();
    if (rc != BK_OK) {
        LOGE("bk_bluetooth_init failed rc=%d\r\n", (int)rc);
        return -1;
    }

    (void)bk_bt_gap_register_callback(bt_gap_event_cb);

    bk_bt_cod_t cod;
    memset(&cod, 0, sizeof(cod));
    cod.cod = COD_PHONE;
    (void)bk_bt_gap_set_cod(cod, BK_BT_INIT_COD);

    const char *local_name = "BK-KeyMate";
    (void)bk_bt_gap_set_local_name((uint8_t *)local_name, (uint8_t)strlen(local_name));
    (void)bk_bt_gap_set_scan_mode(BK_BT_CONNECTABLE, BK_BT_NON_DISCOVERABLE);
    (void)bk_bt_gap_set_page_timeout(4800); /* 3.0 s so manual reconnect never stalls keyboard wake */

    /* General bonding (Just Works / DisplayOnly compatible with Keychron K8 & BT HID keyboards) */
    uint8_t io_cap = BK_BT_IO_CAP_NONE;
    uint8_t auth_req = BK_BT_AUTH_REQ_GENERAL_BONDING;
    (void)bk_bt_gap_set_security_param(BK_BT_SP_IOCAP_MODE, &io_cap, sizeof(io_cap));
    (void)bk_bt_gap_set_security_param(BK_BT_SP_AUTHREQ_MODE, &auth_req, sizeof(auth_req));

    /* Use L2CAP (PSM 0x0011 Control + 0x0013 Interrupt) directly for Classic BT HID Host */
    (void)bk_bt_l2cap_register_callback(bt_l2cap_event_cb);
    (void)bk_bt_l2cap_set_data_callback(bt_l2cap_data_cb);
    if (bk_bt_l2cap_init() != BK_OK) {
        LOGE("bk_bt_l2cap_init failed\r\n");
        return -2;
    }

    (void)bk_ble_gap_register_callback(ble_gap_event_cb);

    s_inited = true;
    LOGI("Dual-mode BT keyboard host ready (L2CAP HIDH 0x11/0x13 + BLE probe, bonded=%d)\r\n",
         s_bonded ? 1 : 0);
    return 0;
}

int bt_kbd_host_start_bt_scan(uint8_t duration_sec)
{
    if (!s_inited) {
        return -1;
    }
    if (duration_sec < 2U) {
        duration_sec = 2U;
    }
    if (duration_sec > 30U) {
        duration_sec = 30U;
    }
    uint8_t inq_len = (uint8_t)(((uint32_t)duration_sec * 100U + 64U) / 128U);
    if (inq_len < BK_BT_GAP_MIN_INQ_LEN) {
        inq_len = BK_BT_GAP_MIN_INQ_LEN;
    }
    if (inq_len > BK_BT_GAP_MAX_INQ_LEN) {
        inq_len = BK_BT_GAP_MAX_INQ_LEN;
    }

    s_bt_dev_cnt = 0;
    memset(s_bt_devs, 0, sizeof(s_bt_devs));
    bk_err_t rc = bk_bt_gap_start_discovery(BK_BT_INQ_MODE_GENERAL_INQUIRY, inq_len, 0);
    if (rc != BK_OK) {
        LOGE("bk_bt_gap_start_discovery failed rc=%d\r\n", (int)rc);
        return -2;
    }
    LOGI("Starting Classic BT inquiry scan (%u s)...\r\n", (unsigned)duration_sec);
    return 0;
}

void bt_kbd_host_stop_bt_scan(void)
{
    if (s_inited && s_bt_scanning) {
        (void)bk_bt_gap_cancel_discovery();
    }
}

int bt_kbd_host_start_ble_scan(uint8_t duration_sec)
{
    if (!s_inited) {
        return -1;
    }
    if (duration_sec < 2U) {
        duration_sec = 2U;
    }
    if (duration_sec > 30U) {
        duration_sec = 30U;
    }

    s_ble_dev_cnt = 0;
    s_ble_adv_seen = 0;
    s_ble_hid_seen = 0;
    memset(s_ble_devs, 0, sizeof(s_ble_devs));

    bk_ble_ext_scan_params_t params;
    memset(&params, 0, sizeof(params));
    params.own_addr_type = BLE_ADDR_TYPE_PUBLIC;
    params.filter_policy = 0;
    params.scan_duplicate = 0;
    params.cfg_mask = BK_BLE_GAP_EXT_SCAN_CFG_UNCODE_MASK;
    params.uncoded_cfg.scan_type = BLE_SCAN_TYPE_ACTIVE;
    params.uncoded_cfg.scan_interval = 0x60;
    params.uncoded_cfg.scan_window = 0x30;

    s_ble_scan_dur_10ms = (uint16_t)duration_sec * 100U;
    s_ble_scan_pending = true;
    ble_err_t rc = bk_ble_gap_set_scan_params(&params);
    if (rc != BK_OK) {
        s_ble_scan_pending = false;
        LOGE("bk_ble_gap_set_scan_params failed rc=%d\r\n", (int)rc);
        return -2;
    }
    LOGI("Starting BLE HID probe scan (%u s)...\r\n", (unsigned)duration_sec);
    return 0;
}

void bt_kbd_host_stop_ble_scan(void)
{
    if (s_inited && s_ble_scanning) {
        (void)bk_ble_gap_stop_scan();
    }
}

int bt_kbd_host_connect(const uint8_t bda[6])
{
    if (!s_inited || !s_hidh_ready || bda == NULL || bda_is_zero(bda)) {
        LOGW("bt_kbd_host_connect rejected: init=%d l2cap=%d\r\n",
             s_inited ? 1 : 0, s_hidh_ready ? 1 : 0);
        return -1;
    }
    if (s_conn_state == L2_STATE_CONNECTED) {
        if (memcmp(s_peer_bda, bda, 6) == 0) {
            LOGI("BT keyboard already connected\r\n");
            return 0;
        }
        (void)bt_kbd_host_disconnect();
        rtos_delay_milliseconds(100);
    } else if (s_conn_state != L2_STATE_IDLE) {
        LOGI("BT connect already in progress (state=%d); ignoring duplicate request\r\n",
             (int)s_conn_state);
        return -3;
    }
    if (s_bt_scanning) {
        (void)bk_bt_gap_cancel_discovery();
        rtos_delay_milliseconds(80);
    }

    s_ctrl_fd = -1;
    s_intr_fd = -1;
    s_acl_up = false;
    s_incoming_acl = false;
    memcpy(s_peer_bda, bda, 6);
    /* User-initiated selection: authorize this peer for a bounded pairing window. */
    memcpy(s_auth_bda, bda, 6);
    s_auth_valid = true;
    s_auth_deadline_ms = (uint32_t)rtos_get_time() + BT_KBD_AUTH_WINDOW_MS;
    set_conn_state(L2_STATE_ACL_CONNECTING);

    char mac[18];
    bt_kbd_format_bda(bda, mac, sizeof(mac));
    LOGI("Connecting Classic BT ACL -> HID L2CAP (0x11/0x13) to %s...\r\n", mac);
    bt_err_t rc = bk_bt_gap_connect(s_peer_bda, 1);
    if (rc != BK_OK) {
        LOGE("bk_bt_gap_connect failed rc=%d\r\n", (int)rc);
        reset_l2cap_session(false);
        return -2;
    }
    return 0;
}

void bt_kbd_host_poll(uint32_t now_ms)
{
    if (!s_inited || !s_hidh_ready) {
        return;
    }
    if (s_conn_state == L2_STATE_IDLE || s_conn_state == L2_STATE_CONNECTED) {
        return;
    }

    /* Fallback: if keyboard opened ACL but didn't open Control L2CAP within 2.5s, host opens it */
    if (s_conn_state == L2_STATE_INCOMING && s_acl_up && s_ctrl_fd < 0 &&
        (now_ms - s_acl_up_ms) >= 2500U) {
        LOGW("Incoming ACL idle 2.5s without L2CAP -> host opening Control PSM 0x0011\r\n");
        s_incoming_acl = false;
        set_conn_state(L2_STATE_CTRL_CONNECTING);
        if (bk_bt_l2cap_connect(BK_BT_L2CAP_SEC_NONE, BT_HID_PSM_CONTROL, s_peer_bda) != BK_OK) {
            reset_l2cap_session(false);
        }
        return;
    }

    /* Watchdog: recover any half-open/stalled handshake > 8s and restore Page Scan */
    if ((now_ms - s_state_enter_ms) >= 8000U) {
        LOGW("BT handshake watchdog timeout in state=%d (ctrl=%d intr=%d) -> resetting\r\n",
             (int)s_conn_state, s_ctrl_fd, s_intr_fd);
        if (s_intr_fd >= 0) {
            (void)bk_bt_l2cap_close(s_intr_fd);
        }
        if (s_ctrl_fd >= 0) {
            (void)bk_bt_l2cap_close(s_ctrl_fd);
        }
        if (s_acl_up && !bda_is_zero(s_peer_bda)) {
            (void)bk_bt_gap_disconnect(s_peer_bda, 0x13);
        }
        reset_l2cap_session(false);
    }
}

int bt_kbd_host_connect_index(int idx)
{
    if (idx < 0 || idx >= (int)s_bt_dev_cnt) {
        LOGW("Invalid scan index %d (available: 0..%d)\r\n", idx, (int)s_bt_dev_cnt - 1);
        return -1;
    }
    return bt_kbd_host_connect(s_bt_devs[idx].bda);
}

int bt_kbd_host_reconnect(void)
{
    if (!s_bonded || bda_is_zero(s_bond.bda)) {
        LOGW("No bonded BT keyboard saved\r\n");
        return -1;
    }
    return bt_kbd_host_connect(s_bond.bda);
}

int bt_kbd_host_disconnect(void)
{
    if (!s_inited) {
        return -1;
    }
    if (s_intr_fd >= 0) {
        (void)bk_bt_l2cap_close(s_intr_fd);
    }
    if (s_ctrl_fd >= 0) {
        (void)bk_bt_l2cap_close(s_ctrl_fd);
    }
    if (!bda_is_zero(s_peer_bda)) {
        (void)bk_bt_gap_disconnect(s_peer_bda, 0x13);
    }
    reset_l2cap_session(true);
    return 0;
}

int bt_kbd_host_clear_bond(void)
{
    s_auth_valid = false;
    memset(s_auth_bda, 0, sizeof(s_auth_bda));
    if (s_bonded) {
        (void)bk_bt_gap_remove_bond_device(s_bond.bda);
    }
    memset(&s_bond, 0, sizeof(s_bond));
    s_bonded = false;
    (void)ef_del_env(BT_KBD_EF_BOND_KEY);
    LOGI("Cleared saved BT keyboard bond\r\n");
    return 0;
}

int bt_kbd_host_set_led(uint8_t led_mask)
{
    if (!s_inited || s_conn_state != L2_STATE_CONNECTED || s_intr_fd < 0) {
        return -1;
    }
    /* HID Interrupt DATA Output Report: [0xA2, ReportID=0x01, led_mask] */
    uint8_t payload[3] = {BT_HID_THDR_DATA_OUTPUT, 0x01U, led_mask};
    return (bk_bt_l2cap_write(s_intr_fd, payload, sizeof(payload)) >= 0) ? 0 : -2;
}

void bt_kbd_host_set_debug_dump(bool enable)
{
    s_debug_dump = enable;
    LOGI("BT HID raw report debug dump = %s\r\n", enable ? "ON (diagnostic only!)" : "OFF");
}

void bt_kbd_host_get_status(bt_kbd_status_t *out)
{
    if (out == NULL) {
        return;
    }
    memset(out, 0, sizeof(*out));
    out->inited = s_inited;
    out->hidh_ready = s_hidh_ready;
    out->bt_scanning = s_bt_scanning;
    out->ble_scanning = s_ble_scanning;
    out->connecting = (s_conn_state != L2_STATE_IDLE && s_conn_state != L2_STATE_CONNECTED);
    out->connected = (s_conn_state == L2_STATE_CONNECTED);
    out->bonded = s_bonded;
    out->debug_dump = s_debug_dump;
    memcpy(out->peer_bda, s_peer_bda, 6);
    memcpy(out->bonded_bda, s_bond.bda, 6);
    (void)snprintf(out->bonded_name, sizeof(out->bonded_name), "%s", s_bond.name);
    out->report_rx_count = s_report_rx_count;
    out->last_report_len = s_last_report_len;
    out->last_report_ms = s_last_report_ms;
    out->ble_adv_seen = s_ble_adv_seen;
    out->ble_hid_seen = s_ble_hid_seen;
    out->bt_scan_count = s_bt_dev_cnt;
}

void bt_kbd_host_print_scan_results(void)
{
    LOGI("Classic BT scan cache (%u devices):\r\n", (unsigned)s_bt_dev_cnt);
    for (uint8_t i = 0; i < s_bt_dev_cnt; ++i) {
        char mac[18];
        bt_kbd_format_bda(s_bt_devs[i].bda, mac, sizeof(mac));
        uint32_t major = (s_bt_devs[i].cod & BK_BT_COD_MAJOR_DEV_BIT_MASK) >> BK_BT_COD_MAJOR_DEV_BIT_OFFSET;
        LOGI("  [%u] %s rssi=%d cod=0x%06lx%s name=\"%s\"\r\n",
             (unsigned)i, mac, (int)s_bt_devs[i].rssi,
             (unsigned long)s_bt_devs[i].cod,
             (major == BK_BT_COD_MAJOR_DEV_PERIPHERAL) ? " [HID/PERIPH]" : "",
             s_bt_devs[i].name);
    }
}

uint8_t bt_kbd_host_get_scan_results(bt_kbd_scan_item_t *out, uint8_t max_items)
{
    if (out == NULL || max_items == 0U) {
        return 0U;
    }

    bt_kbd_scan_item_t tmp[BT_KBD_MAX_SCAN_DEVS];
    uint8_t cnt = s_bt_dev_cnt;
    if (cnt > BT_KBD_MAX_SCAN_DEVS) {
        cnt = BT_KBD_MAX_SCAN_DEVS;
    }

    for (uint8_t i = 0U; i < cnt; ++i) {
        memset(&tmp[i], 0, sizeof(tmp[i]));
        memcpy(tmp[i].bda, s_bt_devs[i].bda, 6);
        tmp[i].rssi = s_bt_devs[i].rssi;
        uint32_t major = (s_bt_devs[i].cod & BK_BT_COD_MAJOR_DEV_BIT_MASK) >> BK_BT_COD_MAJOR_DEV_BIT_OFFSET;
        tmp[i].is_hid = (major == BK_BT_COD_MAJOR_DEV_PERIPHERAL);
        tmp[i].is_bonded = (s_bonded && memcmp(s_bond.bda, s_bt_devs[i].bda, 6) == 0);
        (void)snprintf(tmp[i].name, sizeof(tmp[i].name), "%s", s_bt_devs[i].name);
    }

    /* Sort: bonded first, then [HID/PERIPH], then named, then strongest RSSI */
    for (uint8_t i = 0U; i < cnt; ++i) {
        for (uint8_t j = (uint8_t)(i + 1U); j < cnt; ++j) {
            int score_i = (tmp[i].is_bonded ? 4000 : 0) + (tmp[i].is_hid ? 2000 : 0) +
                          (tmp[i].name[0] ? 500 : 0) + (int)tmp[i].rssi;
            int score_j = (tmp[j].is_bonded ? 4000 : 0) + (tmp[j].is_hid ? 2000 : 0) +
                          (tmp[j].name[0] ? 500 : 0) + (int)tmp[j].rssi;
            if (score_j > score_i) {
                bt_kbd_scan_item_t swap = tmp[i];
                tmp[i] = tmp[j];
                tmp[j] = swap;
            }
        }
    }

    uint8_t copy_cnt = (cnt < max_items) ? cnt : max_items;
    memcpy(out, tmp, (size_t)copy_cnt * sizeof(bt_kbd_scan_item_t));
    return copy_cnt;
}
