# bk_net_diag — 通用网络连通性与下载测速诊断组件

面向 `bk-open-framework` 的传输无关网络诊断与探测组件（公开头文件及构建胶水 Apache-2.0；预编译静态库为专有二进制许可，非 Apache-2.0，见 [`LICENSE-PREBUILT`](LICENSE-PREBUILT)），基于标准 lwIP / POSIX Socket，可在 **Wi-Fi STA / USB 4G ECM / UART 4G NIC / 以太网** 等任意网卡上复用，支持 **BK7259 / BK7258 / BK7239N** 三平台。

## 功能概览

- **端到端 HTTP 连通性诊断（`bk_net_diag_http_check` / `netcheck`）**：零服务端依赖，统计 DNS 解析、TCP 建链与 HTTP 响应状态及耗时。
- **HTTP 下行吞吐测速（`bk_net_diag_http_dl_bench` / `dltest`）**：连续拉流测速并按秒回调实时速率，与 SDK `iperf`（点对点极限吞吐）互补。
- **跨网卡定向探针（供 `bk_net_mgmt` 等多网控制面调用）**：
  - `bk_net_diag_tcp_probe`：非阻塞 TCP 握手探测，支持 `SO_BINDTODEVICE` 绑定指定 lwIP/OS 网卡名（如 `"en0"`、`"EX0"`、`"ec0"`、`"un0"`）。
  - `bk_net_diag_icmp_ping`：ICMP Echo Ping 探针，返回 RTT（min/avg/max）与丢包率，同样支持指定网卡与外部取消标志。
  - 纯协议辅助函数：`bk_net_diag_find_header_end`、`bk_net_diag_parse_http_status`、`bk_net_diag_calc_kbps`、`bk_net_diag_icmp_checksum`、`bk_net_diag_icmp_parse_reply`。

## 预编译静态库交付说明

本组件以闭源预编译静态库（`.a` + 公开头文件 `include/bk_net_diag.h` + `exports.sym`）交付，本仓库已预置三平台预编译库，克隆后即可直接参与固件构建。本组件不提供实现源码；公开头文件及构建胶水（`CMakeLists.txt`/`Kconfig`/`exports.sym`）采用 Apache-2.0，`prebuilt/` 下的 `.a` 采用专有二进制许可（`LicenseRef-Lierda-Binary-1.0`，全文见 [`LICENSE-PREBUILT`](LICENSE-PREBUILT)），非 OSI 开源许可，且不得与 GPL-3.0-or-later 固件（如 `bk_carplay`）混链分发：

```text
components/bk_net_diag/
├── include/bk_net_diag.h
├── exports.sym
├── CMakeLists.txt
├── Kconfig
├── LICENSE-PREBUILT
└── prebuilt/
    ├── bk7259/{libbk_net_diag.a, abi_manifest.json}   # bk_avdk_smp v4.0.1.11 / GCC 14.3.1
    ├── bk7258/{libbk_net_diag.a, abi_manifest.json}   # bk_avdk_smp v3.1.1.10 / GCC 10.3.1
    └── bk7239n/{libbk_net_diag.a, abi_manifest.json}  # bk_idk v2.2.1.21      / GCC 10.3.1
```

如需独立校验全部预编译归档与 SHA-256 摘要，也可执行：

```bash
./tools/bk fetch-prebuilt --component bk_net_diag
```

> **ABI 约束**：`libbk_net_diag.a` 绑定对应平台的 SDK 版本与 `abi_manifest.json` 中的关键 lwIP 宏（如 `CONFIG_LWIP_IPV6`）；构建脚本会在注入阶段自动校验一致性。

## 启用方式

在示例或板卡 `defconfig.fragment` 中开启（默认关闭，不增加量产固件体积）：

```ini
CONFIG_BK_OF_PORT_ENABLE=y
CONFIG_BK_OF_NET_DIAG_ENABLE=y
```

在应用 `CMakeLists.txt` 的 `PRIV_REQUIRES` 加入 `bk_net_diag`，初始化时注册 CLI：

```c
#include "bk_net_diag.h"

bk_net_diag_cli_init();
```

## 交互 CLI

> **注意**：`ap_cmd` 必须带子命令（例如 `ap_cmd <subcommand>`）。

| 命令 | 说明 |
| --- | --- |
| `ap_cmd netcheck [host] [port] [path]` | 探测 DNS + TCP + HTTP 响应状态与耗时（默认 `www.qq.com:80 /`） |
| `ap_cmd dltest [host] [path] [sec]` | HTTP/1.0 下行吞吐测速（默认 `mirrors.ustc.edu.cn` `/ros/ubuntu/db/references.db` `10s`） |

## 实机测速参考对比

使用同一套 `ap_cmd dltest`（`mirrors.ustc.edu.cn/ros/ubuntu/db/references.db`，10 秒 HTTP 下行）在 BK7259 两款开发板上的实测基线：

| 示例 / 板卡 | 底层链路 | `ping 223.5.5.5` | `dltest` 稳态速率 | `dltest` 10s 均值 |
| --- | --- | --- | --- | --- |
| `uart_4g_modem`（`bk7259_robot`） | UART1 NIC @ 2.0 Mbps | 16–49 ms（0% 丢包） | 1.41–1.42 Mbps | **1.33 Mbps** |
| `uart_4g_modem`（`bk7259_robot`） | UART1 NIC @ 5.2 Mbps | 20–41 ms（0% 丢包） | 3.36–3.49 Mbps | **3.15–3.41 Mbps** |
| `usb_4g_ecm`（`bk7259_qfn128b_evb_v1`） | USB 2.0 HS CDC-ECM | 20–49 ms（0% 丢包） | 9.35–9.86 Mbps | **9.39 Mbps** |

## 宿主机单元测试

```bash
cmake -S . -B build/host
cmake --build build/host --parallel
# 运行公开头文件自洽编译验证（test_net_diag_headers）
ctest --test-dir build/host -R test_net_diag --output-on-failure
```
