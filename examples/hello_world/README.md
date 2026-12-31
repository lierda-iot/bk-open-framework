# Hello World 最小示例

## 功能

最小启动与串口日志示例，验证目标板启动流程、`user_app_main` 用户入口和串口输出。

## 支持板卡与硬件要求

- **已实机验证**：`bk7239n_wf29`、`bk7259_robot`
- **具备外设可适配**：`bk7259_qfn128b_evb_v1`、`bk7258_ai_kit`（仅需下载/日志串口，无额外外设；具体构建与烧录方式见对应板卡说明）
- **硬件要求**：开发板 + 可用的下载/日志串口

## 接线与配置

通过板载 USB/串口为开发板供电并查看日志；基本配置由对应板卡的 `defconfig` 和[例程配置片段](app/defconfig.fragment)组合，板卡资源与烧录说明见对应板卡文档。

以 `bk7239n_wf29`（L-WF29A2A0-DK01）为例：通过 Type-C 供电，使用板载 CH342 SERIAL-B（UART0）下载与查看运行日志，详见[板卡说明](../../boards/bk7239n_wf29/README_CN.md)。

## 编译

在 BK Open Framework 根目录执行，将 `<board>` 替换为目标板卡标识（如 `bk7259_qfn128b_evb_v1`、`bk7239n_wf29`）：

~~~bash
./dbuild.sh --board <board> --example hello_world
~~~

首次使用某块板卡前，按对应板卡说明拉取并校验 SDK（例如 `bk7239n_wf29`）：

~~~bash
./tools/bk fetch --profile bk7239n_wf29
./tools/bk doctor --profile bk7239n_wf29 --sdk-dir external/bk_idk
./dbuild.sh --board bk7239n_wf29 --example hello_world
~~~

已配置 ARM GCC 和 SDK Python 依赖的 Linux 环境，可在 `bk7239n_wf29` 编译命令前加 `BK_WF29_NATIVE=1` 使用已验证的原生构建分支。Docker 编译使用本地编译镜像 `bk-open-framework/armino-idk-deps:1.5`（基于官方 `bekencorp/armino-idk:1.5` 补充 `xxd` 与 `pandas`，首次使用自动构建），环境准备见[仓库 README](../../README.md) 的“从源码编译固件”章节。构建成功后，按输出路径取得本次 `all-app.bin`，并核对脚本打印的 SHA-256。

## 烧录与运行

从构建输出找到本次 `all-app.bin`，按对应板卡的烧录说明烧录，并按板卡要求保留 RF 校准和 MAC 数据。

以 `bk7239n_wf29` 为例：用 Windows BKFIL 经板载 CH342 的 SERIAL-B 正常下载，保留 RF 校准和 MAC 数据。

## 自测

下载完成后释放烧录工具占用的端口，用串口工具打开板载日志串口，设为 115200、8N1、无流控。若错过启动日志，保持监听并按开发板 RST。确认串口出现以下关键行：

~~~text
Hello World from BK Open Framework!
SDK: Beken Armino
System is running...
You can add your application code in user_app_main().
~~~

实际输出还包含分隔线和空行（`bk7239n_wf29` 上可能带 `[SYNC]:cpu0:E(...)` 前缀；`bk7259_robot` 上带 `ap1:hello_wo:I(...)` 前缀）。欢迎信息每次启动打印一次。确认板卡没有反复重启、panic 或断言。本例只输出启动日志。

## 修改示例

业务入口在 [app/app_main.c](app/app_main.c)。`main()` 先调用 `bk_init()`，再直接调用 `user_app_main()`，兼容单核 `bk_idk` 与 BK7259/BK7258 SMP AP（AP 核不启动 `user_app_entry` 线程）；输出使用 `BK_LOGI`，确保 SMP 日志级别下可见。修改业务后重新编译并检查启动日志。

## 验证范围与限制

- 2026-12-24：在 `bk7239n_wf29`（DK01）上，原版官方 SDK 构建的固件已通过 BKFIL 正常下载，复位后串口日志正常输出启动信息。
- 2026-12-28：在 `bk7259_robot`（BK7259，COM33）上构建并烧录通过，启动日志正常输出 `Hello World from BK Open Framework!` / `SDK: Beken Armino` / `System is running...`，无重启、panic 或断言。为兼容 SMP AP 入口与日志级别，本次调整了 `main()` 入口调用与 `BK_LOGI` 输出；`bk7239n_wf29` 基线验证在调整前完成，建议后续复测；`bk7259_qfn128b_evb_v1`、`bk7258_ai_kit` 尚未实机验证。

## 许可

本例 `app/app_main.c` 保留原版权与 Apache-2.0 声明。见框架的 [LICENSE](../../LICENSE) 和 [NOTICE](../../NOTICE)。
