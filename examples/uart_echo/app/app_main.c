// SPDX-License-Identifier: Apache-2.0
// Adapted for bk-open-framework: SDK startup for UART byte echo.
/*
 * SDK bootstrap follows the existing Beken Armino Hello World example.
 * Original bootstrap copyright: 2020-2025 Beken, Apache License 2.0.
 */
/**
 * @file app_main.c
 * @brief 独立UART字节回显示例，数据口与SDK日志口分离。
 *
 * 数据口使用板级宏 BOARD_UART1_ID / BOARD_UART1_TX_GPIO / BOARD_UART1_RX_GPIO，
 * 具体引脚见 boards/<board>/pins.h（例如 bk7239n_wf29 为 UART_ID_1、TX=GPIO0、RX=GPIO1）。
 * 使用3.3V USB-TTL交叉连接TX/RX并共地；日志/下载口保持SDK默认。
 * 不增加行尾、不解析字符串，收到的NUL/0xFF也原样回送。
 */
#include "bk_private/bk_init.h"
#include <components/system.h>
#include <os/os.h>
#include <driver/uart.h>
#include "board_pins.h"

#if !defined(BOARD_UART1_ID) || !defined(BOARD_UART1_TX_GPIO) || !defined(BOARD_UART1_RX_GPIO)
#error "uart_echo requires BOARD_UART1_ID, BOARD_UART1_TX_GPIO, and BOARD_UART1_RX_GPIO in boards/<board>/pins.h"
#endif
#if CONFIG_CUSTOMIZE_TY_BOARD
#error "This example requires the board pins.h UART1 mapping (BOARD_UART1_ID/TX/RX)"
#endif
#if CONFIG_UART_PRINT_PORT == BOARD_UART1_ID
#error "UART_ID_1 must not be used as the SDK log port"
#endif

extern void rtos_set_user_app_entry(beken_thread_function_t entry);
static const char *TAG = "uart_echo";
#define ECHO_BAUD_RATE        115200
#define ECHO_BUFFER_BYTES     128

/** 仅释放本例持有的数据UART，不能反初始化全局UART驱动/日志口。 */
static void echo_uart_release(void)
{
    bk_err_t ret = bk_uart_deinit(BOARD_UART1_ID);
    if (ret != BK_OK) {
        bk_printf("[%s] UART release failed: %d\r\n", TAG, ret);
    }
}

/** 初始化独立数据口、软件FIFO和RX中断；失败时停止并回收本例资源。 */
static bk_err_t echo_uart_init(void)
{
    uart_config_t config = {0};
    bk_err_t ret = bk_uart_driver_init();
    if (ret != BK_OK) {
        return ret;
    }
    config.baud_rate = ECHO_BAUD_RATE;
    config.data_bits = UART_DATA_8_BITS;
    config.parity = UART_PARITY_NONE;
    config.stop_bits = UART_STOP_BITS_1;
    config.flow_ctrl = UART_FLOWCTRL_DISABLE;
    config.src_clk = UART_SCLK_XTAL_26M;
    config.rx_dma_en = UART_DMA_DISABLE;
    config.tx_dma_en = UART_DMA_DISABLE;
    ret = bk_uart_init(BOARD_UART1_ID, &config);
    if (ret != BK_OK) {
        return ret;
    }
    ret = bk_uart_enable_sw_fifo(BOARD_UART1_ID);
    if (ret == BK_OK) {
        ret = bk_uart_enable_rx_interrupt(BOARD_UART1_ID);
    }
    if (ret != BK_OK) {
        echo_uart_release();
    }
    return ret;
}

/** 公开业务入口：RX中断进入SDK软件FIFO，任务阻塞等待并按实际长度回送。 */
void user_app_main(void)
{
    uint8_t buffer[ECHO_BUFFER_BYTES];
    bk_err_t ret = echo_uart_init();
    if (ret != BK_OK) {
        bk_printf("[%s] Initialization failed: %d\r\n", TAG, ret);
        return;
    }
    bk_printf("[%s] Ready: UART_ID_%d TX=GPIO%d RX=GPIO%d, %d 8N1\r\n",
              TAG, BOARD_UART1_ID, BOARD_UART1_TX_GPIO, BOARD_UART1_RX_GPIO, ECHO_BAUD_RATE);
    while (1) {
        int count = bk_uart_read_bytes(BOARD_UART1_ID, buffer, sizeof(buffer),
                                       BEKEN_WAIT_FOREVER);
        if (count == BK_ERR_UART_RX_TIMEOUT) {
            continue;
        }
        if (count < 0 || count > (int)sizeof(buffer)) {
            bk_printf("[%s] Read failed: %d\r\n", TAG, count);
            break;
        }
        if (count == 0) {
            rtos_delay_milliseconds(1);
            continue;
        }
        ret = bk_uart_write_bytes(BOARD_UART1_ID, buffer, (uint32_t)count);
        if (ret != BK_OK) {
            bk_printf("[%s] Write failed: %d\r\n", TAG, ret);
            break;
        }
    }
    echo_uart_release();
}

/** 保持SDK原生启动注册方式，所有业务在user_app_main中运行。 */
int main(void)
{
#if CONFIG_SYS_CPU0
    rtos_set_user_app_entry((beken_thread_function_t)user_app_main);
#endif
    bk_init();
    return 0;
}
