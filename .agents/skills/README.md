# BK Open Framework Repository Skills

本目录存放随仓库版本控制的开放格式 Agent Skills（兼容 Codex、Claude Code、Antigravity、Cursor 等客户端）。
仓库级规则与任务路由见根目录 [`AGENTS.md`](../../AGENTS.md)；开发者文档从 [`README.md`](../../README.md) 开始。

## 维护约定

- 每个技能保持**完全独立**：不在技能正文中互相引用或加载其他技能，直接引用仓库的 CLI、脚本、清单与文档。
- 不在技能中硬编码上游 SDK commit SHA、工具链版本号或补丁数量，统一通过 `platforms/*.yaml`、`prebuilt/manifest.yaml` 与 `./tools/bk` 动态读取。
- 技能只包含面向所有开源贡献者的公共工程流程，不包含私有本地路径、凭据或内部发布专用步骤。

## 技能索引

| Skill | 适用范围 |
| --- | --- |
| [`bk-low-noise-build`](bk-low-noise-build/SKILL.md) | 通过 `./tools/bk build` 执行低噪目标固件编译，合理选择增量/全量，并通过 `build-inspect` 渐进定位编译、链接与 Kconfig 错误；`armino_standalone` 布局板卡（如 `bk7239n_wf29`）直接使用 `./dbuild.sh`（固定工作区自动增量，支持 `--clean` / `--no-clean-build`）。 |
| [`bk-board-example-dev`](bk-board-example-dev/SKILL.md) | 新增或修改 `examples/`、`boards/` 与公共组件，保持双端构建、`posix_sim` Host CTest、`docs/architecture.md` 同步与许可证隔离。 |
| [`bk-device-verify`](bk-device-verify/SKILL.md) | 通过 `bk_loader` 烧录、连接 `115200` 串口观察启动日志、执行 `ap_cmd` 交互验证以及使用 `addr2line` 还原崩溃栈。 |
