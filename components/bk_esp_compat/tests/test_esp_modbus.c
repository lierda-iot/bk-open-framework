/* SPDX-License-Identifier: Apache-2.0 */
/*
 * End-to-end Host verification of UNMODIFIED upstream `espressif/esp-modbus` (v2.1.4)
 * fetched from https://components.espressif.com/ via `./tools/bk esp-fetch`:
 *   1. bk_esp_compat UART + RS485 half-duplex DE pin control & event queue shim
 *   2. Modbus RTU Master (UART_NUM_1) <-> Slave (UART_NUM_2) over virtual cross-wired UART
 *      - Input register read, Holding register read/write, Coil read/write
 *      - Slave access notification (check_event / get_param_info)
 *      - Illegal address exception handling & clean multi-task teardown
 *   3. Modbus ASCII Master (UART_NUM_3) <-> Slave (UART_NUM_4) end-to-end verification
 */
#include "driver/gpio.h"
#include "driver/uart.h"
#include "esp_log.h"
#include "mbcontroller.h"

#include "../../../tests/host_check.h"
#include <stdint.h>
#include <stdio.h>
#include <string.h>

/* ============================================================================
 * 1. UART + RS485 Half-Duplex Shim Unit Test
 * ============================================================================ */

static void test_uart_rs485_shim(void)
{
    bk_esp_uart_clear_mocks();
    ESP_ERROR_CHECK(bk_esp_uart_connect_mock_pair(UART_NUM_1, UART_NUM_2));

    const uart_config_t cfg = {
        .baud_rate = 115200,
        .data_bits = UART_DATA_8_BITS,
        .parity = UART_PARITY_DISABLE,
        .stop_bits = UART_STOP_BITS_1,
        .flow_ctrl = UART_HW_FLOWCTRL_DISABLE,
        .source_clk = UART_SCLK_DEFAULT,
    };

    QueueHandle_t q1 = NULL;
    QueueHandle_t q2 = NULL;
    ESP_ERROR_CHECK(uart_param_config(UART_NUM_1, &cfg));
    ESP_ERROR_CHECK(uart_param_config(UART_NUM_2, &cfg));
    ESP_ERROR_CHECK(uart_set_pin(UART_NUM_1, 10, 11, 12, UART_PIN_NO_CHANGE));
    ESP_ERROR_CHECK(uart_set_mode(UART_NUM_1, UART_MODE_RS485_HALF_DUPLEX));
    CHECK(gpio_get_level(12) == 0);

    ESP_ERROR_CHECK(uart_driver_install(UART_NUM_1, 256, 256, 8, &q1, 0));
    ESP_ERROR_CHECK(uart_driver_install(UART_NUM_2, 256, 256, 8, &q2, 0));
    CHECK(q1 != NULL && q2 != NULL);

    const uint8_t tx[6] = { 0x01, 0x03, 0x00, 0x00, 0x00, 0x02 };
    CHECK(uart_write_bytes(UART_NUM_1, tx, sizeof(tx)) == (int)sizeof(tx));
    /* RS485 DE/RTS pin must stay high until uart_wait_tx_done releases the bus */
    CHECK(gpio_get_level(12) == 1);
    ESP_ERROR_CHECK(uart_wait_tx_done(UART_NUM_1, pdMS_TO_TICKS(100)));
    CHECK(gpio_get_level(12) == 0);

    uart_event_t ev;
    memset(&ev, 0, sizeof(ev));
    CHECK(xQueueReceive(q2, &ev, pdMS_TO_TICKS(200)) == pdTRUE);
    CHECK(ev.type == UART_DATA);
    CHECK(ev.timeout_flag == true);
    CHECK(ev.size == sizeof(tx));

    size_t buffered = 0;
    ESP_ERROR_CHECK(uart_get_buffered_data_len(UART_NUM_2, &buffered));
    CHECK(buffered == sizeof(tx));

    uint8_t rx[16] = {0};
    int n = uart_read_bytes(UART_NUM_2, rx, sizeof(rx), pdMS_TO_TICKS(50));
    CHECK(n == (int)sizeof(tx));
    CHECK(memcmp(rx, tx, sizeof(tx)) == 0);

    ESP_ERROR_CHECK(uart_driver_delete(UART_NUM_1));
    ESP_ERROR_CHECK(uart_driver_delete(UART_NUM_2));
    bk_esp_uart_clear_mocks();
}

/* ============================================================================
 * 2 & 3. espressif/esp-modbus RTU & ASCII End-to-End Master <-> Slave Tests
 * ============================================================================ */

enum {
    CID_TEMP_INPUT = 0,
    CID_SETPOINT_HOLD = 1,
    CID_RELAY_COIL = 2,
    CID_COUNT
};

static const mb_parameter_descriptor_t s_device_params[CID_COUNT] = {
    {
        .cid = CID_TEMP_INPUT,
        .param_key = "temperature_x100",
        .param_units = "C",
        .mb_slave_addr = 1,
        .mb_param_type = MB_PARAM_INPUT,
        .mb_reg_start = 0,
        .mb_size = 1,
        .param_offset = 0,
        .param_type = PARAM_TYPE_U16,
        .param_size = PARAM_SIZE_U16,
        .param_opts = { .min = 0, .max = 10000, .step = 1 },
        .access = PAR_PERMS_READ,
    },
    {
        .cid = CID_SETPOINT_HOLD,
        .param_key = "setpoint_reg",
        .param_units = "raw",
        .mb_slave_addr = 1,
        .mb_param_type = MB_PARAM_HOLDING,
        .mb_reg_start = 0,
        .mb_size = 1,
        .param_offset = 0,
        .param_type = PARAM_TYPE_U16,
        .param_size = PARAM_SIZE_U16,
        .param_opts = { .min = 0, .max = 65535, .step = 1 },
        .access = PAR_PERMS_READ_WRITE,
    },
    {
        .cid = CID_RELAY_COIL,
        .param_key = "relay_coil",
        .param_units = "on/off",
        .mb_slave_addr = 1,
        .mb_param_type = MB_PARAM_COIL,
        .mb_reg_start = 0,
        .mb_size = 8,
        .param_offset = 0,
        .param_type = PARAM_TYPE_U8,
        .param_size = PARAM_SIZE_U8,
        .param_opts = { .min = 0, .max = 255, .step = 1 },
        .access = PAR_PERMS_READ_WRITE,
    },
};

static void run_serial_modbus_e2e(mb_comm_mode_t mode, uart_port_t master_port, uart_port_t slave_port)
{
    bk_esp_uart_clear_mocks();
    ESP_ERROR_CHECK(bk_esp_uart_connect_mock_pair(master_port, slave_port));

    uint16_t slave_input_regs[4] = { 2530U, 4120U, 0U, 0U };
    uint16_t slave_holding_regs[4] = { 1234U, 4321U, 0U, 0U };
    uint8_t slave_coils[2] = { 0x05U, 0x00U };

    /* ---- Create & start Slave ---- */
    void *slave_ctx = NULL;
    mb_communication_info_t slave_cfg;
    memset(&slave_cfg, 0, sizeof(slave_cfg));
    slave_cfg.ser_opts.mode = mode;
    slave_cfg.ser_opts.port = slave_port;
    slave_cfg.ser_opts.uid = 1;
    slave_cfg.ser_opts.baudrate = 115200;
    slave_cfg.ser_opts.data_bits = UART_DATA_8_BITS;
    slave_cfg.ser_opts.parity = MB_PARITY_NONE;
    slave_cfg.ser_opts.stop_bits = UART_STOP_BITS_1;

    ESP_ERROR_CHECK(mbc_slave_create_serial(&slave_cfg, &slave_ctx));
    CHECK(slave_ctx != NULL);

    mb_register_area_descriptor_t area;
    memset(&area, 0, sizeof(area));
    area.type = MB_PARAM_INPUT;
    area.start_offset = 0;
    area.address = (void *)slave_input_regs;
    area.size = sizeof(slave_input_regs);
    ESP_ERROR_CHECK(mbc_slave_set_descriptor(slave_ctx, area));

    area.type = MB_PARAM_HOLDING;
    area.start_offset = 0;
    area.address = (void *)slave_holding_regs;
    area.size = sizeof(slave_holding_regs);
    ESP_ERROR_CHECK(mbc_slave_set_descriptor(slave_ctx, area));

    area.type = MB_PARAM_COIL;
    area.start_offset = 0;
    area.address = (void *)slave_coils;
    area.size = sizeof(slave_coils);
    ESP_ERROR_CHECK(mbc_slave_set_descriptor(slave_ctx, area));

    ESP_ERROR_CHECK(mbc_slave_start(slave_ctx));

    /* ---- Create & start Master ---- */
    void *master_ctx = NULL;
    mb_communication_info_t master_cfg;
    memset(&master_cfg, 0, sizeof(master_cfg));
    master_cfg.ser_opts.mode = mode;
    master_cfg.ser_opts.port = master_port;
    master_cfg.ser_opts.baudrate = 115200;
    master_cfg.ser_opts.data_bits = UART_DATA_8_BITS;
    master_cfg.ser_opts.parity = MB_PARITY_NONE;
    master_cfg.ser_opts.stop_bits = UART_STOP_BITS_1;
    master_cfg.ser_opts.response_tout_ms = 500;

    ESP_ERROR_CHECK(mbc_master_create_serial(&master_cfg, &master_ctx));
    CHECK(master_ctx != NULL);
    ESP_ERROR_CHECK(mbc_master_set_descriptor(master_ctx, s_device_params, CID_COUNT));
    ESP_ERROR_CHECK(mbc_master_start(master_ctx));

    /* Allow background port tasks to enter their receive loops cleanly */
    vTaskDelay(pdMS_TO_TICKS(20));

    /* 1. Read Input Register via CID */
    uint16_t temp_val = 0U;
    uint8_t param_type = 0U;
    esp_err_t err = mbc_master_get_parameter(master_ctx, CID_TEMP_INPUT, (uint8_t *)&temp_val, &param_type);
    CHECK(err == ESP_OK);
    CHECK(temp_val == 2530U);
    CHECK(param_type == PARAM_TYPE_U16);

    /* 2. Read initial Holding Register via CID */
    uint16_t hold_val = 0U;
    err = mbc_master_get_parameter(master_ctx, CID_SETPOINT_HOLD, (uint8_t *)&hold_val, &param_type);
    CHECK(err == ESP_OK);
    CHECK(hold_val == 1234U);

    /* 3. Write Holding Register via CID and verify Slave storage + notification */
    uint16_t new_setpoint = 5678U;
    err = mbc_master_set_parameter(master_ctx, CID_SETPOINT_HOLD, (uint8_t *)&new_setpoint, &param_type);
    CHECK(err == ESP_OK);
    CHECK(slave_holding_regs[0] == 5678U);

    mb_event_group_t ev = mbc_slave_check_event(slave_ctx, MB_EVENT_HOLDING_REG_WR);
    CHECK((ev & MB_EVENT_HOLDING_REG_WR) != 0);

    mb_param_info_t info;
    memset(&info, 0, sizeof(info));
    bool saw_holding_wr = false;
    for (int i = 0; i < 8; ++i) {
        if (mbc_slave_get_param_info(slave_ctx, &info, 50) != ESP_OK) {
            break;
        }
        if (info.type == MB_EVENT_HOLDING_REG_WR && info.mb_offset == 0) {
            saw_holding_wr = true;
            break;
        }
    }
    CHECK(saw_holding_wr);

    /* 4. Read back Holding Register to confirm round-trip */
    hold_val = 0U;
    err = mbc_master_get_parameter(master_ctx, CID_SETPOINT_HOLD, (uint8_t *)&hold_val, &param_type);
    CHECK(err == ESP_OK);
    CHECK(hold_val == 5678U);

    /* 5. Read & write Coils via CID */
    uint8_t coil_val = 0U;
    err = mbc_master_get_parameter(master_ctx, CID_RELAY_COIL, &coil_val, &param_type);
    CHECK(err == ESP_OK);
    CHECK(coil_val == 0x05U);

    uint8_t new_coils = 0xAAU;
    err = mbc_master_set_parameter(master_ctx, CID_RELAY_COIL, &new_coils, &param_type);
    CHECK(err == ESP_OK);
    CHECK(slave_coils[0] == 0xAAU);

    /* 6. Raw request to an unmapped register address -> must receive Modbus exception, not timeout */
    mb_param_request_t bad_req = {
        .slave_addr = 1,
        .command = MB_FUNC_READ_HOLDING_REGISTER,
        .reg_start = 200,
        .reg_size = 1,
    };
    uint16_t dummy = 0U;
    err = mbc_master_send_request(master_ctx, &bad_req, &dummy);
    CHECK(err != ESP_OK && err != ESP_ERR_TIMEOUT);

    /* 7. Clean teardown (verifies safe vTaskDelete without deadlock or leaks) */
    ESP_ERROR_CHECK(mbc_master_delete(master_ctx));
    ESP_ERROR_CHECK(mbc_slave_delete(slave_ctx));
    bk_esp_uart_clear_mocks();
}

int main(void)
{
    esp_log_level_set("*", ESP_LOG_WARN);

    test_uart_rs485_shim();
    run_serial_modbus_e2e(MB_RTU, UART_NUM_1, UART_NUM_2);
    run_serial_modbus_e2e(MB_ASCII, UART_NUM_3, UART_NUM_4);

    printf("PASS: test_esp_modbus (UART/RS485 shim + espressif/esp-modbus v2.1.4 RTU & ASCII E2E)\n");
    return 0;
}
