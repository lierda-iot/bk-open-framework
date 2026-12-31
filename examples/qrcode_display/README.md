# 示例：二维码生成与屏幕动态显示 (`qrcode_display`)

使用经由 `bk_esp_compat` 集成的原版 Espressif 组件 `espressif/qrcode`（位于 `components/bk_esp_compat/managed_components/espressif__qrcode`，`qrcode.h`）在 BK7259 MIPI DSI 屏幕上生成并显示高对比度二维码，支持通过串口命令动态刷新内容。

## 适用板卡与硬件要求

- **已实机验证**：`bk7259_robot`
- **硬件要求**：MIPI DSI LCD 屏（`JD9855`，`320×385`）。

## 功能介绍

- **高对比度二维码渲染**：通过 `esp_qrcode` + `DPU` + `LVGL v9`（`lv_canvas`）绘制带 ≥2 个模块白色静区（Quiet Zone）的二维码，开机默认显示 Wi-Fi 配网格式内容：`WIFI:T:WPA;S:BK7259;P:12345678;;`，可用手机直接扫码。
- **底部文本同步**：屏幕底部标签同步展示当前二维码对应的原始文本。
- **运行期动态更新**：支持通过串口命令实时替换二维码内容并重绘。

双端运行行为：
- **Host 端（`main.c`）**：作为 `example_qrcode_display` 纳入 CTest，验证 `esp_qrcode` 矩阵生成与回调输出。
- **目标板端（`app/ap_main.c`）**：初始化显示与 LVGL 画布，绘制默认二维码并注册 `ap_cmd qr` 串口命令。

## Host 仿真测试

```bash
./tools/bk test --host-only --filter example_qrcode_display
```

## 目标板编译与烧录（以 `bk7259_robot` 为例）

```bash
# 首次全量构建（或切换板卡/修改配置后）
./tools/bk build --board bk7259_robot --example qrcode_display --clean

# 仅修改业务代码后的快速增量编译
./tools/bk build --board bk7259_robot --example qrcode_display

# 串口烧录（Linux/Windows 请替换对应串口设备名）
./tools/bk device flash --port <PORT> --bin .build/sdk/bk_avdk_smp/build/bk7259/app/package/all-app.bin
```

## 实机验证与交互 CLI

连接 `115200` 波特率串口并复位：
- 屏幕亮起并显示默认 Wi-Fi 二维码，串口输出：

```text
PASS: example qrcode_display
```

### 常用串口命令（AP 侧 `ap_cmd`）

> **注意**：`ap_cmd` 必须带子命令（例如 `ap_cmd <subcommand>`）。

| 命令 | 说明 |
| --- | --- |
| `ap_cmd qr <text>` | 动态重新生成并刷新屏幕二维码（例如 `ap_cmd qr https://example.com`） |
