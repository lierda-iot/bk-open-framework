/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "bk_carplay.h"

#include <string.h>

#include "bk_port_mem.h"
#include "bk_port_os.h"

#define CP_SESS_LOCK_TIMEOUT_MS 5000U

struct bk_carplay_ctx {
    bk_port_mutex_t lock;
    bk_cp_config_t cfg;
    bk_cp_auth_provider_t auth;
    bool has_auth;
    bk_cp_status_t st;
};

static bool is_valid_transition(bk_cp_state_t cur, bk_cp_state_t next)
{
    if (next == BK_CP_STATE_DETACHED || next == BK_CP_STATE_FAULT) {
        return true;
    }
    if (cur == next) {
        return true;
    }
    switch (cur) {
    case BK_CP_STATE_ENUMERATED:
        return next == BK_CP_STATE_USBMUX;
    case BK_CP_STATE_USBMUX:
        return next == BK_CP_STATE_TRUST_PENDING || next == BK_CP_STATE_LOCKDOWN;
    case BK_CP_STATE_TRUST_PENDING:
        return next == BK_CP_STATE_LOCKDOWN;
    case BK_CP_STATE_LOCKDOWN:
        return next == BK_CP_STATE_IAP2_AUTH;
    case BK_CP_STATE_IAP2_AUTH:
        return next == BK_CP_STATE_NCM_READY;
    case BK_CP_STATE_NCM_READY:
        return next == BK_CP_STATE_SESSION;
    case BK_CP_STATE_SESSION:
        return next == BK_CP_STATE_STREAMING;
    case BK_CP_STATE_STREAMING:
        return next == BK_CP_STATE_SESSION;
    default:
        return false;
    }
}

void bk_carplay_config_default_hx8399c(bk_cp_config_t *cfg)
{
    if (cfg == NULL) {
        return;
    }
    memset(cfg, 0, sizeof(*cfg));
    /* HX8399C 1080x1920 portrait 4-lane MIPI-DSI (36 fps max):
     * Active AirPlay profile is 1024x576 (HID logical max matches). */
    cfg->display.panel_w = 1080U;
    cfg->display.panel_h = 1920U;
    cfg->display.stream_w = 1024U;
    cfg->display.stream_h = 576U;
    cfg->display.target_fps = 30U;
    cfg->display.rotation = BK_CP_ROTATE_90_CW;
    cfg->usb_vbus_gpio = 32U; /* BK7259_QFN128B_EVB_V1 USB-A VBUS enable */
    cfg->max_mode_switch_retries = 2U;
}

bk_err_t bk_carplay_create(const bk_cp_config_t *cfg, bk_carplay_t **out_handle)
{
    if (cfg == NULL || out_handle == NULL) {
        return BK_ERR_INVALID_ARG;
    }
    bk_cp_viewport_t vp;
    if (!bk_cp_display_compute_viewport(&cfg->display, &vp)) {
        return BK_ERR_INVALID_ARG;
    }

    bk_carplay_t *cp = (bk_carplay_t *)bk_port_calloc(1U, sizeof(*cp), BK_MEM_CAP_DEFAULT, "cp_ctx");
    if (cp == NULL) {
        return BK_ERR_NO_MEM;
    }
    if (bk_port_mutex_create(false, &cp->lock) != BK_OK) {
        bk_port_free(cp);
        return BK_ERR_NO_MEM;
    }
    cp->cfg = *cfg;
    cp->st.state = BK_CP_STATE_DETACHED;
    cp->st.auth_status = BK_CP_AUTH_MISSING;
    *out_handle = cp;
    return BK_OK;
}

void bk_carplay_destroy(bk_carplay_t *cp)
{
    if (cp == NULL) {
        return;
    }
    bk_port_mutex_destroy(cp->lock);
    bk_port_free(cp);
}

bk_err_t bk_carplay_set_auth_provider(bk_carplay_t *cp, const bk_cp_auth_provider_t *provider)
{
    if (cp == NULL) {
        return BK_ERR_INVALID_ARG;
    }
    if (bk_port_mutex_lock(cp->lock, CP_SESS_LOCK_TIMEOUT_MS) != BK_OK) {
        return BK_ERR_TIMEOUT;
    }
    if (provider == NULL) {
        memset(&cp->auth, 0, sizeof(cp->auth));
        cp->has_auth = false;
        cp->st.auth_status = BK_CP_AUTH_MISSING;
        (void)bk_port_mutex_unlock(cp->lock);
        return BK_OK;
    }
    if (provider->get_status == NULL ||
        provider->get_certificate == NULL ||
        provider->sign_challenge == NULL) {
        (void)bk_port_mutex_unlock(cp->lock);
        return BK_ERR_INVALID_ARG;
    }
    cp->auth = *provider;
    cp->has_auth = true;
    cp->st.auth_status = cp->auth.get_status(cp->auth.ctx);
    (void)bk_port_mutex_unlock(cp->lock);
    return BK_OK;
}

bk_cp_auth_status_t bk_carplay_get_auth_status(const bk_carplay_t *cp)
{
    if (cp == NULL) {
        return BK_CP_AUTH_MISSING;
    }
    if (bk_port_mutex_lock(cp->lock, CP_SESS_LOCK_TIMEOUT_MS) != BK_OK) {
        return BK_CP_AUTH_MISSING;
    }
    bk_cp_auth_status_t st = cp->st.auth_status;
    (void)bk_port_mutex_unlock(cp->lock);
    return st;
}

bk_err_t bk_carplay_on_usb_attach(bk_carplay_t *cp,
                                  uint16_t vid,
                                  uint16_t pid,
                                  const uint8_t *raw_config_desc,
                                  size_t raw_config_len,
                                  uint32_t *out_generation)
{
    (void)pid;
    if (cp == NULL) {
        return BK_ERR_INVALID_ARG;
    }
    if (vid != BK_CARPLAY_APPLE_VID) {
        return BK_ERR_NOT_SUPPORTED;
    }

    if (bk_port_mutex_lock(cp->lock, CP_SESS_LOCK_TIMEOUT_MS) != BK_OK) {
        return BK_ERR_TIMEOUT;
    }

    cp->st.generation++;
    cp->st.attach_count++;
    cp->st.usb_eps_valid = false;
    memset(&cp->st.usb_eps, 0, sizeof(cp->st.usb_eps));

    if (cp->has_auth) {
        cp->st.auth_status = cp->auth.get_status(cp->auth.ctx);
    } else {
        cp->st.auth_status = BK_CP_AUTH_MISSING;
    }

    uint32_t gen = cp->st.generation;
    if (out_generation != NULL) {
        *out_generation = gen;
    }

    bk_cp_state_t prev = cp->st.state;
    cp->st.state = BK_CP_STATE_ENUMERATED;
    bk_cp_state_cb_t cb = cp->cfg.on_state_change;
    void *uctx = cp->cfg.user_ctx;

    bk_err_t ret = BK_ERR_NOT_FOUND;
    bk_cp_state_t final_state = BK_CP_STATE_ENUMERATED;

    if (raw_config_desc != NULL && raw_config_len >= 9U &&
        bk_cp_usb_scan_config(raw_config_desc, raw_config_len, &cp->st.usb_eps)) {
        cp->st.usb_eps_valid = true;
        cp->st.mode_switch_attempts = 0U;
        cp->st.state = BK_CP_STATE_USBMUX;
        final_state = BK_CP_STATE_USBMUX;
        ret = BK_OK;
    } else {
        if (cp->cfg.max_mode_switch_retries > 0U &&
            cp->st.mode_switch_attempts >= cp->cfg.max_mode_switch_retries) {
            ret = BK_ERR_TIMEOUT;
        } else {
            cp->st.mode_switch_attempts++;
            ret = BK_ERR_NOT_FOUND;
        }
    }

    (void)bk_port_mutex_unlock(cp->lock);

    if (cb != NULL && prev != final_state) {
        cb(prev, final_state, gen, uctx);
    }
    return ret;
}

bk_err_t bk_carplay_on_usb_detach(bk_carplay_t *cp)
{
    if (cp == NULL) {
        return BK_ERR_INVALID_ARG;
    }
    if (bk_port_mutex_lock(cp->lock, CP_SESS_LOCK_TIMEOUT_MS) != BK_OK) {
        return BK_ERR_TIMEOUT;
    }
    bk_cp_state_t prev = cp->st.state;
    uint32_t gen = cp->st.generation;
    bk_cp_state_cb_t cb = cp->cfg.on_state_change;
    void *uctx = cp->cfg.user_ctx;

    cp->st.detach_count++;
    cp->st.mode_switch_attempts = 0U;
    cp->st.usb_eps_valid = false;
    memset(&cp->st.usb_eps, 0, sizeof(cp->st.usb_eps));
    cp->st.state = BK_CP_STATE_DETACHED;
    (void)bk_port_mutex_unlock(cp->lock);

    if (cb != NULL && prev != BK_CP_STATE_DETACHED) {
        cb(prev, BK_CP_STATE_DETACHED, gen, uctx);
    }
    return BK_OK;
}

bk_err_t bk_carplay_advance_state(bk_carplay_t *cp,
                                  uint32_t generation,
                                  bk_cp_state_t target_state)
{
    if (cp == NULL) {
        return BK_ERR_INVALID_ARG;
    }
    if (bk_port_mutex_lock(cp->lock, CP_SESS_LOCK_TIMEOUT_MS) != BK_OK) {
        return BK_ERR_TIMEOUT;
    }
    if (generation == 0U || generation != cp->st.generation) {
        cp->st.stale_events_ignored++;
        (void)bk_port_mutex_unlock(cp->lock);
        return BK_ERR_INVALID_STATE;
    }
    if (cp->st.state == BK_CP_STATE_DETACHED || cp->st.state == BK_CP_STATE_FAULT) {
        (void)bk_port_mutex_unlock(cp->lock);
        return BK_ERR_INVALID_STATE;
    }
    if (!is_valid_transition(cp->st.state, target_state)) {
        (void)bk_port_mutex_unlock(cp->lock);
        return BK_ERR_INVALID_STATE;
    }

    if (target_state == BK_CP_STATE_IAP2_AUTH &&
        (!cp->has_auth || cp->st.auth_status == BK_CP_AUTH_MISSING)) {
        (void)bk_port_mutex_unlock(cp->lock);
        return BK_ERR_NOT_FOUND;
    }
    if ((target_state == BK_CP_STATE_SESSION || target_state == BK_CP_STATE_STREAMING) &&
        cp->st.auth_status != BK_CP_AUTH_ACCEPTED) {
        (void)bk_port_mutex_unlock(cp->lock);
        return BK_ERR_INVALID_STATE;
    }

    bk_cp_state_t prev = cp->st.state;
    cp->st.state = target_state;
    bk_cp_state_cb_t cb = cp->cfg.on_state_change;
    void *uctx = cp->cfg.user_ctx;
    (void)bk_port_mutex_unlock(cp->lock);

    if (cb != NULL && prev != target_state) {
        cb(prev, target_state, generation, uctx);
    }
    return BK_OK;
}

bk_err_t bk_carplay_report_auth_result(bk_carplay_t *cp, uint32_t generation, bool accepted)
{
    if (cp == NULL) {
        return BK_ERR_INVALID_ARG;
    }
    if (bk_port_mutex_lock(cp->lock, CP_SESS_LOCK_TIMEOUT_MS) != BK_OK) {
        return BK_ERR_TIMEOUT;
    }
    if (generation == 0U || generation != cp->st.generation) {
        cp->st.stale_events_ignored++;
        (void)bk_port_mutex_unlock(cp->lock);
        return BK_ERR_INVALID_STATE;
    }
    if (!cp->has_auth) {
        cp->st.auth_status = BK_CP_AUTH_MISSING;
        (void)bk_port_mutex_unlock(cp->lock);
        return BK_ERR_NOT_FOUND;
    }
    cp->st.auth_status = accepted ? BK_CP_AUTH_ACCEPTED : BK_CP_AUTH_REJECTED;
    bk_cp_state_t prev = cp->st.state;
    bk_cp_state_t next = prev;
    if (accepted && prev == BK_CP_STATE_IAP2_AUTH) {
        cp->st.state = BK_CP_STATE_NCM_READY;
        next = BK_CP_STATE_NCM_READY;
    }
    bk_cp_state_cb_t cb = cp->cfg.on_state_change;
    void *uctx = cp->cfg.user_ctx;
    (void)bk_port_mutex_unlock(cp->lock);

    if (cb != NULL && prev != next) {
        cb(prev, next, generation, uctx);
    }
    return BK_OK;
}

bk_err_t bk_carplay_report_fault(bk_carplay_t *cp, uint32_t generation)
{
    if (cp == NULL) {
        return BK_ERR_INVALID_ARG;
    }
    if (bk_port_mutex_lock(cp->lock, CP_SESS_LOCK_TIMEOUT_MS) != BK_OK) {
        return BK_ERR_TIMEOUT;
    }
    if (generation == 0U || generation != cp->st.generation) {
        cp->st.stale_events_ignored++;
        (void)bk_port_mutex_unlock(cp->lock);
        return BK_ERR_INVALID_STATE;
    }
    bk_cp_state_t prev = cp->st.state;
    cp->st.state = BK_CP_STATE_FAULT;
    bk_cp_state_cb_t cb = cp->cfg.on_state_change;
    void *uctx = cp->cfg.user_ctx;
    (void)bk_port_mutex_unlock(cp->lock);

    if (cb != NULL && prev != BK_CP_STATE_FAULT) {
        cb(prev, BK_CP_STATE_FAULT, generation, uctx);
    }
    return BK_OK;
}

bk_err_t bk_carplay_get_status(const bk_carplay_t *cp, bk_cp_status_t *out_status)
{
    if (cp == NULL || out_status == NULL) {
        return BK_ERR_INVALID_ARG;
    }
    if (bk_port_mutex_lock(cp->lock, CP_SESS_LOCK_TIMEOUT_MS) != BK_OK) {
        return BK_ERR_TIMEOUT;
    }
    *out_status = cp->st;
    (void)bk_port_mutex_unlock(cp->lock);
    return BK_OK;
}

const char *bk_carplay_state_name(bk_cp_state_t state)
{
    switch (state) {
    case BK_CP_STATE_DETACHED:      return "DETACHED";
    case BK_CP_STATE_ENUMERATED:    return "ENUMERATED";
    case BK_CP_STATE_USBMUX:        return "USBMUX";
    case BK_CP_STATE_TRUST_PENDING: return "TRUST_PENDING";
    case BK_CP_STATE_LOCKDOWN:      return "LOCKDOWN";
    case BK_CP_STATE_IAP2_AUTH:     return "IAP2_AUTH";
    case BK_CP_STATE_NCM_READY:     return "NCM_READY";
    case BK_CP_STATE_SESSION:       return "SESSION";
    case BK_CP_STATE_STREAMING:     return "STREAMING";
    case BK_CP_STATE_FAULT:         return "FAULT";
    default:                        return "UNKNOWN";
    }
}

const char *bk_carplay_auth_status_name(bk_cp_auth_status_t status)
{
    switch (status) {
    case BK_CP_AUTH_MISSING:  return "MISSING";
    case BK_CP_AUTH_READY:    return "READY";
    case BK_CP_AUTH_REJECTED: return "REJECTED";
    case BK_CP_AUTH_ACCEPTED: return "ACCEPTED";
    default:                  return "UNKNOWN";
    }
}
