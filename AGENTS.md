# BK Open Framework Agent Rules

面向 **BK7259 / BK7258 / BK7239N** 开源应用框架（BK7259 / BK7258 基于 Armino SMP，BK7239N 基于独立 `bk_idk`）的仓库级 Agent 协作指引。
按任务类型选择 [`.agents/skills/`](.agents/skills/README.md) 中对应技能；人类开发者文档从 [`README.md`](README.md)、[`docs/architecture.md`](docs/architecture.md) 与 [`CONTRIBUTING.md`](CONTRIBUTING.md) 开始。

---

## 1. 仓库边界与不可违背红线

- **分层边界**：
  - `examples/`、`products/` 仅调用公共 C API，不直接散落芯片私有寄存器/宏。
  - `components/` 放跨产品可复用机制组件；`product_components/` 放产品策略组件；`boards/` 放板级配置（`board.yaml`、`pins.h`、`defconfig`、`partitions/`）。
  - 上游 SDK（`external/bk_avdk_smp`、`external/bk_solution_ai`）保持外置，版本锁定在 `platforms/*.yaml`；不要在文档或技能中硬编码上游 commit SHA 或版本号，始终从清单或 `./tools/bk list-profiles` 动态读取。
- **Minimal 隔离红线**：`bk7259_minimal`、`bk7259_usb_4g_ecm` 等基础 Profile 严禁引入 `bk_solution_ai` 依赖。
- **合规与许可证边界**：
  - 核心框架为 **Apache-2.0**；`components/bk_carplay` 与 `examples/carplay` 为 **GPL-3.0-or-later** 独立隔离，禁止反向污染核心组件。
  - `components/bk_net_diag/prebuilt/`、`components/bk_net_mgmt/prebuilt/` 与 `prebuilt/archives/` 中的闭源预编译 `.a` 适用 `LicenseRef-Lierda-Binary-1.0`（公开头文件仍为 Apache-2.0，详见 `prebuilt/LICENSE-PREBUILT`），不得与 GPL-3.0-or-later 固件混链分发；除该例外外，严禁将上游 SDK 全量源码、未授权二进制库、模型权重、演示音视频资产或生产私钥提交入仓。
- **上游补丁边界**：对上游 SDK 的持久改动必须沉淀在 `sdk_patches/bk_avdk_smp/` 并同步清单校验，不得只改 `.build/sdk/` 后直接收尾。
- **文档同步校验**：新增或删除 `examples/<name>` 或 `components/bk_port/<backend>` 时，必须同步更新 [`docs/architecture.md`](docs/architecture.md)，并确保 `python3 tools/check_architecture_doc.py` 通过。

---

## 2. 统一 CLI 入口（优先使用）

优先通过 `./tools/bk` 执行常见任务，避免手拼长命令或把海量构建日志倾倒进上下文：

| 任务 | 命令 |
| --- | --- |
| 查看锁定平台 Profile | `./tools/bk list-profiles` |
| 拉取外置 SDK / 预编译组件 | `./tools/bk fetch --profile <name>` / `./tools/bk fetch-prebuilt` |
| 校验清单、补丁与预编译状态 | `./tools/bk doctor --profile <name> [--sdk-dir external/bk_avdk_smp]` |
| 运行 Python 工具单测 + Host CTest | `./tools/bk test [--host-only \| --tools-only] [--filter <regex>] [--json]` |
| 低噪 Docker 目标固件构建（`bk7239n_wf29` 等 `armino_standalone` 布局板卡直接用 `./dbuild.sh --board <board> --example <example>`） | `./tools/bk build --board <board> --example <example> [--clean \| --no-clean-build] [--json]` |
| Windows 直接构建（Docker Desktop，无需 WSL Ubuntu；仓库根目录 PowerShell） | `powershell -ExecutionPolicy Bypass -File tools\build.ps1 -board <board> -example <example> [-clean \| -incremental]` |
| 按需检索最近一次构建日志 | `./tools/bk build-inspect [--run latest] [--grep <pattern>] [--context 4]` |
| 生成新示例最小脚手架 | `./tools/bk init-example <name> [--with-target-app] [--dry-run]` |
| 枚举串口 / 烧录 / 有界日志 / 崩溃解码 | `./tools/bk device ports\|flash\|logs\|crash-decode [...]` |
| 无板 Host 渲染机器人表情预览 PNG | `./tools/bk preview [--emotion sheet\|happy\|...] [--out <file.png>] [--json]` |

---

## 3. 任务级技能路由

根据任务性质按需加载对应独立技能（详见 [`.agents/skills/README.md`](.agents/skills/README.md)）：

| 场景 | 技能 |
| --- | --- |
| 目标板 Docker 固件构建、增量/全量决策、定位编译/链接错误 | [`bk-low-noise-build`](.agents/skills/bk-low-noise-build/SKILL.md) |
| 新增 `examples/<name>`、适配 `boards/<name>`、新增公共组件与 Host CTest | [`bk-board-example-dev`](.agents/skills/bk-board-example-dev/SKILL.md) |
| 串口烧录（`bk_loader`）、`115200` 串口日志与 `ap_cmd` 实机验证、崩溃栈还原 | [`bk-device-verify`](.agents/skills/bk-device-verify/SKILL.md) |

---

## 4. 工程与验证基线

1. **最小改动**：只修改与当前任务直接相关的文件；不顺手重构、统一无关格式或清理无关代码。
2. **先 Host，后目标板**：修改跨端组件或示例后，先用 `./tools/bk test` 在宿主机（开启 `-Wall -Wextra -Werror` 与 ASan/UBSan）通过验证，再触发 Docker 目标固件构建。
3. **默认增量，谨慎全量**：仅修改 `components/`、`product_components/` 或 `examples/` 业务 C 代码时，优先复用增量构建；仅在首次构建、切换 `--board`/`--example`、或修改 `defconfig.fragment` / `Kconfig` / `sdk_patches/` 后执行 `--clean` 全量构建。
4. **诚实汇报验证范围**：未执行全量编译或未上板实测时，必须在交付说明中显式写明跳过的检查项与剩余风险，不得把“编译通过”表述为“实机验证通过”。
