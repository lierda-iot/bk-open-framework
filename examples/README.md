# BK Open Framework 示例总览（Examples Catalog）

本目录收录 **21 个**面向不同复杂度与应用场景的可构建示例。按学习梯度与功能域分组如下，方便新手从 5 分钟入门 Demo 逐步过渡到完整端侧方案。

> **统一构建与测试入口**：
> - Host 仿真测试：`./tools/bk test --host-only --filter example_<name>`
> - Target 固件构建（BK7259 / BK7258）：`./tools/bk build --board <board> --example <name>`
> - Target 固件构建（BK7239N / `bk7239n_wf29`）：`./dbuild.sh --board bk7239n_wf29 --example <name>`
> - Windows 方式一（Docker Desktop）：构建使用 `powershell -ExecutionPolicy Bypass -File tools\build.ps1 -board <board> -example <name>`，其余命令使用 `tools\bk.ps1`，测试使用 `tools\test.ps1`
> - 串口烧录与日志：`./tools/bk device flash --port <PORT>` / `./tools/bk device logs --port <PORT>`（Linux / macOS / WSL2；Windows 方式一暂不支持 `device ports/flash/logs`，需手动使用 BKFIL 桌面版或 [BKFIL Web](https://connect.aclsemi.com/download) 烧录、串口助手查看日志；`device crash-decode` 可正常使用）

---

## 1. 入门基础与外设（推荐新手首选）

| 示例目录 | 功能定位 | Host CTest | 实机验证板卡 | 说明 |
| --- | --- | :---: | --- | --- |
| [`hello_world`](hello_world) | 最小启动与串口日志 | Target-only | `bk7239n_wf29`, `bk7259_robot` | 最简独立启动与日志输出示例 |
| [`gpio_led_blink`](gpio_led_blink) | GPIO LED 1Hz 闪烁 | Target-only | `bk7239n_wf29` | 板级 GPIO 输出与有效电平控制 |
| [`uart_echo`](uart_echo) | 独立 UART 字节回显 | Target-only | `bk7239n_wf29` | 数据串口与日志串口分离的二进制回显 |
| [`wifi_scan`](wifi_scan) | Wi-Fi 硬件扫描与网络状态机自检 | ✅ | `bk7259_qfn128b_evb_v1` · `bk7239n_wf29` · `bk7259_robot` | 最轻量的联网冒烟示例 |
| [`ble_wifi_provision`](ble_wifi_provision) | BLE Wi-Fi 配网与断电自动重连 | ✅ | `bk7259_robot`, `bk7239n_wf29` | 统一核心 + 配网端口（AVDK `bk_network_provisioning` / bk_idk `ble_boarding` 双后端） |
| [`peripheral_control`](peripheral_control) | 按键消抖状态机与优先级 LED 灯效 | ✅ | `bk7258_ai_kit`, `bk7239n_wf29` | 适合作为 `bk7258_ai_kit` / `bk7239n_wf29` 首跑示例 |
| [`sd_nand_msc`](sd_nand_msc) | SD-NAND 读写校验 + USB MSC U 盘切换 | Target-only | `bk7259_robot` | 存储与 USB 从设备切换 |

## 2. 局域网与 4G 无线通信

| 示例目录 | 功能定位 | Host CTest | 实机验证板卡 | 说明 |
| --- | --- | :---: | --- | --- |
| [`lan_device`](lan_device) | UDP `19001` 局域网发现广播（LAN Discovery） | ✅ | `bk7259_qfn128b_evb_v1`, `bk7239n_wf29`, `bk7259_robot` | 局域网设备发现广播样板 |
| [`ch390_eth`](ch390_eth) | SPI0 外接 CH390D 以太网（lwIP netif + DHCP） | `example_ch390_eth`、`test_ch390_bus`（事务核心，无网卡仿真） | `bk7239n_wf29`（需外接 CH390D 模块） | SPI 转以太网驱动接入样板 |
| [`esp_now_probe`](esp_now_probe) | ESP-NOW v1/v2 802.11 Action 帧空口收发互通 | ✅ | `bk7259_qfn128b_evb_v1` | BK7259 ↔ ESP32/ESP8266 点对点通信 |
| [`usb_4g_ecm`](usb_4g_ecm) | USB Host 4G CDC-ECM 网卡 + AT + `bk_net_diag` | Target-only | `bk7259_qfn128b_evb_v1` · `bk7258_ai_kit` | 实测下载均值 **9.39 Mbps** |
| [`uart_4g_modem`](uart_4g_modem) | UART 4G AT + UART NIC 网卡（lwIP/DHCP） | Target-only | `bk7259_robot` | 5.2M 实测 **3.15–3.41 Mbps**，零丢包 |

## 3. 多媒体、显示与视觉

| 示例目录 | 功能定位 | Host CTest | 实机验证板卡 | 说明 |
| --- | --- | :---: | --- | --- |
| [`audio_player`](audio_player) | PA 播音 + 双 DMIC 采集、DOA 与混音 | ✅ | `bk7259_robot` | 音频链路与混音基线 |
| [`display_lvgl`](display_lvgl) | MIPI DSI + LVGL v9 + 电容触摸表情 UI | ✅ | `bk7259_robot` | 支持 `./tools/bk preview` 零硬件出图 |
| [`qrcode_display`](qrcode_display) | `espressif/qrcode` + LVGL 二维码动态刷新 | ✅ | `bk7259_robot` | 演示 `bk_esp_compat` 零修改复用乐鑫组件 |
| [`camera_preview`](camera_preview) | 摄像头零拷贝采集 + LCD 直显 + SD-NAND 校验 | ✅ | `bk7259_robot` | 视觉采集与显示管线 |
| [`video_push`](video_push) | 局域网扫码网页投屏播放器（LAN Video Cast） | ✅ | `bk7259_robot` | `bk_video_push` + `bk_http_vfs` + 硬件 H.264/AAC |

## 4. 完整端侧 AI、USB 复合与车载参考方案

| 示例目录 | 功能定位 | Host CTest | 实机验证板卡 | 说明 |
| --- | --- | :---: | --- | --- |
| [`face_recognition`](face_recognition) | Ethos-U65 NPU 可视门锁 + 中文 UI + 720p 图传 | ✅ | `bk7259_robot` | 需按其 README 准备 Vela 模型 |
| [`xiaozhi_robot`](xiaozhi_robot) | 开源小智 AI 机器人（配网 + WSS + Opus + MCP） | ✅（需 `libopus`） | `bk7259_robot` | 完整对话机器人参考实现 |
| [`key_mate`](key_mate) | USB 复合听写键麦（UAC 1.0 + HID + BT HID 桥接 + EVB 双 SPI USB-LS 抓包） | ✅ | `bk7259_robot` · `bk7259_qfn128b_evb_v1` | 复合 USB/蓝牙外设参考方案 |
| [`carplay`](carplay) | 有线 Apple CarPlay（USB NCM + H.264 + VG-Lite + DPU） | ✅（opt-in GPL） | `bk7259_qfn128b_evb_v1` | **GPL-3.0-or-later** 独立隔离，Host 需 `-DBK_OF_ENABLE_GPL_CARPLAY=ON` |
