# BK7259 Robot Reference Board

`bk7259_robot` 既支持作为**框架内 Board Overlay** 独立构建各功能示例（`./tools/bk build --board bk7259_robot --example <name>`，基于 `bk_avdk_smp/projects/app` 模板），也作为完整机器人产品 Profile（`platforms/bk7259_robot.yaml`）的硬件契约与外部 `bk_solution_ai` 协同。

## 文件边界

- 本目录维护以下板级覆盖文件，供自包含示例构建直接注入：
  - `board.yaml`：板级能力声明与内存/缓存约束；
  - `pins.h` 与 `usr_gpio_cfg.h`：机器人板卡引脚映射与 AP 侧 GPIO 复用配置；
  - `partitions/auto_partitions.csv` 与 `partitions/ram_regions.csv`：8 MB Flash（2048 KB AP 分区）与 32 MB SiP PSRAM 区域布局；
  - `partitions/auto_partitions_ota.csv`：OTA 候选分区表（非默认注入项）。
- 完整机器人产品 Profile（`--profile robot`）所需的 CP 工程模板和产品启动工程仍由锁定版本的 `bk_solution_ai/projects/beken_robot/` 提供，由 `platforms/bk7259_robot.yaml` 声明其版本依赖。

## 与 EVB 板卡的区别

`bk7259_qfn128b_evb_v1` 额外提供独立的 AP/CP `defconfig` 与 CP `usr_gpio_cfg.h` 覆盖，面向 USB Host / 4G ECM / CarPlay / 1080p 显示等通用 EVB 场景；`bk7259_robot` 面向便携 AI 机器人硬件，其独立示例复用 `bk_avdk_smp/projects/app` 的基础配置再叠加本目录 GPIO/分区文件与各示例 `defconfig.fragment`，完整机器人产品 Profile 则绑定 `bk_solution_ai`。

## 当前状态与限制

- **已实机验证外设**：显示（MIPI DSI `JD9855` + `CST9217` 触控）、音频（PA + 双 DMIC）、MIPI CSI 摄像头直显与 Ethos-U65 NPU 推理、SD-NAND 与 Type-C USB MSC 切换、BLE/SoftAP 配网、UART 4G AT + UART NIC 联网测速、USB 键麦与无线视频推送（均已通过对应 `examples/*` 实机验证）。
- `partitions/auto_partitions_ota.csv` 仅为 OTA 候选分区表，不会被构建脚本默认注入。
- 完整 `bk7259_robot` 产品 Profile 仍依赖外置 `bk_solution_ai` 提供的 CP 模板，详见 [`products/bk7259_robot/README.md`](../../products/bk7259_robot/README.md)。
