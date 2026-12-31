/* SPDX-License-Identifier: Apache-2.0 */
#include "../../tests/host_check.h"
#include <ctype.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "bk_board.h"
#include "bk_robot_face.h"
#include "bk_ui_core.h"

#define PREVIEW_W 320
#define PREVIEW_H 385

typedef struct {
    uint8_t r;
    uint8_t g;
    uint8_t b;
} rgb_t;

static const rgb_t COL_BG       = {0x0B, 0x13, 0x2B};
static const rgb_t COL_EYE      = {0x5B, 0xC0, 0xBE};
static const rgb_t COL_GLINT    = {0xB8, 0xF2, 0xE6};
static const rgb_t COL_BROW     = {0x3A, 0x50, 0x6B};
static const rgb_t COL_MOUTH    = {0x6F, 0xFF, 0xE9};
static const rgb_t COL_BTN_BG   = {0x1C, 0x25, 0x41};
static const rgb_t COL_BTN_EDGE = {0x3A, 0x50, 0x6B};
static const rgb_t COL_TEXT     = {0xE0, 0xFB, 0xFC};

static void put_px(uint8_t *fb, int x, int y, rgb_t c)
{
    if (x < 0 || x >= PREVIEW_W || y < 0 || y >= PREVIEW_H) {
        return;
    }
    size_t off = ((size_t)y * (size_t)PREVIEW_W + (size_t)x) * 3U;
    fb[off + 0U] = c.r;
    fb[off + 1U] = c.g;
    fb[off + 2U] = c.b;
}

static void fill_rounded_rect(uint8_t *fb, int x0, int y0, int w, int h, int radius, rgb_t c)
{
    if (w <= 0 || h <= 0) {
        return;
    }
    int r = radius;
    if (r < 0) {
        r = 0;
    }
    if (r > w / 2) {
        r = w / 2;
    }
    if (r > h / 2) {
        r = h / 2;
    }
    int r2 = r * r;

    for (int dy = 0; dy < h; ++dy) {
        for (int dx = 0; dx < w; ++dx) {
            int cx = 0;
            int cy = 0;
            bool in_corner = false;
            if (dx < r && dy < r) {
                cx = r - 1 - dx;
                cy = r - 1 - dy;
                in_corner = true;
            } else if (dx >= w - r && dy < r) {
                cx = dx - (w - r);
                cy = r - 1 - dy;
                in_corner = true;
            } else if (dx < r && dy >= h - r) {
                cx = r - 1 - dx;
                cy = dy - (h - r);
                in_corner = true;
            } else if (dx >= w - r && dy >= h - r) {
                cx = dx - (w - r);
                cy = dy - (h - r);
                in_corner = true;
            }
            if (!in_corner || (cx * cx + cy * cy) <= r2) {
                put_px(fb, x0 + dx, y0 + dy, c);
            }
        }
    }
}

static void draw_thick_line(uint8_t *fb, int x0, int y0, int x1, int y1, int half_thick, rgb_t c)
{
    int steps = abs(x1 - x0);
    int dy_abs = abs(y1 - y0);
    if (dy_abs > steps) {
        steps = dy_abs;
    }
    if (steps == 0) {
        steps = 1;
    }
    for (int i = 0; i <= steps; ++i) {
        int px = x0 + ((x1 - x0) * i) / steps;
        int py = y0 + ((y1 - y0) * i) / steps;
        for (int oy = -half_thick; oy <= half_thick; ++oy) {
            for (int ox = -half_thick; ox <= half_thick; ++ox) {
                if (ox * ox + oy * oy <= half_thick * half_thick + 1) {
                    put_px(fb, px + ox, py + oy, c);
                }
            }
        }
    }
}

typedef struct {
    char ch;
    uint8_t rows[7];
} glyph5x7_t;

/* Compact 5x7 uppercase + punctuation bitmap font for status/button labels. */
static const glyph5x7_t k_font[] = {
    {'A', {0x0E, 0x11, 0x11, 0x1F, 0x11, 0x11, 0x11}},
    {'B', {0x1E, 0x11, 0x11, 0x1E, 0x11, 0x11, 0x1E}},
    {'C', {0x0E, 0x11, 0x10, 0x10, 0x10, 0x11, 0x0E}},
    {'D', {0x1E, 0x11, 0x11, 0x11, 0x11, 0x11, 0x1E}},
    {'E', {0x1F, 0x10, 0x10, 0x1E, 0x10, 0x10, 0x1F}},
    {'F', {0x1F, 0x10, 0x10, 0x1E, 0x10, 0x10, 0x10}},
    {'G', {0x0E, 0x11, 0x10, 0x17, 0x11, 0x11, 0x0F}},
    {'H', {0x11, 0x11, 0x11, 0x1F, 0x11, 0x11, 0x11}},
    {'I', {0x0E, 0x04, 0x04, 0x04, 0x04, 0x04, 0x0E}},
    {'K', {0x11, 0x12, 0x14, 0x18, 0x14, 0x12, 0x11}},
    {'L', {0x10, 0x10, 0x10, 0x10, 0x10, 0x10, 0x1F}},
    {'M', {0x11, 0x1B, 0x15, 0x15, 0x11, 0x11, 0x11}},
    {'N', {0x11, 0x19, 0x15, 0x13, 0x11, 0x11, 0x11}},
    {'O', {0x0E, 0x11, 0x11, 0x11, 0x11, 0x11, 0x0E}},
    {'P', {0x1E, 0x11, 0x11, 0x1E, 0x10, 0x10, 0x10}},
    {'R', {0x1E, 0x11, 0x11, 0x1E, 0x14, 0x12, 0x11}},
    {'S', {0x0F, 0x10, 0x10, 0x0E, 0x01, 0x01, 0x1E}},
    {'T', {0x1F, 0x04, 0x04, 0x04, 0x04, 0x04, 0x04}},
    {'U', {0x11, 0x11, 0x11, 0x11, 0x11, 0x11, 0x0E}},
    {'V', {0x11, 0x11, 0x11, 0x11, 0x11, 0x0A, 0x04}},
    {'W', {0x11, 0x11, 0x11, 0x15, 0x15, 0x1B, 0x11}},
    {'X', {0x11, 0x11, 0x0A, 0x04, 0x0A, 0x11, 0x11}},
    {'Y', {0x11, 0x11, 0x0A, 0x04, 0x04, 0x04, 0x04}},
    {'-', {0x00, 0x00, 0x00, 0x1F, 0x00, 0x00, 0x00}},
    {'_', {0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x1F}},
    {'|', {0x04, 0x04, 0x04, 0x04, 0x04, 0x04, 0x04}},
    {' ', {0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00}},
};

static const uint8_t *find_glyph(char raw)
{
    char ch = (char)toupper((unsigned char)raw);
    for (size_t i = 0; i < sizeof(k_font) / sizeof(k_font[0]); ++i) {
        if (k_font[i].ch == ch) {
            return k_font[i].rows;
        }
    }
    return k_font[(sizeof(k_font) / sizeof(k_font[0])) - 1U].rows;
}

static void draw_text_centered(uint8_t *fb, int y_top, int scale, const char *text, rgb_t c)
{
    size_t len = strlen(text);
    if (len == 0U) {
        return;
    }
    int char_adv = 6 * scale;
    int total_w = (int)len * char_adv - scale;
    int x_start = (PREVIEW_W - total_w) / 2;

    for (size_t i = 0; i < len; ++i) {
        const uint8_t *rows = find_glyph(text[i]);
        int gx = x_start + (int)i * char_adv;
        for (int r = 0; r < 7; ++r) {
            for (int col = 0; col < 5; ++col) {
                if ((rows[r] & (uint8_t)(1U << (4 - col))) != 0U) {
                    for (int sy = 0; sy < scale; ++sy) {
                        for (int sx = 0; sx < scale; ++sx) {
                            put_px(fb, gx + col * scale + sx, y_top + r * scale + sy, c);
                        }
                    }
                }
            }
        }
    }
}

static const char *emotion_to_label(bk_robot_emotion_t emotion)
{
    switch (emotion) {
    case BK_ROBOT_EMOTION_NEUTRAL:     return "NEUTRAL";
    case BK_ROBOT_EMOTION_LISTENING:   return "LISTENING";
    case BK_ROBOT_EMOTION_THINKING:    return "THINKING";
    case BK_ROBOT_EMOTION_SPEAKING:    return "SPEAKING";
    case BK_ROBOT_EMOTION_HAPPY:       return "HAPPY";
    case BK_ROBOT_EMOTION_LOW_BATTERY: return "LOW_BATTERY";
    case BK_ROBOT_EMOTION_SAD:         return "SAD";
    case BK_ROBOT_EMOTION_SURPRISED:   return "SURPRISED";
    case BK_ROBOT_EMOTION_SLEEPY:      return "SLEEPY";
    default:                           return "NEUTRAL";
    }
}

static int render_robot_face_ppm(const bk_robot_face_frame_t *frame, const char *out_path)
{
    size_t fb_size = (size_t)PREVIEW_W * (size_t)PREVIEW_H * 3U;
    uint8_t *fb = (uint8_t *)malloc(fb_size);
    if (fb == NULL) {
        fprintf(stderr, "ERROR: out of memory allocating framebuffer\n");
        return 1;
    }

    for (int y = 0; y < PREVIEW_H; ++y) {
        for (int x = 0; x < PREVIEW_W; ++x) {
            put_px(fb, x, y, COL_BG);
        }
    }

    /* Mirrors examples/display_lvgl/app/ap_main.c geometry & palette. */
    const int cx = PREVIEW_W / 2;
    const int cy = PREVIEW_H / 2;
    int gaze_dx = ((int)frame->gaze_x_pct * 16) / 100;
    int gaze_dy = -(((int)frame->gaze_y_pct * 14) / 100);

    int eye_w = 54;
    int eye_l_h = 10 + ((int)frame->left_eye_open_pct * 62) / 100;
    int eye_r_h = 10 + ((int)frame->right_eye_open_pct * 62) / 100;

    int eye_l_cx = cx - 65 + gaze_dx;
    int eye_r_cx = cx + 65 + gaze_dx;
    int eye_cy = cy - 30 + gaze_dy;

    fill_rounded_rect(fb, eye_l_cx - eye_w / 2, eye_cy - eye_l_h / 2, eye_w, eye_l_h, 22, COL_EYE);
    fill_rounded_rect(fb, eye_r_cx - eye_w / 2, eye_cy - eye_r_h / 2, eye_w, eye_r_h, 22, COL_EYE);

    if (frame->left_eye_open_pct >= 35U) {
        fill_rounded_rect(fb, eye_l_cx - 14, eye_cy - eye_l_h / 2 + 8, 12, 12, 6, COL_GLINT);
    }
    if (frame->right_eye_open_pct >= 35U) {
        fill_rounded_rect(fb, eye_r_cx - 14, eye_cy - eye_r_h / 2 + 8, 12, 12, 6, COL_GLINT);
    }

    if (frame->brow_tilt_deg != 0) {
        int tilt_dy = ((int)frame->brow_tilt_deg * 10) / 30;
        int brow_y = eye_cy - 52;
        draw_thick_line(fb, eye_l_cx - 26, brow_y + tilt_dy, eye_l_cx + 26, brow_y - tilt_dy, 3, COL_BROW);
        draw_thick_line(fb, eye_r_cx - 26, brow_y - tilt_dy, eye_r_cx + 26, brow_y + tilt_dy, 3, COL_BROW);
    }

    int mouth_w = 84;
    int mouth_h = 8 + ((int)frame->mouth_open_pct * 36) / 100;
    int mouth_cy = cy + 52;
    fill_rounded_rect(fb, cx - mouth_w / 2, mouth_cy - mouth_h / 2, mouth_w, mouth_h, 9, COL_MOUTH);

    char header[64];
    snprintf(header, sizeof(header), "BK-OF | %s", emotion_to_label(frame->emotion));
    draw_text_centered(fb, 18, 2, header, COL_TEXT);

    int btn_w = 160;
    int btn_h = 40;
    int btn_x = cx - btn_w / 2;
    int btn_y = PREVIEW_H - 14 - btn_h;
    fill_rounded_rect(fb, btn_x, btn_y, btn_w, btn_h, 12, COL_BTN_EDGE);
    fill_rounded_rect(fb, btn_x + 2, btn_y + 2, btn_w - 4, btn_h - 4, 10, COL_BTN_BG);
    draw_text_centered(fb, btn_y + 16, 1, "NEXT EMOTION", COL_TEXT);

    FILE *fp = fopen(out_path, "wb");
    if (fp == NULL) {
        fprintf(stderr, "ERROR: cannot open output path: %s\n", out_path);
        free(fb);
        return 1;
    }
    fprintf(fp, "P6\n%d %d\n255\n", PREVIEW_W, PREVIEW_H);
    size_t written = fwrite(fb, 1U, fb_size, fp);
    int close_rc = fclose(fp);
    free(fb);
    if (written != fb_size || close_rc != 0) {
        fprintf(stderr, "ERROR: short write to %s\n", out_path);
        return 1;
    }
    return 0;
}

static int run_dump_mode(const char *out_path, const char *emotion_name, uint64_t tick_ms, bool speaking)
{
    CHECK(bk_board_init(BK_BOARD_PROFILE_ROBOT) == BK_OK);
    bk_ui_core_handle_t ui = NULL;
    CHECK(bk_ui_core_create(&ui) == BK_OK);
    CHECK(bk_robot_face_set_emotion_from_str(ui, emotion_name) == BK_OK);

    bk_robot_face_frame_t frame = {0};
    CHECK(bk_robot_face_tick_ms(ui, tick_ms, speaking, &frame) == BK_OK);

    int rc = render_robot_face_ppm(&frame, out_path);
    bk_ui_core_destroy(ui);
    bk_board_deinit();
    if (rc != 0) {
        return rc;
    }

    printf("FRAME: emotion=%s tick_ms=%llu eye_l=%u eye_r=%u gaze=(%d,%d) mouth=%u brow=%d out=%s\n",
           emotion_to_label(frame.emotion),
           (unsigned long long)tick_ms,
           (unsigned)frame.left_eye_open_pct,
           (unsigned)frame.right_eye_open_pct,
           (int)frame.gaze_x_pct,
           (int)frame.gaze_y_pct,
           (unsigned)frame.mouth_open_pct,
           (int)frame.brow_tilt_deg,
           out_path);
    return 0;
}

int main(int argc, char **argv)
{
    const char *dump_path = NULL;
    const char *emotion_name = "neutral";
    uint64_t tick_ms = 100ULL;
    bool speaking = false;

    for (int i = 1; i < argc; ++i) {
        if (strcmp(argv[i], "--dump-frame") == 0 && i + 1 < argc) {
            dump_path = argv[++i];
        } else if (strcmp(argv[i], "--emotion") == 0 && i + 1 < argc) {
            emotion_name = argv[++i];
        } else if (strcmp(argv[i], "--tick-ms") == 0 && i + 1 < argc) {
            tick_ms = strtoull(argv[++i], NULL, 10);
        } else if (strcmp(argv[i], "--speaking") == 0) {
            speaking = true;
        } else {
            fprintf(stderr,
                    "Usage: %s [--dump-frame <out.ppm> --emotion <name> --tick-ms <ms> --speaking]\n",
                    argv[0]);
            return 2;
        }
    }

    if (dump_path != NULL) {
        return run_dump_mode(dump_path, emotion_name, tick_ms, speaking);
    }

    CHECK(bk_board_init(BK_BOARD_PROFILE_ROBOT) == BK_OK);

    bk_ui_core_handle_t ui = NULL;
    CHECK(bk_ui_core_create(&ui) == BK_OK);

    CHECK(bk_robot_face_set_emotion(ui, BK_ROBOT_EMOTION_HAPPY) == BK_OK);
    CHECK(bk_robot_face_get_emotion() == BK_ROBOT_EMOTION_HAPPY);

    bk_robot_face_frame_t frame = {0};
    CHECK(bk_robot_face_tick_ms(ui, 100, false, &frame) == BK_OK);
    CHECK(frame.emotion == BK_ROBOT_EMOTION_HAPPY);
    CHECK(frame.left_eye_open_pct > 0);

    CHECK(bk_robot_face_set_emotion(ui, BK_ROBOT_EMOTION_SPEAKING) == BK_OK);
    CHECK(bk_robot_face_tick_ms(ui, 250, true, &frame) == BK_OK);
    CHECK(frame.emotion == BK_ROBOT_EMOTION_SPEAKING);

    bk_ui_core_destroy(ui);
    bk_board_deinit();
    printf("PASS: example display_lvgl host test\n");
    return 0;
}
