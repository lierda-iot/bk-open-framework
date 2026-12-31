# BK Open Framework

**简体中文** | [English](README_EN.md)

[![License: Apache-2.0](https://img.shields.io/badge/License-Apache--2.0-blue.svg)](LICENSE)
[![Optional CarPlay: GPL-3.0](https://img.shields.io/badge/bk__carplay-GPL--3.0--or--later-orange.svg)](components/bk_carplay/NOTICE)
[![Chips](https://img.shields.io/badge/Chips-BK7259%20%7C%20BK7258%20%7C%20BK7239N-brightgreen.svg)](#平台-profile)

面向 **BK7259 / BK7258 / BK7239N** 模组与量产产品开发的开源应用框架，以**非侵入式外置叠加层**（而非 Fork 替代）的方式构建在 Beken Armino SMP（`bk_avdk_smp`）与独立 `bk_idk` 之上。

| 原生 Armino SDK 开发痛点 | BK Open Framework 解法 |
| --- | --- |
| 板级引脚/配置与业务逻辑强耦合，换板移植改代码面大 | `Board × Example` 叠加层 + `platforms/*.yaml` 外置锁版 + 最小 `sdk_patches/` |
| 依赖目标板才能跑业务逻辑，调试周期长、内存踩踏难定位 | 宿主机 `posix_sim` Host CTest（`-Werror` + ASan/UBSan）+ 免硬件 `bk preview` 出图 |
| 缺少可直接复用的乐鑫生态组件与成熟 4G/AI/车载工程样板 | 内置 `bk_esp_compat`（ESP-IDF v5 兼容层）+ 21 个覆盖入门/4G/NPU/音视频/AI/CarPlay 的实机示例 |
| 手工拼 Docker/CMake/烧录长命令，AI Coding Agent 上下文易被日志淹没 | 统一 `./tools/bk` CLI（低噪增量构建、环境体检、有界串口日志）+ 内置 `AGENTS.md` 技能 |

> 快速导航：[5 分钟快速体验](#5-分钟快速体验) · [支持板卡](#支持板卡速查) · [示例矩阵](#示例矩阵按场景分类) · [从源码编译](#从源码编译固件4-步跑通) · [架构与组件](#架构设计与核心组件边界) · [FAQ](#常见问题-faq) · [参与贡献](#参与贡献与社区)

---

## 能力展示

| 实机验证：BK7259 有线 Apple CarPlay（`bk7259_qfn128b_evb_v1`） | 无板 Host 预览：`./tools/bk preview` 导出 `bk_robot_face` 4 态表情 |
| :---: | :---: |
| <img src="examples/carplay/docs/bk7259_carplay_overview.jpg" alt="BK7259 有线 Apple CarPlay 方案概览" height="260" /> | <img src="examples/display_lvgl/docs/robot_face_host_preview.png" alt="bk_robot_face Host 渲染 4 态预览" height="260" /> |

---

## 5 分钟快速体验

### 无开发板（macOS / Linux，无需 Docker / 无需 pip，1 分钟跑通）

> 前置条件：本机已安装 `Python 3`、`cmake >= 3.20` 与 C11 编译器（macOS Xcode CLT 或 Linux `gcc`/`clang`）。Windows 用户无需安装本机工具链，可直接参考 [Windows 编译指南](docs/getting-started-windows.md) 通过 `tools\bk.ps1 test --host-only` 在容器内运行。

克隆仓库后运行 Host 单元测试并导出 `bk_robot_face` 4 态表情预览 PNG：

```bash
git clone https://github.com/lierda-iot/bk-open-framework.git
cd bk-open-framework

./tools/bk test --host-only
./tools/bk preview --emotion sheet
```

### 有开发板（编译后烧录与抓取日志）

按下方 [从源码编译固件](#从源码编译固件4-步跑通) 生成 `all-app.bin` 后，任选一种方式烧录：

- **方式 1：浏览器免安装烧录（推荐首次体验）**  
  用 Chrome / Edge 桌面版打开 [BKFIL Web](https://connect.aclsemi.com/download)（第三方 Web Serial 工具，非本仓库维护），连接开发板串口，选择 `all-app.bin`（起始地址 `0x0`）点击烧录；若未自动进入下载模式，按提示短按一次 `CEN` / `RST` 键。
- **方式 2：命令行烧录并抓取启动日志**（需本机已安装 Beken 官方 `bk_loader`，可用 `--loader-bin <path>` 指定路径）：
  ```bash
  ./tools/bk device ports
  ./tools/bk device flash --port <PORT> --bin <path/to/all-app.bin>
  ./tools/bk device logs --port <PORT> --duration 15 --expect "PASS:"
  ```
  > 串口名参考：macOS `/dev/cu.usbserial-*`、Linux `/dev/ttyUSB0`、Windows `COMx`；AP 侧交互 CLI 命令前缀为 `ap_cmd <cmd>`（必须带子命令，例如 `ap_cmd <subcommand>`）。
  >
  > **BKFIL 版本提示**：Windows 下使用 BKFIL 4.0.2 自带的 `bk_loader.exe` 烧录 BK7239N / WF29 时，请加 `--reset_type 1`：`bk_loader.exe download -p COM4 -b 1500000 --reset_type 1 -r -i all-app.bin`（`COM4` 按实际串口替换）。旧版 SDK 自带的 `bk_loader` 2.1.11 默认 DTR/RTS 复位可能反复 `GetBus fail`；如遇握手失败请升级到 BKFIL 4.0.2，GUI 同样建议使用 4.0.2。

---

## 用 AI Coding Agent 开发

本仓库对 **Claude Code / Codex / Antigravity / Cursor** 开箱友好：打开仓库根目录后，Agent 会自动识别 [`AGENTS.md`](AGENTS.md) 与 [`.agents/skills/`](.agents/skills/README.md) 中的构建、板级开发与串口验证规范。

可直接复制以下提示词给你的 Coding Agent：

- **无板验证与 UI 迭代**：
  > 请阅读本仓库 `AGENTS.md`，先运行 `./tools/bk test --host-only` 与 `./tools/bk preview --emotion sheet` 确认基线，然后帮我调整 `bk_robot_face` 表情参数并重新导出预览图给我检查。
- **新增业务示例并低噪编译**：
  > 请按 `.agents/skills/bk-board-example-dev/SKILL.md` 用 `./tools/bk init-example sensor_demo --with-target-app` 创建新示例，补齐 Host CTest 和 `docs/architecture.md` 登记，最后用 `./tools/bk build` 做低噪编译验证。

---

## 支持板卡速查

| 板卡参数 (`--board`) | 芯片 / 内存 | 典型外设与定位 | 推荐首跑示例 | 板级文档 |
| --- | --- | --- | --- | --- |
| `bk7259_robot`（旗舰推荐） | BK7259 · 32 MB SiP PSRAM / 8 MB Flash | MIPI DSI `320×385` 触控屏、双 DMIC + PA、摄像头、SD-NAND、UART 4G、舵机/电池 | `display_lvgl`、`audio_player`、`face_recognition`、`xiaozhi_robot`、`key_mate`、`video_push` | [`README_CN.md`](boards/bk7259_robot/README_CN.md) |
| `bk7259_qfn128b_evb_v1` | BK7259 · 32 MB PSRAM / 8 MB Flash | USB-A Host（VBUS 控制）、Wi-Fi / BLE 评估底板 | `wifi_scan`、`usb_4g_ecm`、`carplay` | [`README_CN.md`](boards/bk7259_qfn128b_evb_v1/README_CN.md) |
| `bk7239n_wf29` | BK7239N · 4 MiB Flash / 512 KB SRAM | WF29A DK01（独立 `bk_idk`）· 按键/LED、UART、Wi-Fi 扫描（双频 Wi-Fi 6 + BLE 5.2） | `hello_world`、`gpio_led_blink`、`uart_echo`、`wifi_scan`、`ch390_eth` | [`README_CN.md`](boards/bk7239n_wf29/README_CN.md) |
| `bk7258_ai_kit` | BK7258 · QFN88 | 双 QSPI `160×160` 屏、DVP 摄像头、NFC、G-Sensor、USB 4G、按键/LED | `peripheral_control`、`usb_4g_ecm` | [`README_CN.md`](boards/bk7258_ai_kit/README_CN.md) |

---

## 示例矩阵（按场景分类）

> 说明：标注 `✅` 表示已在该板卡完成单项示例实机验证；未标 `✅` 表示具备对应硬件外设，可按需适配引脚或屏幕/传感器参数。完整学习梯度与示例总览见 [`examples/README.md`](examples/README.md)。

### 1. 基础联网与外设

| 示例 | 核心功能 | 支持板卡 |
| --- | --- | --- |
| [`wifi_scan`](examples/wifi_scan) | Wi-Fi 硬件扫描与网络状态机自检 | `✅ bk7259_qfn128b_evb_v1` · `✅ bk7239n_wf29` · `✅ bk7259_robot` · `bk7258_ai_kit` |
| [`ble_wifi_provision`](examples/ble_wifi_provision) | 真实 BLE Wi-Fi 配网与断电自动重连 | `✅ bk7259_robot` · `bk7259_qfn128b_evb_v1` · `bk7258_ai_kit` · `bk7239n_wf29` |
| [`lan_device`](examples/lan_device) | lwIP UDP `19001` 局域网发现公告 | `✅ bk7259_qfn128b_evb_v1` · `✅ bk7239n_wf29` · `✅ bk7259_robot` · `bk7258_ai_kit` |
| [`ch390_eth`](examples/ch390_eth) | SPI0 外接 CH390D 10/100M 以太网（lwIP netif + DHCP） | `bk7239n_wf29`（需外接 CH390D 模块） |
| [`esp_now_probe`](examples/esp_now_probe) | ESP-NOW v1/v2 短帧 802.11 Action 帧空口互通探针（BK7259 ↔ ESP32/ESP8266） | `✅ bk7259_qfn128b_evb_v1` · `bk7259_robot` |
| [`peripheral_control`](examples/peripheral_control) | 按键消抖状态机与优先级 LED 灯效 | `✅ bk7258_ai_kit` · `✅ bk7239n_wf29` · `bk7259_robot` |
| [`sd_nand_msc`](examples/sd_nand_msc) | SD-NAND 读写校验 + Type-C USB MSC U 盘切换 | `✅ bk7259_robot` |
| [`key_mate`](examples/key_mate) | USB 复合听写键麦（UAC 1.0 16 kHz DMIC + HID 键盘 + 蓝牙键盘桥接 + EVB 双 SPI USB 抓包） | `✅ bk7259_robot` · `✅ bk7259_qfn128b_evb_v1` |
| [`hello_world`](examples/hello_world) | 最小启动与串口日志 | `✅ bk7239n_wf29` · `✅ bk7259_robot` · `bk7259_qfn128b_evb_v1` · `bk7258_ai_kit` |
| [`gpio_led_blink`](examples/gpio_led_blink) | GPIO LED 1Hz 闪烁 | `✅ bk7239n_wf29` · `bk7258_ai_kit` · `bk7259_robot`（需外接 LED）· `bk7259_qfn128b_evb_v1`（需外接 LED） |
| [`uart_echo`](examples/uart_echo) | 独立 UART 字节回显 | `✅ bk7239n_wf29` · `bk7258_ai_kit` · `bk7259_robot` · `bk7259_qfn128b_evb_v1` |

### 2. 多媒体、显示与视觉

| 示例 | 核心功能 | 支持板卡 |
| --- | --- | --- |
| [`audio_player`](examples/audio_player) | PA 播音 + 双 DMIC 采集、DOA 与混音 | `✅ bk7259_robot` · `bk7258_ai_kit` |
| [`display_lvgl`](examples/display_lvgl) | MIPI DSI + LVGL v9 + 电容触摸表情 UI（支持 `./tools/bk preview` 无板出图） | `✅ bk7259_robot` · `bk7258_ai_kit`（QSPI） |
| [`qrcode_display`](examples/qrcode_display) | `esp_qrcode` + LVGL `lv_canvas` 二维码生成与串口动态更新 | `✅ bk7259_robot` |
| [`camera_preview`](examples/camera_preview) | 摄像头零拷贝采集 + LCD 直显 + SD-NAND 校验 | `✅ bk7259_robot` · `bk7258_ai_kit`（DVP） |
| [`video_push`](examples/video_push) | 扫码 / 局域网网页视频推送（`bk_video_push` + `bk_http_vfs` 分块拉流 + 硬件 H.264/AAC 播放） | `✅ bk7259_robot` |

### 3. 端侧 AI 与机器人

| 示例 | 核心功能 | 支持板卡 |
| --- | --- | --- |
| [`face_recognition`](examples/face_recognition) | 模拟可视门锁（Ethos-U65 NPU 人脸识别 + 中文触控屏 UI + 语音提示 + SoftAP 720p 硬件 JPEG 图传） | `✅ bk7259_robot` |
| [`xiaozhi_robot`](examples/xiaozhi_robot) | 开源 AI 机器人参考（SoftAP 配网 + OTA + `wss://` + Opus + MCP + 表情状态机） | `✅ bk7259_robot` |

### 4. 4G 通信与车载扩展

| 示例 | 核心功能 | 支持板卡 |
| --- | --- | --- |
| [`usb_4g_ecm`](examples/usb_4g_ecm) | USB Host 4G CDC-ECM 网卡 + AT + `bk_net_diag` 测速（实测均值 **9.39 Mbps**） | `✅ bk7259_qfn128b_evb_v1` · `✅ bk7258_ai_kit` |
| [`uart_4g_modem`](examples/uart_4g_modem) | UART 4G AT + UART NIC 网卡（lwIP/DHCP）+ `bk_net_diag` 测速（5.2M 实测 **3.15–3.41 Mbps**） | `✅ bk7259_robot` |
| [`carplay`](examples/carplay) | 有线 Apple CarPlay（USB CDC-NCM + VPU H.264 + VG-Lite + DPU 1080×1920 + GT911 触控，**GPL-3.0-or-later**） | `✅ bk7259_qfn128b_evb_v1` |

---

## 从源码编译固件（4 步跑通）

> **宿主机无需安装 ARM 交叉编译器**：BK7259 / BK7258 / BK7239N 均基于官方 `bekencorp/armino-idk` Docker 镜像编译（镜像内置 BK7258/BK7239N 所需 ARM GCC 10.3.1 与 BK7259 所需 ARM GCC 14.3.1，由构建脚本自动定位）。
>
> **Windows 用户**：推荐在 PowerShell 中使用 `tools\bk.ps1` 直接配合 Docker Desktop 编译（免装 Ubuntu 与本机 Python），完整步骤与 WSL2 备选方案见 **[Windows 编译与环境配置指南](docs/getting-started-windows.md)**。以下 4 步适用于 **Linux / macOS / WSL2 Ubuntu**。

### 环境要求

| 项目 | 要求 |
| --- | --- |
| 操作系统 | Ubuntu 22.04 / 24.04、macOS（Docker Desktop）、Windows 11 / 10 x64（见 [Windows 指南](docs/getting-started-windows.md)） |
| 硬件 | 内存建议 ≥ 16 GB；空闲磁盘 ≥ 30 GB（官方镜像 ~5.5 GB、外置 SDK 1.3–2.8 GB/平台、构建缓存 ~5 GB） |
| 基础软件 | Docker、Git；Linux/macOS 直接执行 `./tools/bk` 需要 Python 3 + PyYAML |

### 第 1 步：准备 Docker 与官方编译镜像（一次性）

- **Linux（Ubuntu）**：安装 `git python3 python3-yaml` 与 Docker，执行 `sudo usermod -aG docker $USER` 后重新登录。
- **macOS**：安装并启动 Docker Desktop（不要将仓库放在 iCloud Drive 或网络盘上）。
- **拉取编译镜像（版本 ≥ 1.5）**：
  ```bash
  docker pull bekencorp/armino-idk:1.5
  ```
  > 拉取慢时可在 Docker Engine 配置 `registry-mirrors`（如 `https://docker.m.daocloud.io`），或从 <https://dl.bekencorp.com/tools/arminosdk/docker_img/armino-idk> 下载离线包并 `docker load -i <镜像包.tar>`。

### 第 2 步：克隆仓库、准备 Python 环境并体检

```bash
git clone https://github.com/lierda-iot/bk-open-framework.git
cd bk-open-framework

# 二选一安装 PyYAML：
# Ubuntu 全局安装：sudo apt install -y python3-yaml
# macOS / 虚拟环境（创建后 ./tools/bk 会自动检测 .venv，无需手动激活）：
python3 -m venv .venv && . .venv/bin/activate && python -m pip install -r requirements.txt

# 一键体检（首次未拉取 SDK 时提示 SDK 缺失属正常）
./tools/bk doctor
```

### 第 3 步：拉取对应芯片的上游 SDK（自动浅克隆并校验锁定版本）

上游 `bekencorp/bk_avdk_smp`、`bekencorp/bk_idk`（及可选 `bekencorp/bk_solution_ai`）均为公开仓库，按目标板卡执行**对应一条**命令（版本由 `platforms/*.yaml` 锁定，已就绪时自动跳过）：

```bash
# BK7259 板卡（bk7259_robot / bk7259_qfn128b_evb_v1）：
./tools/bk fetch --profile bk7259_minimal

# BK7258 板卡（bk7258_ai_kit）：
# ./tools/bk fetch --profile bk7258_ai_kit

# BK7239N 板卡（bk7239n_wf29）：
# ./tools/bk fetch --profile bk7239n_wf29
```

> `bk7259_minimal` 已满足全部 `--board × --example` 编译；仅编译完整机器人产品 Profile（`--profile robot`）时才需额外执行 `./tools/bk fetch --profile bk7259_robot`。

### 第 4 步：编译固件并烧录

- **BK7259 / BK7258（Armino SMP 布局）**：
  ```bash
  ./tools/bk build --board bk7259_robot --example audio_player
  ```
  同目标重复编译自动走增量构建（约 10 秒）；切换板卡/示例或改配置后自动全量编译。构建日志存于 `.bk-runs/build/`，失败时可用 `./tools/bk build-inspect --run latest --grep "error:"` 定位。  
  默认固件输出：`.build/sdk/bk_avdk_smp/build/<chip>/app/package/all-app.bin`（`<chip>` 为 `bk7259` 或 `bk7258`）。

- **BK7239N（`bk7239n_wf29`，独立 `bk_idk` 布局）**：
  ```bash
  ./dbuild.sh --board bk7239n_wf29 --example hello_world
  ```
  首次执行会自动基于官方镜像构建约 +84 MB 的本地扩展镜像 `bk-open-framework/armino-idk-deps:<版本>`（补充 `xxd`/`pandas`）并缓存复用。支持例程：`hello_world`、`gpio_led_blink`、`uart_echo`、`wifi_scan`、`ch390_eth`。  
  默认固件输出：`.build/bk7239n_wf29/work/project/<example>/build/bk7239n/<example>/package/all-app.bin`（详见 [`boards/bk7239n_wf29/README_CN.md`](boards/bk7239n_wf29/README_CN.md)）。

- **Windows（PowerShell 方式一）等价命令**：
  ```powershell
  powershell -ExecutionPolicy Bypass -File tools\bk.ps1 fetch --profile bk7259_minimal
  powershell -ExecutionPolicy Bypass -File tools\bk.ps1 build --board bk7259_robot --example audio_player
  # BK7239N 同样直接通过 tools\bk.ps1 build 调度：
  # powershell -ExecutionPolicy Bypass -File tools\bk.ps1 build --board bk7239n_wf29 --example hello_world
  ```

<details>
<summary><strong>按需进阶：更多板卡/示例命令、Host 单测、ESP / 预编译组件与崩溃解码</strong></summary>

#### 1. 更多板卡与示例构建

```bash
# bk7259_robot 示例
./tools/bk build --board bk7259_robot --example display_lvgl
# face_recognition 需按 examples/face_recognition/README.md 准备 Vela 模型
./tools/bk build --board bk7259_robot --example face_recognition
./tools/bk build --board bk7259_robot --example xiaozhi_robot

# bk7259_qfn128b_evb_v1 示例
./tools/bk build --board bk7259_qfn128b_evb_v1 --example wifi_scan
./tools/bk build --board bk7259_qfn128b_evb_v1 --example carplay
./tools/bk build --profile usb_4g_ecm

# bk7258_ai_kit 示例（需先 fetch --profile bk7258_ai_kit）
./tools/bk build --board bk7258_ai_kit --example peripheral_control
./tools/bk build --board bk7258_ai_kit --example usb_4g_ecm

# 底层 dbuild.sh 直接调用（minimal / robot 产品 Profile）
./dbuild.sh --profile minimal --sdk-dir external/bk_avdk_smp
./dbuild.sh --profile robot --sdk-dir external/bk_avdk_smp --solution-dir external/bk_solution_ai
```

#### 2. 宿主机 Host 单元测试

```bash
# 运行 Python 工具单测 + Host CTest（支持 --host-only / --tools-only / --filter / --json）
./tools/bk test
```

> `xiaozhi_robot` Host 音频测试可选依赖 `libopus`（macOS: `brew install opus`；Ubuntu: `sudo apt install libopus-dev`），未安装时自动跳过。

#### 3. 第三方 ESP 组件与预编译静态库（按需）

```bash
# 按需校验或更新 Espressif Registry 托管组件（仓库已内置校验过的锁定版本）
./tools/bk esp-fetch --verify-only

# 预编译组件（bk_net_diag / bk_net_mgmt）：
# - 本仓库已在 components/<comp>/prebuilt/<soc>/ 内置三平台静态库，克隆后可直接编译；
# - 如需独立校验归档 SHA-256 或同步到 external/bk_prebuilt/，可按需执行：
./tools/bk fetch-prebuilt
```

#### 4. Profile 清单、SDK 校验与崩溃 PC 解码

```bash
./tools/bk list-profiles
./tools/bk doctor --profile bk7259_minimal --sdk-dir external/bk_avdk_smp
./tools/bk device crash-decode --elf <path/to/app.elf> --pc 0x02001234
```

</details>

---

## 架构设计与核心组件边界

框架采用 **外置上游依赖 + `Board × Example` 解耦** 架构：

```mermaid
flowchart TB
    EX["examples/ & products/"] --> COMP["components/ (可复用公共组件)"]
    EX --> PCOMP["product_components/ (产品策略组件)"]
    COMP --> BOARD["boards/ (板级引脚、defconfig、分区覆盖)"]
    BOARD --> PATCH["sdk_patches/ + platforms/*.yaml (最小补丁与版本锁定)"]
    PATCH --> SDK["外置上游 SDK: bk_avdk_smp / bk_idk (+ 可选 bk_solution_ai)"]
```

- **基础与网络（Apache-2.0）**：`bk_port`、`bk_board`、`bk_core_event`、`bk_kv_storage`、`bk_net`、`bk_esp_now`（ESP-NOW v1 802.11 帧编解码与收发）、`bk_modem_ecm`（USB 4G ECM + AT）、`bk_modem_uart`（UART 4G AT + NIC）、`bk_http_vfs`（HTTP Range 虚拟文件流）、`bk_video_push`（局域网轻量投屏控制 HTTP 服务）
- **媒体、外设与生态兼容（Apache-2.0）**：`bk_audio_session`、`bk_audio_mixer`、`bk_video_frame_pool`、`bk_cam_gc2083`（GC2083 MIPI CSI 摄像头驱动）、`bk_esp_cam_bridge`（`espressif/esp_cam_sensor` 到 Armino ISP 桥接层）、`bk_ui_core`、`bk_button`、`bk_led_effect`、`bk_health`、`bk_ota`、`bk_esp_compat`（ESP-IDF v5 兼容层与 `./tools/bk esp-fetch` 注册表拉取，统一管理 `espressif/qrcode`、`espressif/esp_schedule`、`espressif/button`、`espressif/aht20`、`espressif/esp_cam_sensor`、`espressif/esp-modbus` 等零修改原包，见 [`docs/espressif-component-porting-guide.md`](docs/espressif-component-porting-guide.md)）
- **机器人产品与可选插件（独立隔离）**：`bk_xiaozhi`（WebSocket/WSS + Xiaozhi 协议）、`product_components/`（`bk_motion`、`bk_robot_face`、`bk_battery_policy`）、`products/bk7259_robot`、`plugins/bk_plugin_agora`
- **车载互联扩展（GPL-3.0-or-later 独立隔离）**：`bk_carplay`（Host 默认关闭，需 `-DBK_OF_ENABLE_GPL_CARPLAY=ON` 显式启用；Target 仅在构建 `examples/carplay` 时注入并链接，始终以完整源码交付，详见 [`components/bk_carplay/NOTICE`](components/bk_carplay/NOTICE)）
- **闭源预编译组件（专有二进制许可，非 Apache-2.0）**：`bk_net_diag`（HTTP 连通性、下载测速与跨网卡 TCP/ICMP 探针）与 `bk_net_mgmt`（Wi-Fi + 4G 多网质量评估与自动切换管理）支持 **BK7259 / BK7258 / BK7239N** 三平台静态库交付；本仓库已内置 `components/<comp>/prebuilt/<soc>/lib<comp>.a` 与 `abi_manifest.json`，公开头文件及构建胶水（`CMakeLists.txt`/`Kconfig`/`exports.sym`）采用 Apache-2.0，预编译 `.a` 采用 [专有二进制许可](prebuilt/LICENSE-PREBUILT)（`LicenseRef-Lierda-Binary-1.0`），不提供实现源码（详见各组件目录 `README_CN.md`）。

### 平台 Profile

| Profile | 用途 | 上游基线 |
| --- | --- | --- |
| [`bk7259_minimal`](platforms/bk7259_minimal.yaml) | 不依赖 solution 的最小集成基线 | Armino SMP (`release/v4.0.1.11`) |
| [`bk7259_usb_4g_ecm`](platforms/bk7259_usb_4g_ecm.yaml) | `bk7259_qfn128b_evb_v1` USB 4G CDC-ECM | Armino SMP (`release/v4.0.1.11`) |
| [`bk7259_robot`](platforms/bk7259_robot.yaml) | 机器人产品集成 | Armino SMP (`release/v4.0.1.11`)、`bk_solution_ai` |
| [`bk7258_ai_kit`](platforms/bk7258_ai_kit.yaml) | `bk7258_ai_kit`（AI 玩具开发板） | Armino SMP (`release/v3.1.1.10`) |
| [`bk7239n_wf29`](platforms/bk7239n_wf29.yaml) | WF29A DK01（BK7239N 独立 `bk_idk` 工程） | `bk_idk`（独立布局，版本见平台清单） |

---

## 目录结构

```text
.agents/skills/      开放格式 Agent 技能（低噪构建、板级/示例开发、设备验证）
AGENTS.md            仓库级 Agent 协作规则与统一 CLI 路由（CLAUDE.md 指向此文件）
boards/              板级配置（board.yaml、defconfig、GPIO 映射、分区覆盖）
components/          可复用框架公共组件（bk_net、bk_net_diag、bk_net_mgmt、bk_modem_ecm、bk_carplay 等）
docs/                架构文档、Windows 编译指南与 Espressif 组件移植指南
examples/            21 个多场景应用示例（按需与支持板卡组合构建）
platforms/           平台 Profile 与上游版本锁定清单
plugins/             可选专有插件适配（如 bk_plugin_agora）
prebuilt/            预编译静态库锁定清单（manifest.yaml）与归档
product_components/  产品级策略组件（运动控制、表情、电池策略）
products/            完整产品工程（如 bk7259_robot）
sdk_patches/         针对外置 SDK 的最小补丁集与校验清单
tests/               宿主机集成与目标适配器单元测试
tools/               bk CLI（test/build/build-inspect/preview/device/init-example/fetch/doctor）与校验工具
```

---

## 当前限制与 Roadmap

- **`bk7259_qfn128b_evb_v1` 外设适配**：`audio_player`、`camera_preview`、`peripheral_control`、`display_lvgl` 尚未补充 EVB 专用引脚映射与实机验证。
- **`uart_4g_modem` 长稳与弱网重连**：已在 `bk7259_robot` 验证 AT 握手、UART NIC + lwIP/DHCP 公网联网及 2M/5.2M 测速（零丢包），后续补充长时间压测与断线自动重连策略。
- **`carplay` 音频通路**：视频（VPU + VG-Lite + DPU）与触控（GT911）已完成实机验证，I2S / Audio DAC 音频输出待接入。
- **`bk_ota` 端到端集成**：已在 Host 单测（`test_ota_fsm`）验证，目标板 OTA 分区重算与端到端签名升级待补齐。

## 常见问题 FAQ

<details>
<summary><strong>点击展开：Apple Silicon / 串口权限 / libopus / BKFIL Web / 缓存清理 / GPL 单测高频排错</strong></summary>

1. **Apple Silicon (M1/M2/M3/M4) 编译慢或提示平台不匹配？**  
   `dbuild.sh` 与 `./tools/bk build` 会自动追加 `--platform linux/amd64`；请确认 Docker Desktop 已启用 Rosetta for x86_64 emulation，并优先使用默认增量构建（约 10 秒）。
2. **Linux 下运行 `./tools/bk device flash/logs` 报串口无权限？**  
   将当前用户加入串口组后重新登录：`sudo usermod -aG dialout $USER`（Arch/Fedora 为 `uucp`）。
3. **运行 `./tools/bk test --host-only` 提示跳过 `test_protocol_xiaozhi` / `example_xiaozhi_robot`？**  
   这两项需要宿主机安装 `libopus`（macOS: `brew install opus`；Ubuntu: `sudo apt install libopus-dev`），未安装时会自动跳过，不影响其他 Host 测试。
4. **BKFIL Web 浏览器烧录握手超时？**  
   确认使用桌面版 Chrome / Edge、未被其他串口终端占用端口；点击烧录后按提示短按一次开发板 `CEN` / `RST` 键触发复位进入下载模式。
   Windows 命令行烧录 BK7239N / WF29 时请使用 BKFIL 4.0.2 的 `bk_loader.exe` 并加 `--reset_type 1`（旧版 2.1.11 可能反复 `GetBus fail`）。
5. **修改框架代码后编译出现宏重复定义或符号未定义？**  
   通常是 `.build/sdk` 缓存与框架不同步：删除 `.build/sdk/bk_avdk_smp`（BK7239N 删除 `.build/bk7239n_wf29/work` 或追加 `--clean`）后重新编译。
6. **想单独编译并测试 GPL-3.0 的 `bk_carplay` Host 单测？**  
   默认 Host 构建为纯 Apache-2.0（不编译 `bk_carplay`）；如需显式启用，执行 `cmake -S . -B build/host-gpl -DBK_OF_ENABLE_GPL_CARPLAY=ON && cmake --build build/host-gpl --parallel && ctest --test-dir build/host-gpl -R carplay --output-on-failure`。

</details>

---

## 更多文档（按角色导航）

- **快速上手与示例使用者**：
  - Windows 编译与环境配置指南：[`docs/getting-started-windows.md`](docs/getting-started-windows.md)
  - 示例分类总览：[`examples/README.md`](examples/README.md)
  - 架构设计与组件成熟度边界：[`docs/architecture.md`](docs/architecture.md)
  - 变更日志与安全策略：[`CHANGELOG.md`](CHANGELOG.md)、[`SECURITY.md`](SECURITY.md)
- **板级移植与社区贡献者**：
  - 参与贡献指南与行为准则：[`CONTRIBUTING.md`](CONTRIBUTING.md)、[`CODE_OF_CONDUCT.md`](CODE_OF_CONDUCT.md)
  - Espressif 组件移植指南：[`docs/espressif-component-porting-guide.md`](docs/espressif-component-porting-guide.md)
  - 许可证与第三方致谢：[`LICENSE`](LICENSE)、[`NOTICE`](NOTICE)

## 参与贡献与社区

欢迎通过 [Issues](https://github.com/lierda-iot/bk-open-framework/issues) 反馈编译/实机问题或提交功能建议，也欢迎提交 PR 贡献新的 `boards/` 板级适配、外设驱动或应用场景示例，开发与提交流程详见 [`CONTRIBUTING.md`](CONTRIBUTING.md)。

## License

- **核心框架与大部分组件 / 示例**：采用 **Apache-2.0** 许可证（见 [`LICENSE`](LICENSE) 与 [`NOTICE`](NOTICE)）。
- **独立隔离组件 `components/bk_carplay` 及 `examples/carplay`**：采用 **GPL-3.0-or-later** 许可证，Host 默认关闭（需 `-DBK_OF_ENABLE_GPL_CARPLAY=ON` 显式开启），Target 仅在构建 CarPlay 示例时注入并链接，不影响核心框架的 Apache-2.0 授权边界（详见 [`components/bk_carplay/NOTICE`](components/bk_carplay/NOTICE)）。
- **闭源预编译组件 `bk_net_diag` / `bk_net_mgmt`**：公开头文件及构建胶水为 Apache-2.0；`components/*/prebuilt/` 与 `prebuilt/archives/` 中的 `.a` 静态库采用专有二进制许可（`LicenseRef-Lierda-Binary-1.0`，全文见 [`prebuilt/LICENSE-PREBUILT`](prebuilt/LICENSE-PREBUILT)），不提供实现源码且非 OSI 开源许可，不得与 GPL-3.0-or-later 固件混链分发。
- **第三方商标免责声明**：Apple、CarPlay、AirPlay、iAP2、MFi 与 iPhone 为 Apple Inc. 的商标或注册商标；Espressif、ESP-IDF 与 ESP-NOW 为 Espressif Systems 的商标；Beken 与 Armino 为 Beken Corporation 的商标；Agora 为 Agora, Inc. 的商标。本项目与上述厂商无官方关联或背书，`bk_carplay` 仅用于开源技术研究与开发板评估，商业量产产品须自行遵循 Apple MFi 认证规范并接入自有认证实现。
