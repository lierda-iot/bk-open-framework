/* SPDX-License-Identifier: Apache-2.0 */
#if defined(BK_OF_TARGET_ARMINO)

#include "bk_cam_gc2083.h"

#include <avdk_check.h>
#include <common/avdk_pixel_types.h>
#include <components/bk_camera_sensor.h>
#include <components/bk_csi_camera_types.h>
#include <components/bk_isp_camera_types.h>
#include <driver/gpio.h>
#include <driver/gpio_types.h>
#include <driver/isp.h>
#include <driver/isp_types.h>
#include <driver/mipi_csi.h>
#include <os/mem.h>
#include <os/os.h>
#include <vsi_list.h>

#include "csi_calib_mem.h"
#include "gpio_driver.h"
#include "mpi_isp_calib.h"
#include "vsi_comm_isp.h"
#include "vsi_comm_sns.h"
#include "vsi_comm_video.h"
#include "vsios_i2c.h"

/* shortcut: reuse GC2053 VSI calibration table for initial bring-up;
 * replace with dedicated GC2083 VSI IQ calibration via bk_cam_gc2083_set_calib()
 * before mass production. */
#include "gc2053_1080p_calib.h"

#define TAG "gc2083"
#define LOGI(...) BK_LOGI(TAG, ##__VA_ARGS__)
#define LOGW(...) BK_LOGW(TAG, ##__VA_ARGS__)
#define LOGE(...) BK_LOGE(TAG, ##__VA_ARGS__)
#define LOGD(...) BK_LOGD(TAG, ##__VA_ARGS__)

#define GC2083_REG_BYTE_NUM  2U
#define GC2083_DATA_BYTE_NUM 1U
#define GC2083_ARRAY_SIZE(a) (sizeof(a) / sizeof((a)[0]))

enum gc2083_vsi_reg_index {
    REG_EXPTIME_H = 0,
    REG_EXPTIME_L,
    REG_AGAIN_L,
    REG_AGAIN_HOLD,
    REG_AGAIN_H,
    REG_AGAIN_REL,
    REG_COL_AGAIN_H,
    REG_COL_AGAIN_L,
    REG_AGAIN_MAG1,
    REG_AGAIN_MAG2,
    REG_AGAIN_MAG3,
    REG_AGAIN_MAG4,
    REG_AGAIN_MAG5,
    REG_AGAIN_MAG6,
    REG_AGAIN_MAG7,
    REG_AGAIN_MAG8,
    REG_AGAIN_MAG9,
    REG_DGAIN_H,
    REG_DGAIN_L,
    REG_TOTAL_CNT
};

typedef struct {
    vsi_u8_t i2cBus;
    vsios_i2c_attr_t i2cAttr;
    ISP_SNS_MODE_S snsMode;
    vsi_bool_t stream;
    AE_SNS_DEFAULT_S aeDefault;
    ISP_SNS_REGS_INFO_S snsRegsInfo;
    vsi_u32_t curIntLine;
    vsi_u32_t curAgain;
    vsi_u32_t curDgain;
} gc2083_vsi_dev_t;

static gc2083_vsi_dev_t *s_gc2083_dev[ISP_DEV_CNT][ISP_PORT_CNT];
static ISP_CALIB_DATA_S *s_gc2083_calib_dynamic = NULL;
static const ISP_CALIB_DATA_S *s_gc2083_custom_calib = NULL;
static uint8_t s_gc2083_write_addr = BK_CAM_GC2083_I2C_ADDR_8BIT_PRIMARY;
static uint16_t s_gc2083_cur_fps = BK_CAM_GC2083_FPS_MAX;
static bool s_gc2083_hmirror = false;
static bool s_gc2083_vflip = false;
static uint32_t s_gc2083_init_exposure = 0U;

avdk_err_t gc2083_detect(bk_camera_sensor_handle_t *handle, bk_camera_sensor_config_t *config);

void bk_cam_gc2083_set_calib(const void *vsi_calib_data)
{
    s_gc2083_custom_calib = (const ISP_CALIB_DATA_S *)vsi_calib_data;
}

static const ISP_CALIB_DATA_S *gc2083_active_calib(void)
{
    return (s_gc2083_custom_calib != NULL) ? s_gc2083_custom_calib : &GC2053_720P_CalibParam;
}

static gc2083_vsi_dev_t *gc2083_get_sensor_dev(ISP_PORT isp_port)
{
    if (isp_port.devId >= ISP_DEV_CNT || isp_port.portId >= ISP_PORT_CNT) {
        return NULL;
    }
    if (s_gc2083_dev[isp_port.devId][isp_port.portId] == NULL) {
        gc2083_vsi_dev_t *dev = (gc2083_vsi_dev_t *)os_malloc(sizeof(gc2083_vsi_dev_t));
        if (dev == NULL) {
            LOGE("%s malloc failed\n", __func__);
            return NULL;
        }
        os_memset(dev, 0, sizeof(*dev));
        s_gc2083_dev[isp_port.devId][isp_port.portId] = dev;
    }
    return s_gc2083_dev[isp_port.devId][isp_port.portId];
}

static void gc2083_init_reg_info(gc2083_vsi_dev_t *dev)
{
    static const uint16_t reg_addrs[REG_TOTAL_CNT] = {
        [REG_EXPTIME_H]   = BK_CAM_GC2083_REG_EXP_H,
        [REG_EXPTIME_L]   = BK_CAM_GC2083_REG_EXP_L,
        [REG_AGAIN_L]     = BK_CAM_GC2083_REG_AGAIN_L,
        [REG_AGAIN_HOLD]  = BK_CAM_GC2083_REG_AGAIN_HOLD,
        [REG_AGAIN_H]     = BK_CAM_GC2083_REG_AGAIN_H,
        [REG_AGAIN_REL]   = BK_CAM_GC2083_REG_AGAIN_HOLD,
        [REG_COL_AGAIN_H] = BK_CAM_GC2083_REG_COL_AGAIN_H,
        [REG_COL_AGAIN_L] = BK_CAM_GC2083_REG_COL_AGAIN_L,
        [REG_AGAIN_MAG1]  = BK_CAM_GC2083_REG_AGAIN_MAG1,
        [REG_AGAIN_MAG2]  = BK_CAM_GC2083_REG_AGAIN_MAG2,
        [REG_AGAIN_MAG3]  = BK_CAM_GC2083_REG_AGAIN_MAG3,
        [REG_AGAIN_MAG4]  = BK_CAM_GC2083_REG_AGAIN_MAG4,
        [REG_AGAIN_MAG5]  = BK_CAM_GC2083_REG_AGAIN_MAG5,
        [REG_AGAIN_MAG6]  = BK_CAM_GC2083_REG_AGAIN_MAG6,
        [REG_AGAIN_MAG7]  = BK_CAM_GC2083_REG_AGAIN_MAG7,
        [REG_AGAIN_MAG8]  = BK_CAM_GC2083_REG_AGAIN_MAG8,
        [REG_AGAIN_MAG9]  = BK_CAM_GC2083_REG_AGAIN_MAG9,
        [REG_DGAIN_H]     = BK_CAM_GC2083_REG_DGAIN_H,
        [REG_DGAIN_L]     = BK_CAM_GC2083_REG_DGAIN_L,
    };

    ISP_SNS_REGS_INFO_S *info = &dev->snsRegsInfo;
    os_memset(info, 0, sizeof(*info));
    info->snsDev      = dev->i2cBus;
    info->addrByteNum = dev->i2cAttr.reg_bytes;
    info->dataByteNum = dev->i2cAttr.data_bytes;
    info->slaveAddr   = dev->i2cAttr.slave_addr;
    info->regCnt      = REG_TOTAL_CNT;
    info->delayMax    = 2U;

    for (uint32_t i = 0U; i < REG_TOTAL_CNT; ++i) {
        info->snsData[i].delayFrameNum = 2U;
        info->snsData[i].regAddr       = reg_addrs[i];
    }

    uint32_t gain = BK_CAM_GC2083_GAIN_1X_Q6;
    bk_cam_gc2083_gain_regs_t gregs;
    bk_cam_gc2083_calc_gain(&gain, &gregs);

    info->snsData[REG_EXPTIME_H].data   = 0x00U;
    info->snsData[REG_EXPTIME_L].data   = 0x08U;
    info->snsData[REG_AGAIN_L].data     = gregs.again_l;
    info->snsData[REG_AGAIN_HOLD].data  = 0x2EU;
    info->snsData[REG_AGAIN_H].data     = gregs.again_h;
    info->snsData[REG_AGAIN_REL].data   = 0x28U;
    info->snsData[REG_COL_AGAIN_H].data = gregs.col_again_h;
    info->snsData[REG_COL_AGAIN_L].data = gregs.col_again_l;
    for (uint32_t m = 0U; m < 9U; ++m) {
        info->snsData[REG_AGAIN_MAG1 + m].data = gregs.mag[m];
    }
    info->snsData[REG_DGAIN_H].data = gregs.dgain_h;
    info->snsData[REG_DGAIN_L].data = gregs.dgain_l;

    dev->curIntLine = 8U;
    dev->curAgain   = gain;
    dev->curDgain   = ISP_SNS_GAIN_ACCU;
}

static void gc2083_init_ae_default(gc2083_vsi_dev_t *dev, uint16_t fps)
{
    uint16_t vts = bk_cam_gc2083_calc_vts(fps);
    uint16_t eff_fps = (fps < BK_CAM_GC2083_FPS_MIN) ? BK_CAM_GC2083_FPS_MIN
                     : (fps > BK_CAM_GC2083_FPS_MAX) ? BK_CAM_GC2083_FPS_MAX : fps;

    AE_SNS_DEFAULT_S *ae = &dev->aeDefault;
    os_memset(ae, 0, sizeof(*ae));

    ae->fullLinesMax  = BK_CAM_GC2083_VTS_MAX;
    ae->fullLinesStd  = vts;
    ae->fullLines     = vts;
    ae->fps           = (vsi_u32_t)eff_fps * ISP_SNS_FPS_ACCU;
    ae->linesPer500ms = ((vsi_u32_t)vts * eff_fps) / 2U;

    ae->maxIntLine  = (vts > 8U) ? (vts - 8U) : 1U;
    ae->minIntLine  = 1U;
    ae->intLineStep = 1U;

    ae->maxAgain  = BK_CAM_GC2083_GAIN_MAX_Q6;
    ae->minAgain  = BK_CAM_GC2083_GAIN_1X_Q6;
    ae->againStep = 1U;

    ae->maxDgain  = ISP_SNS_GAIN_ACCU;
    ae->minDgain  = ISP_SNS_GAIN_ACCU;
    ae->dgainStep = 1U;

    ae->aeTarget     = 48U;
    ae->dampOver     = 0x40U;
    ae->dampUnder    = 0x40U;
    ae->tolerance    = 1U;
    ae->initExposure = (s_gc2083_init_exposure != 0U)
                     ? s_gc2083_init_exposure
                     : (400U * ae->minAgain);
}

static int vsi_gc2083_set_stream(ISP_PORT isp_port, vsi_bool_t stream)
{
    gc2083_vsi_dev_t *dev = gc2083_get_sensor_dev(isp_port);
    if (dev == NULL) {
        return BK_FAIL;
    }
    dev->stream = stream;
    return BK_OK;
}

static int vsi_gc2083_init(ISP_PORT isp_port, vsi_u8_t sns_dev)
{
    if (s_gc2083_calib_dynamic == NULL) {
        s_gc2083_calib_dynamic = (ISP_CALIB_DATA_S *)CSI_CALIB_MALLOC(sizeof(ISP_CALIB_DATA_S));
        if (s_gc2083_calib_dynamic == NULL) {
            LOGE("malloc gc2083 calib failed\n");
            return BK_FAIL;
        }
    }
    os_memcpy(s_gc2083_calib_dynamic, gc2083_active_calib(), sizeof(ISP_CALIB_DATA_S));

    gc2083_vsi_dev_t *dev = gc2083_get_sensor_dev(isp_port);
    if (dev == NULL) {
        return BK_FAIL;
    }

    os_memset(dev, 0, sizeof(*dev));
    dev->i2cBus             = sns_dev;
    dev->i2cAttr.slave_addr = s_gc2083_write_addr;
    dev->i2cAttr.reg_bytes  = GC2083_REG_BYTE_NUM;
    dev->i2cAttr.data_bytes = GC2083_DATA_BYTE_NUM;
    gc2083_init_reg_info(dev);
    gc2083_init_ae_default(dev, s_gc2083_cur_fps);

    if (vsios_i2c_sys_init(sns_dev) != 0) {
        LOGE("vsios_i2c_sys_init(%u) failed\n", (unsigned)sns_dev);
        return BK_FAIL;
    }

    (void)vsi_gc2083_set_stream(isp_port, 0);
    return BK_OK;
}

static int vsi_gc2083_exit(ISP_PORT isp_port)
{
    if (isp_port.devId >= ISP_DEV_CNT || isp_port.portId >= ISP_PORT_CNT) {
        return BK_OK;
    }
    gc2083_vsi_dev_t *dev = s_gc2083_dev[isp_port.devId][isp_port.portId];
    if (dev != NULL) {
        vsios_i2c_sys_exit(dev->i2cBus);
        os_free(dev);
        s_gc2083_dev[isp_port.devId][isp_port.portId] = NULL;
    }
    if (s_gc2083_calib_dynamic != NULL) {
        CSI_CALIB_FREE(s_gc2083_calib_dynamic);
        s_gc2083_calib_dynamic = NULL;
    }
    return BK_OK;
}

static int vsi_gc2083_write_reg(ISP_PORT isp_port, vsi_u32_t addr, vsi_u32_t data)
{
    gc2083_vsi_dev_t *dev = gc2083_get_sensor_dev(isp_port);
    if (dev == NULL) {
        return BK_FAIL;
    }
    vsios_i2c_write(dev->i2cBus, &dev->i2cAttr, addr, data);
    return BK_OK;
}

static int vsi_gc2083_read_reg(ISP_PORT isp_port, vsi_u32_t addr, vsi_u32_t *pdata)
{
    gc2083_vsi_dev_t *dev = gc2083_get_sensor_dev(isp_port);
    if (dev == NULL || pdata == NULL) {
        return BK_FAIL;
    }
    *pdata = vsios_i2c_read(dev->i2cBus, &dev->i2cAttr, addr);
    return BK_OK;
}

static int vsi_gc2083_set_mode(ISP_PORT isp_port, ISP_SNS_MODE_S *mode)
{
    gc2083_vsi_dev_t *dev = gc2083_get_sensor_dev(isp_port);
    if (dev == NULL || mode == NULL) {
        return BK_FAIL;
    }
    os_memcpy(&dev->snsMode, mode, sizeof(*mode));
    uint16_t fps = (mode->fps >= ISP_SNS_FPS_ACCU)
                 ? (uint16_t)(mode->fps / ISP_SNS_FPS_ACCU)
                 : s_gc2083_cur_fps;
    gc2083_init_ae_default(dev, fps);
    return BK_OK;
}

static int vsi_gc2083_set_isp_default(ISP_PORT isp_port)
{
    if (s_gc2083_calib_dynamic != NULL) {
        VSI_MPI_ISP_SetCalib(isp_port, s_gc2083_calib_dynamic);
    }
    return BK_OK;
}

static int vsi_gc2083_get_ae_default(ISP_PORT isp_port, AE_SNS_DEFAULT_S *ae_dft)
{
    gc2083_vsi_dev_t *dev = gc2083_get_sensor_dev(isp_port);
    if (dev == NULL || ae_dft == NULL) {
        return BK_FAIL;
    }
    os_memcpy(ae_dft, &dev->aeDefault, sizeof(*ae_dft));
    return BK_OK;
}

static int vsi_gc2083_set_fps(ISP_PORT isp_port, vsi_u32_t fps_q100)
{
    gc2083_vsi_dev_t *dev = gc2083_get_sensor_dev(isp_port);
    if (dev == NULL) {
        return BK_FAIL;
    }
    uint16_t fps = (uint16_t)(fps_q100 / ISP_SNS_FPS_ACCU);
    uint16_t vts = bk_cam_gc2083_calc_vts(fps);
    vsios_i2c_write(dev->i2cBus, &dev->i2cAttr, BK_CAM_GC2083_REG_VTS_H, (vts >> 8U) & 0xFFU);
    vsios_i2c_write(dev->i2cBus, &dev->i2cAttr, BK_CAM_GC2083_REG_VTS_L, vts & 0xFFU);
    gc2083_init_ae_default(dev, fps);
    return BK_OK;
}

static int vsi_gc2083_int_time_update(ISP_PORT isp_port, vsi_u32_t *pint_line)
{
    gc2083_vsi_dev_t *dev = gc2083_get_sensor_dev(isp_port);
    if (dev == NULL || pint_line == NULL) {
        return BK_FAIL;
    }
    uint8_t exp_h = 0U;
    uint8_t exp_l = 0U;
    uint32_t applied = bk_cam_gc2083_encode_exp(*pint_line, dev->aeDefault.maxIntLine, &exp_h, &exp_l);
    *pint_line = applied;
    dev->curIntLine = applied;
    dev->snsRegsInfo.snsData[REG_EXPTIME_H].data = exp_h;
    dev->snsRegsInfo.snsData[REG_EXPTIME_L].data = exp_l;
    return BK_OK;
}

static int vsi_gc2083_gain_update(ISP_PORT isp_port, vsi_u32_t *pagain, vsi_u32_t *pdgain)
{
    gc2083_vsi_dev_t *dev = gc2083_get_sensor_dev(isp_port);
    if (dev == NULL || pagain == NULL || pdgain == NULL) {
        return BK_FAIL;
    }
    uint32_t total_gain = (*pagain == 0U) ? BK_CAM_GC2083_GAIN_1X_Q6 : *pagain;
    bk_cam_gc2083_gain_regs_t gregs;
    bk_cam_gc2083_calc_gain(&total_gain, &gregs);

    *pagain = total_gain;
    *pdgain = ISP_SNS_GAIN_ACCU;
    dev->curAgain = total_gain;
    dev->curDgain = ISP_SNS_GAIN_ACCU;

    ISP_SNS_REGS_INFO_S *info = &dev->snsRegsInfo;
    info->snsData[REG_AGAIN_L].data     = gregs.again_l;
    info->snsData[REG_AGAIN_HOLD].data  = 0x2EU;
    info->snsData[REG_AGAIN_H].data     = gregs.again_h;
    info->snsData[REG_AGAIN_REL].data   = 0x28U;
    info->snsData[REG_COL_AGAIN_H].data = gregs.col_again_h;
    info->snsData[REG_COL_AGAIN_L].data = gregs.col_again_l;
    for (uint32_t m = 0U; m < 9U; ++m) {
        info->snsData[REG_AGAIN_MAG1 + m].data = gregs.mag[m];
    }
    info->snsData[REG_DGAIN_H].data = gregs.dgain_h;
    info->snsData[REG_DGAIN_L].data = gregs.dgain_l;
    return BK_OK;
}

static int vsi_gc2083_get_sns_reg_info(ISP_PORT isp_port, ISP_SNS_REGS_INFO_S *info)
{
    gc2083_vsi_dev_t *dev = gc2083_get_sensor_dev(isp_port);
    if (dev == NULL || info == NULL) {
        return BK_FAIL;
    }
    os_memcpy(info, &dev->snsRegsInfo, sizeof(*info));
    return BK_OK;
}

static int vsi_gc2083_query_exp_info(ISP_PORT isp_port,
                                     vsi_u32_t *pint_line,
                                     vsi_u32_t *pagain,
                                     vsi_u32_t *pdgain)
{
    gc2083_vsi_dev_t *dev = gc2083_get_sensor_dev(isp_port);
    if (dev == NULL) {
        return BK_FAIL;
    }
    if (pint_line != NULL) {
        *pint_line = dev->curIntLine;
    }
    if (pagain != NULL) {
        *pagain = dev->curAgain;
    }
    if (pdgain != NULL) {
        *pdgain = dev->curDgain;
    }
    return BK_OK;
}

static int vsi_gc2083_init_isp_sns_func(ISP_SNS_FUNC_S *fn)
{
    fn->pfnSensorInit    = vsi_gc2083_init;
    fn->pfnSensorExit    = vsi_gc2083_exit;
    fn->pfnWriteReg      = vsi_gc2083_write_reg;
    fn->pfnReadReg       = vsi_gc2083_read_reg;
    fn->pfnSetMode       = vsi_gc2083_set_mode;
    fn->pfnSetStream     = vsi_gc2083_set_stream;
    fn->pfnSetIspDefault = vsi_gc2083_set_isp_default;
    return BK_OK;
}

static int vsi_gc2083_init_ae_sns_func(AE_SNS_FUNC_S *fn)
{
    fn->pfnGetAeDefault  = vsi_gc2083_get_ae_default;
    fn->pfnSetFps        = vsi_gc2083_set_fps;
    fn->pfnSlowFrameRate = NULL;
    fn->pfnIntTimeUpdate = vsi_gc2083_int_time_update;
    fn->pfnGainUpdate    = vsi_gc2083_gain_update;
    fn->pfnSetExpRatio   = NULL;
    fn->pfnGetSnsRegInfo = vsi_gc2083_get_sns_reg_info;
    fn->pfnQueryExpInfo  = vsi_gc2083_query_exp_info;
    return BK_OK;
}

static const ISP_SNS_OBJ_S s_sns_gc2083_obj = {
    .pfnInitIspSnsFunc = vsi_gc2083_init_isp_sns_func,
    .pfnInitAeSnsFunc  = vsi_gc2083_init_ae_sns_func,
};

/* ---------------- BK Camera Sensor Controller Implementation ---------------- */

static void gc2083_write_table(bk_camera_bus_t *bus, const bk_cam_gc2083_reg_t *tbl, size_t cnt)
{
    for (size_t i = 0U; i < cnt; ++i) {
        bus->write16(bus, tbl[i].reg, tbl[i].val);
    }
}

static void gc2083_apply_mirror_flip(bk_camera_bus_t *bus)
{
    if (bus == NULL) {
        return;
    }
    uint8_t val = bk_cam_gc2083_encode_mirror_flip(s_gc2083_hmirror, s_gc2083_vflip);
    bus->write16(bus, BK_CAM_GC2083_REG_MIRROR_FLIP_0, val);
    bus->write16(bus, BK_CAM_GC2083_REG_MIRROR_FLIP_1, val);
}

static int gc2083_init(bk_camera_sensor_ctlr_t *controller)
{
    bk_camera_csi_sensor_t *csi_sensor = __containerof(controller, bk_camera_csi_sensor_t, ops);
    AVDK_RETURN_ON_FALSE(csi_sensor && csi_sensor->config.bus, AVDK_ERR_INVAL, TAG, "csi sensor/bus NULL");
    bk_camera_bus_t *bus = csi_sensor->config.bus;
    bus->write_address = s_gc2083_write_addr;

    if (bus->pin_xclk != BK_CAMERA_PIN_INVALID) {
        bk_cis_auxs_clock_enable(BK_CAM_GC2083_MCLK_HZ, bus->pin_xclk, 1);
    }
    rtos_delay_milliseconds(10);

    bk_mipi_csi_ext_set_enable(0);

    size_t count = 0U;
    const bk_cam_gc2083_reg_t *init_tbl = bk_cam_gc2083_get_init_table_1080p30(&count);
    gc2083_write_table(bus, init_tbl, count);

    bk_mipi_csi_phy_term_set(0x303, 0x808);
    rtos_delay_milliseconds(10);
    return AVDK_ERR_OK;
}

static avdk_err_t gc2083_set_ppi(bk_camera_sensor_ctlr_t *controller, uint16_t width, uint16_t height)
{
    bk_camera_csi_sensor_t *csi_sensor = __containerof(controller, bk_camera_csi_sensor_t, ops);
    AVDK_RETURN_ON_FALSE(csi_sensor && csi_sensor->config.bus, AVDK_ERR_INVAL, TAG, "csi sensor/bus NULL");

    if (width != BK_CAM_GC2083_WIDTH_1080P || height != BK_CAM_GC2083_HEIGHT_1080P) {
        LOGE("unsupported resolution %ux%u (only 1920x1080)\n", (unsigned)width, (unsigned)height);
        return AVDK_ERR_UNSUPPORTED;
    }

    bk_mipi_csi_controller_init(width, height, BK_CAM_GC2083_MIPI_DT_RAW10);
    return AVDK_ERR_OK;
}

static avdk_err_t gc2083_set_fps(bk_camera_sensor_ctlr_t *controller, uint16_t fps)
{
    bk_camera_csi_sensor_t *csi_sensor = __containerof(controller, bk_camera_csi_sensor_t, ops);
    AVDK_RETURN_ON_FALSE(csi_sensor && csi_sensor->config.bus, AVDK_ERR_INVAL, TAG, "csi sensor/bus NULL");
    bk_camera_bus_t *bus = csi_sensor->config.bus;
    bus->write_address = s_gc2083_write_addr;

    if (fps < BK_CAM_GC2083_FPS_MIN || fps > BK_CAM_GC2083_FPS_MAX) {
        LOGE("unsupported fps %u\n", (unsigned)fps);
        return AVDK_ERR_INVAL;
    }

    uint16_t vts = bk_cam_gc2083_calc_vts(fps);
    bus->write16(bus, BK_CAM_GC2083_REG_VTS_H, (uint8_t)((vts >> 8U) & 0xFFU));
    bus->write16(bus, BK_CAM_GC2083_REG_VTS_L, (uint8_t)(vts & 0xFFU));
    s_gc2083_cur_fps = fps;
    return AVDK_ERR_OK;
}

static int gc2083_set_format(bk_camera_sensor_ctlr_t *controller, bk_camera_sensor_format_t *format)
{
    bk_camera_csi_sensor_t *csi_sensor = __containerof(controller, bk_camera_csi_sensor_t, ops);
    AVDK_RETURN_ON_FALSE(csi_sensor && csi_sensor->config.bus, AVDK_ERR_INVAL, TAG, "csi sensor/bus NULL");
    AVDK_RETURN_ON_FALSE(format, AVDK_ERR_INVAL, TAG, "format is NULL");

    AVDK_RETURN_ON_ERROR(gc2083_set_ppi(controller, format->width, format->height), TAG, "set_ppi fail");
    AVDK_RETURN_ON_ERROR(gc2083_set_fps(controller, format->fps), TAG, "set_fps fail");

    bk_mipi_csi_controller_reset();
    gc2083_apply_mirror_flip(csi_sensor->config.bus);
    return AVDK_ERR_OK;
}

static int gc2083_reg_ctrl(bk_camera_sensor_ctlr_t *controller, uint8_t cmd, uint16_t addr, uint8_t val)
{
    bk_camera_csi_sensor_t *csi_sensor = __containerof(controller, bk_camera_csi_sensor_t, ops);
    AVDK_RETURN_ON_FALSE(csi_sensor && csi_sensor->config.bus, AVDK_ERR_INVAL, TAG, "csi sensor/bus NULL");
    bk_camera_bus_t *bus = csi_sensor->config.bus;
    bus->write_address = s_gc2083_write_addr;

    if (cmd == 0U) {
        uint8_t cur = 0U;
        bus->read16(bus, addr, &cur);
        LOGI("gc2083 read {0x%04x, 0x%02x}\n", (unsigned)addr, (unsigned)cur);
    } else if (cmd == 1U) {
        bus->write16(bus, addr, val);
    } else if (cmd == 2U) {
        size_t cnt = 0U;
        const bk_cam_gc2083_reg_t *tbl = bk_cam_gc2083_get_standby_table(&cnt);
        gc2083_write_table(bus, tbl, cnt);
    } else if (cmd == 3U) {
        size_t cnt = 0U;
        const bk_cam_gc2083_reg_t *tbl = bk_cam_gc2083_get_restart_table(&cnt);
        gc2083_write_table(bus, tbl, cnt);
    }
    return AVDK_ERR_OK;
}

static avdk_err_t gc2083_set_hmirror(bk_camera_sensor_ctlr_t *controller, bool enable)
{
    bk_camera_csi_sensor_t *csi_sensor = __containerof(controller, bk_camera_csi_sensor_t, ops);
    AVDK_RETURN_ON_FALSE(csi_sensor, AVDK_ERR_INVAL, TAG, "csi sensor NULL");
    s_gc2083_hmirror = enable;
    gc2083_apply_mirror_flip(csi_sensor->config.bus);
    return AVDK_ERR_OK;
}

static avdk_err_t gc2083_set_vflip(bk_camera_sensor_ctlr_t *controller, bool enable)
{
    bk_camera_csi_sensor_t *csi_sensor = __containerof(controller, bk_camera_csi_sensor_t, ops);
    AVDK_RETURN_ON_FALSE(csi_sensor, AVDK_ERR_INVAL, TAG, "csi sensor NULL");
    s_gc2083_vflip = enable;
    gc2083_apply_mirror_flip(csi_sensor->config.bus);
    return AVDK_ERR_OK;
}

static const bk_camera_sensor_format_t s_gc2083_formats[] = {
    {
        .width = BK_CAM_GC2083_WIDTH_1080P,
        .height = BK_CAM_GC2083_HEIGHT_1080P,
        .fps = 30U,
        .xclk = BK_CAM_GC2083_MCLK_HZ,
        .output_pixel_fmt = BK_PIXEL_FORMAT_RGGB10,
    },
    {
        .width = BK_CAM_GC2083_WIDTH_1080P,
        .height = BK_CAM_GC2083_HEIGHT_1080P,
        .fps = 25U,
        .xclk = BK_CAM_GC2083_MCLK_HZ,
        .output_pixel_fmt = BK_PIXEL_FORMAT_RGGB10,
    },
    {
        .width = BK_CAM_GC2083_WIDTH_1080P,
        .height = BK_CAM_GC2083_HEIGHT_1080P,
        .fps = 20U,
        .xclk = BK_CAM_GC2083_MCLK_HZ,
        .output_pixel_fmt = BK_PIXEL_FORMAT_RGGB10,
    },
    {
        .width = BK_CAM_GC2083_WIDTH_1080P,
        .height = BK_CAM_GC2083_HEIGHT_1080P,
        .fps = 15U,
        .xclk = BK_CAM_GC2083_MCLK_HZ,
        .output_pixel_fmt = BK_PIXEL_FORMAT_RGGB10,
    },
};

static avdk_err_t gc2083_query_support_formats(bk_camera_sensor_ctlr_t *controller,
                                               bk_camera_sensor_format_array_t *format_array)
{
    (void)controller;
    AVDK_RETURN_ON_FALSE(format_array, AVDK_ERR_INVAL, TAG, "format array NULL");
    format_array->format_array = &s_gc2083_formats[0];
    format_array->size = GC2083_ARRAY_SIZE(s_gc2083_formats);
    return AVDK_ERR_OK;
}

static avdk_err_t gc2083_ioctl(bk_camera_sensor_ctlr_t *controller, uint32_t cmd, void *arg)
{
    (void)controller;

    switch (cmd) {
        case BK_CAMERA_SENSOR_IOCTL_GET_DEFAULT_CPROC: {
            bk_isp_cproc_attr_t *out = (bk_isp_cproc_attr_t *)arg;
            AVDK_RETURN_ON_FALSE(out, AVDK_ERR_INVAL, TAG, "default cproc arg NULL");
            const ISP_CPROC_ATTR_S *src = &gc2083_active_calib()->modules.cproc;
            out->enable            = src->enable ? 1U : 0U;
            out->op_type           = src->opType;
            out->manual.brightness = src->manualAttr.brightness;
            out->manual.contrast   = src->manualAttr.contrast;
            out->manual.saturation = src->manualAttr.saturation;
            out->manual.hue        = src->manualAttr.hue;
            os_memcpy(out->auto_attr.brightness, src->autoAttr.brightness, sizeof(out->auto_attr.brightness));
            os_memcpy(out->auto_attr.contrast, src->autoAttr.contrast, sizeof(out->auto_attr.contrast));
            os_memcpy(out->auto_attr.saturation, src->autoAttr.saturation, sizeof(out->auto_attr.saturation));
            os_memcpy(out->auto_attr.hue, src->autoAttr.hue, sizeof(out->auto_attr.hue));
            return AVDK_ERR_OK;
        }
        case BK_CAMERA_SENSOR_IOCTL_SET_INIT_EXPOSURE: {
            const bk_camera_sensor_init_exposure_t *exp = (const bk_camera_sensor_init_exposure_t *)arg;
            AVDK_RETURN_ON_FALSE(exp, AVDK_ERR_INVAL, TAG, "init exposure arg NULL");
            s_gc2083_init_exposure = exp->exposure;
            return AVDK_ERR_OK;
        }
        default:
            return AVDK_ERR_UNSUPPORTED;
    }
}

static void *gc2083_get_sensor_object(bk_camera_sensor_ctlr_t *controller)
{
    bk_camera_csi_sensor_t *csi_sensor = __containerof(controller, bk_camera_csi_sensor_t, ops);
    AVDK_RETURN_ON_FALSE(csi_sensor, NULL, TAG, "csi sensor NULL");
    return (void *)&s_sns_gc2083_obj;
}

static void *gc2083_get_sensor_cfg(bk_camera_sensor_ctlr_t *controller)
{
    bk_camera_csi_sensor_t *csi_sensor = __containerof(controller, bk_camera_csi_sensor_t, ops);
    AVDK_RETURN_ON_FALSE(csi_sensor, NULL, TAG, "csi sensor NULL");
    return (void *)csi_sensor->sensor_config;
}

static const csi_sensor_config_t s_csi_sensor_gc2083 = {
    .name           = "gc2083",
    .clk            = MCLK_24M,
    .mipi_data_type = BK_CAM_GC2083_MIPI_DT_RAW10,
    .default_width  = BK_CAM_GC2083_WIDTH_1080P,
    .default_height = BK_CAM_GC2083_HEIGHT_1080P,
    .default_fps    = BK_CAM_GC2083_FPS_MAX,
    .id             = ID_UNKNOW,
    .address        = BK_CAM_GC2083_I2C_ADDR_7BIT_PRIMARY,
    .init           = gc2083_init,
    .detect         = gc2083_detect,
    .set_ppi        = gc2083_set_ppi,
    .set_fps        = gc2083_set_fps,
    .reg_ctrl       = gc2083_reg_ctrl,
};

static const ISP_PUB_ATTR_S s_gc2083_mipi_linear_attr = {
    .pSnsObj      = (void *)&s_sns_gc2083_obj,
    .ispInputType = INPUT_TYPE_SENSOR,
    .ispMode      = ISP_MODE_RAW,
    .hdrMode      = HDR_MODE_LINEAR,
    .pixelFormat  = PIXEL_FORMAT_RGGB10,
    .snsFps       = 30U * ISP_SNS_FPS_ACCU,
};

static bool gc2083_probe_address(bk_camera_bus_t *bus, uint8_t write_addr, uint8_t *out_h, uint8_t *out_l)
{
    uint8_t hb = 0U;
    uint8_t lb = 0U;
    bus->write_address = write_addr;
    bus->read16(bus, BK_CAM_GC2083_REG_CHIP_ID_H, &hb);
    bus->read16(bus, BK_CAM_GC2083_REG_CHIP_ID_L, &lb);
    if (out_h != NULL) {
        *out_h = hb;
    }
    if (out_l != NULL) {
        *out_l = lb;
    }
    return bk_cam_gc2083_match_chip_id(hb, lb);
}

avdk_err_t gc2083_detect(bk_camera_sensor_handle_t *handle, bk_camera_sensor_config_t *config)
{
    AVDK_RETURN_ON_FALSE(handle && config && config->bus, AVDK_ERR_GENERIC, TAG, "invalid detect args");

    LOGI("%s reset_pin=%u pwdn_pin=%u\n", __func__, (unsigned)config->pin_reset, (unsigned)config->pin_pwdn);

    if (config->pin_pwdn != BK_CAMERA_PIN_INVALID) {
        BK_LOG_ON_ERR(bk_gpio_enable_output(config->pin_pwdn));
        bk_gpio_set_capacity(config->pin_pwdn, GPIO_DRIVER_CAPACITY_3);
        bk_gpio_set_output_high(config->pin_pwdn);
        rtos_delay_milliseconds(10);
    }

    if (config->pin_reset != BK_CAMERA_PIN_INVALID) {
        BK_LOG_ON_ERR(bk_gpio_enable_output(config->pin_reset));
        bk_gpio_set_capacity(config->pin_reset, GPIO_DRIVER_CAPACITY_3);
        bk_gpio_set_output_high(config->pin_reset);
        rtos_delay_milliseconds(10);
    }

    static const uint8_t probe_addrs[2] = {
        BK_CAM_GC2083_I2C_ADDR_8BIT_PRIMARY,
        BK_CAM_GC2083_I2C_ADDR_8BIT_ALT,
    };

    uint8_t hb_id = 0U;
    uint8_t lb_id = 0U;
    bool matched = false;
    for (size_t i = 0U; i < GC2083_ARRAY_SIZE(probe_addrs); ++i) {
        if (gc2083_probe_address(config->bus, probe_addrs[i], &hb_id, &lb_id)) {
            s_gc2083_write_addr = probe_addrs[i];
            matched = true;
            break;
        }
    }

    if (!matched) {
        if (config->pin_reset != BK_CAMERA_PIN_INVALID) {
            bk_gpio_set_output_low(config->pin_reset);
        }
        if (config->pin_pwdn != BK_CAMERA_PIN_INVALID) {
            bk_gpio_set_output_low(config->pin_pwdn);
        }
        return AVDK_ERR_GENERIC;
    }

    LOGI("%s success addr=0x%02X id=0x%02X%02X\n",
         __func__, (unsigned)s_gc2083_write_addr, (unsigned)hb_id, (unsigned)lb_id);

    bk_camera_csi_sensor_t *csi_sensor = (bk_camera_csi_sensor_t *)os_malloc(sizeof(bk_camera_csi_sensor_t));
    AVDK_RETURN_ON_FALSE(csi_sensor, AVDK_ERR_NOMEM, TAG, AVDK_ERR_NOMEM_TEXT);
    os_memset(csi_sensor, 0, sizeof(*csi_sensor));
    config->bus->write_address = s_gc2083_write_addr;
    os_memcpy(&csi_sensor->config, config, sizeof(bk_camera_sensor_config_t));

    csi_sensor->ops.init                  = gc2083_init;
    csi_sensor->ops.set_format            = gc2083_set_format;
    csi_sensor->ops.reg_ctrl              = gc2083_reg_ctrl;
    csi_sensor->ops.set_hmirror           = gc2083_set_hmirror;
    csi_sensor->ops.set_vflip             = gc2083_set_vflip;
    csi_sensor->ops.get_sensor_object     = gc2083_get_sensor_object;
    csi_sensor->ops.get_sensor_cfg        = gc2083_get_sensor_cfg;
    csi_sensor->ops.query_support_formats = gc2083_query_support_formats;
    csi_sensor->ops.ioctl                 = gc2083_ioctl;

    csi_sensor->isp_pub_attr  = &s_gc2083_mipi_linear_attr;
    csi_sensor->sensor_config = &s_csi_sensor_gc2083;
    *handle = (bk_camera_sensor_handle_t)&csi_sensor->ops;
    return AVDK_ERR_OK;
}

BK_CAMERA_SENSOR_DETECT_SECTION(gc2083_detect, CSI_CAMERA_PORT);

#endif /* BK_OF_TARGET_ARMINO */
