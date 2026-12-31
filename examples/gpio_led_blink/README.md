# GPIO LED Blink 示例

使用 Beken Armino SDK 的 GPIO API，控制板载或外接 LED 以 1Hz 频率闪烁。

## 功能

- 初始化 GPIO 驱动，把板级宏 `BOARD_LED1_GPIO` 指定的引脚配置为输出模式（初始按有效电平熄灭）
- 按 `BOARD_LED1_ACTIVE_LOW` 指定的有效电平控制 LED，亮 500ms、灭 500ms
- 串口输出每次亮灭切换的日志，每 10 个周期输出一次统计
- 所有 GPIO 驱动调用都检查返回值，失败时打印错误码

## 支持板卡与硬件要求

- **已实机验证**：`bk7239n_wf29`（板载绿灯 GPIO15，低电平点亮）
- **具备外设可适配**：`bk7258_ai_kit`（板载 LED1 红色已映射为 `BOARD_LED1_GPIO`，需按板卡硬件定义确认 `BOARD_LED1_ACTIVE_LOW`）；`bk7259_robot`、`bk7259_qfn128b_evb_v1`（当前 `BOARD_LED1_GPIO=(-1)`，无板载 LED，可外接 LED 并按板卡说明适配）
- **硬件要求**：一个可由 GPIO 驱动的 LED（板载或外接）

## 接线与配置

| 信号 | 板级宏 | 说明 |
|------|--------|------|
| LED 控制引脚 | `BOARD_LED1_GPIO` | 由对应板卡的 `boards/<board>/pins.h` 指定 |
| LED 有效电平 | `BOARD_LED1_ACTIVE_LOW` | `1` 表示低电平点亮，`0` 表示高电平点亮，按板卡硬件定义或实测确认 |

### 在 bk7239n_wf29（DK01）上

| 外设 | 开发板引脚 | 备注 |
|------|----------|------|
| 板载绿色 LED | 模组 PIN14 / 芯片引脚 P15（GPIO15） | 板上已连接，无需接线；低电平点亮、高电平熄灭 |

板载绿色 LED 为低电平点亮（高电平熄灭）；2026-10-15 实机确认可通过 GPIO15 正常控制亮灭。

## 软件依赖

官方 SDK 由平台清单管理。原生构建使用 ARM GCC 10.3.1、GNU Make、CMake、Ninja 和 SDK 的 Python 依赖。Windows 烧录使用 BKFIL。板卡外设、引脚与烧录说明见对应板卡文档（`bk7239n_wf29` 见[板卡说明](../../boards/bk7239n_wf29/README_CN.md)）。

## 编译

在 BK Open Framework 根目录执行，将 `<board>` 替换为目标板卡标识（如 `bk7258_ai_kit`、`bk7239n_wf29`）：

~~~bash
./dbuild.sh --board <board> --example gpio_led_blink
~~~

首次使用某块板卡前，按对应板卡说明拉取并校验 SDK（例如 `bk7239n_wf29`）：

~~~bash
./tools/bk fetch --profile bk7239n_wf29
./tools/bk doctor --profile bk7239n_wf29 --sdk-dir external/bk_idk
./dbuild.sh --board bk7239n_wf29 --example gpio_led_blink
~~~

已配置 ARM GCC 和 SDK Python 依赖的 Linux 环境，可在 `bk7239n_wf29` 编译命令前加 `BK_WF29_NATIVE=1` 使用已验证的原生构建分支。Docker 编译使用本地编译镜像 `bk-open-framework/armino-idk-deps:1.5`（基于官方 `bekencorp/armino-idk:1.5` 补充 `xxd` 与 `pandas`，首次使用自动构建），环境准备见[仓库 README](../../README.md) 的“从源码编译固件”章节。构建成功后，按输出路径取得本次 `all-app.bin`，并核对脚本打印的 SHA-256。

## 烧录与运行

使用构建输出的 `all-app.bin`，按对应板卡说明烧录，并按板卡要求保留 RF 校准和 MAC 数据；下载完成后再打开日志口。

以 `bk7239n_wf29` 为例：用 Windows BKFIL 经板载 CH342 SERIAL-B 正常下载，保留 RF 校准和 MAC 数据。

## 自测

### 1. 串口工具配置

**波特率**：115200　**数据位**：8　**停止位**：1　**校验位**：无

按对应板卡说明确认板载下载/日志串口（`bk7239n_wf29` 为 CH342 SERIAL-B），烧录结束后再用串口工具打开该端口。烧录与查看日志可在 Windows 上使用 BKFIL 和串口工具完成，或按板卡说明使用框架的设备命令。

### 2. 观察 LED

烧录完成后程序自动运行。LED 以 1Hz 频率闪烁（亮 500ms，灭 500ms）。如需重新查看启动日志，可按开发板 RST 按钮或重新上电。

### 3. 预期串口输出

以下为 `bk7239n_wf29`（DK01）上的输出示例，按当前 `app/app_main.c` 的打印格式整理；行前缀、时间戳与任务交错会随 SDK 日志配置和运行时序略有差异。片段从 `user app entry` 开始，前面的 SDK 启动日志已省略；中间重复的 Loop 3~8 用 `...` 省略。

```
[SYNC]:cpu0:I(376):user app entry(0x201de9d)
[SYNC]:cpu[SYNC]:cpu0:rosc:W(380):32000 21102 60 2c6ce
0:E(380):
[SYNC]:cpu0:E(382):========================================
[SYNC]:cpu0:E(388):  GPIO LED Blink Example
[SYNC]:cpu0:E(394):========================================
[SYNC]:cpu0:E(400):LED:    Board LED1 (GPIO15)
[SYNC]:cpu0:E(406):Blink:  500ms ON, 500ms OFF
[SYNC]:cpu0:E(412):========================================
[SYNC]:cpu0:E(416):
[SYNC]:cpu0:gpio:I(418):bk_gpio_driver_init:has inited
[SYNC]:cpu0:E(424):[gpio_led_blink] GPIO15 initialized as output
[SYNC]:cpu0:E(430):[gpio_led_blink] Starting blink loop...
[SYNC]:cpu0:E(434):
[SYNC]:cpu0:E(436):[gpio_led_blink] Loop 0: ON
[SYNC]:cp[SYNC]:cpu0:os:I(442):create cli, tcb=28043d50, stack=[28043128-28043d28:3072], prio=3
u0:r[SYNC]:cpu0:cli:I(450):osc:I(440):ckmn calib rrx event <1 7>
osc thread start
[SYNC]:cpu0:rosc:I(458):rosc calib complete 79 216
[SYNC]:cpu0:E(940):[gpio_led_blink] Loop 0: OFF
[SYNC]:cpu0:E(1440):[gpio_led_blink] Loop 1: ON
[SYNC]:cpu0:E(1940):[gpio_led_blink] Loop 1: OFF
[SYNC]:cpu0:E(2440):[gpio_led_blink] Loop 2: ON
[SYNC]:cpu0:E(2940):[gpio_led_blink] Loop 2: OFF
...
[SYNC]:cpu0:E(9440):[gpio_led_blink] Loop 9: ON
[SYNC]:cpu0:E(9940):[gpio_led_blink] Loop 9: OFF
[SYNC]:cpu0:E(10440):[gpio_led_blink] --- Completed 10 blink cycles ---
[SYNC]:cpu0:E(10440):[gpio_led_blink] Loop 10: ON
```

日志说明：
- 在 `bk7239n_wf29` 上，每行前缀为 `[SYNC]:cpu0:`，`bk_printf` 输出再带 `E(时间戳):`，时间戳单位为 ms；相邻 ON/OFF 间隔为 500。
- 该板卡工程关闭了异步日志（`CONFIG_SHELL_ASYNCLOG=n`），日志同步输出，多个任务同时打印时会在同一行内交错（如上面 `rosc`、`cli` 两处），属正常现象。
- 启动日志中不再出现 AT、BLE 相关初始化输出（该板卡配置裁剪生效）。

### 4. 正常运行判据

- ✅ LED 以稳定的 1Hz 频率闪烁
- ✅ 串口每 1 秒输出 2 条日志（ON + OFF）
- ✅ 每 10 个周期输出一次统计信息

### 5. 异常现象速查

| 现象 | 可能原因 | 解决方法 |
|---|---|---|
| LED 不亮，串口无日志 | 固件未正确烧录或未运行 | 确认 BKFIL 报告下载成功、固件为本例，再打开板载日志串口并按 RST 查看启动日志 |
| LED 不亮，串口出现 `Initialization failed` | GPIO 初始化失败 | 根据前一行日志中的 `ret` 错误码排查 |
| LED 不亮，串口 `Loop X: ON/OFF` 正常 | 代码电平与 LED 极性不符 | 确认板级 `BOARD_LED1_ACTIVE_LOW` 与板卡 LED 有效电平一致；用万用表测 LED 对应引脚电平是否按 500ms 翻转 |
| LED 常亮或常灭，日志停止刷新 | 程序在循环中卡住或复位 | 查看日志中最后一条输出及是否有异常重启信息 |
| LED 闪烁频率不对 | 半周期宏取值不对 | 检查 `app/app_main.c` 中 `BLINK_HALF_PERIOD_MS` 的值（默认 500） |
| 串口输出乱码 | 波特率不匹配 | 确认串口工具波特率设置为 115200 |

## 修改示例

所有可调参数都是 `app/app_main.c` 顶部的宏。

### 修改闪烁频率

`BLINK_HALF_PERIOD_MS` 是亮、灭各保持的时间，一个周期 = 2 × `BLINK_HALF_PERIOD_MS`：

```c
#define BLINK_HALF_PERIOD_MS    250     // 2Hz（亮 250ms，灭 250ms）
#define BLINK_HALF_PERIOD_MS    1000    // 0.5Hz（亮 1000ms，灭 1000ms）
```

SDK 系统节拍通常为 500Hz（每 tick 2ms，具体以目标 SDK 配置为准），延时精度受节拍限制。

### 修改统计日志间隔

```c
#define BLINK_STATS_INTERVAL    10      // 每完成 10 个周期输出一次统计
```

### 修改 LED 引脚

在对应板卡的 `boards/<board>/pins.h` 中设置 `BOARD_LED1_GPIO` 和 `BOARD_LED1_ACTIVE_LOW`（`bk7239n_wf29` 见 [pins.h](../../boards/bk7239n_wf29/pins.h)）。改接外部 LED 前核对模块引脚图、SDK 复用和外部电路的有效电平。

## 验证范围与限制

2026-12-24，在 `bk7239n_wf29`（DK01）上，使用原版官方 SDK 和当前板级宏编译的固件已正常下载。SERIAL-B 记录 GPIO15 共 36 次切换，间隔为 500～506 ms，未报告 GPIO 错误。实物目视确认板载绿灯正常闪烁。本次仅调整启动 banner 文案，需重新构建烧录后按上方预期日志复核。其他板卡尚未实机验证。

## 设计要点

### 1. 有效电平控制

板级宏 `BOARD_LED1_ACTIVE_LOW` 决定点亮/熄灭电平：为 `1` 时低电平点亮、高电平熄灭（如 `bk7239n_wf29` 的板载绿灯）。因此 `led_gpio_init()` 在使能输出后先输出熄灭电平；主循环中 ON 按有效电平输出，OFF 输出相反电平。上电后到第一次 `Loop 0: ON` 之前 LED 保持熄灭。

### 2. 在 bk7239n_wf29 上的引脚映射说明

SDK 的 `middleware/soc/bk7239n/soc/gpio_map.h` 默认映射表把 GPIO15 登记为 SPI0_CSN，但该表只在开启 `CONFIG_GPIO_DEFAULT_SET_SUPPORT` 时才会应用，本工程未开启。本工程实际编译的驱动是 `middleware/driver/io_matrix/v2.0/gpio_adapter.c`，其中 `bk_gpio_enable_output()` 直接把引脚功能设为 GPIO 输出，因此无需修改 SDK 配置。

### 3. GPIO 驱动重复初始化

SDK 启动时已经初始化过 GPIO 驱动。示例中再次调用 `bk_gpio_driver_init()` 时，驱动打印 `bk_gpio_driver_init:has inited` 并直接返回 `BK_OK`，属于正常现象。示例仍保留这次调用和返回值检查，便于移植到未提前初始化驱动的场景。

### 4. 工程配置来源

构建脚本合并板级 defconfig 和 `app/defconfig.fragment`，生成 SDK 读取的工程配置（`bk7239n_wf29` 为 `config/bk7239n/config`）。在 `bk7239n_wf29` 上关闭 `CONFIG_SHELL_ASYNCLOG` 时，串口日志可能带 `[SYNC]:cpu0` 前缀。

### 关键函数

- `led_gpio_init()`：依次调用 `bk_gpio_driver_init()`、`bk_gpio_disable_pull()`、`bk_gpio_enable_output()`、`led1_set(false)`，任一步失败都打印错误码并返回
- `user_app_main()`：打印横幅，调用 `led_gpio_init()`，失败则停止；成功后进入亮灭循环

### GPIO API 参考

| API 函数 | 功能 | 返回值 |
|---|---|---|
| `bk_gpio_driver_init()` | 初始化 GPIO 驱动 | BK_OK / 错误码 |
| `bk_gpio_disable_pull(gpio_id)` | 禁用 GPIO 上下拉电阻 | BK_OK / 错误码 |
| `bk_gpio_enable_output(gpio_id)` | 使能 GPIO 输出模式 | BK_OK / 错误码 |
| `bk_gpio_set_output_high(gpio_id)` | 设置 GPIO 输出高电平 | BK_OK / 错误码 |
| `bk_gpio_set_output_low(gpio_id)` | 设置 GPIO 输出低电平 | BK_OK / 错误码 |

完整 API 声明：SDK 的 `include/driver/gpio.h`；本工程实际编译的实现以目标 SDK 为准（`bk7239n_wf29` 为 `middleware/driver/io_matrix/v2.0/gpio_adapter.c`）。

## 依赖组件

`app/CMakeLists.txt` 只注册了 `app_main.c`，没有显式声明 `REQUIRES`，由 SDK 构建系统默认引入公共组件。代码用到的 SDK 模块：

- GPIO 驱动：`<driver/gpio.h>`（实现位置随 SDK，`bk7239n_wf29` 为 `middleware/driver/io_matrix/v2.0/gpio_adapter.c`）
- RTOS 接口：`<os/os.h>`（`rtos_delay_milliseconds`）
- 系统组件：`<components/system.h>`、`bk_private/bk_init.h`

## 参考资料

板卡引脚、外设资源与烧录步骤见对应板卡文档；`bk7239n_wf29` 见[板卡说明](../../boards/bk7239n_wf29/README_CN.md)、[pins.h](../../boards/bk7239n_wf29/pins.h) 和[分区表](../../boards/bk7239n_wf29/partitions/auto_partitions.csv)。

## 许可

本例 `app/app_main.c` 保留原版权与 Apache-2.0 声明。见框架的 [LICENSE](../../LICENSE) 和 [NOTICE](../../NOTICE)。
