/* SPDX-License-Identifier: Apache-2.0 */
#ifndef BK_CAM_GC2083_H
#define BK_CAM_GC2083_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/** GalaxyCore GC2083 I2C 7-bit / 8-bit write addresses */
#define BK_CAM_GC2083_I2C_ADDR_7BIT_PRIMARY   0x37U
#define BK_CAM_GC2083_I2C_ADDR_8BIT_PRIMARY   0x6EU
#define BK_CAM_GC2083_I2C_ADDR_7BIT_ALT       0x3FU
#define BK_CAM_GC2083_I2C_ADDR_8BIT_ALT       0x7EU

/** Chip ID registers (16-bit register address, 8-bit value) */
#define BK_CAM_GC2083_REG_CHIP_ID_H           0x03F0U
#define BK_CAM_GC2083_REG_CHIP_ID_L           0x03F1U
#define BK_CAM_GC2083_CHIP_ID_H               0x20U
#define BK_CAM_GC2083_CHIP_ID_L               0x83U
#define BK_CAM_GC2083_CHIP_ID                 0x2083U

/** Core timing & geometry constants (1080p30 RAW10 Linear, 2-lane MIPI, 24MHz MCLK) */
#define BK_CAM_GC2083_WIDTH_1080P             1920U
#define BK_CAM_GC2083_HEIGHT_1080P            1080U
#define BK_CAM_GC2083_MCLK_HZ                 24000000U
#define BK_CAM_GC2083_MIPI_DT_RAW10           0x2BU
#define BK_CAM_GC2083_VTS_30FPS               1125U
#define BK_CAM_GC2083_VTS_MAX                 0x3FFFU
#define BK_CAM_GC2083_FPS_MAX                 30U
#define BK_CAM_GC2083_FPS_MIN                 3U

/** Key control registers */
#define BK_CAM_GC2083_REG_EXP_H               0x0D03U
#define BK_CAM_GC2083_REG_EXP_L               0x0D04U
#define BK_CAM_GC2083_REG_VTS_H               0x0D41U
#define BK_CAM_GC2083_REG_VTS_L               0x0D42U
#define BK_CAM_GC2083_REG_MIRROR_FLIP_0       0x0015U
#define BK_CAM_GC2083_REG_MIRROR_FLIP_1       0x0D15U

#define BK_CAM_GC2083_REG_AGAIN_L             0x00D0U
#define BK_CAM_GC2083_REG_AGAIN_HOLD          0x031DU
#define BK_CAM_GC2083_REG_AGAIN_H             0x0DC1U
#define BK_CAM_GC2083_REG_COL_AGAIN_H         0x00B8U
#define BK_CAM_GC2083_REG_COL_AGAIN_L         0x00B9U
#define BK_CAM_GC2083_REG_AGAIN_MAG1          0x0155U
#define BK_CAM_GC2083_REG_AGAIN_MAG2          0x0410U
#define BK_CAM_GC2083_REG_AGAIN_MAG3          0x0411U
#define BK_CAM_GC2083_REG_AGAIN_MAG4          0x0412U
#define BK_CAM_GC2083_REG_AGAIN_MAG5          0x0413U
#define BK_CAM_GC2083_REG_AGAIN_MAG6          0x0414U
#define BK_CAM_GC2083_REG_AGAIN_MAG7          0x0415U
#define BK_CAM_GC2083_REG_AGAIN_MAG8          0x0416U
#define BK_CAM_GC2083_REG_AGAIN_MAG9          0x0417U
#define BK_CAM_GC2083_REG_DGAIN_H             0x00B1U
#define BK_CAM_GC2083_REG_DGAIN_L             0x00B2U

/** VSI AE gain range (Q6 format: 64 == 1.0x) */
#define BK_CAM_GC2083_GAIN_1X_Q6              64U
#define BK_CAM_GC2083_GAIN_MAX_Q6             9474U
#define BK_CAM_GC2083_GAIN_LEVELS             29U

typedef struct {
    uint16_t reg;
    uint8_t val;
} bk_cam_gc2083_reg_t;

typedef struct {
    uint8_t again_l;     /**< 0x00D0 */
    uint8_t again_h;     /**< 0x0DC1 */
    uint8_t col_again_h; /**< 0x00B8 */
    uint8_t col_again_l; /**< 0x00B9 */
    uint8_t mag[9];      /**< 0x0155, 0x0410..0x0417 */
    uint8_t dgain_h;     /**< 0x00B1 */
    uint8_t dgain_l;     /**< 0x00B2 */
    uint8_t level_idx;   /**< Matched analog gain table index [0..28] */
} bk_cam_gc2083_gain_regs_t;

/**
 * @brief Get GC2083 1920x1080@30fps RAW10 Linear 2-lane MIPI register init sequence.
 */
const bk_cam_gc2083_reg_t *bk_cam_gc2083_get_init_table_1080p30(size_t *out_count);

/**
 * @brief Get standby (stream off) register sequence.
 */
const bk_cam_gc2083_reg_t *bk_cam_gc2083_get_standby_table(size_t *out_count);

/**
 * @brief Get restart (stream on) register sequence.
 */
const bk_cam_gc2083_reg_t *bk_cam_gc2083_get_restart_table(size_t *out_count);

/**
 * @brief Compute vertical total lines (VTS) for target FPS (clamped to [3..30]).
 */
uint16_t bk_cam_gc2083_calc_vts(uint16_t fps);

/**
 * @brief Encode integration time (exposure lines) into 0x0D03 / 0x0D04 register bytes.
 * @return Clamped integration line count actually encoded.
 */
uint32_t bk_cam_gc2083_encode_exp(uint32_t int_line,
                                  uint32_t max_int_line,
                                  uint8_t *out_exp_h,
                                  uint8_t *out_exp_l);

/**
 * @brief Convert total gain in Q6 units (64 == 1.0x) into GC2083 analog + pre-digital gain registers.
 * @param[in,out] inout_gain_q6 Requested total gain on input; quantized gain on output.
 * @param[out]    out_regs      Encoded register values.
 */
void bk_cam_gc2083_calc_gain(uint32_t *inout_gain_q6, bk_cam_gc2083_gain_regs_t *out_regs);

/**
 * @brief Encode horizontal mirror / vertical flip flags for registers 0x0015 & 0x0D15.
 */
uint8_t bk_cam_gc2083_encode_mirror_flip(bool hmirror, bool vflip);

/**
 * @brief Validate Chip ID high/low bytes.
 */
bool bk_cam_gc2083_match_chip_id(uint8_t id_h, uint8_t id_l);

#if defined(BK_OF_TARGET_ARMINO)
/**
 * @brief Optionally inject a custom VeriSilicon ISP_CALIB_DATA_S table before opening ISP.
 *
 * Pass NULL to revert to the built-in bring-up fallback calibration table.
 */
void bk_cam_gc2083_set_calib(const void *vsi_calib_data);
#endif

#ifdef __cplusplus
}
#endif

#endif /* BK_CAM_GC2083_H */
