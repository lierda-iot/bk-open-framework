/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "bk_carplay_display.h"

#include <string.h>

static bool is_valid_cfg(const bk_cp_display_cfg_t *cfg)
{
    if (cfg == NULL) {
        return false;
    }
    if (cfg->panel_w == 0U || cfg->panel_h == 0U ||
        cfg->stream_w == 0U || cfg->stream_h == 0U) {
        return false;
    }
    return cfg->rotation == BK_CP_ROTATE_0 ||
           cfg->rotation == BK_CP_ROTATE_90_CW ||
           cfg->rotation == BK_CP_ROTATE_180 ||
           cfg->rotation == BK_CP_ROTATE_270_CW;
}

bool bk_cp_display_compute_viewport(const bk_cp_display_cfg_t *cfg, bk_cp_viewport_t *out)
{
    if (!is_valid_cfg(cfg) || out == NULL) {
        return false;
    }
    memset(out, 0, sizeof(*out));

    if (cfg->rotation == BK_CP_ROTATE_90_CW || cfg->rotation == BK_CP_ROTATE_270_CW) {
        out->logical_w = cfg->panel_h;
        out->logical_h = cfg->panel_w;
    } else {
        out->logical_w = cfg->panel_w;
        out->logical_h = cfg->panel_h;
    }

    /* Aspect-preserving fit of stream (stream_w x stream_h) inside logical (logical_w x logical_h). */
    uint64_t lhs = (uint64_t)cfg->stream_w * (uint64_t)out->logical_h;
    uint64_t rhs = (uint64_t)out->logical_w * (uint64_t)cfg->stream_h;

    if (lhs >= rhs) {
        /* Stream is wider than or equal to logical screen: fit width, letterbox top/bottom. */
        out->content_w = out->logical_w;
        out->content_h = (uint16_t)(((uint64_t)out->logical_w * cfg->stream_h) / cfg->stream_w);
    } else {
        /* Stream is taller than logical screen: fit height, pillarbox left/right. */
        out->content_h = out->logical_h;
        out->content_w = (uint16_t)(((uint64_t)out->logical_h * cfg->stream_w) / cfg->stream_h);
    }

    if (out->content_w == 0U) {
        out->content_w = 1U;
    }
    if (out->content_h == 0U) {
        out->content_h = 1U;
    }

    out->offset_x = (uint16_t)((out->logical_w - out->content_w) / 2U);
    out->offset_y = (uint16_t)((out->logical_h - out->content_h) / 2U);
    return true;
}

void bk_cp_display_estimate_psram(const bk_cp_display_cfg_t *cfg,
                                  uint8_t fb_count,
                                  size_t queue_budget_bytes,
                                  bk_cp_psram_budget_t *out)
{
    if (out == NULL) {
        return;
    }
    memset(out, 0, sizeof(*out));
    if (!is_valid_cfg(cfg)) {
        return;
    }

    /* Compressed ARGB8888 DEC_HV (VG_LITE_DEC_HV_SAMPLE): 4 * (W_aligned/4) * H
     * == W_aligned * H. Matches bk_cp_video_hw strip+HPDMA DPU path. */
    size_t aligned_w = ((size_t)cfg->panel_w + 15U) & ~(size_t)15U;
    out->display_fb_bytes = aligned_w * (size_t)cfg->panel_h;
    out->display_total_bytes = out->display_fb_bytes * (size_t)(fb_count == 0U ? 1U : fb_count);

    /* H.264 VPU NV12 DPB estimate: 4 frames x (W * H * 3 / 2) */
    size_t nv12_frame = ((size_t)cfg->stream_w * (size_t)cfg->stream_h * 3U) / 2U;
    out->vpu_dpb_bytes = nv12_frame * 4U;

    out->stream_queue_bytes = queue_budget_bytes;
    out->total_estimated_bytes = out->display_total_bytes + out->vpu_dpb_bytes + out->stream_queue_bytes;

    /* Leave >= 1.5 MiB for lwIP, mbedTLS, audio rings, and OS stacks inside 16 MiB PSRAM. */
    const size_t safe_16mb_limit = (14U * 1024U * 1024U) + (512U * 1024U);
    out->fits_16mb_psram = (out->total_estimated_bytes <= safe_16mb_limit);
}

bool bk_cp_display_map_touch(const bk_cp_display_cfg_t *cfg,
                             uint16_t panel_x,
                             uint16_t panel_y,
                             bool pressed,
                             bool *in_out_dragging,
                             bk_cp_touch_point_t *out_point)
{
    if (!is_valid_cfg(cfg) || in_out_dragging == NULL || out_point == NULL) {
        return false;
    }

    bk_cp_viewport_t vp;
    if (!bk_cp_display_compute_viewport(cfg, &vp)) {
        return false;
    }

    /* Clamp raw panel input to physical panel bounds */
    uint16_t px = (panel_x >= cfg->panel_w) ? (uint16_t)(cfg->panel_w - 1U) : panel_x;
    uint16_t py = (panel_y >= cfg->panel_h) ? (uint16_t)(cfg->panel_h - 1U) : panel_y;

    /* Transform physical panel coordinates into logical post-rotation coordinates */
    int32_t lx = 0;
    int32_t ly = 0;
    switch (cfg->rotation) {
    case BK_CP_ROTATE_0:
        lx = (int32_t)px;
        ly = (int32_t)py;
        break;
    case BK_CP_ROTATE_90_CW:
        /* Physical (px, py) on portrait 1080x1920 -> landscape 1920x1080 rotated 90 deg CW:
         * top-left of landscape corresponds to (panel_w - 1, 0) on portrait. */
        lx = (int32_t)py;
        ly = (int32_t)(cfg->panel_w - 1U) - (int32_t)px;
        break;
    case BK_CP_ROTATE_180:
        lx = (int32_t)(cfg->panel_w - 1U) - (int32_t)px;
        ly = (int32_t)(cfg->panel_h - 1U) - (int32_t)py;
        break;
    case BK_CP_ROTATE_270_CW:
        lx = (int32_t)(cfg->panel_h - 1U) - (int32_t)py;
        ly = (int32_t)px;
        break;
    default:
        return false;
    }

    bool inside = (lx >= (int32_t)vp.offset_x &&
                   lx < (int32_t)(vp.offset_x + vp.content_w) &&
                   ly >= (int32_t)vp.offset_y &&
                   ly < (int32_t)(vp.offset_y + vp.content_h));

    if (!(*in_out_dragging)) {
        if (!pressed || !inside) {
            return false;
        }
        *in_out_dragging = true;
    }

    /* Clamp into active content rectangle (preserves smooth drag & guaranteed release) */
    int32_t rel_x = lx - (int32_t)vp.offset_x;
    int32_t rel_y = ly - (int32_t)vp.offset_y;
    if (rel_x < 0) {
        rel_x = 0;
    } else if (rel_x >= (int32_t)vp.content_w) {
        rel_x = (int32_t)vp.content_w - 1;
    }
    if (rel_y < 0) {
        rel_y = 0;
    } else if (rel_y >= (int32_t)vp.content_h) {
        rel_y = (int32_t)vp.content_h - 1;
    }

    uint32_t sx = (vp.content_w > 1U)
                      ? (uint32_t)(((uint64_t)rel_x * (uint64_t)(cfg->stream_w - 1U)) /
                                   (uint64_t)(vp.content_w - 1U))
                      : 0U;
    uint32_t sy = (vp.content_h > 1U)
                      ? (uint32_t)(((uint64_t)rel_y * (uint64_t)(cfg->stream_h - 1U)) /
                                   (uint64_t)(vp.content_h - 1U))
                      : 0U;

    out_point->active = pressed;
    out_point->x = (uint16_t)sx;
    out_point->y = (uint16_t)sy;

    if (!pressed) {
        *in_out_dragging = false;
    }
    return true;
}
