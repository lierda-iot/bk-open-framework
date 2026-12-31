/* SPDX-License-Identifier: Apache-2.0 */
#ifndef BK_ESP_CAM_BRIDGE_H
#define BK_ESP_CAM_BRIDGE_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/** Port identifiers mirrored cleanly without forcing ESP-IDF headers onto Armino callers */
typedef enum {
    BK_ESP_CAM_PORT_DVP      = 1,
    BK_ESP_CAM_PORT_MIPI_CSI = 2,
} bk_esp_cam_port_t;

/** Pixel format codes aligned with BK_PIXEL_FORMAT_* (avdk_pixel_types.h) */
typedef enum {
    BK_ESP_CAM_PIXFMT_UNKNOWN = 0,
    BK_ESP_CAM_PIXFMT_BGGR8   = 1,
    BK_ESP_CAM_PIXFMT_GBRG8   = 2,
    BK_ESP_CAM_PIXFMT_GRBG8   = 3,
    BK_ESP_CAM_PIXFMT_RGGB8   = 4,
    BK_ESP_CAM_PIXFMT_RAW8    = 5,
    BK_ESP_CAM_PIXFMT_BGGR10  = 6,
    BK_ESP_CAM_PIXFMT_GBRG10  = 7,
    BK_ESP_CAM_PIXFMT_GRBG10  = 8,
    BK_ESP_CAM_PIXFMT_RGGB10  = 9,
    BK_ESP_CAM_PIXFMT_RAW10   = 10,
    BK_ESP_CAM_PIXFMT_RGB565  = 11,
    BK_ESP_CAM_PIXFMT_RGB888  = 17,
    BK_ESP_CAM_PIXFMT_BGR888  = 18,
    BK_ESP_CAM_PIXFMT_NV12    = 23,
    BK_ESP_CAM_PIXFMT_YUYV    = 25,
    BK_ESP_CAM_PIXFMT_UYVY    = 27,
} bk_esp_cam_pixfmt_t;

/** Generic SCCB register bus callbacks (can wrap bk_camera_bus_t or custom sw_i2c) */
typedef struct {
    void *ctx;
    int (*set_addr_7bit)(void *ctx, uint8_t addr_7bit);
    int (*read8)(void *ctx, uint8_t reg, uint8_t *val);
    int (*write8)(void *ctx, uint8_t reg, uint8_t val);
    int (*read16)(void *ctx, uint16_t reg, uint8_t *val);
    int (*write16)(void *ctx, uint16_t reg, uint8_t val);
} bk_esp_cam_sccb_ops_t;

/** Format metadata translated from esp_cam_sensor_format_t */
typedef struct {
    const char *name;
    uint16_t width;
    uint16_t height;
    uint16_t fps;
    uint32_t xclk_hz;
    bk_esp_cam_pixfmt_t pixel_fmt;
    uint8_t mipi_data_type;
    uint8_t mipi_lanes;
    bool is_raw;
} bk_esp_cam_format_info_t;

typedef struct {
    int reset_pin;           /**< -1 if unused */
    int pwdn_pin;            /**< -1 if unused */
    int xclk_pin;            /**< -1 if unused */
    int32_t xclk_freq_hz;    /**< XCLK frequency in Hz (0 if managed externally) */
    uint32_t i2c_scl_hz;     /**< SCCB I2C clock frequency (default 100000 when 0) */
    bk_esp_cam_port_t port;  /**< DVP or MIPI_CSI */
} bk_esp_cam_bridge_probe_cfg_t;

/** Opaque handle owning a detected esp_cam_sensor_device_t + its SCCB IO handle */
typedef struct bk_esp_cam_session bk_esp_cam_session_t;

/**
 * @brief Translate an ESP output format enum (esp_cam_sensor_output_format_t) into MIPI CSI-2 DataType.
 * @return MIPI CSI-2 DataType (e.g. 0x2B RAW10, 0x2A RAW8, 0x1E YUV422, 0x22 RGB565), or 0 if unsupported.
 */
uint8_t bk_esp_cam_bridge_map_mipi_dt(int esp_output_fmt);

/**
 * @brief Translate ESP output format + Bayer pattern into BK_PIXEL_FORMAT_* equivalent code.
 */
bk_esp_cam_pixfmt_t bk_esp_cam_bridge_map_pixel_fmt(int esp_output_fmt, int esp_bayer_pattern);

/**
 * @brief Return true if the ESP output format is a raw Bayer format requiring external ISP.
 */
bool bk_esp_cam_bridge_is_raw_format(int esp_output_fmt);

/**
 * @brief Auto-detect an esp_cam_sensor over an ESP-IDF v5 i2c_master_bus_handle_t.
 * @param i2c_bus_handle Opaque i2c_master_bus_handle_t created via i2c_new_master_bus().
 * @return 0 on success, negative error code on failure.
 */
int bk_esp_cam_bridge_probe_i2c(void *i2c_bus_handle,
                                const bk_esp_cam_bridge_probe_cfg_t *cfg,
                                bk_esp_cam_session_t **out_session);

/**
 * @brief Auto-detect an esp_cam_sensor over generic register read/write callbacks (e.g. bk_camera_bus_t).
 * @return 0 on success, negative error code on failure.
 */
int bk_esp_cam_bridge_probe_callbacks(const bk_esp_cam_sccb_ops_t *bus_ops,
                                      const bk_esp_cam_bridge_probe_cfg_t *cfg,
                                      bk_esp_cam_session_t **out_session);

/**
 * @brief Query sensor name and chip PID from an active session.
 */
const char *bk_esp_cam_bridge_get_name(const bk_esp_cam_session_t *session);
uint16_t bk_esp_cam_bridge_get_pid(const bk_esp_cam_session_t *session);
uint8_t bk_esp_cam_bridge_get_sccb_addr_7bit(const bk_esp_cam_session_t *session);

/**
 * @brief Enumerate supported formats translated into bk_esp_cam_format_info_t entries.
 * @return Number of entries written into out_formats (up to max_count), or negative error.
 */
int bk_esp_cam_bridge_list_formats(bk_esp_cam_session_t *session,
                                   bk_esp_cam_format_info_t *out_formats,
                                   size_t max_count);

/**
 * @brief Select and apply the matching (width, height, fps) format on the underlying esp_cam_sensor.
 *        When width==0 && height==0, applies the sensor's default format.
 */
int bk_esp_cam_bridge_set_format(bk_esp_cam_session_t *session,
                                 uint16_t width,
                                 uint16_t height,
                                 uint16_t fps,
                                 bk_esp_cam_format_info_t *out_applied);

/**
 * @brief Control sensor streaming (1=on, 0=off), hmirror/vflip, and 3A exposure/gain parameters.
 */
int bk_esp_cam_bridge_set_stream(bk_esp_cam_session_t *session, bool enable);
int bk_esp_cam_bridge_set_hmirror(bk_esp_cam_session_t *session, bool enable);
int bk_esp_cam_bridge_set_vflip(bk_esp_cam_session_t *session, bool enable);
int bk_esp_cam_bridge_set_exposure(bk_esp_cam_session_t *session, int32_t int_time);
int bk_esp_cam_bridge_set_gain(bk_esp_cam_session_t *session, int32_t gain_index);
int bk_esp_cam_bridge_read_reg(bk_esp_cam_session_t *session, uint32_t reg, uint32_t *out_val);
int bk_esp_cam_bridge_write_reg(bk_esp_cam_session_t *session, uint32_t reg, uint32_t val);

/**
 * @brief Stop streaming and release esp_cam_sensor_device_t and SCCB resources.
 */
void bk_esp_cam_bridge_destroy(bk_esp_cam_session_t *session);

#if defined(BK_OF_TARGET_ARMINO) && BK_OF_TARGET_ARMINO && defined(CONFIG_BK_CAMERA) && CONFIG_BK_CAMERA
#include <common/avdk_pixel_types.h>
#include <components/bk_camera_sensor.h>

/**
 * @brief Auto-detect any compiled espressif/esp_cam_sensor over BK7259 bk_camera_bus_t
 *        and wrap it as a native bk_camera_sensor_handle_t for bk_isp_camera_* pipelines.
 *
 * @param config           Native BK camera sensor config (bus + reset/pwdn pins).
 * @param port             DVP_CAMERA_PORT or CSI_CAMERA_PORT.
 * @param custom_vsi_calib Optional VeriSilicon ISP_CALIB_DATA_S pointer for RAW sensors (NULL for YUV/bypass).
 * @param out_handle       Returned native bk_camera_sensor_handle_t.
 */
avdk_err_t bk_esp_cam_bridge_auto_detect(bk_camera_sensor_config_t *config,
                                         bk_camera_port_t port,
                                         const void *custom_vsi_calib,
                                         bk_camera_sensor_handle_t *out_handle);

/**
 * @brief Destroy a native bk_camera_sensor_handle_t created by bk_esp_cam_bridge_auto_detect().
 */
void bk_esp_cam_bridge_sensor_destroy(bk_camera_sensor_handle_t handle);
#endif

#ifdef __cplusplus
}
#endif

#endif /* BK_ESP_CAM_BRIDGE_H */
