# Contributing to BK Open Framework

感谢对 BK Open Framework 的贡献！请在提交 PR 前阅读以下基本规范。

## 1. 本地验证要求

所有 PR 至少需要通过 Host 侧基础检查（与 `.github/workflows/build.yml` 保持一致）：

```bash
# 1. 一键运行 Python 工具单测 + Host CTest（默认开启 -Wall -Wextra -Werror 及 ASan/UBSan）
./tools/bk test

# 2. 平台 Manifest、架构文档同步与 SDK 补丁校验
./tools/bk list-profiles
./tools/bk doctor --profile bk7259_minimal
./tools/bk doctor --profile bk7259_robot
./tools/bk doctor --profile bk7259_usb_4g_ecm
./tools/bk doctor --profile bk7258_ai_kit
./tools/bk doctor --profile bk7239n_wf29
./tools/bk esp-fetch --verify-only
python3 tools/check_architecture_doc.py
python3 tools/sdk_patch/apply_sdk_patches.py --manifest sdk_patches/bk_avdk_smp/manifest.yaml --validate-only
```

如涉及目标固件或板级修改，请同步使用 `./tools/bk build`（或 `./dbuild.sh`）验证对应 `Board × Example` 或 Profile 构建，并在 PR 描述中注明已验证的硬件/容器环境；`bk7239n_wf29` 等独立布局板卡请使用 `./dbuild.sh --board bk7239n_wf29 --example <example>`。

## 2. 架构与合规红线

1. **禁止将上游 SDK 全量代码、专有 `.a`/`.so` 库、模型权重、演示音视频资产或生产私钥提交到本仓库**（注：`components/bk_net_diag/prebuilt/` 与 `components/bk_net_mgmt/prebuilt/` 为项目随仓提供的闭源预编译组件，公开头文件为 Apache-2.0，`.a` 采用 `LicenseRef-Lierda-Binary-1.0` 专有二进制许可，全文见 [`prebuilt/LICENSE-PREBUILT`](prebuilt/LICENSE-PREBUILT)，实现源码不在本仓库维护范围内，且不得与 GPL-3.0-or-later 固件混链分发；`components/bk_carplay` 遵循 GPL-3.0-or-later 以完整源码隔离发布，边界详见 `components/bk_carplay/NOTICE`；除上述例外外严禁新增任何预编译库、密钥或证书私钥）。
2. **禁止在 `bk7259_minimal` 等基础 Profile 中引入 `bk_solution_ai` 依赖**。
3. **新增公共组件**需同时提供：
   - 清晰的公共头文件契约与 `posix_sim` Host 单元测试；
   - Kconfig 开关（关闭时不引入多余符号）；
   - 如需接入目标 SDK 工作区，确保同步更新构建注册与补丁清单。
4. **外部生态组件（如 Espressif 组件）**如依赖 `bk_esp_compat`，请遵循 [docs/espressif-component-porting-guide.md](docs/espressif-component-porting-guide.md) 中的兼容边界说明，不要虚标未验证的 API 语义。

## 3. 提交与 PR 规范

- Commit 信息建议遵循 Conventional Commits（如 `feat(board): ...`、`fix(modem-ecm): ...`、`docs(readme): ...`）。
- 保持 PR 范围聚焦，避免无关格式化或顺带重构。
- 若涉及硬件问题反馈或修复，请附上板卡型号、Profile、上游 SDK commit 及关键串口日志。
