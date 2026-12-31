# 示例：SPI 外接 CH390D 以太网 (`ch390_eth`)

通过 SPI 外接 CH390D 10/100M 以太网控制器，接入 lwIP netif 并自动启动 DHCP 获取 IP。应用只调用 `components/bk_ch390` 的公共 C API；当前硬件后端支持 BK7239N SPI0，其他板卡待适配。

## 适用板卡与硬件要求

- **目标板卡**：`bk7239n_wf29`（WF29A DK01，BK7239N，独立 `bk_idk` 布局）
- **硬件要求**：CH390D SPI 以太网模块（3.3 V 供电）+ 网线 + 路由器（DHCP 服务器）
- **验证状态**：`bk7239n_wf29` 实机验证通过（链路、DHCP、ping、双向 iperf、重启与热插拔恢复）；详见文末“吞吐参考与验证状态”

## bk7239n_wf29 运行说明

### 硬件接线

| WF29A GPIO | CH390D 引脚 | 说明 |
| --- | --- | --- |
| GPIO14 | SPI0_SCK | SPI 时钟 |
| GPIO15 | SPI0_CS | 片选（驱动内部改为 GPIO 手动控制，保证整笔事务 CS 持续拉低） |
| GPIO16 | SPI0_MOSI | SPI 数据输出 |
| GPIO17 | SPI0_MISO | SPI 数据输入 |
| GPIO21 | INT | 中断，上升沿触发（内部下拉） |
| GPIO22 | RST | 复位，低电平有效 |
| 3.3 V / GND | VCC / GND | 3.3 V 供电并与开发板共地 |

注意事项：

- CH390D 的 VCC 必须接 3.3 V，并与开发板共地。
- SPI 走线尽量短，40 MHz 时钟下建议 < 5 cm。
- RST 上电时需保持低电平至少 50 ms 再释放（驱动内部已按此实现）。
- **引脚复用冲突**：GPIO15 同时是 DK01 板载 LED1（`BOARD_LED1_GPIO`），GPIO17 同时是板卡 UART3 TX（`BOARD_UART3_TX_GPIO`，SDK 默认未开启 UART3）。外接 CH390D 时不要同时驱动 LED1 或开启 UART3。
- GPIO14～17 由 SDK 复用为 SPI0，驱动通过 `gpio_dev_unmap` 接管 GPIO15 作为手动片选；`pins.h` 中已补充 `BOARD_CH390_*` 宏。

## 配置

示例配置片段 [app/defconfig.fragment](app/defconfig.fragment) 显式打开所需功能：

```text
CONFIG_BK_OF_PORT_ENABLE=y
CONFIG_BK_OF_CH390_ENABLE=y
CONFIG_SPI=y
CONFIG_LWIP=y
CONFIG_DHCP=y
CONFIG_CLI=y
```

Kconfig 选项见 [`components/bk_ch390/Kconfig`](../../components/bk_ch390/Kconfig)：

| 配置项 | 说明 | 默认值 |
| --- | --- | --- |
| `BK_OF_CH390_ENABLE` | 使能 CH390D 驱动；依赖 `SOC_BK7239N`、`BK_OF_PORT_ENABLE`、`LWIP`、`DHCP`、`SPI` | `n` |

> SDK 中 `LWIP` 依赖 `WIFI_ENABLE || ETH || PSA_MBEDTLS`，`DHCP` 当前依赖 `WIFI_ENABLE`；`bk7239n_wf29` 默认开启 Wi-Fi，满足条件。若后续关闭 Wi-Fi，需要在 SDK 层补充独立的 `ETH` 支持。

接线与时钟的唯一来源为 `boards/bk7239n_wf29/pins.h` 的 `BOARD_CH390_*` 宏，应用组装 `bk_ch390_config_t` 传入驱动。底层保留 BK7239N 寄存器后端以控制整笔 SPI 时序，暂不支持 SPI1 或任意 SCK/MOSI/MISO 重映射。移植其他芯片需要适配后端并验证，不能只更换 GPIO。

## 功能介绍

- 驱动初始化流程：硬件复位 → SPI0 初始化（8 bit、Mode 0、MSB first、轮询传输）→ 软复位并校验芯片 PID → 读取并校验 MAC（必须为合法单播地址）→ 写寄存器并重启自协商 → 配置 INT → 注册 lwIP netif、设置默认出口 → 启动 DHCP 与 RX 线程。
- 接收为中断驱动（INT 触发信号量唤醒 RX 线程，轮询 ISR/读取 RX FIFO），发送为轮询写入 TX FIFO 后置 `TCR_TXREQ`。
- 公共 API（[`bk_ch390.h`](../../components/bk_ch390/include/bk_ch390.h)）：`bk_ch390_init(&config)`、`bk_ch390_deinit()`、`bk_ch390_is_link_up()`、`bk_ch390_get_status()`、`bk_ch390_get_mac()`。
- TX 超时会尝试清除 `TCR_TXREQ` 并恢复控制器；首次 SPI 故障会打印日志、锁存 `io_error` 并计数。RX 长度非法、状态错误、`pbuf` 分配失败分别计数并限流告警；链路更新失败保持原状态并自动重试。
- 应用入口 [app/app_main.c](app/app_main.c)：初始化协议栈后注册 `ch390_info`、`ch390_reinit` 命令，再以最多 3 次、间隔 500 ms 重试初始化驱动；成功打印启动自检 `PASS`。初始化失败后命令仍可用，可通过 `ch390_reinit` 重新初始化。初始化成功不保证链路或 IP 已就绪。
- `bk_ch390_get_status()` 返回 `initialized`、`link_up`、`io_error`、`io_error_count`、`rx_packet_count`、`tx_packet_count`、`irq_count`、`rx_drop_count`、`tx_drop_count`；恢复流程为 `bk_ch390_deinit()` 后重新 `bk_ch390_init()`。退出等待 RX 明确完成；若退出超时则保留资源，不能立即再次初始化。

## 编译

在 BK Open Framework 根目录执行（`bk7239n_wf29` 必须走 `dbuild.sh` 或 Windows `tools\build.ps1`，不支持 `./tools/bk build`）：

```bash
# Linux / macOS / WSL2
./dbuild.sh --board bk7239n_wf29 --example ch390_eth
```

```powershell
# Windows PowerShell（仓库根目录）
powershell -ExecutionPolicy Bypass -File tools\build.ps1 -board bk7239n_wf29 -example ch390_eth
```

首次使用需拉取并校验 SDK：

```bash
./tools/bk fetch --profile bk7239n_wf29
./tools/bk doctor --profile bk7239n_wf29 --sdk-dir external/bk_idk
```

产物：`.build/bk7239n_wf29/work/project/ch390_eth/build/bk7239n/ch390_eth/package/all-app.bin`（起始地址 `0x0`）。构建脚本会打印 SHA-256，请核对。

## 烧录与运行

1. 用 Windows BKFIL 4.0.2 自带的 `bk_loader.exe` 经板载 CH342 SERIAL-B 下载，保留 RF 校准和 MAC 数据：

   ```powershell
   bk_loader.exe download -p COM4 -b 1500000 --reset_type 1 -r -i <all-app.bin>
   ```

2. 释放下载口后用串口工具打开 SERIAL-B，115200、8N1、无流控，复位开发板。
3. 串口日志包含以下阶段；链路与 IP 异步到达，不保证与启动 PASS 的先后顺序：

   ```text
   [ch390:...] MAC: xx:xx:xx:xx:xx:xx
   PASS: example ch390_eth target startup complete (waiting for link/IP)
   [ch390:...] link up
   [ch390:...] IP: 192.168.x.x (DHCP address ready)
   ```

   `link up` 与 `IP:` 行由驱动在链路/地址就绪后打印；若网线未插或未获取到地址，会停留在等待状态。初始化失败时会打印 `CH390 init failed (attempt n/3)`，并保留 `ch390_info`/`ch390_reinit` 命令。
4. 串口命令：

   | 命令 | 说明 |
   | --- | --- |
   | `ch390_info` | 打印初始化状态、链路状态、错误码、收发/中断/丢弃计数、MAC |
   | `ch390_reinit` | 先反初始化再重新初始化 CH390 驱动 |

## 吞吐测试（iperf）

设备获取 IP 后可在串口执行 iperf 命令（需要 `CONFIG_CLI=y` 与 `CONFIG_IPERF_TEST=y`；当前 `bk7239n_wf29` 默认配置通常已满足，示例不强制依赖该符号）：

- 局域网 PC 启动服务端：`iperf -s -i 1`
- 设备作为客户端发包：`iperf -c <PC_IP> -t 10 -p 5001`

## 吞吐参考与验证状态

已在 `bk7239n_wf29`（WF29A DK01 + CH390D，40 MHz SPI，100 Mbps 有线链路）完成实机验证：
链路 up、DHCP 自动获址、ping（含 1472 B 大包）、`ch390_info` / `ch390_reinit`、
网线热插拔、重启恢复均正常。

- 设备 → PC：TCP 约 7.4 Mbps，UDP 最高约 11 Mbps。
- PC → 设备：有效接收约 5 Mbps；超过时 CH390D RX FIFO 溢出，
  丢包计入 `rx_drop_count`，日志按 1 s 限流。
- 当前仅支持 BK7239N SPI0，其他板卡需适配后端；SDK 的 Wi-Fi/DHCP 依赖未解耦。

## Host 测试

```powershell
powershell -ExecutionPolicy Bypass -File tools\test.ps1 -hostOnly -filter ch390
```

Linux/macOS 可使用 `./tools/bk test --host-only --filter ch390`。组件测试覆盖真实事务核心的读写、TX/RX 同时收发、零长度事务、FIFO/完成超时清理、计时回绕，以及 RX 帧头未就绪/长度 17/18/1536/1537 边界/各状态错误位；示例 Host 入口验证帧头解析结果与错误分类。Host 测试仅覆盖总线状态机与帧头解析，不模拟实机 SPI 时序与网络功能。
