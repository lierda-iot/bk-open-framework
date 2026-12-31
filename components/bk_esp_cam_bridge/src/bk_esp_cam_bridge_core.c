/* SPDX-License-Identifier: Apache-2.0 */
#include "bk_esp_cam_bridge.h"

#include <stdlib.h>
#include <string.h>

#include "esp_cam_sensor.h"
#include "esp_cam_sensor_detect.h"
#include "esp_cam_sensor_types.h"
#include "esp_sccb_i2c.h"
#include "esp_sccb_intf.h"
#include "esp_sccb_io_interface.h"

#define BK_ESP_CAM_DEFAULT_I2C_HZ 100000U

struct bk_esp_cam_session {
    esp_cam_sensor_device_t *dev;
    esp_sccb_io_handle_t sccb_io;
    uint8_t sccb_addr_7bit;
    bk_esp_cam_port_t port;
    bk_esp_cam_format_info_t cur_fmt;
};

/* ---------------- Callback-backed esp_sccb_io_t Adapter ---------------- */

typedef struct {
    esp_sccb_io_t base;
    bk_esp_cam_sccb_ops_t ops;
    uint8_t addr_7bit;
    uint8_t pending_reg8;
    bool has_pending_reg8;
} bk_cb_sccb_io_t;

static esp_err_t cb_sccb_select_addr(bk_cb_sccb_io_t *io)
{
    if (io->ops.set_addr_7bit != NULL) {
        return (io->ops.set_addr_7bit(io->ops.ctx, io->addr_7bit) == 0) ? ESP_OK : ESP_FAIL;
    }
    return ESP_OK;
}

static esp_err_t cb_transmit_a8v8(esp_sccb_io_t *handle, const uint8_t *buf, size_t size, int timeout_ms)
{
    (void)timeout_ms;
    bk_cb_sccb_io_t *io = (bk_cb_sccb_io_t *)handle;
    if (io == NULL || buf == NULL || size < 2U || io->ops.write8 == NULL) {
        return ESP_ERR_INVALID_ARG;
    }
    if (cb_sccb_select_addr(io) != ESP_OK) {
        return ESP_FAIL;
    }
    return (io->ops.write8(io->ops.ctx, buf[0], buf[1]) == 0) ? ESP_OK : ESP_FAIL;
}

static esp_err_t cb_transmit_a16v8(esp_sccb_io_t *handle, const uint8_t *buf, size_t size, int timeout_ms)
{
    (void)timeout_ms;
    bk_cb_sccb_io_t *io = (bk_cb_sccb_io_t *)handle;
    if (io == NULL || buf == NULL || size < 3U || io->ops.write16 == NULL) {
        return ESP_ERR_INVALID_ARG;
    }
    if (cb_sccb_select_addr(io) != ESP_OK) {
        return ESP_FAIL;
    }
    uint16_t reg = (uint16_t)(((uint16_t)buf[0] << 8U) | buf[1]);
    return (io->ops.write16(io->ops.ctx, reg, buf[2]) == 0) ? ESP_OK : ESP_FAIL;
}

static esp_err_t cb_transmit_receive_a8v8(esp_sccb_io_t *handle,
                                          const uint8_t *wbuf, size_t wsize,
                                          uint8_t *rbuf, size_t rsize,
                                          int timeout_ms)
{
    (void)timeout_ms;
    bk_cb_sccb_io_t *io = (bk_cb_sccb_io_t *)handle;
    if (io == NULL || wbuf == NULL || rbuf == NULL || wsize < 1U || rsize < 1U || io->ops.read8 == NULL) {
        return ESP_ERR_INVALID_ARG;
    }
    if (cb_sccb_select_addr(io) != ESP_OK) {
        return ESP_FAIL;
    }
    return (io->ops.read8(io->ops.ctx, wbuf[0], &rbuf[0]) == 0) ? ESP_OK : ESP_FAIL;
}

static esp_err_t cb_transmit_receive_a16v8(esp_sccb_io_t *handle,
                                           const uint8_t *wbuf, size_t wsize,
                                           uint8_t *rbuf, size_t rsize,
                                           int timeout_ms)
{
    (void)timeout_ms;
    bk_cb_sccb_io_t *io = (bk_cb_sccb_io_t *)handle;
    if (io == NULL || wbuf == NULL || rbuf == NULL || wsize < 2U || rsize < 1U || io->ops.read16 == NULL) {
        return ESP_ERR_INVALID_ARG;
    }
    if (cb_sccb_select_addr(io) != ESP_OK) {
        return ESP_FAIL;
    }
    uint16_t reg = (uint16_t)(((uint16_t)wbuf[0] << 8U) | wbuf[1]);
    return (io->ops.read16(io->ops.ctx, reg, &rbuf[0]) == 0) ? ESP_OK : ESP_FAIL;
}

static esp_err_t cb_transmit_v16(esp_sccb_io_t *handle, const uint8_t *buf, size_t size, int timeout_ms)
{
    (void)timeout_ms;
    bk_cb_sccb_io_t *io = (bk_cb_sccb_io_t *)handle;
    if (io == NULL || buf == NULL || size < 1U) {
        return ESP_ERR_INVALID_ARG;
    }
    if (cb_sccb_select_addr(io) != ESP_OK) {
        return ESP_FAIL;
    }
    /* esp_sccb_transmit_receive_reg_a8v8 issues 1-byte address phase via transmit_v16 */
    if (size == 1U) {
        io->pending_reg8 = buf[0];
        io->has_pending_reg8 = true;
        return ESP_OK;
    }
    if (size == 2U && io->ops.write8 != NULL) {
        return (io->ops.write8(io->ops.ctx, buf[0], buf[1]) == 0) ? ESP_OK : ESP_FAIL;
    }
    return ESP_ERR_NOT_SUPPORTED;
}

static esp_err_t cb_receive_v16(esp_sccb_io_t *handle, uint8_t *rbuf, size_t rsize, int timeout_ms)
{
    (void)timeout_ms;
    bk_cb_sccb_io_t *io = (bk_cb_sccb_io_t *)handle;
    if (io == NULL || rbuf == NULL || rsize < 1U || !io->has_pending_reg8 || io->ops.read8 == NULL) {
        return ESP_ERR_INVALID_ARG;
    }
    if (cb_sccb_select_addr(io) != ESP_OK) {
        return ESP_FAIL;
    }
    io->has_pending_reg8 = false;
    return (io->ops.read8(io->ops.ctx, io->pending_reg8, &rbuf[0]) == 0) ? ESP_OK : ESP_FAIL;
}

static esp_err_t cb_del(esp_sccb_io_t *handle)
{
    free(handle);
    return ESP_OK;
}

static esp_err_t create_cb_sccb_io(const bk_esp_cam_sccb_ops_t *ops,
                                   uint8_t addr_7bit,
                                   esp_sccb_io_handle_t *out_io)
{
    bk_cb_sccb_io_t *io = (bk_cb_sccb_io_t *)calloc(1U, sizeof(bk_cb_sccb_io_t));
    if (io == NULL) {
        return ESP_ERR_NO_MEM;
    }
    io->ops = *ops;
    io->addr_7bit = addr_7bit;
    io->base.transmit_reg_a8v8 = cb_transmit_a8v8;
    io->base.transmit_reg_a16v8 = cb_transmit_a16v8;
    io->base.transmit_receive_reg_a8v8 = cb_transmit_receive_a8v8;
    io->base.transmit_receive_reg_a16v8 = cb_transmit_receive_a16v8;
    io->base.transmit_v16 = cb_transmit_v16;
    io->base.receive_v16 = cb_receive_v16;
    io->base.del = cb_del;
    *out_io = &io->base;
    return ESP_OK;
}

/* ---------------- Format & Port Translation ---------------- */

static esp_cam_sensor_port_t to_esp_port(bk_esp_cam_port_t port)
{
    return (port == BK_ESP_CAM_PORT_MIPI_CSI) ? ESP_CAM_SENSOR_MIPI_CSI : ESP_CAM_SENSOR_DVP;
}

uint8_t bk_esp_cam_bridge_map_mipi_dt(int esp_output_fmt)
{
    switch ((esp_cam_sensor_output_format_t)esp_output_fmt) {
        case ESP_CAM_SENSOR_PIXFORMAT_RAW8:
        case ESP_CAM_SENSOR_PIXFORMAT_GRAYSCALE:
            return 0x2AU;
        case ESP_CAM_SENSOR_PIXFORMAT_RAW10:
            return 0x2BU;
        case ESP_CAM_SENSOR_PIXFORMAT_RAW12:
            return 0x2CU;
        case ESP_CAM_SENSOR_PIXFORMAT_YUV422_UYVY:
        case ESP_CAM_SENSOR_PIXFORMAT_YUV422_YUYV:
            return 0x1EU;
        case ESP_CAM_SENSOR_PIXFORMAT_RGB565_LE:
        case ESP_CAM_SENSOR_PIXFORMAT_RGB565_BE:
            return 0x22U;
        case ESP_CAM_SENSOR_PIXFORMAT_RGB888:
        case ESP_CAM_SENSOR_PIXFORMAT_BGR888:
            return 0x24U;
        default:
            return 0U;
    }
}

bool bk_esp_cam_bridge_is_raw_format(int esp_output_fmt)
{
    switch ((esp_cam_sensor_output_format_t)esp_output_fmt) {
        case ESP_CAM_SENSOR_PIXFORMAT_RAW8:
        case ESP_CAM_SENSOR_PIXFORMAT_RAW10:
        case ESP_CAM_SENSOR_PIXFORMAT_RAW12:
            return true;
        default:
            return false;
    }
}

bk_esp_cam_pixfmt_t bk_esp_cam_bridge_map_pixel_fmt(int esp_output_fmt, int esp_bayer_pattern)
{
    switch ((esp_cam_sensor_output_format_t)esp_output_fmt) {
        case ESP_CAM_SENSOR_PIXFORMAT_RAW8:
            switch ((esp_cam_sensor_bayer_pattern_t)esp_bayer_pattern) {
                case ESP_CAM_SENSOR_BAYER_RGGB: return BK_ESP_CAM_PIXFMT_RGGB8;
                case ESP_CAM_SENSOR_BAYER_GRBG: return BK_ESP_CAM_PIXFMT_GRBG8;
                case ESP_CAM_SENSOR_BAYER_GBRG: return BK_ESP_CAM_PIXFMT_GBRG8;
                case ESP_CAM_SENSOR_BAYER_BGGR: return BK_ESP_CAM_PIXFMT_BGGR8;
                default:                        return BK_ESP_CAM_PIXFMT_RAW8;
            }
        case ESP_CAM_SENSOR_PIXFORMAT_RAW10:
            switch ((esp_cam_sensor_bayer_pattern_t)esp_bayer_pattern) {
                case ESP_CAM_SENSOR_BAYER_RGGB: return BK_ESP_CAM_PIXFMT_RGGB10;
                case ESP_CAM_SENSOR_BAYER_GRBG: return BK_ESP_CAM_PIXFMT_GRBG10;
                case ESP_CAM_SENSOR_BAYER_GBRG: return BK_ESP_CAM_PIXFMT_GBRG10;
                case ESP_CAM_SENSOR_BAYER_BGGR: return BK_ESP_CAM_PIXFMT_BGGR10;
                default:                        return BK_ESP_CAM_PIXFMT_RAW10;
            }
        case ESP_CAM_SENSOR_PIXFORMAT_RGB565_LE:
        case ESP_CAM_SENSOR_PIXFORMAT_RGB565_BE:
            return BK_ESP_CAM_PIXFMT_RGB565;
        case ESP_CAM_SENSOR_PIXFORMAT_RGB888:
            return BK_ESP_CAM_PIXFMT_RGB888;
        case ESP_CAM_SENSOR_PIXFORMAT_BGR888:
            return BK_ESP_CAM_PIXFMT_BGR888;
        case ESP_CAM_SENSOR_PIXFORMAT_YUV422_YUYV:
            return BK_ESP_CAM_PIXFMT_YUYV;
        case ESP_CAM_SENSOR_PIXFORMAT_YUV422_UYVY:
            return BK_ESP_CAM_PIXFMT_UYVY;
        case ESP_CAM_SENSOR_PIXFORMAT_YUV420:
            return BK_ESP_CAM_PIXFMT_NV12;
        default:
            return BK_ESP_CAM_PIXFMT_UNKNOWN;
    }
}

static void translate_format(const esp_cam_sensor_format_t *src, bk_esp_cam_format_info_t *dst)
{
    memset(dst, 0, sizeof(*dst));
    if (src == NULL) {
        return;
    }
    int bayer = -1;
    if (src->isp_info != NULL) {
        bayer = (int)src->isp_info->isp_v1_info.bayer_type;
    }
    dst->name = src->name;
    dst->width = src->width;
    dst->height = src->height;
    dst->fps = src->fps;
    dst->xclk_hz = (src->xclk > 0) ? (uint32_t)src->xclk : 0U;
    dst->pixel_fmt = bk_esp_cam_bridge_map_pixel_fmt((int)src->format, bayer);
    dst->mipi_data_type = bk_esp_cam_bridge_map_mipi_dt((int)src->format);
    dst->mipi_lanes = (src->port == ESP_CAM_SENSOR_MIPI_CSI) ? (uint8_t)src->mipi_info.lane_num : 0U;
    dst->is_raw = bk_esp_cam_bridge_is_raw_format((int)src->format);
}

/* ---------------- Auto-Detection & Session Lifecycle ---------------- */

typedef esp_err_t (*sccb_factory_fn_t)(void *factory_ctx, uint16_t addr_7bit, esp_sccb_io_handle_t *out_io);

static int probe_with_factory(sccb_factory_fn_t factory,
                              void *factory_ctx,
                              const bk_esp_cam_bridge_probe_cfg_t *cfg,
                              bk_esp_cam_session_t **out_session)
{
    if (factory == NULL || cfg == NULL || out_session == NULL) {
        return -1;
    }
    *out_session = NULL;

    esp_cam_sensor_detect_fn_t *start = NULL;
    esp_cam_sensor_detect_fn_t *end = NULL;
    esp_cam_sensor_detect_get_array(&start, &end);
    if (start == NULL || end == NULL || start >= end) {
        return -2;
    }

    esp_cam_sensor_port_t target_port = to_esp_port(cfg->port);

    for (esp_cam_sensor_detect_fn_t *p = start; p < end; ++p) {
        if (p->detect == NULL || p->port != target_port) {
            continue;
        }
        esp_sccb_io_handle_t sccb_io = NULL;
        if (factory(factory_ctx, p->sccb_addr, &sccb_io) != ESP_OK || sccb_io == NULL) {
            continue;
        }

        esp_cam_sensor_config_t scfg;
        memset(&scfg, 0, sizeof(scfg));
        scfg.sccb_handle = sccb_io;
        scfg.reset_pin = (gpio_num_t)cfg->reset_pin;
        scfg.pwdn_pin = (gpio_num_t)cfg->pwdn_pin;
        scfg.xclk_pin = (gpio_num_t)cfg->xclk_pin;
        scfg.xclk_freq_hz = cfg->xclk_freq_hz;
        scfg.sensor_port = target_port;

        esp_cam_sensor_device_t *dev = p->detect(&scfg);
        if (dev != NULL) {
            bk_esp_cam_session_t *sess = (bk_esp_cam_session_t *)calloc(1U, sizeof(bk_esp_cam_session_t));
            if (sess == NULL) {
                (void)esp_cam_sensor_del_dev(dev);
                (void)esp_sccb_del_i2c_io(sccb_io);
                return -3;
            }
            sess->dev = dev;
            sess->sccb_io = sccb_io;
            sess->sccb_addr_7bit = (uint8_t)(p->sccb_addr & 0x7FU);
            sess->port = cfg->port;
            if (dev->cur_format != NULL) {
                translate_format(dev->cur_format, &sess->cur_fmt);
            }
            *out_session = sess;
            return 0;
        }

        (void)esp_sccb_del_i2c_io(sccb_io);
    }

    return -4;
}

typedef struct {
    i2c_master_bus_handle_t bus;
    uint32_t scl_hz;
} i2c_factory_ctx_t;

static esp_err_t i2c_sccb_factory(void *ctx, uint16_t addr_7bit, esp_sccb_io_handle_t *out_io)
{
    i2c_factory_ctx_t *ic = (i2c_factory_ctx_t *)ctx;
    sccb_i2c_config_t sccb_cfg;
    memset(&sccb_cfg, 0, sizeof(sccb_cfg));
    sccb_cfg.dev_addr_length = I2C_ADDR_BIT_LEN_7;
    sccb_cfg.device_address = addr_7bit;
    sccb_cfg.scl_speed_hz = (ic->scl_hz != 0U) ? ic->scl_hz : BK_ESP_CAM_DEFAULT_I2C_HZ;
    return sccb_new_i2c_io(ic->bus, &sccb_cfg, out_io);
}

static esp_err_t callback_sccb_factory(void *ctx, uint16_t addr_7bit, esp_sccb_io_handle_t *out_io)
{
    const bk_esp_cam_sccb_ops_t *ops = (const bk_esp_cam_sccb_ops_t *)ctx;
    return create_cb_sccb_io(ops, (uint8_t)(addr_7bit & 0x7FU), out_io);
}

int bk_esp_cam_bridge_probe_i2c(void *i2c_bus_handle,
                                const bk_esp_cam_bridge_probe_cfg_t *cfg,
                                bk_esp_cam_session_t **out_session)
{
    if (i2c_bus_handle == NULL || cfg == NULL || out_session == NULL) {
        return -1;
    }
    i2c_factory_ctx_t fctx = {
        .bus = (i2c_master_bus_handle_t)i2c_bus_handle,
        .scl_hz = cfg->i2c_scl_hz,
    };
    return probe_with_factory(i2c_sccb_factory, &fctx, cfg, out_session);
}

int bk_esp_cam_bridge_probe_callbacks(const bk_esp_cam_sccb_ops_t *bus_ops,
                                      const bk_esp_cam_bridge_probe_cfg_t *cfg,
                                      bk_esp_cam_session_t **out_session)
{
    if (bus_ops == NULL || cfg == NULL || out_session == NULL) {
        return -1;
    }
    return probe_with_factory(callback_sccb_factory, (void *)bus_ops, cfg, out_session);
}

const char *bk_esp_cam_bridge_get_name(const bk_esp_cam_session_t *session)
{
    if (session == NULL || session->dev == NULL) {
        return NULL;
    }
    return esp_cam_sensor_get_name(session->dev);
}

uint16_t bk_esp_cam_bridge_get_pid(const bk_esp_cam_session_t *session)
{
    if (session == NULL || session->dev == NULL) {
        return 0U;
    }
    return session->dev->id.pid;
}

uint8_t bk_esp_cam_bridge_get_sccb_addr_7bit(const bk_esp_cam_session_t *session)
{
    if (session == NULL) {
        return 0U;
    }
    return session->sccb_addr_7bit;
}

int bk_esp_cam_bridge_list_formats(bk_esp_cam_session_t *session,
                                   bk_esp_cam_format_info_t *out_formats,
                                   size_t max_count)
{
    if (session == NULL || session->dev == NULL || out_formats == NULL || max_count == 0U) {
        return -1;
    }
    esp_cam_sensor_format_array_t arr;
    memset(&arr, 0, sizeof(arr));
    if (esp_cam_sensor_query_format(session->dev, &arr) != ESP_OK || arr.format_array == NULL) {
        return -2;
    }
    size_t n = (arr.count < max_count) ? (size_t)arr.count : max_count;
    for (size_t i = 0U; i < n; ++i) {
        translate_format(&arr.format_array[i], &out_formats[i]);
    }
    return (int)n;
}

int bk_esp_cam_bridge_set_format(bk_esp_cam_session_t *session,
                                 uint16_t width,
                                 uint16_t height,
                                 uint16_t fps,
                                 bk_esp_cam_format_info_t *out_applied)
{
    if (session == NULL || session->dev == NULL) {
        return -1;
    }

    const esp_cam_sensor_format_t *chosen = NULL;
    if (width != 0U || height != 0U) {
        esp_cam_sensor_format_array_t arr;
        memset(&arr, 0, sizeof(arr));
        if (esp_cam_sensor_query_format(session->dev, &arr) != ESP_OK || arr.format_array == NULL || arr.count == 0U) {
            return -2;
        }
        for (uint32_t i = 0U; i < arr.count; ++i) {
            const esp_cam_sensor_format_t *f = &arr.format_array[i];
            if (f->width == width && f->height == height && (fps == 0U || f->fps == fps)) {
                chosen = f;
                break;
            }
        }
        if (chosen == NULL) {
            for (uint32_t i = 0U; i < arr.count; ++i) {
                const esp_cam_sensor_format_t *f = &arr.format_array[i];
                if (f->width == width && f->height == height) {
                    chosen = f;
                    break;
                }
            }
        }
        if (chosen == NULL) {
            return -3;
        }
    }

    if (esp_cam_sensor_set_format(session->dev, chosen) != ESP_OK) {
        return -4;
    }

    esp_cam_sensor_format_t actual;
    memset(&actual, 0, sizeof(actual));
    if (esp_cam_sensor_get_format(session->dev, &actual) == ESP_OK) {
        translate_format(&actual, &session->cur_fmt);
    } else if (chosen != NULL) {
        translate_format(chosen, &session->cur_fmt);
    }

    if (out_applied != NULL) {
        *out_applied = session->cur_fmt;
    }
    return 0;
}

int bk_esp_cam_bridge_set_stream(bk_esp_cam_session_t *session, bool enable)
{
    if (session == NULL || session->dev == NULL) {
        return -1;
    }
    int flag = enable ? 1 : 0;
    return (esp_cam_sensor_ioctl(session->dev, ESP_CAM_SENSOR_IOC_S_STREAM, &flag) == ESP_OK) ? 0 : -2;
}

int bk_esp_cam_bridge_set_hmirror(bk_esp_cam_session_t *session, bool enable)
{
    if (session == NULL || session->dev == NULL) {
        return -1;
    }
    int32_t val = enable ? 1 : 0;
    return (esp_cam_sensor_set_para_value(session->dev, ESP_CAM_SENSOR_HMIRROR, &val, sizeof(val)) == ESP_OK) ? 0 : -2;
}

int bk_esp_cam_bridge_set_vflip(bk_esp_cam_session_t *session, bool enable)
{
    if (session == NULL || session->dev == NULL) {
        return -1;
    }
    int32_t val = enable ? 1 : 0;
    return (esp_cam_sensor_set_para_value(session->dev, ESP_CAM_SENSOR_VFLIP, &val, sizeof(val)) == ESP_OK) ? 0 : -2;
}

int bk_esp_cam_bridge_set_exposure(bk_esp_cam_session_t *session, int32_t int_time)
{
    if (session == NULL || session->dev == NULL) {
        return -1;
    }
    return (esp_cam_sensor_set_para_value(session->dev, ESP_CAM_SENSOR_INT_TIME, &int_time, sizeof(int_time)) == ESP_OK) ? 0 : -2;
}

int bk_esp_cam_bridge_set_gain(bk_esp_cam_session_t *session, int32_t gain_index)
{
    if (session == NULL || session->dev == NULL) {
        return -1;
    }
    return (esp_cam_sensor_set_para_value(session->dev, ESP_CAM_SENSOR_GAIN, &gain_index, sizeof(gain_index)) == ESP_OK) ? 0 : -2;
}

int bk_esp_cam_bridge_read_reg(bk_esp_cam_session_t *session, uint32_t reg, uint32_t *out_val)
{
    if (session == NULL || session->dev == NULL || out_val == NULL) {
        return -1;
    }
    esp_cam_sensor_reg_val_t rv = { .regaddr = reg, .value = 0U };
    if (esp_cam_sensor_ioctl(session->dev, ESP_CAM_SENSOR_IOC_G_REG, &rv) != ESP_OK) {
        return -2;
    }
    *out_val = rv.value;
    return 0;
}

int bk_esp_cam_bridge_write_reg(bk_esp_cam_session_t *session, uint32_t reg, uint32_t val)
{
    if (session == NULL || session->dev == NULL) {
        return -1;
    }
    esp_cam_sensor_reg_val_t rv = { .regaddr = reg, .value = val };
    return (esp_cam_sensor_ioctl(session->dev, ESP_CAM_SENSOR_IOC_S_REG, &rv) == ESP_OK) ? 0 : -2;
}

void bk_esp_cam_bridge_destroy(bk_esp_cam_session_t *session)
{
    if (session == NULL) {
        return;
    }
    if (session->dev != NULL) {
        int off = 0;
        (void)esp_cam_sensor_ioctl(session->dev, ESP_CAM_SENSOR_IOC_S_STREAM, &off);
        (void)esp_cam_sensor_del_dev(session->dev);
    }
    if (session->sccb_io != NULL) {
        (void)esp_sccb_del_i2c_io(session->sccb_io);
    }
    free(session);
}
