# 示例：USB 复合听写键麦 (`key_mate`)

基于 CherryUSB v1.6.1 在 BK7259 上实现的 **USB 复合设备（UAC 1.0 16 kHz 单声道实时 DMIC 麦克风 + HID Boot 键盘）**，参考 `openbrt/voxstick` 交互思路并采用精简配置路线（串口 CLI + EasyFlash 持久化，无 WebUSB/Vendor 接口）。

- **已验证板卡**：`bk7259_robot`（USB 复合键麦 + 触控 UI + 蓝牙键盘桥接）、`bk7259_qfn128b_evb_v1`（双 SPI + DMA USB Low-Speed 键盘被动抓包 Sniffer 模式）
- **USB 标识（`bk7259_robot`）**：`VID = 0x25A7`（Beken），`PID = 0x0120`，产品名 `BK-KeyMate`
- **已验证能力**：USB 复合枚举（UAC 1.0 16 kHz DMIC + Async 15/16/17 采样稳频 + HID Boot 键盘）、物理 ADC 按键手势 + EasyFlash 持久化、LVGL v9 `385×320` 中文触控界面、板载蓝牙键盘扫描配对桥接（BT HID Host），以及 EVB 双 SPI 13.333 MHz 过采样 USB LS 键盘抓包解码

## 触控屏与物理按键交互（`bk7259_robot`）

采用适配 `bk7259_robot` 大圆角屏的**全中文苹方 4bpp 抗锯齿触控界面**（纯黑底色、圆角安全区排版），上电 2 秒自动进入 USB 键麦模式（即插即用）：
- **主屏**：顶部连接状态胶囊 + 正中大号声波主按钮（点击触发热键，默认 `Cmd+Space` 方便一秒验证 Mac 聚焦搜索，内置 5 柱动态收音声波）+ 底部对称 `静音` / `发送 ↵` 按钮；
- **设置与引导页**（点右上角 `设置 ›`）：一键切换并持久化 7 组跨平台快捷键预设（`Win+H` / `Ctrl+F12` / `Ctrl+Shift+A` / `Alt+Space` / `Ctrl+Alt+Space` / `Cmd+Space` / `F19`）、内置 Mac/Windows 听写引导、开机直连开关及「切回串口模式」按钮；
- 物理按键保持同步兜底：

| 按键 | 手势 | 功能 |
| --- | --- | --- |
| **S4**（V2 板亦支持 **S2**） | 短按 | 发送主快捷键（默认 `Cmd + Space`，可在屏幕「设置」或 `km_set_tap` 切换并持久化） |
| **S4**（V2 板亦支持 **S2**） | 长按（≥ 600 ms） | 发送确认快捷键（默认 `Enter`，可用 `km_set_hold` 自定义或设为 `none`） |
| **S5**（V2 板亦支持 **S3**） | 短按 | 切换本地麦克风静音（静音期间保持发零包，不断流） |
| **S5**（V2 板亦支持 **S3**） | 长按（≥ 600 ms） | 在 **USB KeyMate 模式** 与 **CH340 串口模式** 之间一键切换 |

## 编译与烧录

### 1. Host 单元测试
```bash
./tools/bk test --host-only --filter example_key_mate
```

### 2. 目标板构建（`bk7259_robot` / `bk7259_qfn128b_evb_v1`）
```bash
# bk7259_robot：USB 复合听写键麦 + 触控 UI + 蓝牙键盘桥接
./tools/bk build --board bk7259_robot --example key_mate

# bk7259_qfn128b_evb_v1：双 SPI USB Low-Speed 键盘被动抓包（D+/D-=GPIO33/34，SCK0/1=GPIO35/36 短接）
./tools/bk build --board bk7259_qfn128b_evb_v1 --example key_mate

# 或使用底层 dbuild.sh（首次全量 / 日常增量）
./dbuild.sh --board bk7259_robot --example key_mate --config-mode on --no-probe
./dbuild.sh --board bk7259_robot --example key_mate --config-mode on --no-probe --no-clean-build
```

### 3. 常用串口命令（115200 波特率）

> **注意**：`ap_cmd` 必须带子命令（例如 `ap_cmd <subcommand>`）。

```text
ap_cmd km_stat                  # 查看 USB/DMIC/按键状态与统计计数
ap_cmd km_set_tap ctrl+f12      # 修改并保存 S2 短按快捷键（支持 f19 / cmd+shift+space 等）
ap_cmd km_set_hold enter        # 修改并保存 S2 长按快捷键（支持 none 禁用）
ap_cmd km_autousb on            # 开启上电 2 秒后自动切入 USB KeyMate 即插即用模式（长按 S3 随时切回串口）
ap_cmd km_reset_cfg             # 恢复默认配置并保存
ap_cmd km_usb on                # 立即进入 USB 复合模式（长按 S3 或硬复位返回串口）
ap_cmd km_usb timed 30          # 进入 USB 复合模式 30 秒后自动切回串口并打印统计
ap_cmd km_src <mic|tone>        # 切换真实 DMIC 或 800 Hz 测试音
ap_cmd km_mute <on|off>         # 本地静音开关
```
