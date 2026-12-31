/* SPDX-License-Identifier: Apache-2.0 */
#ifndef VIDEO_PUSH_PLAYER_H
#define VIDEO_PUSH_PLAYER_H

#include <stdbool.h>
#include <stdint.h>
#include "bk_err.h"
#include "bk_video_push.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef void (*vp_on_frame_nv12_cb_t)(const uint8_t *nv12,
                                      uint32_t width,
                                      uint32_t height,
                                      uint64_t pts_ms,
                                      void *user_ctx);

typedef void (*vp_on_state_cb_t)(const bk_push_status_t *status, void *user_ctx);

typedef struct {
    vp_on_frame_nv12_cb_t on_frame;
    vp_on_state_cb_t on_state;
    void *user_ctx;
} vp_player_cfg_t;

bk_err_t vp_player_init(const vp_player_cfg_t *cfg);
bk_err_t vp_player_start_url(uint32_t session, const char *url);
bk_err_t vp_player_handle_ctl(bk_push_ctl_act_t act, int32_t value);
void vp_player_stop(void);
void vp_player_tick_status(void);

#ifdef __cplusplus
}
#endif

#endif /* VIDEO_PUSH_PLAYER_H */
