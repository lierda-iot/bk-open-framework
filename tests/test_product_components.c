/* SPDX-License-Identifier: Apache-2.0 */
#include "bk_battery_policy.h"
#include "bk_board.h"
#include "bk_motion.h"
#include "bk_port_mem.h"
#include "bk_robot_face.h"
#include "bk_ui_core.h"

#include "host_check.h"
#include <stdio.h>

static void test_bk_motion(void)
{
    bk_motion_keyframe_t start = { .timestamp_ms = 0U, .yaw_deg = -120, .pitch_deg = -50 };
    bk_motion_keyframe_t end = { .timestamp_ms = 1000U, .yaw_deg = 120, .pitch_deg = 50 };
    int16_t yaw = 0;
    int16_t pitch = 0;
    bool finished = false;

    CHECK(bk_motion_interpolate(NULL, &end, 500U, &yaw, &pitch) == BK_ERR_INVALID_ARG);
    CHECK(bk_motion_interpolate_smooth(&start, &end, 0U, &yaw, &pitch) == BK_OK);
    CHECK(yaw >= BK_MOTION_YAW_MIN_DEG && yaw <= BK_MOTION_YAW_MAX_DEG);
    CHECK(pitch >= BK_MOTION_PITCH_MIN_DEG && pitch <= BK_MOTION_PITCH_MAX_DEG);

    CHECK(bk_motion_interpolate_smooth(&start, &end, 500U, &yaw, &pitch) == BK_OK);
    CHECK(yaw == 0 && pitch == 0);

    CHECK(bk_motion_interpolate_smooth(&start, &end, 1000U, &yaw, &pitch) == BK_OK);
    CHECK(yaw == BK_MOTION_YAW_MAX_DEG && pitch == BK_MOTION_PITCH_MAX_DEG);

    bk_motion_keyframe_t seq[3] = {
        { .timestamp_ms = 0U, .yaw_deg = 0, .pitch_deg = 0 },
        { .timestamp_ms = 200U, .yaw_deg = 30, .pitch_deg = 15 },
        { .timestamp_ms = 500U, .yaw_deg = -30, .pitch_deg = -10 },
    };
    CHECK(bk_motion_eval_sequence(seq, 3U, 200U, &yaw, &pitch, &finished) == BK_OK);
    CHECK(!finished);
    CHECK(yaw == 30 && pitch == 15);
    CHECK(bk_motion_eval_sequence(seq, 3U, 600U, &yaw, &pitch, &finished) == BK_OK);
    CHECK(finished);
    CHECK(yaw == -30 && pitch == -10);

    CHECK(bk_motion_eval_preset(BK_MOTION_PRESET_NOD_YES, 100U, &yaw, &pitch, &finished) == BK_OK);
    CHECK(bk_motion_eval_preset(BK_MOTION_PRESET_SHAKE_NO, 5000U, &yaw, &pitch, &finished) == BK_OK);
    CHECK(finished);
}

static void test_bk_battery_policy(void)
{
    bk_battery_level_t level = BK_BATTERY_LEVEL_NORMAL;
    bool allow_motion = false;
    uint8_t soc = 0U;

    CHECK(bk_battery_evaluate_mv(4000U, &level, &allow_motion) == BK_OK);
    CHECK(level == BK_BATTERY_LEVEL_NORMAL && allow_motion);

    CHECK(bk_battery_evaluate_mv(3500U, &level, &allow_motion) == BK_OK);
    CHECK(level == BK_BATTERY_LEVEL_WARNING && allow_motion);

    CHECK(bk_battery_evaluate_mv(3300U, &level, &allow_motion) == BK_OK);
    CHECK(level == BK_BATTERY_LEVEL_CRITICAL_CUTOFF && !allow_motion);

    bk_battery_monitor_t mon;
    bk_battery_monitor_init(&mon);
    CHECK(bk_battery_monitor_feed_mv(NULL, 4000U, false, &level, &soc, &allow_motion) == BK_ERR_INVALID_ARG);

    /* Feed steady normal voltage */
    for (int i = 0; i < 4; ++i) {
        CHECK(bk_battery_monitor_feed_mv(&mon, 4000U, false, &level, &soc, &allow_motion) == BK_OK);
    }
    CHECK(level == BK_BATTERY_LEVEL_NORMAL && allow_motion && soc > 50U);

    /* Single transient droop sample should not trigger cutoff thanks to moving average */
    CHECK(bk_battery_monitor_feed_mv(&mon, 3300U, false, &level, &soc, &allow_motion) == BK_OK);
    CHECK(level == BK_BATTERY_LEVEL_NORMAL && allow_motion);

    /* Sustained low voltage triggers cutoff */
    for (int i = 0; i < 4; ++i) {
        CHECK(bk_battery_monitor_feed_mv(&mon, 3300U, false, &level, &soc, &allow_motion) == BK_OK);
    }
    CHECK(level == BK_BATTERY_LEVEL_CRITICAL_CUTOFF && !allow_motion);

    /* Recovery requires exceeding threshold + hysteresis */
    for (int i = 0; i < 4; ++i) {
        CHECK(bk_battery_monitor_feed_mv(&mon, 3480U, false, &level, &soc, &allow_motion) == BK_OK);
    }
    CHECK(level == BK_BATTERY_LEVEL_CRITICAL_CUTOFF);

    for (int i = 0; i < 4; ++i) {
        CHECK(bk_battery_monitor_feed_mv(&mon, 3700U, true, &level, &soc, &allow_motion) == BK_OK);
    }
    CHECK(level == BK_BATTERY_LEVEL_NORMAL && allow_motion);
}

static void test_bk_robot_face(void)
{
    bk_ui_core_handle_t ui = NULL;
    bk_robot_face_frame_t frame;

    CHECK(bk_ui_core_create(&ui) == BK_OK);
    CHECK(bk_robot_face_set_emotion(ui, BK_ROBOT_EMOTION_HAPPY) == BK_OK);
    CHECK(bk_robot_face_get_emotion() == BK_ROBOT_EMOTION_HAPPY);

    CHECK(bk_robot_face_set_emotion_from_str(ui, "surprised") == BK_OK);
    CHECK(bk_robot_face_get_emotion() == BK_ROBOT_EMOTION_SURPRISED);

    CHECK(bk_robot_face_set_emotion_from_str(ui, "thinking") == BK_OK);
    CHECK(bk_robot_face_tick_ms(ui, 100U, false, &frame) == BK_OK);
    CHECK(frame.emotion == BK_ROBOT_EMOTION_THINKING);

    /* TTS speaking modulates mouth_open_pct */
    CHECK(bk_robot_face_tick_ms(ui, 250U, true, &frame) == BK_OK);
    CHECK(frame.mouth_open_pct > 0U);

    CHECK(bk_robot_face_tick_ms(ui, 250U, false, NULL) == BK_ERR_INVALID_ARG);
    bk_ui_core_destroy(ui);
}

int main(void)
{
    bk_port_mem_stats_t before = {0};
    bk_port_mem_stats_t after = {0};
    bk_port_get_mem_stats(&before);

    CHECK(bk_board_init(BK_BOARD_PROFILE_ROBOT) == BK_OK);
    test_bk_motion();
    test_bk_battery_policy();
    test_bk_robot_face();
    bk_board_deinit();

    bk_port_get_mem_stats(&after);
    CHECK(after.current_allocated_bytes == before.current_allocated_bytes);

    printf("PASS: product components unit tests (bk_motion, bk_battery_policy, bk_robot_face)\n");
    return 0;
}
