# 示例：局域网设备发现与控制节点 (`lan_device`)

演示基于 `bk_net` 与 lwIP UDP Socket 的局域网设备发现公告帧封装及网络能力校验。

## 适用板卡与硬件要求

- **已实机验证**：`bk7259_qfn128b_evb_v1`、`bk7239n_wf29`、`bk7259_robot`（启动/公告/稳定性/AP CLI 均通过）
- **具备外设可适配**：`bk7258_ai_kit`
- **硬件要求**：开发板板载 Wi-Fi，无需额外外设。

> `bk7239n_wf29`（DK01）：使用板载 Wi-Fi + SERIAL-B（COM4）验证，无需额外外设；`./tools/bk build` 不支持 WF29，需走 `./dbuild.sh --board bk7239n_wf29 --example lan_device` 或 Windows `tools\build.ps1`。
>
> `bk7259_robot`（BK7259，COM33）：使用板载 Wi-Fi + UART0 验证，无需额外外设；构建用 `./tools/bk build --board bk7259_robot --example lan_device` 或 Windows `tools\build.ps1`，烧录用 BKFIL 4.0.2 `bk_loader.exe --reset_type 1`。

## 功能介绍

- **`bk_lan_format_announce`**：按框架规范格式化 JSON 局域网公告报文。
- **`bk_board`**：执行板级能力检查。

双端运行行为：
- **Host 端（`main.c`）**：作为 `example_lan_device` 纳入 CTest，验证局域网公告报文生成。
- **目标板端（`app/ap_main.c`）**：初始化板级环境与 `net_ipv4stack_init()`，绑定真实 lwIP UDP `19001` 端口，生成 JSON 公告载荷，并注册 `lan_announce` 串口命令（BK7259/BK7258 AP 侧通过 `ap_cmd lan_announce` 调用；WF29 CLI 直接使用 `lan_announce`）。

## Host 仿真测试

```bash
./tools/bk test --host-only --filter example_lan_device
```

## 目标板编译与烧录（以 `bk7259_qfn128b_evb_v1` 为例）

```bash
# 首次全量构建（或切换板卡/修改配置后）
./tools/bk build --board bk7259_qfn128b_evb_v1 --example lan_device --clean

# 仅修改业务代码后的快速增量编译
./tools/bk build --board bk7259_qfn128b_evb_v1 --example lan_device

# 串口烧录（Linux/Windows 请替换对应串口设备名）
./tools/bk device flash --port <PORT> --bin .build/sdk/bk_avdk_smp/build/bk7259/app/package/all-app.bin
```

### WF29A DK01（`bk7239n_wf29`）构建与烧录

```powershell
# Windows PowerShell（公仓根目录）
powershell -ExecutionPolicy Bypass -File tools\build.ps1 -board bk7239n_wf29 -example lan_device
```

Linux / macOS / WSL 使用 `./dbuild.sh --board bk7239n_wf29 --example lan_device`。产物路径：`.build\bk7239n_wf29\work\project\lan_device\build\bk7239n\lan_device\package\all-app.bin`（起始地址 `0x0`）。烧录使用 BKFIL 4.0.2 自带的 `bk_loader.exe`：

```powershell
bk_loader.exe download -p COM4 -b 1500000 --reset_type 1 -r -i <all-app.bin>
```

串口使用 SERIAL-B（115200、8N1、无流控）。

## 实机验证与交互 CLI

连接 `115200` 波特率串口并复位：
- 启动日志显示 UDP `19001` 端口绑定成功及 JSON 公告帧信息；
- 若设备已接入局域网，可在同网段 PC 上运行 `nc -ul 19001` 监听端口收包验证。
- `bk7239n_wf29` 实测启动日志：`PASS: example lan_device ({"type":"lan_announce","device_id":"bk7259-lan-node","ip":"10.0.0.21"})`；`lan_announce` 命令输出 `announce=...`；连续运行 65 秒无崩溃/复位（真实 STA 入网收包未测，示例不做配网）。
- `bk7259_robot` 实测（COM33，2026-12-28）：启动日志 `PASS: example lan_device ({"type":"lan_announce","device_id":"bk7259-lan-node","ip":"10.0.0.21"})`，无 UDP socket/bind 失败，65 秒运行无崩溃/复位，真实 STA 入网收包未测；2026-12-30 复测补充：`ap_cmd reboot` / `ap_cmd help` 可正常回显，`ap_cmd lan_announce` 返回 `announce={"type":"lan_announce","device_id":"bk7259-lan-node","ip":"10.0.0.21"}`，AP CLI 交互通过。

### 常用串口命令（AP 侧 `ap_cmd` / WF29 直接 `lan_announce`）

> `bk7239n_wf29` 的 CLI 命令名为 `lan_announce`（无需 `ap_cmd` 前缀），下表 `ap_cmd lan_announce` 对应 WF29 的 `lan_announce`。

> **注意**：`ap_cmd` 必须带子命令（例如 `ap_cmd <subcommand>`）。

| 命令 | 说明 |
| --- | --- |
| `ap_cmd lan_announce` | 手动触发一次局域网公告报文生成与发送检查（`bk7259_robot` 已实测返回 `announce=...`） |
