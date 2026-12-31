/* SPDX-License-Identifier: Apache-2.0 */
/*
 * Isolated ESP-IDF v5 driver/uart.h compatibility shim for bk_esp_compat.
 * Placed under include_esp_idf/ so it does not shadow Armino's native <driver/uart.h>.
 */
#ifndef BK_OPEN_FRAMEWORK_ESP_DRIVER_UART_H
#define BK_OPEN_FRAMEWORK_ESP_DRIVER_UART_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "esp_err.h"
#include "esp_intr_alloc.h"
#include "freertos/FreeRTOS.h"
#include "freertos/queue.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef int uart_port_t;

#define UART_NUM_0   ((uart_port_t)0)
#define UART_NUM_1   ((uart_port_t)1)
#define UART_NUM_2   ((uart_port_t)2)
#define UART_NUM_3   ((uart_port_t)3)
#define UART_NUM_4   ((uart_port_t)4)
#define UART_NUM_5   ((uart_port_t)5)
#define UART_NUM_MAX ((uart_port_t)6)

#define UART_PIN_NO_CHANGE (-1)

typedef enum {
    UART_MODE_UART = 0x00,
    UART_MODE_RS485_HALF_DUPLEX = 0x01,
    UART_MODE_IRDA = 0x02,
    UART_MODE_RS485_COLLISION_DETECT = 0x03,
    UART_MODE_RS485_APP_CTRL = 0x04,
} uart_mode_t;

typedef enum {
    UART_DATA_5_BITS = 0x0,
    UART_DATA_6_BITS = 0x1,
    UART_DATA_7_BITS = 0x2,
    UART_DATA_8_BITS = 0x3,
    UART_DATA_BITS_MAX = 0x4,
} uart_word_length_t;

typedef enum {
    UART_STOP_BITS_1 = 0x1,
    UART_STOP_BITS_1_5 = 0x2,
    UART_STOP_BITS_2 = 0x3,
    UART_STOP_BITS_MAX = 0x4,
} uart_stop_bits_t;

typedef enum {
    UART_PARITY_DISABLE = 0x0,
    UART_PARITY_EVEN = 0x2,
    UART_PARITY_ODD = 0x3,
} uart_parity_t;

typedef enum {
    UART_HW_FLOWCTRL_DISABLE = 0x0,
    UART_HW_FLOWCTRL_RTS = 0x1,
    UART_HW_FLOWCTRL_CTS = 0x2,
    UART_HW_FLOWCTRL_CTS_RTS = 0x3,
    UART_HW_FLOWCTRL_MAX = 0x4,
} uart_hw_flowcontrol_t;

typedef enum {
    UART_SCLK_DEFAULT = 0,
    UART_SCLK_APB = 1,
    UART_SCLK_XTAL = 2,
    UART_SCLK_REF_TICK = 3,
} uart_sclk_t;

typedef struct {
    int baud_rate;
    uart_word_length_t data_bits;
    uart_parity_t parity;
    uart_stop_bits_t stop_bits;
    uart_hw_flowcontrol_t flow_ctrl;
    uint8_t rx_flow_ctrl_thresh;
    uart_sclk_t source_clk;
    struct {
        uint32_t allow_pd : 1;
        uint32_t backup_before_sleep : 1;
    } flags;
} uart_config_t;

typedef enum {
    UART_DATA = 0,
    UART_BREAK,
    UART_BUFFER_FULL,
    UART_FIFO_OVF,
    UART_FRAME_ERR,
    UART_PARITY_ERR,
    UART_DATA_BREAK,
    UART_PATTERN_DET,
    UART_EVENT_MAX,
} uart_event_type_t;

typedef struct {
    uart_event_type_t type;
    size_t size;
    bool timeout_flag;
} uart_event_t;

esp_err_t uart_param_config(uart_port_t uart_num, const uart_config_t *uart_config);
esp_err_t uart_set_pin(uart_port_t uart_num, int tx_io_num, int rx_io_num, int rts_io_num, int cts_io_num);
esp_err_t uart_set_mode(uart_port_t uart_num, uart_mode_t mode);
esp_err_t uart_set_baudrate(uart_port_t uart_num, uint32_t baudrate);
esp_err_t uart_get_baudrate(uart_port_t uart_num, uint32_t *baudrate);

esp_err_t uart_driver_install(uart_port_t uart_num,
                              int rx_buffer_size,
                              int tx_buffer_size,
                              int queue_size,
                              QueueHandle_t *uart_queue,
                              int intr_alloc_flags);
esp_err_t uart_driver_delete(uart_port_t uart_num);
bool uart_is_driver_installed(uart_port_t uart_num);

int uart_write_bytes(uart_port_t uart_num, const void *src, size_t size);
int uart_read_bytes(uart_port_t uart_num, void *buf, uint32_t length, TickType_t ticks_to_wait);
esp_err_t uart_wait_tx_done(uart_port_t uart_num, TickType_t ticks_to_wait);
esp_err_t uart_flush_input(uart_port_t uart_num);
esp_err_t uart_flush(uart_port_t uart_num);
esp_err_t uart_get_buffered_data_len(uart_port_t uart_num, size_t *size);

esp_err_t uart_set_rx_timeout(uart_port_t uart_num, const uint8_t tout_thresh);
esp_err_t uart_set_always_rx_timeout(uart_port_t uart_num, bool always_rx_timeout);
esp_err_t uart_set_rx_full_threshold(uart_port_t uart_num, int threshold);

/*
 * Host test / simulation helpers (no-op or loopback wiring for boardless CTest).
 * Connects port_a TX -> port_b RX and port_b TX -> port_a RX so two real
 * serial protocol instances (e.g. esp-modbus Master & Slave) communicate end-to-end.
 */
esp_err_t bk_esp_uart_connect_mock_pair(uart_port_t port_a, uart_port_t port_b);
esp_err_t bk_esp_uart_disconnect_mock_pair(uart_port_t port);
esp_err_t bk_esp_uart_mock_inject_rx(uart_port_t port,
                                     const uint8_t *data,
                                     size_t len,
                                     bool timeout_flag);
esp_err_t bk_esp_uart_mock_inject_event(uart_port_t port, uart_event_type_t type);
void bk_esp_uart_clear_mocks(void);

#ifdef __cplusplus
}
#endif

#endif /* BK_OPEN_FRAMEWORK_ESP_DRIVER_UART_H */
