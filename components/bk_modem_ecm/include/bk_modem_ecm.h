/* SPDX-License-Identifier: Apache-2.0 */
#ifndef BK_OPEN_FRAMEWORK_BK_MODEM_ECM_H
#define BK_OPEN_FRAMEWORK_BK_MODEM_ECM_H

#include "modem_ecm.h"

#ifdef __cplusplus
extern "C" {
#endif

/* Canonical bk_modem_ecm_* namespace aliases for legacy modem_ecm_* symbols */
typedef modem_event_t bk_modem_ecm_event_t;
typedef modem_signal_t bk_modem_ecm_signal_t;
typedef modem_event_cb_t bk_modem_ecm_event_cb_t;
typedef modem_ecm_hooks_t bk_modem_ecm_hooks_t;
typedef modem_profile_t bk_modem_ecm_profile_t;

#define bk_modem_ecm_init                  modem_ecm_init
#define bk_modem_ecm_configure_hooks       modem_ecm_configure_hooks
#define bk_modem_ecm_start                 modem_ecm_start
#define bk_modem_ecm_stop                  modem_ecm_stop
#define bk_modem_ecm_deinit                modem_ecm_deinit
#define bk_modem_ecm_is_online             modem_ecm_is_online
#define bk_modem_ecm_get_ip                modem_ecm_get_ip
#define bk_modem_ecm_get_signal            modem_ecm_get_signal
#define bk_modem_ecm_get_generation        modem_ecm_get_generation
#define bk_modem_ecm_notify_enumerated     modem_ecm_notify_enumerated
#define bk_modem_ecm_notify_dhcp_bound     modem_ecm_notify_dhcp_bound
#define bk_modem_ecm_notify_dhcp_bound_gen modem_ecm_notify_dhcp_bound_gen
#define bk_modem_ecm_notify_link_lost      modem_ecm_notify_link_lost
#define bk_modem_ecm_notify_probe_result   modem_ecm_notify_probe_result
#define bk_modem_ecm_cfg_apply             modem_ecm_cfg_apply
#define bk_modem_ecm_monitor_poll_once     modem_monitor_poll_once

#ifdef __cplusplus
}
#endif

#endif /* BK_OPEN_FRAMEWORK_BK_MODEM_ECM_H */
