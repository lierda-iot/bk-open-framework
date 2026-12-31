# BK Open Framework 架构概览

BK Open Framework 是面向 BK7259 / BK7258 / BK7239N 模组与应用开发的开源应用框架：BK7259 / BK7258 建立在 Beken Armino SMP（`bk_avdk_smp`）之上，BK7239N 使用独立布局的官方 `bk_idk`；整体采用 **外置上游 SDK + `Board × Example` 解耦** 设计。

---

## 1. 分层架构

```text
应用示例 / 产品工程（examples/, products/bk7259_robot）
        │  公共机制优先调用框架 C API；多媒体硬管线（ISP/GPU/DPU/AudioPipeline）按需直透 Armino SDK
        ▼
产品策略组件（product_components/）与可选专有插件（plugins/）
        │  bk_motion, bk_robot_face, bk_battery_policy, bk_plugin_agora
        ▼
框架公共机制组件（components/）
        │  事件、存储、配网、USB/UART 4G、音视频、摄像头驱动与桥接、外设、AI 协议、ESP 兼容层
        ▼
平台后端与板级适配层（bk_port, bk_board, boards/）
        │  posix_sim（Host 单测）/ armino（Armino 适配，BK7259 / BK7258 / BK7239N 复用）
        ▼
Armino SMP / BK IDK SDK（external/，通过 platforms/*.yaml 锁定版本）
```

---

## 2. 核心设计原则

1. **外置上游依赖与版本锁定**：
   - `bk_avdk_smp` 与可选 `bk_solution_ai` 不 vendoring 进主仓，通过 `platforms/*.yaml` 中的 `tag_object_sha` 与 `peeled_commit_sha` 锁定基线版本。
   - `bk7239n_wf29` 等独立工程 Profile 使用官方 `bk_idk` 的独立 Armino 布局（清单 `project_layout: armino_standalone`），SDK 置于 `external/bk_idk/`，同样通过 `platforms/*.yaml` 锁定版本。
   - 对上游 SDK 的必要最小修改统一收口在 `sdk_patches/`，通过 `tools/sdk_patch/apply_sdk_patches.py` 校验与应用。
2. **Minimal 与 Solution 严格隔离**：
   - `bk7259_minimal`、`bk7259_usb_4g_ecm` 等基础 Profile 仅依赖 `bk_avdk_smp`，不得引入 `bk_solution_ai`。
   - `bk7259_robot` 等产品级 Profile 才通过 manifest 显式引入 `bk_solution_ai` 参考资源。
3. **Host-first 可测性**：
   - 所有公共机制组件均提供 `posix_sim` 后端，可在宿主机直接开启 `-Wall -Wextra -Werror -fsanitize=address,undefined` 运行 CTest。
4. **细粒度裁剪与合规隔离**：
   - 组件通过 Kconfig 独立开关；除 `bk_net_diag` / `bk_net_mgmt` 等经授权随仓的 `prebuilt/` 专有组件（见 `prebuilt/LICENSE-PREBUILT`）外，其他专有二进制库（如 Agora/VolcEngine）、未明确授权的模型权重/音视频资产与测试私钥均不进入主仓库。

---

## 3. 目录职责

| 目录 | 职责说明 |
| --- | --- |
| `boards/` | 板级配置（`defconfig`、GPIO/引脚映射、分区覆盖） |
| `components/` | 可复用公共机制组件（如 `bk_port`、`bk_core_event`、`bk_kv_storage`、`bk_net`、`bk_net_diag`、`bk_net_mgmt`、`bk_modem_ecm`、`bk_esp_compat` 等） |
| `product_components/` | 产品级策略组件（`bk_motion`、`bk_robot_face`、`bk_battery_policy`） |
| `products/` | 完整产品参考工程（如 `bk7259_robot`） |
| `plugins/` | 可选专有或商业插件适配边界（如 `bk_plugin_agora`） |
| `examples/` | 面向不同场景的可构建示例（`audio_player`、`ble_wifi_provision`、`camera_preview`、`carplay`、`ch390_eth`、`display_lvgl`、`esp_now_probe`、`face_recognition`、`key_mate`、`lan_device`、`peripheral_control`、`qrcode_display`、`sd_nand_msc`、`uart_4g_modem`、`usb_4g_ecm`、`video_push`、`gpio_led_blink`、`hello_world`、`uart_echo`、`wifi_scan`、`xiaozhi_robot`） |
| `platforms/` | 平台 Profile 与上游 SDK 版本锁定清单（YAML） |
| `prebuilt/` | 预编译静态库锁定清单（`manifest.yaml`）与归档 |
| `sdk_patches/` | 针对外置上游 SDK 的最小补丁集与校验清单 |
| `tools/` | `bk` CLI（`test`/`build`/`build-inspect`/`preview`/`device`/`init-example`/`fetch`/`doctor`）、SDK 补丁与架构文档校验工具 |
| `tests/` | 宿主机集成测试与目标适配器单元测试 |
| `docs/` | 架构说明、Windows 编译指南与组件移植指南 |

### 板级硬件命名

新增板卡时先核对框架已有板卡的引脚命名约定：已有同义公共宏时沿用既有名称，在 `pins.h` 中填写本板卡的引脚、控制器实例和有效电平。例程通过构建注入的 `board_pins.h` 读取板级定义。示例见 [WF29A DK01 板卡说明](../boards/bk7239n_wf29/README_CN.md)。

---

## 4. 组件成熟度分层与演进基线

为便于开发者明确各组件当前在目标芯片上的真实接入深度，仓库组件按以下两档演进策略维护：

| 成熟度档位 | 组件 / 目录 | 说明与使用边界 |
| --- | --- | --- |
| **核心底座与目标已验证（Target-Verified / Hardened）** | `bk_port`、`bk_core_event`、`bk_kv_storage`、`bk_modem_ecm`、`bk_modem_uart`、`bk_net_diag`、`bk_net_mgmt`、`bk_net`（`bk_softap_prov`）、`bk_esp_now`、`bk_xiaozhi`、`bk_http_vfs`、`bk_video_push`、`bk_cam_gc2083`、`bk_esp_cam_bridge`、`bk_esp_compat`（含 `managed_components` 零修改拉取的 `espressif/qrcode`、`espressif/esp_schedule`、`espressif/esp-modbus`、`espressif/esp_cam_sensor` 等）、`bk_video_frame_pool`、`bk_audio_mixer`、`bk_robot_face`、`bk_carplay`（GPL-3.0-or-later 显式 opt-in 隔离） | 直接面向实机或核心跨平台运行时契约维护；优先保障内存安全、并发正确性与目标 ABI 一致性。其中默认 `bk_kv_storage`（8 KB RAM 映像 + XOR 掩码）仅作为 Host / Bring-up 基线，量产持久化需绑定真实 Flash/EasyFlash 与硬件加密后端。 |
| **Experimental / Host-Sim 基线** | `bk_board`、`bk_net`（核心连接状态机）、`bk_audio_session`、`bk_ota`、`bk_button`、`bk_led_effect`、`bk_ui_core`、`bk_health`、`product_components/bk_motion`、`product_components/bk_battery_policy`、`products/bk7259_robot`、`plugins/bk_plugin_agora` | 第一代抽象状态机 / 能力契约与 Host 仿真基线；当前尚未在目标板绑定完整底层硬件驱动（如真实 PWM/ADC/EC-P256 验签/专有 RTC SDK），在实机示例中以直接调用 SDK 或第二代实机组件为主，后续按实际硬件需求渐进替换或收敛。 |
