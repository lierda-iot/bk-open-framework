/* SPDX-License-Identifier: Apache-2.0 */
#if defined(BK_OF_TARGET_ARMINO) && defined(CONFIG_BK_CAMERA) && CONFIG_BK_CAMERA

#include "bk_esp_cam_bridge.h"

#include <avdk_check.h>
#include <common/avdk_pixel_types.h>
#include <components/bk_camera_bus.h>
#include <components/bk_camera_sensor.h>
#include <driver/isp.h>
#include <driver/mipi_csi.h>
#include <os/mem.h>
#include <os/os.h>

#include "mpi_isp_calib.h"
#include "vsi_comm_isp.h"
#include "vsi_comm_sns.h"

#define TAG "esp_cam_br"
#define LOGI(...) BK_LOGI(TAG, ##__VA_ARGS__)
#define LOGW(...) BK_LOGW(TAG, ##__VA_ARGS__)
#define LOGE(...) BK_LOGE(TAG, ##__VA_ARGS__)

#define BK_ESP_CAM_MAX_FORMATS 16U

typedef struct {
    bk_camera_csi_sensor_t base; /* base.ops is returned as bk_camera_sensor_handle_t */
    bk_esp_cam_session_t *session;
    bk_camera_port_t port;
    const ISP_CALIB_DATA_S *custom_calib;
    ISP_SNS_OBJ_S vsi_sns_obj;
    bk_camera_sensor_format_t bk_formats[BK_ESP_CAM_MAX_FORMATS];
    size_t bk_format_count;
} bk_esp_cam_wrapper_t;

static bk_esp_cam_wrapper_t *s_active_vsi_wrapper = NULL;

/* ---------------- bk_camera_bus_t -> bk_esp_cam_sccb_ops_t ---------------- */

static int bk_bus_set_addr_7bit(void *ctx, uint8_t addr_7bit)
{
    bk_camera_bus_t *bus = (bk_camera_bus_t *)ctx;
    if (bus == NULL) {
        return -1;
    }
    bus->write_address = (uint16_t)((uint16_t)addr_7bit << 1U);
    return 0;
}

static int bk_bus_read8(void *ctx, uint8_t reg, uint8_t *val)
{
    bk_camera_bus_t *bus = (bk_camera_bus_t *)ctx;
    if (bus == NULL || bus->read8 == NULL || val == NULL) {
        return -1;
    }
    return (bus->read8(bus, reg, val) == AVDK_ERR_OK) ? 0 : -1;
}

static int bk_bus_write8(void *ctx, uint8_t reg, uint8_t val)
{
    bk_camera_bus_t *bus = (bk_camera_bus_t *)ctx;
    if (bus == NULL || bus->write8 == NULL) {
        return -1;
    }
    return (bus->write8(bus, reg, val) == AVDK_ERR_OK) ? 0 : -1;
}

static int bk_bus_read16(void *ctx, uint16_t reg, uint8_t *val)
{
    bk_camera_bus_t *bus = (bk_camera_bus_t *)ctx;
    if (bus == NULL || bus->read16 == NULL || val == NULL) {
        return -1;
    }
    return (bus->read16(bus, reg, val) == AVDK_ERR_OK) ? 0 : -1;
}

static int bk_bus_write16(void *ctx, uint16_t reg, uint8_t val)
{
    bk_camera_bus_t *bus = (bk_camera_bus_t *)ctx;
    if (bus == NULL || bus->write16 == NULL) {
        return -1;
    }
    return (bus->write16(bus, reg, val) == AVDK_ERR_OK) ? 0 : -1;
}

/* ---------------- Generic VSI ISP_SNS_OBJ_S Bridge ---------------- */

static int bridge_vsi_init(ISP_PORT isp_port, vsi_u8_t sns_dev)
{
    (void)isp_port;
    (void)sns_dev;
    return 0;
}

static int bridge_vsi_exit(ISP_PORT isp_port)
{
    (void)isp_port;
    return 0;
}

static int bridge_vsi_write_reg(ISP_PORT isp_port, vsi_u32_t addr, vsi_u32_t data)
{
    (void)isp_port;
    if (s_active_vsi_wrapper == NULL) {
        return 0;
    }
    return bk_esp_cam_bridge_write_reg(s_active_vsi_wrapper->session, addr, data);
}

static int bridge_vsi_read_reg(ISP_PORT isp_port, vsi_u32_t addr, vsi_u32_t *pdata)
{
    (void)isp_port;
    if (s_active_vsi_wrapper == NULL || pdata == NULL) {
        return 0;
    }
    uint32_t v = 0U;
    int rc = bk_esp_cam_bridge_read_reg(s_active_vsi_wrapper->session, addr, &v);
    *pdata = v;
    return rc;
}

static int bridge_vsi_set_mode(ISP_PORT isp_port, ISP_SNS_MODE_S *mode)
{
    (void)isp_port;
    (void)mode;
    return 0;
}

static int bridge_vsi_set_stream(ISP_PORT isp_port, vsi_bool_t stream)
{
    (void)isp_port;
    if (s_active_vsi_wrapper == NULL) {
        return 0;
    }
    (void)bk_esp_cam_bridge_set_stream(s_active_vsi_wrapper->session, stream != 0);
    return 0;
}

static int bridge_vsi_set_isp_default(ISP_PORT isp_port)
{
    if (s_active_vsi_wrapper != NULL && s_active_vsi_wrapper->custom_calib != NULL) {
        VSI_MPI_ISP_SetCalib(isp_port, (ISP_CALIB_DATA_S *)s_active_vsi_wrapper->custom_calib);
    }
    return 0;
}

static int bridge_vsi_init_isp_sns_func(ISP_SNS_FUNC_S *fn)
{
    fn->pfnSensorInit    = bridge_vsi_init;
    fn->pfnSensorExit    = bridge_vsi_exit;
    fn->pfnWriteReg      = bridge_vsi_write_reg;
    fn->pfnReadReg       = bridge_vsi_read_reg;
    fn->pfnSetMode       = bridge_vsi_set_mode;
    fn->pfnSetStream     = bridge_vsi_set_stream;
    fn->pfnSetIspDefault = bridge_vsi_set_isp_default;
    return 0;
}

static int bridge_vsi_init_ae_sns_func(AE_SNS_FUNC_S *fn)
{
    /* shortcut: YUV/RGB sensors use internal 3A; RAW sensors needing closed-loop VSI AE
     * should attach a sensor-specific AE_SNS_FUNC_S and VSI ISP_CALIB_DATA_S table. */
    (void)fn;
    return 0;
}

/* ---------------- bk_camera_sensor_ctlr_t Operations ---------------- */

static bk_esp_cam_wrapper_t *wrapper_from_ctlr(bk_camera_sensor_ctlr_t *controller)
{
    bk_camera_csi_sensor_t *base = __containerof(controller, bk_camera_csi_sensor_t, ops);
    return __containerof(base, bk_esp_cam_wrapper_t, base);
}

static int bridge_sensor_init(bk_camera_sensor_ctlr_t *controller)
{
    bk_esp_cam_wrapper_t *w = wrapper_from_ctlr(controller);
    bk_camera_bus_t *bus = w->base.config.bus;
    if (w->port == CSI_CAMERA_PORT) {
        bk_mipi_csi_ext_set_enable(0);
        bk_mipi_csi_phy_term_set(0x303, 0x808);
    } else {
        bk_dvp_io_config();
    }
    if (bus != NULL && w->bk_format_count > 0U && w->bk_formats[0].xclk != 0U &&
        bus->pin_xclk != BK_CAMERA_PIN_INVALID) {
        if (w->port == CSI_CAMERA_PORT) {
            bk_cis_auxs_clock_enable(w->bk_formats[0].xclk, bus->pin_xclk, 1U);
        } else {
            bk_cis_mclk_clock_enable(w->bk_formats[0].xclk, bus->pin_xclk, 1U);
        }
    }
    return (bk_esp_cam_bridge_set_format(w->session, 0U, 0U, 0U, NULL) == 0) ? AVDK_ERR_OK : AVDK_ERR_GENERIC;
}

static int bridge_sensor_set_format(bk_camera_sensor_ctlr_t *controller, bk_camera_sensor_format_t *format)
{
    AVDK_RETURN_ON_FALSE(controller && format, AVDK_ERR_INVAL, TAG, "invalid args");
    bk_esp_cam_wrapper_t *w = wrapper_from_ctlr(controller);
    bk_camera_bus_t *bus = w->base.config.bus;

    bk_esp_cam_format_info_t applied;
    if (bk_esp_cam_bridge_set_format(w->session, format->width, format->height, format->fps, &applied) != 0) {
        LOGE("esp_cam_sensor set_format(%ux%u@%u) failed\n",
             (unsigned)format->width, (unsigned)format->height, (unsigned)format->fps);
        return AVDK_ERR_UNSUPPORTED;
    }

    if (bus != NULL && applied.xclk_hz != 0U && bus->pin_xclk != BK_CAMERA_PIN_INVALID) {
        if (w->port == CSI_CAMERA_PORT) {
            bk_cis_auxs_clock_enable(applied.xclk_hz, bus->pin_xclk, 1U);
        } else {
            bk_cis_mclk_clock_enable(applied.xclk_hz, bus->pin_xclk, 1U);
        }
    }

    if (w->port == CSI_CAMERA_PORT && applied.mipi_data_type != 0U) {
        bk_mipi_csi_controller_init(applied.width, applied.height, applied.mipi_data_type);
        bk_mipi_csi_controller_reset();
    }

    (void)bk_esp_cam_bridge_set_stream(w->session, true);
    return AVDK_ERR_OK;
}

static avdk_err_t bridge_sensor_set_hmirror(bk_camera_sensor_ctlr_t *controller, bool enable)
{
    bk_esp_cam_wrapper_t *w = wrapper_from_ctlr(controller);
    return (bk_esp_cam_bridge_set_hmirror(w->session, enable) == 0) ? AVDK_ERR_OK : AVDK_ERR_UNSUPPORTED;
}

static avdk_err_t bridge_sensor_set_vflip(bk_camera_sensor_ctlr_t *controller, bool enable)
{
    bk_esp_cam_wrapper_t *w = wrapper_from_ctlr(controller);
    return (bk_esp_cam_bridge_set_vflip(w->session, enable) == 0) ? AVDK_ERR_OK : AVDK_ERR_UNSUPPORTED;
}

static avdk_err_t bridge_sensor_query_formats(bk_camera_sensor_ctlr_t *controller,
                                              bk_camera_sensor_format_array_t *format_array)
{
    AVDK_RETURN_ON_FALSE(controller && format_array, AVDK_ERR_INVAL, TAG, "invalid args");
    bk_esp_cam_wrapper_t *w = wrapper_from_ctlr(controller);
    format_array->format_array = w->bk_formats;
    format_array->size = (uint32_t)w->bk_format_count;
    return AVDK_ERR_OK;
}

static void *bridge_sensor_get_object(bk_camera_sensor_ctlr_t *controller)
{
    bk_esp_cam_wrapper_t *w = wrapper_from_ctlr(controller);
    s_active_vsi_wrapper = w;
    return &w->vsi_sns_obj;
}

avdk_err_t bk_esp_cam_bridge_auto_detect(bk_camera_sensor_config_t *config,
                                         bk_camera_port_t port,
                                         const void *custom_vsi_calib,
                                         bk_camera_sensor_handle_t *out_handle)
{
    AVDK_RETURN_ON_FALSE(config && config->bus && out_handle, AVDK_ERR_INVAL, TAG, "invalid args");
    *out_handle = NULL;

    bk_esp_cam_sccb_ops_t sccb_ops = {
        .ctx = config->bus,
        .set_addr_7bit = bk_bus_set_addr_7bit,
        .read8 = bk_bus_read8,
        .write8 = bk_bus_write8,
        .read16 = bk_bus_read16,
        .write16 = bk_bus_write16,
    };

    bk_esp_cam_bridge_probe_cfg_t pcfg = {
        .reset_pin = (config->pin_reset == BK_CAMERA_PIN_INVALID) ? -1 : (int)config->pin_reset,
        .pwdn_pin  = (config->pin_pwdn == BK_CAMERA_PIN_INVALID) ? -1 : (int)config->pin_pwdn,
        .xclk_pin  = -1, /* XCLK is owned by bk_camera_bus / bk_cis_*_clock_enable */
        .xclk_freq_hz = 0,
        .i2c_scl_hz = 100000U,
        .port = (port == CSI_CAMERA_PORT) ? BK_ESP_CAM_PORT_MIPI_CSI : BK_ESP_CAM_PORT_DVP,
    };

    bk_esp_cam_session_t *session = NULL;
    if (bk_esp_cam_bridge_probe_callbacks(&sccb_ops, &pcfg, &session) != 0 || session == NULL) {
        return AVDK_ERR_NODEV;
    }

    bk_esp_cam_wrapper_t *w = (bk_esp_cam_wrapper_t *)os_malloc(sizeof(bk_esp_cam_wrapper_t));
    if (w == NULL) {
        bk_esp_cam_bridge_destroy(session);
        return AVDK_ERR_NOMEM;
    }
    os_memset(w, 0, sizeof(*w));
    os_memcpy(&w->base.config, config, sizeof(bk_camera_sensor_config_t));
    w->session = session;
    w->port = port;
    w->custom_calib = (const ISP_CALIB_DATA_S *)custom_vsi_calib;
    w->vsi_sns_obj.pfnInitIspSnsFunc = bridge_vsi_init_isp_sns_func;
    w->vsi_sns_obj.pfnInitAeSnsFunc  = bridge_vsi_init_ae_sns_func;
    w->vsi_sns_obj.userData          = w;

    bk_esp_cam_format_info_t esp_fmts[BK_ESP_CAM_MAX_FORMATS];
    int n = bk_esp_cam_bridge_list_formats(session, esp_fmts, BK_ESP_CAM_MAX_FORMATS);
    if (n > 0) {
        w->bk_format_count = (size_t)n;
        for (int i = 0; i < n; ++i) {
            w->bk_formats[i].width            = esp_fmts[i].width;
            w->bk_formats[i].height           = esp_fmts[i].height;
            w->bk_formats[i].fps              = esp_fmts[i].fps;
            w->bk_formats[i].xclk             = esp_fmts[i].xclk_hz;
            w->bk_formats[i].output_pixel_fmt = (bk_pixel_format_t)esp_fmts[i].pixel_fmt;
        }
    }

    w->base.ops.init                  = bridge_sensor_init;
    w->base.ops.set_format            = bridge_sensor_set_format;
    w->base.ops.set_hmirror           = bridge_sensor_set_hmirror;
    w->base.ops.set_vflip             = bridge_sensor_set_vflip;
    w->base.ops.query_support_formats = bridge_sensor_query_formats;
    w->base.ops.get_sensor_object     = bridge_sensor_get_object;

    LOGI("detected esp_cam_sensor '%s' pid=0x%04x addr=0x%02x fmts=%u\n",
         bk_esp_cam_bridge_get_name(session),
         (unsigned)bk_esp_cam_bridge_get_pid(session),
         (unsigned)bk_esp_cam_bridge_get_sccb_addr_7bit(session),
         (unsigned)w->bk_format_count);

    *out_handle = &w->base.ops;
    return AVDK_ERR_OK;
}

void bk_esp_cam_bridge_sensor_destroy(bk_camera_sensor_handle_t handle)
{
    if (handle == NULL) {
        return;
    }
    bk_esp_cam_wrapper_t *w = wrapper_from_ctlr(handle);
    if (s_active_vsi_wrapper == w) {
        s_active_vsi_wrapper = NULL;
    }
    bk_esp_cam_bridge_destroy(w->session);
    os_free(w);
}

#endif /* BK_OF_TARGET_ARMINO && CONFIG_BK_CAMERA */
