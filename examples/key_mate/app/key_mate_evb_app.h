/* SPDX-License-Identifier: Apache-2.0 */
#ifndef KEY_MATE_EVB_APP_H
#define KEY_MATE_EVB_APP_H

#ifdef __cplusplus
extern "C" {
#endif

/* Entry point for bk7259_qfn128b_evb_v1 Dual-SPI USB Low-Speed passive keyboard sniffer app.
 * Compiled and invoked only when KEY_MATE_EVB_LS_SNIFFER != 0. */
int key_mate_evb_app_start(void);

#ifdef __cplusplus
}
#endif

#endif /* KEY_MATE_EVB_APP_H */
