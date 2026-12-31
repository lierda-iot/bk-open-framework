// Copyright 2020-2025 Beken
// Adapted for bk-open-framework: SDK startup for the GPIO LED blink example.
//
// Licensed under the Apache License, Version 2.0 (the "License");
// you may not use this file except in compliance with the License.
// You may obtain a copy of the License at
//
//     http://www.apache.org/licenses/LICENSE-2.0
//
// Unless required by applicable law or agreed to in writing, software
// distributed under the License is distributed on an "AS IS" BASIS,
// WITHOUT WARRANTIES OR CONDITIONS OF ANY KIND, either express or implied.
// See the License for the specific language governing permissions and
// limitations under the License.

/**
 * @file app_main.c
 * @brief GPIO LED 闪烁示例
 *
 * 本示例演示如何使用 Beken Armino SDK 的 GPIO API 控制 LED 以 1Hz 频率闪烁。
 * 帮助开发者熟悉：
 * - GPIO 初始化流程
 * - GPIO 输出模式配置
 * - GPIO 输出电平控制
 * - 延时函数使用
 *
 * 硬件说明：
 * - LED 控制引脚由板级宏 BOARD_LED1_GPIO 指定
 * - LED 有效电平由板级宏 BOARD_LED1_ACTIVE_LOW 指定
 * - 引脚与有效电平见对应板卡的 boards/<board>/pins.h（例如 bk7239n_wf29 的板载绿灯为
 *   GPIO15、低电平点亮），也可外接 LED 并按板卡说明调整宏
 *
 * 预期行为：
 * - LED 以 1Hz 频率闪烁（亮 500ms，灭 500ms）
 * - 串口输出每次状态切换的日志
 */

#include "bk_private/bk_init.h"
#include <components/system.h>
#include <os/os.h>

#include <driver/gpio.h>
#include <stdbool.h>
#include "board_pins.h"

#if !defined(BOARD_LED1_GPIO) || (BOARD_LED1_GPIO < 0)
#error "gpio_led_blink requires BOARD_LED1_GPIO >= 0 in boards/<board>/pins.h"
#endif
#ifndef BOARD_LED1_ACTIVE_LOW
#define BOARD_LED1_ACTIVE_LOW 0
#endif

extern void user_app_main(void);
extern void rtos_set_user_app_entry(beken_thread_function_t entry);

static const char *TAG = "gpio_led_blink";

/**
 * @brief LED 控制的 GPIO 引脚编号
 *
 * 引脚与有效电平由板级宏 BOARD_LED1_GPIO / BOARD_LED1_ACTIVE_LOW 定义，
 * 具体值见 boards/<board>/pins.h。
 */

/** LED 亮、灭各保持的时间：亮 500ms + 灭 500ms 为一个周期，即 1Hz */
#define BLINK_HALF_PERIOD_MS    500

/** 每完成多少个闪烁周期输出一次统计日志（避免串口日志过多） */
#define BLINK_STATS_INTERVAL    10

static bk_err_t led1_set(bool on)
{
    if (on != (BOARD_LED1_ACTIVE_LOW != 0)) {
        return bk_gpio_set_output_high(BOARD_LED1_GPIO);
    }
    return bk_gpio_set_output_low(BOARD_LED1_GPIO);
}

/**
 * @brief 初始化 LED 控制的 GPIO
 *
 * 配置 GPIO 为输出模式，初始输出高电平（LED 熄灭）
 *
 * @return
 *    - BK_OK: 初始化成功
 *    - 其他值: 初始化失败，返回错误码
 */
static bk_err_t led_gpio_init(void)
{
    bk_err_t ret;

    /* 步骤1：初始化 GPIO 驱动（全局初始化，仅需调用一次） */
    ret = bk_gpio_driver_init();
    if (ret != BK_OK) {
        bk_printf("[%s] GPIO driver init failed, ret=%d\r\n", TAG, ret);
        return ret;
    }

    /* 步骤2：禁用 GPIO 的上拉/下拉电阻（LED 控制不需要上下拉） */
    ret = bk_gpio_disable_pull(BOARD_LED1_GPIO);
    if (ret != BK_OK) {
        bk_printf("[%s] Disable pull failed, ret=%d\r\n", TAG, ret);
        return ret;
    }

    /* 步骤3：使能 GPIO 输出模式 */
    ret = bk_gpio_enable_output(BOARD_LED1_GPIO);
    if (ret != BK_OK) {
        bk_printf("[%s] Enable output failed, ret=%d\r\n", TAG, ret);
        return ret;
    }

    /* 步骤4：按板级有效电平关闭 LED */
    ret = led1_set(false);
    if (ret != BK_OK) {
        bk_printf("[%s] Set initial level failed, ret=%d\r\n", TAG, ret);
        return ret;
    }

    bk_printf("[%s] GPIO%d initialized as output\r\n", TAG, BOARD_LED1_GPIO);
    return BK_OK;
}

/**
 * @brief 用户应用入口函数
 *
 * 这是应用的用户入口函数，在 RTOS 初始化完成后被调用。
 * 本示例在此函数中实现 LED 闪烁的主循环逻辑。
 */
void user_app_main(void)
{
    bk_err_t ret;
    uint32_t loop_count = 0;

    /* 打印示例信息 */
    bk_printf("\r\n");
    bk_printf("========================================\r\n");
    bk_printf("  GPIO LED Blink Example               \r\n");
    bk_printf("========================================\r\n");
    bk_printf("LED:    Board LED1 (GPIO%d)\r\n", BOARD_LED1_GPIO);
    bk_printf("Blink:  %dms ON, %dms OFF\r\n", BLINK_HALF_PERIOD_MS, BLINK_HALF_PERIOD_MS);
    bk_printf("========================================\r\n");
    bk_printf("\r\n");

    /* 初始化 LED GPIO */
    ret = led_gpio_init();
    if (ret != BK_OK) {
        bk_printf("[%s] Initialization failed! Example stopped.\r\n", TAG);
        return;
    }

    bk_printf("[%s] Starting blink loop...\r\n", TAG);
    bk_printf("\r\n");

    /* LED 闪烁主循环 */
    while (1) {
        /* 按板级有效电平点亮 LED */
        ret = led1_set(true);
        if (ret == BK_OK) {
            bk_printf("[%s] Loop %u: ON\r\n", TAG, (unsigned int)loop_count);
        } else {
            bk_printf("[%s] Set ON failed, ret=%d\r\n", TAG, ret);
        }

        rtos_delay_milliseconds(BLINK_HALF_PERIOD_MS);

        /* 按板级有效电平关闭 LED */
        ret = led1_set(false);
        if (ret == BK_OK) {
            bk_printf("[%s] Loop %u: OFF\r\n", TAG, (unsigned int)loop_count);
        } else {
            bk_printf("[%s] Set OFF failed, ret=%d\r\n", TAG, ret);
        }

        rtos_delay_milliseconds(BLINK_HALF_PERIOD_MS);

        loop_count++;

        /* 每 BLINK_STATS_INTERVAL 个周期输出一次统计信息 */
        if (loop_count % BLINK_STATS_INTERVAL == 0) {
            bk_printf("[%s] --- Completed %u blink cycles ---\r\n", TAG, (unsigned int)loop_count);
        }
    }
}

/**
 * @brief 系统入口函数
 *
 * 由 SDK 调用，不需要修改此函数。
 */
int main(void)
{
#if (CONFIG_SYS_CPU0)
    rtos_set_user_app_entry((beken_thread_function_t)user_app_main);
#endif
    bk_init();

    return 0;
}
