/* SPDX-License-Identifier: Apache-2.0 */
#include "bk_esp_cam_bridge.h"

#include <assert.h>
#include <stdio.h>
#include <string.h>

#include "driver/i2c_master.h"
#include "driver/ledc.h"
#include "esp_cam_sensor_types.h"
#include "esp_cam_sensor_xclk.h"
#include "i2c_bus.h"

/* ---------------- Mock OV2640 (DVP YUV/RGB, 7-bit addr 0x30) ---------------- */
typedef struct {
    uint8_t bank;
    uint8_t latched_reg;
    uint8_t regs[2][256];
    uint32_t write_count;
} mock_ov2640_t;

static esp_err_t mock_ov2640_i2c(i2c_port_t port, uint16_t addr,
                                 const uint8_t *wbuf, size_t wlen,
                                 uint8_t *rbuf, size_t rlen,
                                 void *ctx)
{
    (void)port;
    (void)addr;
    mock_ov2640_t *dev = (mock_ov2640_t *)ctx;
    if (wbuf != NULL && wlen == 1U && (rbuf == NULL || rlen == 0U)) {
        dev->latched_reg = wbuf[0];
        return ESP_OK;
    }
    if ((wbuf == NULL || wlen == 0U) && rbuf != NULL && rlen >= 1U) {
        rbuf[0] = (dev->latched_reg == 0xFFU) ? dev->bank : dev->regs[dev->bank][dev->latched_reg];
        return ESP_OK;
    }
    if (wbuf != NULL && wlen >= 2U && (rbuf == NULL || rlen == 0U)) {
        uint8_t reg = wbuf[0];
        uint8_t val = wbuf[1];
        if (reg == 0xFFU) {
            dev->bank = val & 0x01U;
        } else {
            dev->regs[dev->bank][reg] = val;
        }
        dev->write_count++;
        return ESP_OK;
    }
    if (wbuf != NULL && wlen >= 1U && rbuf != NULL && rlen >= 1U) {
        uint8_t reg = wbuf[0];
        if (reg == 0xFFU) {
            rbuf[0] = dev->bank;
        } else {
            rbuf[0] = dev->regs[dev->bank][reg];
        }
        return ESP_OK;
    }
    return ESP_ERR_INVALID_ARG;
}

/* ---------------- Mock GC2053 (MIPI-CSI RAW10, 7-bit addr 0x37) ---------------- */
typedef struct {
    uint8_t latched_reg;
    uint8_t regs[256];
    uint32_t write_count;
} mock_gc2053_t;

static esp_err_t mock_gc2053_i2c(i2c_port_t port, uint16_t addr,
                                 const uint8_t *wbuf, size_t wlen,
                                 uint8_t *rbuf, size_t rlen,
                                 void *ctx)
{
    (void)port;
    (void)addr;
    mock_gc2053_t *dev = (mock_gc2053_t *)ctx;
    if (wbuf != NULL && wlen == 1U && (rbuf == NULL || rlen == 0U)) {
        dev->latched_reg = wbuf[0];
        return ESP_OK;
    }
    if ((wbuf == NULL || wlen == 0U) && rbuf != NULL && rlen >= 1U) {
        rbuf[0] = dev->regs[dev->latched_reg];
        return ESP_OK;
    }
    if (wbuf != NULL && wlen >= 2U && (rbuf == NULL || rlen == 0U)) {
        dev->regs[wbuf[0]] = wbuf[1];
        dev->write_count++;
        return ESP_OK;
    }
    if (wbuf != NULL && wlen >= 1U && rbuf != NULL && rlen >= 1U) {
        rbuf[0] = dev->regs[wbuf[0]];
        return ESP_OK;
    }
    return ESP_ERR_INVALID_ARG;
}

/* ---------------- Mock Generic Callback Bus (mirrors bk_camera_bus_t with GC0308) ---------------- */
typedef struct {
    uint8_t active_addr_7bit;
    uint8_t regs[256];
    uint32_t write_count;
} mock_cb_bus_t;

static int mock_cb_set_addr(void *ctx, uint8_t addr_7bit)
{
    ((mock_cb_bus_t *)ctx)->active_addr_7bit = addr_7bit;
    return 0;
}

static int mock_cb_read8(void *ctx, uint8_t reg, uint8_t *val)
{
    mock_cb_bus_t *b = (mock_cb_bus_t *)ctx;
    if (b->active_addr_7bit != 0x21U) {
        return -1;
    }
    *val = b->regs[reg];
    return 0;
}

static int mock_cb_write8(void *ctx, uint8_t reg, uint8_t val)
{
    mock_cb_bus_t *b = (mock_cb_bus_t *)ctx;
    if (b->active_addr_7bit != 0x21U) {
        return -1;
    }
    b->regs[reg] = val;
    b->write_count++;
    return 0;
}

static void test_format_mapping(void)
{
    assert(bk_esp_cam_bridge_map_mipi_dt(ESP_CAM_SENSOR_PIXFORMAT_RAW10) == 0x2BU);
    assert(bk_esp_cam_bridge_map_mipi_dt(ESP_CAM_SENSOR_PIXFORMAT_RAW8) == 0x2AU);
    assert(bk_esp_cam_bridge_map_mipi_dt(ESP_CAM_SENSOR_PIXFORMAT_YUV422_YUYV) == 0x1EU);
    assert(bk_esp_cam_bridge_map_mipi_dt(ESP_CAM_SENSOR_PIXFORMAT_RGB565_LE) == 0x22U);
    assert(bk_esp_cam_bridge_map_mipi_dt(ESP_CAM_SENSOR_PIXFORMAT_JPEG) == 0U);

    assert(bk_esp_cam_bridge_is_raw_format(ESP_CAM_SENSOR_PIXFORMAT_RAW10));
    assert(bk_esp_cam_bridge_is_raw_format(ESP_CAM_SENSOR_PIXFORMAT_RAW8));
    assert(!bk_esp_cam_bridge_is_raw_format(ESP_CAM_SENSOR_PIXFORMAT_YUV422_YUYV));

    assert(bk_esp_cam_bridge_map_pixel_fmt(ESP_CAM_SENSOR_PIXFORMAT_RAW10, ESP_CAM_SENSOR_BAYER_RGGB) == BK_ESP_CAM_PIXFMT_RGGB10);
    assert(bk_esp_cam_bridge_map_pixel_fmt(ESP_CAM_SENSOR_PIXFORMAT_RAW8, ESP_CAM_SENSOR_BAYER_BGGR) == BK_ESP_CAM_PIXFMT_BGGR8);
    assert(bk_esp_cam_bridge_map_pixel_fmt(ESP_CAM_SENSOR_PIXFORMAT_YUV422_YUYV, 0) == BK_ESP_CAM_PIXFMT_YUYV);
    assert(bk_esp_cam_bridge_map_pixel_fmt(ESP_CAM_SENSOR_PIXFORMAT_RGB565_LE, 0) == BK_ESP_CAM_PIXFMT_RGB565);
}

static void test_xclk_ledc_shim(void)
{
    esp_cam_sensor_xclk_handle_t xclk = NULL;
    assert(esp_cam_sensor_xclk_allocate(ESP_CAM_SENSOR_XCLK_LEDC, &xclk) == ESP_OK);
    assert(xclk != NULL);

    esp_cam_sensor_xclk_config_t cfg = {
        .ledc_cfg = {
            .timer = LEDC_TIMER_0,
            .clk_cfg = LEDC_AUTO_CLK,
            .channel = LEDC_CHANNEL_0,
            .xclk_freq_hz = 24000000U,
            .xclk_pin = 27,
        },
    };
    assert(esp_cam_sensor_xclk_start(xclk, &cfg) == ESP_OK);

    int gpio = -1;
    uint32_t freq = 0U;
    assert(bk_esp_ledc_get_channel_state(LEDC_CHANNEL_0, &gpio, &freq));
    assert(gpio == 27 && freq == 24000000U);

    assert(esp_cam_sensor_xclk_stop(xclk) == ESP_OK);
    assert(!bk_esp_ledc_get_channel_state(LEDC_CHANNEL_0, &gpio, &freq));
    assert(esp_cam_sensor_xclk_free(xclk) == ESP_OK);
}

static void test_ov2640_dvp_end_to_end(void)
{
    bk_esp_i2c_clear_mocks();
    mock_ov2640_t ov = {0};
    ov.regs[1][0x0AU] = 0x26U; /* OV2640 PIDH */
    ov.regs[1][0x0BU] = 0x42U; /* OV2640 PIDL */
    assert(bk_esp_i2c_register_mock(I2C_NUM_0, 0x30U, mock_ov2640_i2c, &ov) == ESP_OK);

    i2c_master_bus_config_t bus_cfg = {
        .i2c_port = I2C_NUM_0,
        .sda_io_num = 1,
        .scl_io_num = 0,
        .clk_source = I2C_CLK_SRC_DEFAULT,
    };
    i2c_master_bus_handle_t bus = NULL;
    assert(i2c_new_master_bus(&bus_cfg, &bus) == ESP_OK);

    bk_esp_cam_bridge_probe_cfg_t pcfg = {
        .reset_pin = -1,
        .pwdn_pin = -1,
        .xclk_pin = -1,
        .xclk_freq_hz = 20000000,
        .i2c_scl_hz = 100000U,
        .port = BK_ESP_CAM_PORT_DVP,
    };
    bk_esp_cam_session_t *sess = NULL;
    assert(bk_esp_cam_bridge_probe_i2c(bus, &pcfg, &sess) == 0);
    assert(sess != NULL);
    assert(strcmp(bk_esp_cam_bridge_get_name(sess), "OV2640") == 0);
    assert(bk_esp_cam_bridge_get_pid(sess) == 0x26U);
    assert(bk_esp_cam_bridge_get_sccb_addr_7bit(sess) == 0x30U);

    bk_esp_cam_format_info_t fmts[8];
    int n = bk_esp_cam_bridge_list_formats(sess, fmts, 8U);
    assert(n >= 1);

    bk_esp_cam_format_info_t applied = {0};
    assert(bk_esp_cam_bridge_set_format(sess, 640U, 480U, 6U, &applied) == 0);
    assert(applied.width == 640U && applied.height == 480U && applied.fps == 6U);
    assert(!applied.is_raw);
    assert(ov.write_count > 50U);

    assert(bk_esp_cam_bridge_set_stream(sess, true) == 0);
    assert(bk_esp_cam_bridge_set_stream(sess, false) == 0);

    bk_esp_cam_bridge_destroy(sess);
    assert(i2c_del_master_bus(bus) == ESP_OK);
}

static void test_gc2053_mipi_end_to_end(void)
{
    bk_esp_i2c_clear_mocks();
    mock_gc2053_t gc = {0};
    gc.regs[0xF0U] = 0x20U; /* GC2053 PIDH */
    gc.regs[0xF1U] = 0x53U; /* GC2053 PIDL */
    assert(bk_esp_i2c_register_mock(I2C_NUM_0, 0x37U, mock_gc2053_i2c, &gc) == ESP_OK);

    i2c_master_bus_config_t bus_cfg = {
        .i2c_port = I2C_NUM_0,
        .sda_io_num = 70,
        .scl_io_num = 69,
        .clk_source = I2C_CLK_SRC_DEFAULT,
    };
    i2c_master_bus_handle_t bus = NULL;
    assert(i2c_new_master_bus(&bus_cfg, &bus) == ESP_OK);

    bk_esp_cam_bridge_probe_cfg_t pcfg = {
        .reset_pin = -1,
        .pwdn_pin = -1,
        .xclk_pin = -1,
        .xclk_freq_hz = 24000000,
        .i2c_scl_hz = 100000U,
        .port = BK_ESP_CAM_PORT_MIPI_CSI,
    };
    bk_esp_cam_session_t *sess = NULL;
    assert(bk_esp_cam_bridge_probe_i2c(bus, &pcfg, &sess) == 0);
    assert(sess != NULL);
    assert(strcmp(bk_esp_cam_bridge_get_name(sess), "GC2053") == 0);
    assert(bk_esp_cam_bridge_get_pid(sess) == 0x2053U);
    assert(bk_esp_cam_bridge_get_sccb_addr_7bit(sess) == 0x37U);

    bk_esp_cam_format_info_t fmts[4];
    int n = bk_esp_cam_bridge_list_formats(sess, fmts, 4U);
    assert(n >= 1);
    assert(fmts[0].width == 1920U && fmts[0].height == 1080U);
    assert(fmts[0].mipi_data_type == 0x2BU);
    assert(fmts[0].is_raw);

    bk_esp_cam_format_info_t applied = {0};
    assert(bk_esp_cam_bridge_set_format(sess, 1920U, 1080U, 30U, &applied) == 0);
    assert(applied.width == 1920U && applied.height == 1080U);
    assert(gc.write_count > 50U);

    assert(bk_esp_cam_bridge_set_stream(sess, true) == 0);
    bk_esp_cam_bridge_destroy(sess);
    assert(i2c_del_master_bus(bus) == ESP_OK);
}

static void test_callback_sccb_adapter(void)
{
    mock_cb_bus_t cb_bus = {0};
    cb_bus.regs[0x00U] = 0x9BU; /* GC0308 PID */

    bk_esp_cam_sccb_ops_t ops = {
        .ctx = &cb_bus,
        .set_addr_7bit = mock_cb_set_addr,
        .read8 = mock_cb_read8,
        .write8 = mock_cb_write8,
    };
    bk_esp_cam_bridge_probe_cfg_t pcfg = {
        .reset_pin = -1,
        .pwdn_pin = -1,
        .xclk_pin = -1,
        .xclk_freq_hz = 20000000,
        .port = BK_ESP_CAM_PORT_DVP,
    };

    bk_esp_cam_session_t *sess = NULL;
    assert(bk_esp_cam_bridge_probe_callbacks(&ops, &pcfg, &sess) == 0);
    assert(sess != NULL);
    assert(strcmp(bk_esp_cam_bridge_get_name(sess), "GC0308") == 0);
    assert(bk_esp_cam_bridge_get_pid(sess) == 0x9BU);
    assert(bk_esp_cam_bridge_set_format(sess, 640U, 480U, 16U, NULL) == 0);
    assert(cb_bus.write_count > 50U);
    bk_esp_cam_bridge_destroy(sess);
}

int main(void)
{
    test_format_mapping();
    test_xclk_ledc_shim();
    test_ov2640_dvp_end_to_end();
    test_gc2053_mipi_end_to_end();
    test_callback_sccb_adapter();
    printf("PASS: test_bk_esp_cam_bridge\n");
    return 0;
}
