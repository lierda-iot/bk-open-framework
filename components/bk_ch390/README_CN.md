# bk_ch390

CH390D SPI 10/100M 以太网控制器驱动。硬件后端当前限定 BK7239N SPI0，已接入板卡为 `bk7239n_wf29`；其他板卡待适配。

组件由 BK Open Framework 独立实现，按框架规范组织：

- 目录 `components/bk_ch390/`：公共头文件 `include/bk_ch390.h`，目标驱动 `src/ch390.c`，寄存器定义 `src/ch390_regs.h`，Host/目标共用总线核心 `src/ch390_bus.c`、`src/ch390_bus.h`，Host 测试 `tests/test_ch390_bus.c`。
- Kconfig 使用 `CONFIG_BK_OF_CH390_ENABLE` 开关，并显式依赖 SoC、端口层、lwIP、DHCP 与 SPI 配置；接线参数由应用通过 `bk_ch390_config_t` 传入。
- 公共 API：`bk_ch390_init(&config)`、`bk_ch390_deinit()`、`bk_ch390_is_link_up()`、`bk_ch390_get_status()`、`bk_ch390_get_mac()`。

## 配置项

| Kconfig | 默认值 | 说明 |
| --- | --- | --- |
| `BK_OF_CH390_ENABLE` | `n` | 使能驱动；`depends on SOC_BK7239N && BK_OF_PORT_ENABLE && LWIP && DHCP && SPI` |

示例从 `boards/<board>/pins.h` 的 `BOARD_CH390_*` 宏读取 SPI0、CS、INT、RST 和时钟，组件不包含板卡接线默认值。SPI0 的 SCK/MOSI/MISO 由 SDK 默认复用配置；不支持任意引脚重映射。使用示例见 [`examples/ch390_eth`](../../examples/ch390_eth/README.md)。

> SDK 中 `LWIP` 依赖 `WIFI_ENABLE || ETH || PSA_MBEDTLS`，`DHCP` 当前依赖 `WIFI_ENABLE`。`bk7239n_wf29` 默认开启 Wi-Fi，满足上述条件；若未来需要 Wi-Fi 关闭的纯以太网配置，应在 SDK 层提供独立的 `ETH` 能力并解除 DHCP 对 Wi-Fi 的依赖。

## 构建约束

- 目标组件依赖 `bk_port`、`bk_common`、`lwip_intf_v2_1`（lwIP）与 `driver`（SPI/GPIO）。Host 构建编译同一 SPI 事务与 RX 帧头解析核心，以模拟寄存器测试成功收发、超时清理及帧头边界；不模拟整个网卡。
- 调用 `bk_ch390_init()` 前需先初始化 lwIP 协议栈（`net_ipv4stack_init()`），否则 netifapi 调用无法工作。
- 当前 `bk7239n_wf29` 构建由 `tools/sdk_patch/build_bk7239n.sh` 按示例映射同步 `bk_ch390` 组件，示例为 `ch390_eth`。

## 并发与错误处理

- SPI 事务串行化，RX 完成取包后释放硬件锁，再调用 lwIP；链路状态通过 `netifapi` 更新。查询接口只读取缓存字段，不访问硬件。
- 单笔 SPI 事务和 TX 忙等待有截止时间；TX 超时会尝试清除 `TCR_TXREQ` 与 TX 完成标志，控制器仍卡死时锁存故障。RX 帧头按未就绪、长度非法、状态错误与 `pbuf` 分配失败分别处理并计数，异常日志按时间限流。
- 首次 SPI 故障会打印一次错误日志、设置 `io_error` 并累加 `io_error_count`；通过 `bk_ch390_get_status()` 可查询 `initialized`、`link_up`、`io_error`、`io_error_count`、`rx_packet_count`、`tx_packet_count`、`irq_count`、`rx_drop_count`、`tx_drop_count`。故障后停止驱动并重新初始化恢复，避免继续发送损坏的数据。
- RX 帧头状态位按 CH390DS1 5.7 定义：`RSR_MF`（bit6，多播/广播帧）仅是信息位，不作为错误丢弃；FOE/CE/AE/PLE/RWTO/LCS/RF 才视为错误。
- 初始化时校验芯片 MAC 为合法单播地址（非全 `00`、非全 `FF`、首字节 bit0 为 0）；读取或校验失败会中止初始化并回滚。
- 链路状态更新失败时保持原状态并限流记录错误，后续周期自动重试；I/O 故障不会被误报为物理断链。
- 应用须在普通工作线程中串行调用 init/deinit，退出前停止查询调用者。不要从 TCP/IP 线程或中断调用生命周期 API。SPI0 在驱动启用期间需独占。
- 退出等待 RX 完成通知，超时则保留资源以供重试；初始化失败按阶段回滚。SDK 管理的 DMA 资源由 SPI deinit 配对释放，组件不额外申请 DMA 通道。
- `default_route=true` 将该接口设为默认出口，移除时仅在默认出口仍属于本组件的情况下恢复此前仍存在的接口。Wi-Fi 共存的动态优先级应由应用管理。
- 初始化成功仅表示 DHCP 已启动，不表示已经取得地址；应以 `IP:` 日志确认地址就绪。
