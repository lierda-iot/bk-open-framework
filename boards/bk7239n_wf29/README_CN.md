# WF29A DK01 开发板

- **板卡标识** `bk7239n_wf29`
- **板卡型号** L-WF29A2A0-DK01
- **主控芯片** BK7239N
- **模组规格** L-WF29A2A0_0950P01：4 MB Flash + 512 KB SRAM，2.4/5 GHz 双频 Wi-Fi 6 + BLE 5.2，板载 PCB 天线
- **Flash 布局** 4 MiB，分区表见 [auto_partitions.csv](partitions/auto_partitions.csv)
- **SDK 基线** Beken（博通集成）官方 `bk_idk`，版本和提交见[平台清单](../../platforms/bk7239n_wf29.yaml)

## 硬件资源与引脚

GPIO 编号以模组为视角。表中的 UART3 是 DK01 的硬件接线。

| 资源 | 接口 | 模组引脚与使用说明 |
| --- | --- | --- |
| 板载绿灯 | LED1 | GPIO15（模组 PIN14 / 芯片 P15），低电平点亮。例程使用 `BOARD_LED1_GPIO` 和 `BOARD_LED1_ACTIVE_LOW` |
| 应用按键 | KEY1 | GPIO1（模组 PIN4 / 芯片 P1），按下接地、低电平有效；板载未贴外部上拉，使用按键时需开启内部上拉。与 UART1 RX 共用 GPIO1，不能同时用作 UART1 数据口 |
| 复位按键 | RST | CEN（模组 PIN3），低电平复位 |
| 无线 | 板载 PCB 天线 | 2.4/5 GHz 双频 Wi-Fi 6 + BLE 5.2 |
| 下载与日志 | 板载 SERIAL-B，UART0 | TX GPIO11，RX GPIO10。运行日志为 115200、8N1，下载使用 BKFIL 正常下载流程 |
| 串口回显 | UART1，外接 3.3 V USB 转串口 | TX GPIO0，RX GPIO1。115200、8N1，无硬件流控。适配器与模组的 TX／RX 交叉连接并共地；GPIO1 同时连接板载 KEY1 |
| AT 串口（SERIAL-A） | UART3 | TX GPIO17，RX GPIO18，CTS GPIO19，RTS GPIO20。OpenAT 当前框架尚未提供例程，未纳入支持范围 |
| 外接以太网（可选） | SPI0 + CH390D | SCK GPIO14、CS GPIO15、MOSI GPIO16、MISO GPIO17、INT GPIO21、RST GPIO22。仅 `ch390_eth` 例程使用，需外接 CH390D 模块；GPIO15 与板载 LED1 共用，GPIO17 与 UART3 TX 共用，使用以太网时不要同时驱动 LED1 或开启 UART3 |

引脚常量见 [pins.h](pins.h)，板卡与例程清单见 [board.yaml](board.yaml)，公共构建选项见 [defconfig](defconfig)，Flash 分区见 [auto_partitions.csv](partitions/auto_partitions.csv)。

## 背板排针丝印映射

开发板背面有两排 2×20PIN 排针：左侧 J2、右侧 J3。下表位置按开发板**底视图**（Type-C 在下方、模组天线在上方，J2 在左、J3 在右）从天线端向下计数；从正面看左右镜像。排针丝印为模组引脚名（`PINxx` 等），芯片引脚 `Pxx` 即 `GPIOxx`。依据 Lierda L-WF29A2A0-DK01 开发板应用指导 Rev1.1 图 3.10 整理。

| 用途 | GPIO（芯片脚） | 模组引脚 / 背板丝印 | 排针位置 | 图中默认功能 |
| --- | --- | --- | --- | --- |
| CH390D SCK | GPIO14（P14） | PIN13 | J2 第 12 脚 | REV |
| CH390D CS / 板载 LED1 | GPIO15（P15） | PIN14 | J2 第 13 脚 | REV |
| CH390D MOSI | GPIO16（P16） | PIN25 | J3 第 13 脚 | REV |
| CH390D MISO / UART3 TX | GPIO17（P17） | PIN31 | J3 第 7 脚 | TX_UART3 |
| CH390D INT | GPIO21（P21） | PIN28 | J3 第 10 脚 | REV |
| CH390D RST | GPIO22（P22） | PIN12 | J2 第 11 脚 | REV |
| 按键 KEY1 / UART1 RX | GPIO1（P1） | PIN4 | J2 第 3 脚 | REV |
| 复位 CEN | CEN | CEN | J2 第 2 脚 | CEN |
| CH390D 供电 3.3 V | — | — | J2 第 19/20 脚（VDD） | — |
| 共地 GND | — | — | J2 第 14 脚，或 J3 第 19/20 脚（GND） | — |

注意：J2 第 1 脚虽标 VDD，但对应功能为 VBAT；给 CH390D 供电使用 J2 第 19/20 脚的 VDD。

板卡头文件记录引脚映射，驱动实际使用的复用以 SDK 和构建后的配置为准。
