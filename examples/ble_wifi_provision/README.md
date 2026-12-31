# 示例：真实 BLE Wi-Fi 配网 (`ble_wifi_provision`)

将框架网络状态机（`bk_net`）与 SDK 原生 BLE 配网能力对接，实现低功耗蓝牙（BLE）Wi-Fi 配网与断电自动重连。

示例采用 **统一核心 + 配网端口** 的两层结构：`app/ap_main.c` 中的 `prov_app_task()` 是与 SDK 无关的一份核心逻辑，真正与芯片 SDK 绑定的差异被收口到两个可替换的端口后端（`bk_idk` / `AVDK`），由编译期配置 `CONFIG_BK_NETWORK_PROVISIONING` 决定编译哪一个。

## 适用板卡与后端

| 板卡 | SDK | 配网后端（`g_prov_port.name`） | 状态 |
| --- | --- | --- | --- |
| `bk7259_robot` | AVDK | `avdk-bk_network_provisioning` | 已实机验证 |
| `bk7259_qfn128b_evb_v1`、`bk7258_ai_kit` | AVDK | `avdk-bk_network_provisioning` | 具备外设可适配 |
| `bk7239n_wf29` | bk_idk | `bk_idk-ble_boarding` | 已实板验证（2026-12-30，含断 AP 退避重连） |

后端选择在 `app/CMakeLists.txt` 中完成：

- `CONFIG_BK_NETWORK_PROVISIONING=y` → 编译 `prov_port_avdk.c`，依赖 `bk_network_provisioning`（AVDK 工程由 `app/defconfig.fragment` 打开）。
- 未开启该配置 → 编译 `prov_port_boarding.c`，依赖 `bt` / `bk_bluetooth` / `easy_flash` / `lwip_intf_v2_1`（`bk7239n_wf29` 的配置见 `app/defconfig.bk7239n_wf29.fragment`）。
- AVDK 构建在生成 `sdkconfig.cmake` 之前会先展开一次组件依赖，此时 `CONFIG_*` 尚不可见；`app/CMakeLists.txt` 在该阶段按 SDK 布局回退识别（AVDK 存在 `ap/components/bk_network_provisioning`，bk_idk 不存在），保证干净构建也能选中正确后端。两个后端源文件顶部的 `#error` 守卫用于拦截配置与后端不一致的情况。

两个后端都导出同一个符号 `g_prov_port`，同一份构建里只允许且必须存在一个定义，漏编或重复编译都会在链接期直接报错。

## 目录结构

| 文件 | 职责 |
| --- | --- |
| `app/ap_main.c` | `main()`：入口，`bk_init()` + 创建 `prov_app_task` 线程，不含任何配置分支；`prov_app_task()`：与 SDK 无关的核心（板级能力检查、`bk_storage`、`bk_event_loop`、`bk_net` 创建与事件桥接、消息队列、单线程状态变更、统一 CLI） |
| `app/prov_port.h` | 端口契约：归一化事件 `prov_event_t`、操作表 `prov_port_t` 以及 `extern const prov_port_t g_prov_port` |
| `app/prov_port_boarding.c` | bk_idk 后端：`ble_boarding` 广播与 GATT、通知帧拼装、`bk_wifi_sta` 连接与断线归类、EasyFlash 凭据读写 |
| `app/prov_port_avdk.c` | AVDK 后端：包装 `bk_network_provisioning` 的状态回调、从 `netif` 读取真实 IPv4、监听 Wi-Fi 断连原因（配网会话内认证类原因归类为 `PROV_DOWN_AUTH` 并打断 SDK 重试）、向手机补发失败帧 / 重连成功帧、擦除自动重连信息 |
| `main.c` | Host 端：作为 `example_ble_wifi_provision` 纳入 CTest，验证 `bk_net` 配网状态机与 `bk_kv_storage` 持久化 |

### 端口契约

端口只向核心上报四类归一化事件，核心只在任务线程里消费它们；所有后端回调（BLE 回调、Wi-Fi 事件、netif 事件、SDK 状态回调）都**只入队**，不直接操作 `bk_net`。

| 事件 / 操作 | 含义 |
| --- | --- |
| `PROV_EVT_SESSION_STARTED` | 配网会话已开始（BLE 广播已开启），核心切换到配网状态 |
| `PROV_EVT_CREDENTIAL` | 有一份可用凭据（手机下发或从 Flash 恢复），核心驱动 `bk_net` 并调用 `port.apply_credential()` |
| `PROV_EVT_LINK_UP` | 已获取 IPv4 地址（字符串），核心解析后通知 `bk_net` DHPC 绑定并调用 `port.report(true, ip)` |
| `PROV_EVT_LINK_DOWN` | 链接断开，`reason` 区分 `PROV_DOWN_AUTH`（认证失败，终态）与 `PROV_DOWN_LOST`（可退避重试） |
| `init / resume / start` | 后端初始化、上电恢复（有凭据重连、无凭据进配网）、手动重新进入配网 |
| `apply_credential` | 后端发起实际 Wi-Fi 连接（AVDK 由 SDK 自己发起，此回调为 `NULL`） |
| `report` | 后端把结果回传给手机（bk_idk 与 AVDK 均实现；AVDK 仅在 SDK 自身不回包的路径上补发） |
| `on_auth_failure` | 认证失败终态时调用（核心在 `report(false)` 之后调用）；AVDK 用它停止 SDK 内部对错误密码的无限重试，bk_idk 为 `NULL` |
| `erase / describe` | 清除持久化凭据 / 输出后端诊断信息 |

## 功能介绍

- **未配网时**：自动开启 BLE 配网广播，等待手机端下发 Wi-Fi SSID/密码并连接路由器。
- **已配网时**：开机自动读取已保存凭证重连，并把配网状态同步给 `bk_net` 与 `bk_core_event`。

两个后端的行为差异：

| 项目 | AVDK 后端（`bk_network_provisioning`） | bk_idk 后端（`ble_boarding`） |
| --- | --- | --- |
| 广播与会话 | SDK 组件托管；`RUNNING` 上报 `SESSION_STARTED`。手机断开 BLE 后由 SDK 补丁 `0014-ble-boarding-rearm-adv-on-disconnect.patch` 自动重开广播（`ble_boarding.c` 缓存最近一次广播数据，断开事件后延时重建广播） | 本示例调用 `ble_boarding_adv_start()` 启动广播，名字取 BLE 地址前 3 字节为 `bk_XXXXXX`（取不到时回退 Wi-Fi MAC） |
| 凭据下发 | SDK 直接处理，不出 `CREDENTIAL` 事件；端口在消息回调中感知 `BOARDING_OP_STATION_START`（手机下发凭据）以标记/重置配网会话 | `BOARDING_OP_STATION_START` 回调校验长度后上报 `CREDENTIAL` |
| Wi-Fi 连接 | SDK 发起 | `bk_wifi_sta_set_config()` + `bk_wifi_sta_start()`；`security=WIFI_SECURITY_AUTO`，`auto_reconnect_count=5`，之后的长退避交给 `bk_net` |
| 结果回传 | SDK demo 在 `SUCCEED` 时回成功帧；端口在两条 SDK 未回包的路径上补齐同格式 5 字节头帧：认证失败时 `report(false)` 发送失败帧 `[01 00 01 00 00]`；手机下发凭据后以 `RECONNECT_SUCCEED` 成功时 `report(true, ip)` 发送成功帧（`status=0`，payload 为 IPv4 字符串）。开机自连不向手机发帧 | 核心 `LINK_UP` / 认证失败时由 `report()` 发送 5 字节头帧 `[op_lo, op_hi, status, len_lo, len_hi, payload]`：`status=0` 成功且 `payload` 为 IPv4 字符串，`status=1` 失败无 payload |
| IP 获取 | `SUCCEED` / `RECONNECT_SUCCEED` 时用 `bk_netif_get_ip4_config()` 读真实地址 | `EVENT_NETIF_GOT_IP4` 的 `ip` 字段 |
| 断线归类 | 端口提前注册 `EVENT_MOD_WIFI` 监听（早于 SDK 自身处理器）：配网会话期间（含设备在线时手机直接下发新凭据）`reason` 为 `258/15/14/23` 时归为 `PROV_DOWN_AUTH` 并去重抑制随后 SDK 的 `FAILED` / `RECONNECT_FAILED`；`on_auth_failure` 调用 `bk_wifi_sta_stop()` 打断 SDK 对错误密码的无限重试。其余 `FAILED` / `RECONNECT_FAILED` 以及开机自连阶段的 `reason=15` 仍为 `PROV_DOWN_LOST` | 原因码白名单（`WRONG_PASSWORD 258`、`SECURITY_LEVEL_NOT_MATCH 261`、`4WAY_HANDSHAKE_TIMEOUT 15`、`MICHAEL_MIC_FAILURE 14`、`IEEE_802_1X_AUTH_FAILED 23`）→ `PROV_DOWN_AUTH`，其余 → `PROV_DOWN_LOST`。SDK 在重试用尽后以 `local_generated=1` 上报最终 `WRONG_PASSWORD 258`，AP 掉电则以 `local_generated=1` 上报 `reason=1`，因此**认证类判断优先**，且非认证的 `local_generated` 不再被丢弃（只有擦除/重配时的 `bk_wifi_sta_stop()`（`s_stopping`）和 `DISCONNECT_BY_APP 259` 视为本端主动断开并忽略）。非认证掉线由核心按 `bk_net_get_next_backoff_ms()` 做 1s→30s 退避重连 |
| 持久化 | SDK 内部保存（`d_network_id` 等），`erase` 调 `erase_network_auto_reconnect_info()`；SDK 补丁 `0015-save-credentials-on-reconnect-success.patch` 使 `RECONNECT_SUCCEED`（认证失败后重配、在线重配成功）同样落盘 | 首次拿到 IP 且凭据为新下发时写入 EasyFlash（key `wifi_prov_cred`），重启从 EF 恢复后直接重连、不再广播；`erase` 用 `ef_del_env()` 真删除 |
| TCP/IP 上电重连失败 | 若 `LINK_UP` 的 IP 为空或非法，核心按一次链路失败处理（不伪造地址） | 同左 |

两种后端的 GATT 服务一致（`FA00` 服务，`EA01` 通知、`EA02` 操作、`EA05` SSID、`EA06` 密码），手机端操作步骤相同。

双端运行行为：
- **Host 端（`main.c`）**：作为 `example_ble_wifi_provision` 纳入 CTest，验证 `bk_net` 配网状态机与 `bk_kv_storage` 持久化。
- **目标板端（`app/ap_main.c` → `prov_app_task`）**：初始化框架设施与配网端口，桥接 `bk_net` 状态机，并注册串口交互命令。

## Host 仿真测试

```bash
./tools/bk test --host-only --filter example_ble_wifi_provision
```

## 目标板编译与烧录

```bash
# AVDK 板卡（以 bk7259_robot 为例）：首次全量构建（或切换板卡/修改配置后）
./tools/bk build --board bk7259_robot --example ble_wifi_provision --clean

# 仅修改业务代码后的快速增量编译
./tools/bk build --board bk7259_robot --example ble_wifi_provision

# bk7239n_wf29（bk_idk，Windows 使用 tools\build.ps1；Linux/macOS 使用 ./dbuild.sh）
powershell -ExecutionPolicy Bypass -File tools\build.ps1 -board bk7239n_wf29 -example ble_wifi_provision

# 串口烧录（Linux/Windows 请替换对应串口设备名）
./tools/bk device flash --port <PORT> --bin .build/sdk/bk_avdk_smp/build/bk7259/app/package/all-app.bin
```

`bk7239n_wf29` 固件产物位于 `.build\bk7239n_wf29\work\project\ble_wifi_provision\build\bk7239n\ble_wifi_provision\package\all-app.bin`，构建日志中的分区表为 `boards/bk7239n_wf29/partitions/auto_partitions.csv`（EasyFlash 64K @ `0x3ee000`）。

## 实机验证与交互 CLI

### 使用 `nRF Connect` 实机配网步骤（无专用 App 时）

1. 手机打开 `nRF Connect` / `LightBlue`，扫描并连接蓝牙设备（`bk_XXXXXX`），展开主服务 **`FA00`**；
2. 开启 **`EA01`** 的 Notify 通知（用于接收设备配网状态回传）；
3. 向 **`EA05`** 写入 **SSID**（格式选 Text / UTF-8）；
4. 向 **`EA06`** 写入 **密码**（格式选 Text / UTF-8，长度需为 `8~63` 位）；
5. 向 **`EA02`** 写入 Hex 指令 **`0100`**（小端 `0x0001`，触发连接路由器；写入 **`1800`** 可触发 Wi-Fi 扫描）。

成功连网并获取 IP 后，串口（`115200` 波特率）预期输出：

```text
ap0:ex_ble_prov:I(...):PASS: example ble_wifi_provision (port=avdk-bk_network_provisioning, bk_net FSM ready)
ap0:ex_ble_prov:I(...):bk_network_provisioning status=2
ap0:ex_ble_prov:I(...):PASS: example ble_wifi_provision got ip=192.168.88.254
ap0:ex_ble_prov:I(...):bk_net event id=3 state=4
```

`bk_idk` 后端（`bk7239n_wf29`）对应输出形态：

```text
ap0:ex_ble_prov:I(...):PASS: example ble_wifi_provision (port=bk_idk-ble_boarding, bk_net FSM ready)
ap0:ex_ble_prov:I(...):ble_boarding adv started name=bk_XXXXXX
ap0:ex_ble_prov:I(...):ble_boarding op=0x0001
ap0:ex_ble_prov:I(...):Wi-Fi STA got ip=192.168.88.254
ap0:ex_ble_prov:I(...):PASS: example ble_wifi_provision got ip=192.168.88.254
ap0:ex_ble_prov:I(...):bk_net event id=3 state=4
```

### 常用串口命令

| 命令 | 来源 | 说明 |
| --- | --- | --- |
| `prov_status` | 核心（两个后端通用） | 查看 `bk_net` 状态、当前活跃 SSID、端口名及端口诊断（`bk_idk`：`saved_cred/link_state/adv/ip/got_ip/save_try/ef_err/ef_got`） |
| `prov_start` | 核心（两个后端通用） | 手动进入配网模式（AVDK 调 `bk_network_provisioning_start(BLE)`；bk_idk 仅在未广播时启动广播并上报 `SESSION_STARTED`） |
| `prov_erase` | 核心（两个后端通用） | 清除已保存凭据（`bk_net_factory_reset` + 后端擦除 + 立即重新进入配网） |
| `ap_cmd np ble` | AVDK SDK demo 组件（`CONFIG_BK_NETWORK_PROVISIONING_BLE_EXAMPLE`） | 手动触发 BLE 配网模式 |
| `ap_cmd np_erase` | AVDK SDK demo 组件（同上） | 清除 SDK 侧已保存的配网信息 |

> AVDK 后端的示例 CLI 注册在应用核，AVDK 串口控制台在另一核，因此需加 `ap_cmd` 前缀调用（如 `ap_cmd prov_status`、`ap_cmd prov_erase`）；`bk_idk` 后端直接输入 `prov_status` 即可。
>
> **注意**：`ap_cmd` 必须带子命令（例如 `ap_cmd <subcommand>`）。

## 实板回归清单（bk7239n_wf29，2026-12-30 全部通过）

| 项目 | 预期 | 结果 |
| --- | --- | --- |
| 空 EasyFlash | 上电广播 `bk_XXXXXX`，`prov_status` 显示 `adv=1 saved_cred=0` | ✅ `ble_boarding adv started name=bk_98F003`，`state=2` |
| 正确密码 | `got ip` + `bk_net event id=3 state=4`，手机 `EA01` 收到 `[01 00 00 <len> 00 <ip 字符串>]`，凭据落盘 | ✅ `got ip=192.168.88.242`，`EasyFlash saved credential ssid=wifitest bytes=98`，`saved_cred=1` |
| 非法密码长度 | 本地校验拒绝，手机收到 `status=1` 失败帧，不发起连接 | ✅ `invalid password length=7`（7 位被拒） |
| 错误密码 | 认证失败只上报一次 `PROV_DOWN_AUTH`，`bk_net` 进入认证失败终态（state=7），手机收到 `status=1` | ✅ `reason=258 local=1` → `auth failure reason=258, reporting to core` → `state=7`；不擦除直接重配正确密码可恢复 `state=4` |
| 断电重启 | 从 EF 恢复凭据直接重连，不再广播 | ✅ `loaded saved credential ssid=... auto-reconnecting` → `got ip` → `state=4` |
| `prov_erase` | 删除凭据后重新广播 | ✅ `ef_got=0 saved_cred=0`，`adv started`，`state=2` |
| 断 AP | 掉线进入 `bk_net` 退避重试（1s..30s），AP 恢复后自动重连 | ✅ `reason=1 local=1` → `state=6`，重试间隔 `1073ms → 2146ms → 4219ms`，热点恢复后 `got ip=192.168.223.37` → `state=4` |
| 手机未连接 | 结果通知失败（`BLE result notify failed`）不崩溃 | ✅ 重启自动重连时复现，仅打印错误日志 |

## 实板回归清单（bk7259_robot，AVDK 后端，2026-12-30 全部通过）

| 项目 | 预期 | 结果 |
| --- | --- | --- |
| 正确密码配网 | `status=2`、`got ip`、`bk_net event id=3 state=4`，手机 `EA01` 收到成功帧 | ✅ `got ip=192.168.88.246`，手机收到 `[01 00 00 0e 00 <ip>]` |
| `ap_cmd prov_erase` | 清空凭据，回到 `status=1`（`state=2`）并重新广播 | ✅ `credential erased, provisioning restarted` → `wifi_boarding_adv_start` |
| 错误密码 | 认证失败只上报一次 `PROV_DOWN_AUTH`（`state=7`），手机收到失败帧，SDK 不再无限重试 | ✅ `reason(258)` → `auth failure reason=258` → `state=7` → `failure frame sent to peer` → `STA retry stopped`；手机收到 `[01 00 01 00 00]`，随后无新重试 |
| 手机断开 BLE | 自动重开广播，可重新被扫描连接 | ✅ `BLE disconnected, restart adv` → `delete adv success`（SDK 补丁 0014） |
| 认证失败后不擦除重配正确密码 | 直接恢复在线，手机收到成功帧 | ✅ `status=5` → `got ip=192.168.88.246` → `success frame sent to peer` → `state=4`，手机收到 `[01 00 00 0e 00 <ip>]` |
| 设备在线时再写错误密码 | 同样归类为 `PROV_DOWN_AUTH`、发失败帧、停重试，最终状态保持 `state=7`（不被 `RECONNECT_FAILED` 覆盖） | ✅ `auth failure reason=258` → 仅一次 `state=7` → `failure frame sent to peer`；随后写正确密码直接恢复 `state=4` |
| 断电重启自动重连 | 从 SDK 保存的凭据自动重连（含认证失败后重配的新凭据） | ✅ 上电约 0.34 s 内 `status=4 → conn → got ip → status=5 → state=4`（SDK 补丁 0015） |
