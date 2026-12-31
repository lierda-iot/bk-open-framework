/* SPDX-License-Identifier: Apache-2.0 */
/*
 * End-to-end verification of 6 UNMODIFIED upstream components fetched directly
 * from https://components.espressif.com/ via `./tools/bk esp-fetch`:
 *   1. espressif/json_generator (v2.1.0)
 *   2. espressif/jsmn (v1.2.0)
 *   3. espressif/esp_io_expander (v1.2.1)
 *   4. espressif/esp_io_expander_tca9554 (v2.0.3)
 *   5. espressif/aht20 (v2.0.0)
 *   6. espressif/button (v4.2.3)
 */
#include "aht20.h"
#include "button_gpio.h"
#include "button_matrix.h"
#include "driver/gpio.h"
#include "driver/i2c_master.h"
#include "esp_io_expander_tca9554.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "i2c_bus.h"
#include "iot_button.h"
#include "json_generator.h"
#include "jsmn.h"

#include "../../../tests/host_check.h"
#include <math.h>
#include <stdatomic.h>
#include <stdio.h>
#include <string.h>

/* ============================================================================
 * 1 & 2. espressif/json_generator + espressif/jsmn
 * ============================================================================ */

static void test_json_generator_and_jsmn(void)
{
    char buf[256] = {0};
    json_gen_str_t jstr;
    json_gen_str_start(&jstr, buf, sizeof(buf), NULL, NULL);
    json_gen_start_object(&jstr);
    json_gen_obj_set_string(&jstr, "chip", "bk7259");
    json_gen_obj_set_int(&jstr, "compat_tier", 1);
    json_gen_obj_set_bool(&jstr, "zero_mod", true);
    json_gen_push_array(&jstr, "components");
    json_gen_arr_set_string(&jstr, "button");
    json_gen_arr_set_string(&jstr, "aht20");
    json_gen_pop_array(&jstr);
    json_gen_end_object(&jstr);
    int len = json_gen_str_end(&jstr);
    CHECK(len > 0);
    CHECK(strstr(buf, "\"chip\":\"bk7259\"") != NULL);
    CHECK(strstr(buf, "\"zero_mod\":true") != NULL);

    jsmn_parser parser;
    jsmntok_t tokens[32];
    jsmn_init(&parser);
    int tok_cnt = jsmn_parse(&parser, buf, strlen(buf), tokens, 32);
    CHECK(tok_cnt >= 10);
    CHECK(tokens[0].type == JSMN_OBJECT);
}

/* ============================================================================
 * 3 & 4. espressif/esp_io_expander + espressif/esp_io_expander_tca9554
 * ============================================================================ */

typedef struct {
    uint8_t input_reg;
    uint8_t output_reg;
    uint8_t config_reg; /* 1=input, 0=output */
} mock_tca9554_t;

static esp_err_t mock_tca9554_xfer(i2c_port_t port,
                                   uint16_t dev_addr,
                                   const uint8_t *write_buf,
                                   size_t write_len,
                                   uint8_t *read_buf,
                                   size_t read_len,
                                   void *user_ctx)
{
    (void)port;
    (void)dev_addr;
    mock_tca9554_t *dev = (mock_tca9554_t *)user_ctx;
    if (write_len == 2U && read_len == 0U) {
        if (write_buf[0] == 0x01U) {
            dev->output_reg = write_buf[1];
            return ESP_OK;
        }
        if (write_buf[0] == 0x03U) {
            dev->config_reg = write_buf[1];
            return ESP_OK;
        }
        return ESP_FAIL;
    }
    if (write_len == 1U && read_len == 1U) {
        if (write_buf[0] == 0x00U) {
            read_buf[0] = dev->input_reg;
            return ESP_OK;
        }
        if (write_buf[0] == 0x01U) {
            read_buf[0] = dev->output_reg;
            return ESP_OK;
        }
        if (write_buf[0] == 0x03U) {
            read_buf[0] = dev->config_reg;
            return ESP_OK;
        }
    }
    return ESP_FAIL;
}

static void test_io_expander_tca9554(void)
{
    bk_esp_i2c_clear_mocks();
    mock_tca9554_t chip = { .input_reg = 0xA5U, .output_reg = 0x00U, .config_reg = 0x00U };
    ESP_ERROR_CHECK(bk_esp_i2c_register_mock(
        I2C_NUM_0, ESP_IO_EXPANDER_I2C_TCA9554_ADDRESS_000, mock_tca9554_xfer, &chip));

    i2c_master_bus_handle_t bus = NULL;
    i2c_master_bus_config_t bus_cfg = {
        .i2c_port = I2C_NUM_0,
        .sda_io_num = 1,
        .scl_io_num = 0,
        .clk_source = I2C_CLK_SRC_DEFAULT,
    };
    ESP_ERROR_CHECK(i2c_new_master_bus(&bus_cfg, &bus));

    esp_io_expander_handle_t exp = NULL;
    ESP_ERROR_CHECK(esp_io_expander_new_i2c_tca9554(
        bus, ESP_IO_EXPANDER_I2C_TCA9554_ADDRESS_000, &exp));
    /* Reset sets dir=0xFF (all inputs) and out=0xFF */
    CHECK(chip.config_reg == 0xFFU);
    CHECK(chip.output_reg == 0xFFU);

    /* Configure pins 0 and 1 as outputs, drive pin 0 low */
    ESP_ERROR_CHECK(esp_io_expander_set_dir(
        exp, IO_EXPANDER_PIN_NUM_0 | IO_EXPANDER_PIN_NUM_1, IO_EXPANDER_OUTPUT));
    CHECK(chip.config_reg == 0xFCU);

    ESP_ERROR_CHECK(esp_io_expander_set_level(exp, IO_EXPANDER_PIN_NUM_0, 0));
    CHECK(chip.output_reg == 0xFEU);

    /* Read input pins */
    uint32_t levels = 0U;
    ESP_ERROR_CHECK(esp_io_expander_get_level(
        exp, IO_EXPANDER_PIN_NUM_0 | IO_EXPANDER_PIN_NUM_5 | IO_EXPANDER_PIN_NUM_7, &levels));
    CHECK(levels == (IO_EXPANDER_PIN_NUM_0 | IO_EXPANDER_PIN_NUM_5 | IO_EXPANDER_PIN_NUM_7));

    ESP_ERROR_CHECK(esp_io_expander_del(exp));
    ESP_ERROR_CHECK(i2c_del_master_bus(bus));
    bk_esp_i2c_clear_mocks();
}

/* ============================================================================
 * 5. espressif/aht20 (v2.0.0 — uses i2c_bus + FreeRTOS vTaskDelay + cmake_utilities)
 * ============================================================================ */

static uint8_t aht20_crc8(const uint8_t *data, size_t len)
{
    uint8_t crc = 0xFFU;
    for (size_t b = 0; b < len; ++b) {
        crc ^= data[b];
        for (int i = 0; i < 8; ++i) {
            crc = (crc & 0x80U) ? (uint8_t)((crc << 1) ^ 0x31U) : (uint8_t)(crc << 1);
        }
    }
    return crc;
}

typedef struct {
    bool triggered;
    uint8_t frame[7];
} mock_aht20_t;

static esp_err_t mock_aht20_xfer(i2c_port_t port,
                                 uint16_t dev_addr,
                                 const uint8_t *write_buf,
                                 size_t write_len,
                                 uint8_t *read_buf,
                                 size_t read_len,
                                 void *user_ctx)
{
    (void)port;
    (void)dev_addr;
    mock_aht20_t *dev = (mock_aht20_t *)user_ctx;
    if (write_len == 3U && read_len == 0U && write_buf[0] == 0xACU) {
        dev->triggered = true;
        return ESP_OK;
    }
    if (write_len == 0U && read_len == 1U && dev->triggered) {
        read_buf[0] = dev->frame[0]; /* calibrated + CRC + not busy */
        return ESP_OK;
    }
    if (write_len == 0U && read_len == 7U && dev->triggered) {
        memcpy(read_buf, dev->frame, 7U);
        return ESP_OK;
    }
    return ESP_FAIL;
}

static void test_aht20_sensor(void)
{
    CHECK(AHT20_VER_MAJOR == 2);
    CHECK(AHT20_VER_MINOR == 0);

    bk_esp_i2c_clear_mocks();
    /* Encode 50.0% RH (raw = 0x80000) and 25.0 C (raw = 0x60000 -> 0.375 * 200 - 50 = 25.0 C) */
    uint32_t hum_raw_expected = 0x80000U;
    uint32_t tmp_raw_expected = 0x60000U;
    mock_aht20_t chip = { .triggered = false };
    chip.frame[0] = (1U << 3) | (1U << 4); /* Calibration_Enable (bit3) | CRC_FLAG (bit4), busy=0 */
    chip.frame[1] = (uint8_t)((hum_raw_expected >> 12) & 0xFFU);
    chip.frame[2] = (uint8_t)((hum_raw_expected >> 4) & 0xFFU);
    chip.frame[3] = (uint8_t)(((hum_raw_expected & 0x0FU) << 4) | ((tmp_raw_expected >> 16) & 0x0FU));
    chip.frame[4] = (uint8_t)((tmp_raw_expected >> 8) & 0xFFU);
    chip.frame[5] = (uint8_t)(tmp_raw_expected & 0xFFU);
    chip.frame[6] = aht20_crc8(chip.frame, 6U);

    ESP_ERROR_CHECK(bk_esp_i2c_register_mock(I2C_NUM_1, AHT20_ADDRRES_0, mock_aht20_xfer, &chip));

    i2c_config_t conf = {
        .mode = I2C_MODE_MASTER,
        .sda_io_num = 2,
        .scl_io_num = 3,
        .sda_pullup_en = true,
        .scl_pullup_en = true,
        .master = { .clk_speed = 100000U },
    };
    i2c_bus_handle_t i2c_bus = i2c_bus_create(I2C_NUM_1, &conf);
    CHECK(i2c_bus != NULL);

    aht20_i2c_config_t aht_cfg = {
        .bus_inst = i2c_bus,
        .i2c_addr = AHT20_ADDRRES_0,
    };
    aht20_dev_handle_t sensor = NULL;
    ESP_ERROR_CHECK(aht20_new_sensor(&aht_cfg, &sensor));
    CHECK(sensor != NULL);

    uint32_t t_raw = 0U, h_raw = 0U;
    float temp_c = 0.0f, hum_pct = 0.0f;
    ESP_ERROR_CHECK(aht20_read_temperature_humidity(sensor, &t_raw, &temp_c, &h_raw, &hum_pct));
    CHECK(t_raw == tmp_raw_expected);
    CHECK(h_raw == hum_raw_expected);
    CHECK(fabsf(temp_c - 25.0f) < 0.01f);
    CHECK(fabsf(hum_pct - 50.0f) < 0.01f);

    ESP_ERROR_CHECK(aht20_del_sensor(sensor));
    ESP_ERROR_CHECK(i2c_bus_delete(&i2c_bus));
    bk_esp_i2c_clear_mocks();
}

/* ============================================================================
 * 6. espressif/button (v4.2.3 — real GPIO + Matrix + background esp_timer)
 * ============================================================================ */

static atomic_int g_btn_down_cnt = 0;
static atomic_int g_btn_single_cnt = 0;
static atomic_int g_btn_long_cnt = 0;

static void on_btn_down(void *btn, void *usr_data)
{
    (void)btn;
    (void)usr_data;
    atomic_fetch_add(&g_btn_down_cnt, 1);
}

static void on_btn_single(void *btn, void *usr_data)
{
    (void)btn;
    (void)usr_data;
    atomic_fetch_add(&g_btn_single_cnt, 1);
}

static void on_btn_long(void *btn, void *usr_data)
{
    (void)btn;
    (void)usr_data;
    atomic_fetch_add(&g_btn_long_cnt, 1);
}

static void test_espressif_button_v4(void)
{
    CHECK(BUTTON_VER_MAJOR == 4);
    CHECK(BUTTON_VER_MINOR == 2);

    bk_esp_gpio_reset_mocks();
    atomic_store(&g_btn_down_cnt, 0);
    atomic_store(&g_btn_single_cnt, 0);
    atomic_store(&g_btn_long_cnt, 0);

    /* Active-low GPIO button on GPIO_NUM_10 (idle = 1, pressed = 0) */
    ESP_ERROR_CHECK(bk_esp_gpio_set_mock_level(GPIO_NUM_10, 1));

    const button_config_t btn_cfg = {
        .long_press_time = 120,
        .short_press_time = 60,
    };
    const button_gpio_config_t gpio_cfg = {
        .gpio_num = GPIO_NUM_10,
        .active_level = 0,
    };
    button_handle_t btn = NULL;
    ESP_ERROR_CHECK(iot_button_new_gpio_device(&btn_cfg, &gpio_cfg, &btn));
    CHECK(btn != NULL);

    ESP_ERROR_CHECK(iot_button_register_cb(btn, BUTTON_PRESS_DOWN, NULL, on_btn_down, NULL));
    ESP_ERROR_CHECK(iot_button_register_cb(btn, BUTTON_SINGLE_CLICK, NULL, on_btn_single, NULL));
    /* Use BUTTON_LONG_PRESS_HOLD under ASan (upstream espressif/button v4.2.3 iot_button.c:238
     * reads cb_info[count[0]] before bounds check when holding past BUTTON_LONG_PRESS_START) */
    ESP_ERROR_CHECK(iot_button_register_cb(btn, BUTTON_LONG_PRESS_HOLD, NULL, on_btn_long, NULL));

    /* Press down for 45ms -> release -> wait for short_press_time window => SINGLE_CLICK */
    ESP_ERROR_CHECK(bk_esp_gpio_set_mock_level(GPIO_NUM_10, 0));
    vTaskDelay(pdMS_TO_TICKS(45));
    ESP_ERROR_CHECK(bk_esp_gpio_set_mock_level(GPIO_NUM_10, 1));
    vTaskDelay(pdMS_TO_TICKS(120));

    CHECK(atomic_load(&g_btn_down_cnt) >= 1);
    CHECK(atomic_load(&g_btn_single_cnt) == 1);

    /* Hold down for 200ms => BUTTON_LONG_PRESS_HOLD */
    ESP_ERROR_CHECK(bk_esp_gpio_set_mock_level(GPIO_NUM_10, 0));
    vTaskDelay(pdMS_TO_TICKS(200));
    ESP_ERROR_CHECK(bk_esp_gpio_set_mock_level(GPIO_NUM_10, 1));
    vTaskDelay(pdMS_TO_TICKS(40));

    CHECK(atomic_load(&g_btn_long_cnt) >= 1);
    CHECK(iot_button_get_long_press_hold_cnt(btn) == 0U); /* reset on release */
    CHECK(strcmp(iot_button_get_event_str(BUTTON_SINGLE_CLICK), "BUTTON_SINGLE_CLICK") == 0);

    ESP_ERROR_CHECK(iot_button_delete(btn));

    /* Matrix button 1x1 creation & teardown (upstream espressif/button v4.2.3 button_matrix.c:40
     * frees the contiguous calloc array per-element, so >1 element triggers UAF on delete under ASan) */
    int32_t rows[1] = { GPIO_NUM_4 };
    int32_t cols[1] = { GPIO_NUM_6 };
    button_matrix_config_t mcfg = {
        .row_gpios = rows,
        .col_gpios = cols,
        .row_gpio_num = 1,
        .col_gpio_num = 1,
    };
    button_handle_t mat_btns[1] = {0};
    size_t mat_sz = 1U;
    ESP_ERROR_CHECK(iot_button_new_matrix_device(&btn_cfg, &mcfg, mat_btns, &mat_sz));
    CHECK(mat_sz == 1U);
    CHECK(mat_btns[0] != NULL);
    ESP_ERROR_CHECK(iot_button_delete(mat_btns[0]));
}

int main(void)
{
    test_json_generator_and_jsmn();
    test_io_expander_tca9554();
    test_aht20_sensor();
    test_espressif_button_v4();

    printf("PASS: test_esp_registry_benchmarks (6 unmodified components.espressif.com packages: json_generator, jsmn, esp_io_expander, tca9554, aht20, button v4)\n");
    return 0;
}
