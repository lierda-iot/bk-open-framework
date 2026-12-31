/* SPDX-License-Identifier: Apache-2.0 */
/*
 * ble_wifi_provision example.
 *
 * main() is the thin SDK entry: bk_init() plus creating the example task.
 * prov_app_task() is the port-agnostic core: it creates the framework
 * plumbing (board caps, storage, event loop, bk_net), drives the
 * provisioning port, bridges port events into the bk_net FSM and owns the
 * CLI. The core must not include any SDK provisioning header and must not
 * test CONFIG_* symbols; SDK differences live behind prov_port.h.
 */
#include <stdio.h>
#include <string.h>

#include <components/system.h>
#include <os/os.h>
#include <components/log.h>
#include <bk_private/bk_init.h>
#include <bk_private/bk_cli.h>

#include "prov_port.h"

#include "bk_board.h"
#include "bk_core_event.h"
#include "bk_of_net.h"
#include "bk_kv_storage.h"

#define TAG "ex_ble_prov"
#define LOGI(...) BK_LOGI(TAG, ##__VA_ARGS__)
#define LOGE(...) BK_LOGE(TAG, ##__VA_ARGS__)

typedef enum {
    PROV_APP_MSG_PORT_EVT = 1, /* normalized event from the provisioning port */
    PROV_APP_MSG_START = 2,    /* CLI prov_start */
    PROV_APP_MSG_ERASE = 3,    /* CLI prov_erase */
} prov_app_msg_type_t;

typedef struct {
    prov_app_msg_type_t type;
    prov_event_t evt;
} prov_app_msg_t;

static bk_net_handle_t s_net = NULL;
static beken_queue_t s_msg_queue = NULL;
static prov_cred_t s_active_cred;

/* Backoff reconnect state, touched only from prov_app_task(). */
static bool s_retry_pending = false;
static uint32_t s_retry_deadline_ms = 0;

static void cancel_retry(void)
{
    s_retry_pending = false;
}

/*
 * bk_net enters DISCONNECTED_BACKOFF on a non-auth link loss and exposes the
 * next delay via bk_net_get_next_backoff_ms() (1s..30s); the core is the one
 * that owns the timer and re-applies the last good credential. Ports whose
 * SDK reconnects on its own (apply_credential == NULL, e.g. AVDK) skip this.
 */
static void schedule_retry(void)
{
    if (s_net == NULL || g_prov_port.apply_credential == NULL ||
        s_active_cred.ssid[0] == '\0') {
        s_retry_pending = false;
        return;
    }
    uint32_t delay_ms = bk_net_get_next_backoff_ms(s_net);
    s_retry_deadline_ms = rtos_get_time() + delay_ms;
    s_retry_pending = true;
    LOGI("link lost, reconnect scheduled in %u ms\r\n", (unsigned)delay_ms);
}

static void do_retry(void)
{
    if (s_net == NULL || g_prov_port.apply_credential == NULL ||
        s_active_cred.ssid[0] == '\0') {
        return;
    }
    LOGI("backoff retry: connecting ssid=%s\r\n", s_active_cred.ssid);
    bk_err_t rc = bk_net_connect(s_net);
    if (rc != BK_OK) {
        LOGE("bk_net_connect failed rc=%d\r\n", rc);
    }
    rc = g_prov_port.apply_credential(&s_active_cred);
    if (rc != BK_OK) {
        LOGE("retry apply_credential failed rc=%d, rescheduling\r\n", rc);
        (void)bk_net_notify_link_lost(s_net, false);
        schedule_retry();
    }
}

static void on_net_event(const bk_event_msg_t *evt, void *ctx)
{
    (void)ctx;
    if (evt == NULL || evt->family_id != BK_EVENT_FAMILY_NET) {
        return;
    }
    int32_t state = -1;
    if (evt->payload != NULL && evt->payload_len == sizeof(state)) {
        state = *(const int32_t *)evt->payload;
    }
    LOGI("bk_net event id=%d state=%d\r\n", evt->event_id, state);
}

static void push_msg(const prov_app_msg_t *msg)
{
    if (s_msg_queue == NULL) {
        return;
    }
    if (rtos_push_to_queue(&s_msg_queue, (void *)msg, BEKEN_NO_WAIT) != BK_OK) {
        LOGE("prov message queue full, drop type=%d\r\n", (int)msg->type);
    }
}

/* Port callback: only enqueue, never touch bk_net or the port from here. */
static void on_port_event(const prov_event_t *evt, void *ctx)
{
    (void)ctx;
    if (evt == NULL) {
        return;
    }
    prov_app_msg_t msg;
    memset(&msg, 0, sizeof(msg));
    msg.type = PROV_APP_MSG_PORT_EVT;
    msg.evt = *evt;
    push_msg(&msg);
}

static bool parse_ipv4_be(const char *ip_str, uint32_t *out_be)
{
    unsigned int a = 0, b = 0, c = 0, d = 0;
    char tail = 0;

    if (ip_str == NULL || out_be == NULL) {
        return false;
    }
    if (sscanf(ip_str, "%u.%u.%u.%u%c", &a, &b, &c, &d, &tail) != 4) {
        return false;
    }
    if (a > 255U || b > 255U || c > 255U || d > 255U) {
        return false;
    }
    *out_be = ((uint32_t)a << 24) | ((uint32_t)b << 16) | ((uint32_t)c << 8) | (uint32_t)d;
    return true;
}

static void handle_port_event(const prov_event_t *evt)
{
    switch (evt->type) {
    case PROV_EVT_SESSION_STARTED:
        if (s_net != NULL) {
            (void)bk_net_start_provisioning(s_net);
        }
        break;

    case PROV_EVT_CREDENTIAL:
        cancel_retry();
        s_active_cred = evt->u.cred;
        if (s_net != NULL) {
            (void)bk_net_complete_provisioning(s_net, evt->u.cred.ssid, evt->u.cred.psk);
        }
        if (g_prov_port.apply_credential != NULL) {
            (void)g_prov_port.apply_credential(&evt->u.cred);
        }
        break;

    case PROV_EVT_LINK_UP: {
        uint32_t ip_be = 0;
        if (!parse_ipv4_be(evt->u.link_up.ip, &ip_be)) {
            LOGE("LINK_UP with invalid ip '%s'\r\n", evt->u.link_up.ip);
            if (s_net != NULL) {
                (void)bk_net_notify_link_lost(s_net, false);
            }
            schedule_retry();
            break;
        }
        cancel_retry();
        LOGI("PASS: example ble_wifi_provision got ip=%s\r\n", evt->u.link_up.ip);
        if (s_net != NULL) {
            (void)bk_net_notify_dhcp_bound(s_net, ip_be);
        }
        if (g_prov_port.report != NULL) {
            (void)g_prov_port.report(true, evt->u.link_up.ip);
        }
        break;
    }

    case PROV_EVT_LINK_DOWN: {
        bool auth_failure = (evt->u.link_down.reason == PROV_DOWN_AUTH);
        if (s_net != NULL) {
            (void)bk_net_notify_link_lost(s_net, auth_failure);
        }
        if (auth_failure) {
            cancel_retry();
            if (g_prov_port.report != NULL) {
                (void)g_prov_port.report(false, NULL);
            }
            if (g_prov_port.on_auth_failure != NULL) {
                (void)g_prov_port.on_auth_failure();
            }
        } else {
            schedule_retry();
        }
        break;
    }

    default:
        break;
    }
}

static void handle_command(const prov_app_msg_t *msg)
{
    switch (msg->type) {
    case PROV_APP_MSG_START:
        LOGI("prov_start requested\r\n");
        if (g_prov_port.start != NULL) {
            (void)g_prov_port.start();
        }
        break;

    case PROV_APP_MSG_ERASE:
        LOGI("prov_erase requested\r\n");
        cancel_retry();
        if (g_prov_port.erase != NULL) {
            (void)g_prov_port.erase();
        }
        memset(&s_active_cred, 0, sizeof(s_active_cred));
        if (s_net != NULL) {
            (void)bk_net_factory_reset(s_net);
        }
        if (g_prov_port.start != NULL) {
            (void)g_prov_port.start();
        }
        LOGI("credential erased, provisioning restarted\r\n");
        break;

    default:
        break;
    }
}

static void prov_status_cmd(char *buf, int len, int argc, char **argv)
{
    char port_info[160] = {0};
    (void)buf;
    (void)len;
    (void)argc;
    (void)argv;

    if (g_prov_port.describe != NULL) {
        (void)g_prov_port.describe(port_info, sizeof(port_info));
    }
    LOGI("bk_net state=%d active_ssid=%s port=%s\r\n",
         s_net ? (int)bk_net_get_state(s_net) : -1,
         s_active_cred.ssid,
         g_prov_port.name);
    if (port_info[0] != '\0') {
        LOGI("prov port: %s\r\n", port_info);
    }
}

static void send_simple_cmd(prov_app_msg_type_t type)
{
    prov_app_msg_t msg;
    memset(&msg, 0, sizeof(msg));
    msg.type = type;
    push_msg(&msg);
}

static void prov_start_cmd(char *buf, int len, int argc, char **argv)
{
    (void)buf;
    (void)len;
    (void)argc;
    (void)argv;
    send_simple_cmd(PROV_APP_MSG_START);
}

static void prov_erase_cmd(char *buf, int len, int argc, char **argv)
{
    (void)buf;
    (void)len;
    (void)argc;
    (void)argv;
    send_simple_cmd(PROV_APP_MSG_ERASE);
}

static const struct cli_command s_prov_cmds[] = {
    {"prov_status", "show bk_net and provisioning port state", prov_status_cmd},
    {"prov_start", "enter provisioning mode", prov_start_cmd},
    {"prov_erase", "erase saved credentials and restart provisioning", prov_erase_cmd},
};

static void prov_app_task(void *arg)
{
    (void)arg;
    bk_storage_handle_t storage = NULL;
    bk_event_loop_handle_t loop = NULL;
    uint32_t sub = 0;

    if (bk_board_init(BK_BOARD_PROFILE_MINIMAL) != BK_OK ||
        bk_board_require_cap(BK_BOARD_CAP_WIFI_STA, false) != BK_OK ||
        bk_board_require_cap(BK_BOARD_CAP_BLE_PROV, false) != BK_OK) {
        LOGE("board init/cap check failed\r\n");
        goto out;
    }

    if (bk_storage_open(NULL, &storage) != BK_OK) {
        LOGE("bk_storage_open failed\r\n");
        goto out;
    }

    bk_event_loop_config_t ev_cfg = {
        .queue_depth = 8,
        .worker_stack_size = 4096,
        .worker_name = "ble_prov_evt",
    };
    if (bk_event_loop_create(&ev_cfg, &loop) != BK_OK) {
        LOGE("bk_event_loop_create failed\r\n");
        goto out;
    }

    (void)bk_event_subscribe(loop, BK_EVENT_FAMILY_NET, BK_EVENT_ANY_ID, on_net_event, NULL, &sub);

    bk_net_config_t net_cfg = {
        .event_loop = loop,
        .storage = storage,
        .sntp_timeout_ms = 5000,
    };
    if (bk_net_create(&net_cfg, &s_net) != BK_OK) {
        LOGE("bk_net_create failed\r\n");
        goto out;
    }

    if (rtos_init_queue(&s_msg_queue, "ble_prov_q", sizeof(prov_app_msg_t), 4) != BK_OK) {
        LOGE("rtos_init_queue failed\r\n");
        goto out;
    }

    if (g_prov_port.init == NULL || g_prov_port.init(on_port_event, NULL) != BK_OK) {
        LOGE("provisioning port %s init failed\r\n", g_prov_port.name);
        goto out;
    }

    (void)cli_register_commands(s_prov_cmds, sizeof(s_prov_cmds) / sizeof(s_prov_cmds[0]));

    if (g_prov_port.resume != NULL) {
        (void)g_prov_port.resume();
    }

    LOGI("PASS: example ble_wifi_provision (port=%s, bk_net FSM ready)\r\n", g_prov_port.name);

    for (;;) {
        prov_app_msg_t msg;
        uint32_t wait_ms = BEKEN_WAIT_FOREVER;
        if (s_retry_pending) {
            int32_t remain = (int32_t)(s_retry_deadline_ms - rtos_get_time());
            wait_ms = (remain > 0) ? (uint32_t)remain : 0U;
        }
        if (rtos_pop_from_queue(&s_msg_queue, &msg, wait_ms) == BK_OK) {
            if (msg.type == PROV_APP_MSG_PORT_EVT) {
                handle_port_event(&msg.evt);
            } else {
                handle_command(&msg);
            }
        }
        if (s_retry_pending &&
            (int32_t)(s_retry_deadline_ms - rtos_get_time()) <= 0) {
            s_retry_pending = false;
            do_retry();
        }
    }

out:
    rtos_delete_thread(NULL);
}

int main(void)
{
    bk_init();

    beken_thread_t thread = NULL;
    if (rtos_create_thread(&thread, BEKEN_DEFAULT_WORKER_PRIORITY, "ex_ble_prov",
                           (beken_thread_function_t)prov_app_task, 8192, NULL) != BK_OK) {
        LOGE("create ex_ble_prov task failed\r\n");
        return -1;
    }
    return 0;
}
