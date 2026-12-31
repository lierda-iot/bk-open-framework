/* SPDX-License-Identifier: Apache-2.0 */
#include "bk_cam_gc2083.h"

#include <assert.h>
#include <stdio.h>

static void test_init_and_stream_tables(void)
{
    size_t init_cnt = 0U;
    const bk_cam_gc2083_reg_t *init_tbl = bk_cam_gc2083_get_init_table_1080p30(&init_cnt);
    assert(init_tbl != NULL);
    assert(init_cnt >= 130U);

    /* Verify soft-reset prefix, 1920x1080 output window, and final MIPI enable */
    assert(init_tbl[0].reg == 0x03FEU && init_tbl[0].val == 0xF0U);
    assert(init_tbl[init_cnt - 1U].reg == 0x023EU && init_tbl[init_cnt - 1U].val == 0x99U);

    bool saw_width_h = false, saw_width_l = false, saw_height_h = false, saw_height_l = false;
    for (size_t i = 0U; i < init_cnt; ++i) {
        if (init_tbl[i].reg == 0x0197U && init_tbl[i].val == 0x07U) saw_width_h = true;
        if (init_tbl[i].reg == 0x0198U && init_tbl[i].val == 0x80U) saw_width_l = true;
        if (init_tbl[i].reg == 0x0195U && init_tbl[i].val == 0x04U) saw_height_h = true;
        if (init_tbl[i].reg == 0x0196U && init_tbl[i].val == 0x38U) saw_height_l = true;
    }
    assert(saw_width_h && saw_width_l && saw_height_h && saw_height_l);

    size_t standby_cnt = 0U;
    const bk_cam_gc2083_reg_t *st = bk_cam_gc2083_get_standby_table(&standby_cnt);
    assert(st != NULL && standby_cnt == 4U);

    size_t restart_cnt = 0U;
    const bk_cam_gc2083_reg_t *rs = bk_cam_gc2083_get_restart_table(&restart_cnt);
    assert(rs != NULL && restart_cnt == 4U);
}

static void test_chip_id_and_mirror_flip(void)
{
    assert(bk_cam_gc2083_match_chip_id(0x20U, 0x83U));
    assert(!bk_cam_gc2083_match_chip_id(0x20U, 0x53U));
    assert(!bk_cam_gc2083_match_chip_id(0x20U, 0xC3U));

    assert(bk_cam_gc2083_encode_mirror_flip(false, false) == 0x00U);
    assert(bk_cam_gc2083_encode_mirror_flip(true,  false) == 0x01U);
    assert(bk_cam_gc2083_encode_mirror_flip(false, true)  == 0x02U);
    assert(bk_cam_gc2083_encode_mirror_flip(true,  true)  == 0x03U);
}

static void test_vts_and_exposure(void)
{
    assert(bk_cam_gc2083_calc_vts(30U) == 1125U);
    assert(bk_cam_gc2083_calc_vts(25U) == 1350U);
    assert(bk_cam_gc2083_calc_vts(20U) == 1687U);
    assert(bk_cam_gc2083_calc_vts(15U) == 2250U);
    assert(bk_cam_gc2083_calc_vts(60U) == 1125U); /* clamped to 30fps */
    assert(bk_cam_gc2083_calc_vts(0U)  == 11250U); /* clamped to 3fps */

    uint8_t eh = 0U, el = 0U;
    assert(bk_cam_gc2083_encode_exp(0U, 1117U, &eh, &el) == 1U);
    assert(eh == 0x00U && el == 0x01U);

    assert(bk_cam_gc2083_encode_exp(0x0345U, 1117U, &eh, &el) == 0x0345U);
    assert(eh == 0x03U && el == 0x45U);

    assert(bk_cam_gc2083_encode_exp(5000U, 1117U, &eh, &el) == 1117U);
    assert(eh == ((1117U >> 8U) & 0x3FU) && el == (1117U & 0xFFU));
}

static void test_gain_table_monotonicity(void)
{
    bk_cam_gc2083_gain_regs_t regs = {0};

    /* 1x gain */
    uint32_t g = 64U;
    bk_cam_gc2083_calc_gain(&g, &regs);
    assert(g == 64U);
    assert(regs.level_idx == 0U);
    assert(regs.again_l == 0x00U && regs.again_h == 0x00U);
    assert(regs.dgain_h == 0x01U && regs.dgain_l == 0x00U);

    /* Sub-1x clamps to 1x */
    g = 10U;
    bk_cam_gc2083_calc_gain(&g, &regs);
    assert(g == 64U && regs.level_idx == 0U);

    /* Mid-range gain with pre-dgain interpolation */
    g = 200U;
    bk_cam_gc2083_calc_gain(&g, &regs);
    assert(regs.level_idx == 6U); /* base 186 */
    assert(g >= 186U && g <= 200U);

    /* Max gain clamps to level 28 */
    g = 50000U;
    bk_cam_gc2083_calc_gain(&g, &regs);
    assert(g == BK_CAM_GC2083_GAIN_MAX_Q6);
    assert(regs.level_idx == 28U);
    assert(regs.again_l == 0xA5U && regs.again_h == 0x01U);

    /* Monotonic quantized gain across full sweep */
    uint32_t prev_g = 0U;
    for (uint32_t req = 64U; req <= BK_CAM_GC2083_GAIN_MAX_Q6; req += 17U) {
        uint32_t cur = req;
        bk_cam_gc2083_calc_gain(&cur, &regs);
        assert(cur >= prev_g);
        assert(regs.level_idx < BK_CAM_GC2083_GAIN_LEVELS);
        prev_g = cur;
    }
}

int main(void)
{
    test_init_and_stream_tables();
    test_chip_id_and_mirror_flip();
    test_vts_and_exposure();
    test_gain_table_monotonicity();
    printf("PASS: test_bk_cam_gc2083\n");
    return 0;
}
