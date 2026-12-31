# 示例：按键消抖状态机与优先级 LED 灯效控制 (`peripheral_control`)

演示外设控制公共组件（`bk_button` + `bk_led_effect`）在实际板卡上的联动，支持单击/双击/长按手势识别与多优先级抢占式 LED 灯效。

## 适用板卡与硬件要求

- **已实机验证**：`bk7258_ai_kit`、`bk7239n_wf29`
- **具备外设可适配**：`bk7259_robot`
- **硬件要求**：板载按键（`BOARD_KEY1_GPIO`）与 LED（`BOARD_LED1_GPIO`、`BOARD_LED2_GPIO`），具体引脚定义见对应板卡的 `boards/<board>/pins.h`（如 [`boards/bk7258_ai_kit/pins.h`](../../boards/bk7258_ai_kit/pins.h)、[`boards/bk7239n_wf29/pins.h`](../../boards/bk7239n_wf29/pins.h)）；未映射引脚会通过 `>= 0` 检查安全跳过。

> `bk7239n_wf29`（DK01）：KEY1=GPIO1（低电平有效，与 UART1 RX 共用 GPIO1，测试时拔掉 UART1 外接串口线）、LED1=GPIO15（`BOARD_LED1_ACTIVE_LOW=1`，低电平点亮）、LED2 未映射（`-1`）；示例已按 `BOARD_LED1_ACTIVE_LOW` 适配 LED1 输出极性。

## 功能介绍

- **`bk_button`**：支持按键硬件消抖以及单击、双击、长按事件识别的状态机。
- **`bk_led_effect`**：支持多优先级抢占的 LED 灯效控制器（常亮、慢闪、快闪、呼吸及告警抢占恢复）。

双端运行行为：
- **Host 端（`main.c`）**：作为 `example_peripheral_control` 纳入 CTest，模拟按键时序验证状态机与灯效优先级抢占逻辑。
- **目标板端（`app/ap_main.c`）**：初始化映射 GPIO，上电执行快速自检后进入 20ms 实时轮询循环，并注册 `led` 串口命令（BK7259/BK7258 AP 侧通过 `ap_cmd led` 调用；WF29 CLI 直接使用 `led`）。

## Host 仿真测试

```bash
./tools/bk test --host-only --filter example_peripheral_control
```

## 目标板编译与烧录（以 `bk7258_ai_kit` 为例）

> 构建 `bk7258_ai_kit` 前需先通过 `./tools/bk fetch --profile bk7258_ai_kit` 拉取 `external/v311/bk_avdk_smp`。

```bash
# 首次全量构建（或切换板卡/修改配置后）
./tools/bk build --board bk7258_ai_kit --example peripheral_control --clean

# 仅修改业务代码后的快速增量编译
./tools/bk build --board bk7258_ai_kit --example peripheral_control

# 串口烧录（注意 BK7258 产物位于 build/bk7258/ 目录）
./tools/bk device flash --port <PORT> --bin .build/sdk/bk_avdk_smp/build/bk7258/app/package/all-app.bin
```

### WF29A DK01（`bk7239n_wf29`）构建与烧录

```powershell
# Windows PowerShell（公仓根目录）
powershell -ExecutionPolicy Bypass -File tools\build.ps1 -board bk7239n_wf29 -example peripheral_control
```

Linux / macOS / WSL 使用 `./dbuild.sh --board bk7239n_wf29 --example peripheral_control`；WF29 独立 `bk_idk` 布局不支持 `./tools/bk build`。

产物路径：`.build\bk7239n_wf29\work\project\peripheral_control\build\bk7239n\peripheral_control\package\all-app.bin`（起始地址 `0x0`）。烧录使用 BKFIL 4.0.2 自带的 `bk_loader.exe`（旧版 2.1.11 自动复位会 `GetBus fail`）：

```powershell
bk_loader.exe download -p COM4 -b 1500000 --reset_type 1 -r -i <all-app.bin>
```

串口使用 SERIAL-B（115200、8N1、无流控）。

## 实机验证与交互 CLI

连接 `115200` 波特率串口并复位：
- 上电后串口打印板级能力检查、外设初始化及 `PASS: example peripheral_control (...)` 自检通过日志；
- 通过板载按键或串口命令实时切换 `BOARD_LED1_GPIO` 灯效，并通过 `BOARD_LED2_GPIO` 观察当前灯效激活/告警状态指示。
- `bk7239n_wf29` 实测启动日志：`PASS: example peripheral_control (LED1=15 LED2=-1 KEY1=1 pressed=0 btn_evt=1 led_pat=1)`；LED1 低电平点亮、KEY1 单击/双击/长按与 `led` 六模式均正常，LED2 未映射按预期跳过。

### 板载按键手势（`BOARD_KEY1_GPIO`）

- **单击**：循环切换 `BK_LED_PRIO_NORMAL` 普通灯效（`SOLID` → `SLOW_BLINK` → `BREATHE` → `OFF`）。
- **双击**：触发 3 秒 `BK_LED_PRIO_HIGH` 高优先级 `FAST_BLINK` 告警灯效，3 秒后自动恢复此前的普通灯效。
- **长按**：清除普通与高优先级灯效，关闭 LED（`OFF`）。

### 常用串口命令（AP 侧 `ap_cmd` / WF29 直接 `led`）

> `bk7239n_wf29` 的 CLI 命令名为 `led`（无需 `ap_cmd` 前缀），下表 `ap_cmd led ...` 对应 WF29 的 `led ...`。

> **注意**：`ap_cmd` 必须带子命令（例如 `ap_cmd <subcommand>`）。

| 命令 | 说明 |
| --- | --- |
| `ap_cmd led off` | 关闭灯效 |
| `ap_cmd led solid` | 常亮 |
| `ap_cmd led slow` | 慢闪 |
| `ap_cmd led fast` | 快闪 |
| `ap_cmd led breathe` | 呼吸灯 |
| `ap_cmd led alert` | 触发 3 秒高优先级快闪告警，结束后自动恢复原灯效 |
