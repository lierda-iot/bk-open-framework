/* SPDX-License-Identifier: Apache-2.0 */
/*
 * Provisioning port contract for the ble_wifi_provision example.
 *
 * The example core (prov_app_task in ap_main.c) owns the lifecycle, the
 * request queue, the CLI and the bk_net state bridge. Everything that differs
 * between SDKs (who hosts the provisioning session, how credentials are
 * persisted, which transport is used) lives behind this port.
 *
 * Exactly one port implementation is compiled into an image; the build
 * selects it from CMakeLists.txt. The core never checks CONFIG_* symbols and
 * never knows which port is compiled.
 */
#ifndef BK_OF_EXAMPLE_BLE_WIFI_PROVISION_PORT_H
#define BK_OF_EXAMPLE_BLE_WIFI_PROVISION_PORT_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include "bk_of_net.h"

#ifdef __cplusplus
extern "C" {
#endif

#define PROV_IPV4_STR_MAX 16U

typedef struct {
    char ssid[BK_NET_MAX_SSID_LEN + 1U];
    char psk[BK_NET_MAX_PSK_LEN + 1U];
} prov_cred_t;

typedef enum {
    PROV_EVT_SESSION_STARTED = 1, /* provisioning transport is active (advertising / listening) */
    PROV_EVT_CREDENTIAL,          /* credential to use: received from the user, or restored at boot */
    PROV_EVT_LINK_UP,             /* IPv4 bound; u.link_up.ip may be empty when the port cannot tell */
    PROV_EVT_LINK_DOWN,           /* link down or failed; u.link_down.reason classifies it */
} prov_evt_type_t;

typedef enum {
    PROV_DOWN_LOST = 0, /* transient disconnect / timeout: bk_net backs off and retries */
    PROV_DOWN_AUTH,     /* authentication failure: bk_net enters terminal AUTH_FAILED */
} prov_down_reason_t;

typedef struct {
    prov_evt_type_t type;
    union {
        prov_cred_t cred;
        struct {
            char ip[PROV_IPV4_STR_MAX];
        } link_up;
        struct {
            prov_down_reason_t reason;
        } link_down;
    } u;
} prov_event_t;

/*
 * Port callback into the core. It is invoked from arbitrary SDK callback
 * contexts (BLE, Wi-Fi, netif); implementations must only hand the event off
 * to the core and must not call back into the port.
 */
typedef void (*prov_event_cb_t)(const prov_event_t *evt, void *ctx);

typedef struct prov_port {
    const char *name;

    /* One-time setup. Registers SDK callbacks and prepares the transport. */
    bk_err_t (*init)(prov_event_cb_t on_event, void *ctx);

    /* Boot-time restore: reconnect with saved credentials if any, otherwise
     * enter provisioning (advertise + PROV_EVT_SESSION_STARTED). May emit
     * events synchronously. */
    bk_err_t (*resume)(void);

    /* Enter provisioning explicitly (CLI prov_start, after prov_erase). */
    bk_err_t (*start)(void);

    /* Connect the station with the credential carried by PROV_EVT_CREDENTIAL.
     * Optional: NULL when the SDK hosts the session and never emits that event. */
    bk_err_t (*apply_credential)(const prov_cred_t *cred);

    /* Report the provisioning result to the peer (success with IP, or failure).
     * Optional: NULL when the SDK reports by itself. A port may also persist
     * the credential here on success. Called from the core task. */
    bk_err_t (*report)(bool ok, const char *ip_or_null);

    /* Optional reaction to a terminal authentication failure, called from
     * the core task right after report(false). Ports whose SDK retries a
     * rejected credential on its own use this hook to stop that retry loop
     * (and return to a state where the peer can provision again). NULL when
     * the SDK already stops on its own. */
    bk_err_t (*on_auth_failure)(void);

    /* Drop saved credentials and stop any own station connection. */
    bk_err_t (*erase)(void);

    /* Append port-specific diagnostics for the prov_status CLI. */
    int (*describe)(char *buf, size_t len);
} prov_port_t;

/* The port baked into this image. Defined by exactly one prov_port_*.c. */
extern const prov_port_t g_prov_port;

#ifdef __cplusplus
}
#endif

#endif /* BK_OF_EXAMPLE_BLE_WIFI_PROVISION_PORT_H */
