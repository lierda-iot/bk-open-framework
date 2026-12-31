// Copyright 2020-2025 Beken
// Adapted for bk-open-framework: SDK startup and the Hello World example.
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
 * @brief Hello World 最小示例
 *
 * 本示例验证目标板的基础启动与日志输出流程：
 * - 独立示例工程架构
 * - SDK 外部引用机制
 * - 编译、烧录、运行流程
 *
 * 预期行为：
 * - 串口输出欢迎信息和 SDK 信息
 * - 验证 user_app_main() 入口函数机制
 */

#include "bk_private/bk_init.h"
#include <components/system.h>
#include <components/log.h>
#include <os/os.h>

#define TAG "hello_world"

extern void user_app_main(void);
extern void rtos_set_user_app_entry(beken_thread_function_t entry);

/**
 * @brief 用户应用入口函数
 *
 * 这是应用的用户入口函数，在 RTOS 初始化完成后被调用。
 * 你可以在这里创建任务、初始化外设、启动业务逻辑。
 */
void user_app_main(void)
{
    BK_LOGI(TAG, "========================================\r\n");
    BK_LOGI(TAG, "  Hello World from BK Open Framework!  \r\n");
    BK_LOGI(TAG, "========================================\r\n");
    BK_LOGI(TAG, "SDK: Beken Armino\r\n");
    BK_LOGI(TAG, "========================================\r\n");
    BK_LOGI(TAG, "\r\n");
    BK_LOGI(TAG, "System is running...\r\n");
    BK_LOGI(TAG, "You can add your application code in user_app_main().\r\n");
    BK_LOGI(TAG, "\r\n");

    // 在这里添加你的应用代码
    // 例如：创建任务、初始化 GPIO、连接 Wi-Fi 等
}

/**
 * @brief 系统入口函数
 *
 * 由 SDK 调用，不需要修改此函数。
 */
int main(void)
{
    bk_init();
    /* Run directly from main() so the example works on both single-core bk_idk
     * and SMP AP core (where user_app_entry thread is not started). */
    user_app_main();

    return 0;
}
