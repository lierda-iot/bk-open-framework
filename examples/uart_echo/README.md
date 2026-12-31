# UART 字节回显

## 功能

通过独立 UART 数据口做二进制逐字节回显，SDK 日志/下载口保持不变。

## 支持板卡与硬件要求

- **已实机验证**：`bk7239n_wf29`（UART1，TX=GPIO0、RX=GPIO1）
- **具备外设可适配**：`bk7258_ai_kit`（板级 UART1 引脚已标注，需确认与 NFC/CN1 复用关系并在 `pins.h` 补齐 `BOARD_UART1_*` 宏）；`bk7259_robot`（UART1 当前用于 4G 模组宏 `BOARD_MODEM_UART_*`，需按板卡调整）；`bk7259_qfn128b_evb_v1`（需选择空闲 GPIO 作为数据 UART）
- **硬件要求**：一个独立于日志口的 UART 数据口 + 3.3V 逻辑电平 USB-TTL

## 接线与配置

### 通用要求

数据口使用板级宏 `BOARD_UART1_ID` 指定的 UART 实例（`bk7239n_wf29` 为 `UART_ID_1`，即第二个实例），115200、8N1、无流控；TX/RX 引脚由 `BOARD_UART1_TX_GPIO`、`BOARD_UART1_RX_GPIO` 指定，均定义在对应板卡的 `boards/<board>/pins.h`。板载日志/下载口保持 SDK 默认配置，数据口使用单独枚举的外接 USB-TTL。

使用 3.3 V 逻辑电平 USB-TTL：适配器 TX 接板卡数据 RX、适配器 RX 接板卡数据 TX、GND 共地；适配器供电脚悬空，开发板沿用板载供电。只接 TXD/RXD/GND；部分模块的 3.3V/5V 跳帽只选择电源输出，不能代替逻辑电平确认。

### 在 bk7239n_wf29（DK01）上

数据口使用 `UART_ID_1`（第二个实例），115200、8N1、无流控，TX=GPIO0、RX=GPIO1。板载 UART_ID_0 继续用于下载和日志，数据使用单独枚举的外接 USB-TTL。GPIO1（模组 PIN4 / 芯片 P1）同时连接板载 KEY1 按键（按下接地、低电平有效，板载未贴外部上拉，使用按键时需开启内部上拉），使用 UART1 时不要同时按 KEY1。

来源（相对 SDK 根）：`middleware/soc/bk7239n/soc/gpio_map.h` 第 166～172 行；`middleware/driver/uart/uart_driver.c` 的 `uart_init_gpio` 将 `UART_ID_1` 映射为 `GPIO_DEV_UART2_TXD/RXD`。`GPIO_DEV` 编号与软件 API 序号不同。特殊 `CONFIG_CUSTOMIZE_TY_BOARD` 会翻转映射，本例编译期拒绝该配置。

板载下载/调试串口为 SERIAL-B（UART0，P10/P11）。本例数据口单独使用外接 3.3 V USB-TTL，按当前 SDK 映射和下方排针丝印接线。

使用 3.3 V 逻辑电平 USB-TTL，适配器 TX 接 GPIO1、RX 接 GPIO0、GND 共地，适配器供电脚悬空。

#### 实际排针与接线

以下为 DK01 排针与模组引脚的接线对应关系；仓库不附带板卡硬件资料，接线以本表及 [pins.h](../../boards/bk7239n_wf29/pins.h) 为准。

| 本例信号 | 芯片GPIO / 模组引脚名 | WF29模组物理脚号 | DK01排针丝印 | 连接USB-TTL |
| --- | --- | --- | --- | --- |
| 数据TX | GPIO0 / P0 | 17 | J3侧 PIN27 | RXD |
| 数据RX | GPIO1 / P1 | 4 | J2侧 PIN4 | TXD |
| 公共地 | GND | 1、28为模组地脚 | 标有GND的排针 | GND |

板上 PIN27 是排针丝印；模组 P0/P1 即芯片引脚 P0/P1，当前示例由 SDK 将两脚复用为 UART。

核对方法：

1. 确认实板型号/版本相符。将板翻到背面，Type-C朝下，按丝印找 PIN27（PIN28 与 PIN26 之间）、PIN4（CEN 与 PIN5 之间）和 GND；正面观察左右会镜像，优先认丝印。
2. 若丝印不清或版本不同，先核对对应板卡版本的引脚资料；需要时，在开发板与 USB-TTL 全部断电且断开连接后，用万用表通断档核对 PIN27 到模组物理 17 脚、PIN4 到模组物理 4 脚、GND 到模组地脚。探针避免跨接相邻焊盘；不能确认时不按其他板版本接线。
3. 适配器须为3.3V逻辑电平；部分模块的3.3V/5V跳帽只选择电源输出，不能代替逻辑电平确认。只接TXD/RXD/GND，适配器VCC、3.3V、5V供电脚均不接；开发板沿用Type-C供电。
4. 断电接线：适配器TXD→PIN4，适配器RXD←PIN27，GND↔GND。KEY 按键接 P1（GPIO1，按下接地），本例P1用作RX，测试时不按KEY，不把KEY操作混入回显验收。

## 编译

在 BK Open Framework 根目录执行，将 `<board>` 替换为目标板卡标识（如 `bk7258_ai_kit`、`bk7239n_wf29`）：

~~~bash
./dbuild.sh --board <board> --example uart_echo
~~~

首次使用某块板卡前，按对应板卡说明拉取并校验 SDK（例如 `bk7239n_wf29`）：

~~~bash
./tools/bk fetch --profile bk7239n_wf29
./tools/bk doctor --profile bk7239n_wf29 --sdk-dir external/bk_idk
./dbuild.sh --board bk7239n_wf29 --example uart_echo
~~~

已配置 ARM GCC 和 SDK Python 依赖的 Linux 环境，可在 `bk7239n_wf29` 编译命令前加 `BK_WF29_NATIVE=1` 使用已验证的原生构建分支。Docker 编译使用本地编译镜像 `bk-open-framework/armino-idk-deps:1.5`（基于官方 `bekencorp/armino-idk:1.5` 补充 `xxd` 与 `pandas`，首次使用自动构建），环境准备见[仓库 README](../../README.md) 的“从源码编译固件”章节。构建成功后，按输出路径取得本次 `all-app.bin`，并核对脚本打印的 SHA-256。

## 烧录与运行

实际操作按本机枚举选择下载和数据端口。

1. 按对应板卡说明确认下载/日志串口（`bk7239n_wf29` 为板载 CH342 SERIAL-B）的实际 COM 号。插拔外接 USB-TTL，对比新出现的 COM 号作为数据口。
2. 按接线说明确认电平/板卡丝印并完成三线连接，再给开发板与适配器上电。记录适配器型号/COM号和实际连接。
3. 按对应板卡烧录说明核对本次 `uart_echo` 的 `all-app.bin`，释放下载/日志串口后用该端口正常下载，保留 RF/MAC 数据（`bk7239n_wf29` 用 Windows BKFIL 经板载 CH342 SERIAL-B 正常下载）。
4. 下载后打开板载日志串口，115200、8N1、无流控。需重看启动日志时先监听再按 RST，预期出现 `[uart_echo] Ready: UART_ID_<id> TX=GPIO<tx> RX=GPIO<rx>, 115200 8N1`（`bk7239n_wf29` 为 `UART_ID_1 TX=GPIO0 RX=GPIO1`）。
5. 打开外置 USB-TTL 的数据 COM 口，设置 115200、8 数据位、无校验、1 停止位、无流控。关闭自动循环发送和自动追加换行。串口工具有本地回显选项时将其关闭。SSCOM 分别用「发→」和「收←」标记发送和接收，只核对「收←」的内容。执行自动化测试前，先释放数据 COM 口。
6. 文本发送 `hello uart_echo`，数据口应收到完全相同的 `hello uart_echo`，无前缀或额外行尾。
7. 切换十六进制发送/接收，发送`00 01 55 AA FE FF 0D 0A`，应原样收到这8字节（空格只分隔显示，不是发送字节）。随后按下方自测方法检查边界和恢复。单次文本成功只算初步连通。

## 自测

| 自测项 | 操作与通过标准 |
| --- | --- |
| 长度边界 | 分别以十六进制发送从 `00` 递增到 `7E`、`7F`、`80` 的数据，分别为 127、128、129 字节。每组收发长度、字节值和顺序应一致。也可复验 1023、1024、1025 字节。 |
| 分片与连续收发 | 将一组数据分几次发出，按接收顺序拼接并与原数据比较。多组连续发送时，确认回显完整且没有多余字符。串口工具可能把多次回显合并显示。 |
| 空闲和串口重开 | 空闲 3 秒时数据口应无额外输出。空闲后重发，再关闭并重开 USB-TTL 的 COM 口重发，确认每次正常回显。 |
| 物理断线与接回 | 开发板断电后断开板端数据 TX 引脚（`bk7239n_wf29` 为 PIN27）至 USB-TTL RXD 的回线，保留 TXD 和 GND。重新上电后连续试发 3 次，数据口每次应收到 0 字节。再次断电接回并上电，再发 3 次，每次应原样回显。 |

板载日志串口上的 `[uart_echo] Ready` 表示回显示例已就绪。该行可能带 SDK 的 `E` 日志前缀。在 `bk7239n_wf29` 上，SERIAL-B 空闲时的 `recv data timeout:120000` 是 SDK 调试 CLI 的等待超时。本例的回显数据走外接 USB-TTL。

## 验证范围与限制

2026-12-24，在 `bk7239n_wf29`（DK01）、官方原版 SDK、115200／8N1／无流控下完成实板验收。SERIAL-B（当次 COM4）捕获 Ready，UART1 数据口（当次 COM55）通过 66 项用例，收发各 17,197 字节且逐字节一致。覆盖 ASCII、全 256 个字节值、长度边界、分片、连续收发、空闲和主机端口重开。本轮未执行物理断线／接回、无限连续满速传输和 Flash 读回。其他板卡尚未实机验证。

应用循环每次最多从 SDK 读取 128 字节，按实际长度原样写回。剩余数据由下一轮继续读取。回显支持 NUL 和 `0xFF`，无需文本行尾。SDK 通过 RX 中断和 1024 字节的软件 FIFO 接收，DMA 关闭。实测范围为有界传输，未覆盖无限连续满速传输或 Flash 读回。

SDK bk_uart_write_bytes成功返回BK_OK，不是已写字节数；读取返回>=0长度或负错误。初始化/读写错误有日志并停止，仅释放本例UART，不反初始化全局日志驱动。空读让出1ms，正常接收不忙等。单次应用写失败不自动重发，避免重复字节。

## 许可

本例 `app/app_main.c` 保留原版权与 Apache-2.0 声明。见框架的 [LICENSE](../../LICENSE) 和 [NOTICE](../../NOTICE)。
