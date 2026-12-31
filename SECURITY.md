# Security Policy

## Supported Versions

| 版本 | 安全修复支持状态 |
| --- | :---: |
| `main`（当前主分支） | ✅ 积极维护 |
| `v0.3.x` | ✅ 安全修复支持 |
| `< v0.3.0` | ❌ 不再维护，请升级至最新版本 |

## Supported Scope

`bk-open-framework` 维护以下核心组件与工具的安全修复：

- 核心运行底座与网络协议组件（`bk_port`、`bk_core_event`、`bk_kv_storage`、`bk_net`、`bk_net_diag`、`bk_net_mgmt`、`bk_modem_ecm`、`bk_modem_uart`、`bk_http_vfs`、`bk_video_push`、`bk_xiaozhi`、`bk_esp_compat`）
- 宿主机 CLI 与构建/补丁校验工具（`tools/`、`sdk_patches/`、`prebuilt/manifest.yaml`）

外置上游 SDK（`bekencorp/bk_avdk_smp`、`bk_idk`、`bekencorp/bk_solution_ai`）及第三方协议栈（lwIP、mbedTLS、CherryUSB）本身的安全漏洞请同步关注上游安全公告。

## Reporting a Vulnerability

如果您发现了安全漏洞（例如内存破坏、远程拒绝服务、命令/协议注入、凭证泄漏、TLS 校验绕过或构建供应链篡改），**请勿直接提交公开 Issue**。

请通过以下渠道私密报告：

1. **私密安全报告（推荐）**：请通过仓库托管平台的私密安全报告入口（如 GitLab Confidential Issue 或 GitHub Security Advisories），或直接联系仓库维护者私下提交，勿公开披露未修复漏洞细节。
2. 报告内容建议包含：
   - 受影响的组件、示例、板卡及 commit SHA；
   - 最小复现步骤（优先提供可在 Host CTest 或本地回环复现的用例）；
   - 影响范围评估（如是否需要局域网接入、UART/USB 物理接入或远程触发）。

## Response Expectations

- 维护者通常在 **5 个工作日** 内确认收到报告并评估严重级别；
- 修复完成后将同步补充 Host 回归测试，并在发布说明与 `CHANGELOG.md` 中致谢报告者（除非报告者要求匿名）。

## Embedded Deployment Security Notes

- **OTA 与存储基线**：`bk_ota` 与默认 `bk_kv_storage`（8 KB RAM 映像 + XOR 掩码）当前仅作为 Host 仿真 / Bring-up 基线，量产固件必须启用硬件信任根（BL2 安全启动、EC-P256 验签）与基于设备唯一密钥的加密存储后端。
- **TLS 校验**：所有 `wss://` / `https://` 连接（含 `bk_xiaozhi` 与 `bk_http_tiny`）默认采用 fail-closed 策略，要求提供受信任 CA 证书并启用证书链与 SNI 校验；禁止在量产固件中开启 `CONFIG_BK_OF_HTTP_VFS_ALLOW_INSECURE_TLS` 或跳过证书验证。
