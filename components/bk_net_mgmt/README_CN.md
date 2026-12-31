# bk_net_mgmt — 多网质量评估与自动切换管理组件

面向 `bk-open-framework` 的多网卡路由与链路守护组件（公开头文件及构建胶水 Apache-2.0；预编译静态库为专有二进制许可，非 Apache-2.0，见 [`LICENSE-PREBUILT`](LICENSE-PREBUILT)），支持 **BK7259 / BK7258 / BK7239N** 三平台，与只读诊断组件 `bk_net_diag` 分层协作：

- **`bk_net_diag`**：无状态、只读、传输无关的底层网络探针（HTTP 连通性、下行测速、绑定网卡的 TCP / ICMP Ping 探针）。
- **`bk_net_mgmt`**：常驻控制面，复用 `bk_net_diag` 的 `SO_BINDTODEVICE` 探针，实现 **Wi-Fi STA + 4G（USB ECM / UART NIC）** 的综合评分、故障自动切换、DNS 同步与 Wi-Fi 优先回切。

## 设计特点

- **底层 4G 传输解耦**：不内置 4G 驱动，同时兼容 `bk_modem_ecm`（USB 4G ECM）和 `bk_modem_uart`（UART 4G NIC），自动识别 `EX`（BK7259 ECM）、`ec`（BK7258 ECM）、`un`（UART NIC）、`pp`（PPP）等 4G 网卡名，也支持通过 `bk_net_mgmt_armino_register_netif()` 显式注册。
- **无 SDK 补丁的跨网卡探测**：直接利用 Armino lwIP 原生 `SO_BINDTODEVICE` 精确探测非默认网卡，规避 `LWIP_HOOK_IP4_ROUTE_SRC` 关闭导致的误探。
- **防抖与防抢占**：
  - 冷却期内返回缓存可达性，不再误判为断网；
  - 备网后上线时不会抢占已健康的 Wi-Fi，同时重新校准默认网卡与全局 DNS，防止 DHCP 续租覆盖；
  - 质量劣化需连续多次低于阈值才切换，断网（`score == 0` 或 `LINK_DOWN`）立即切换；
  - 协作式线程退出，避免强制杀线程导致 socket 泄漏。
- **内置旧接口兼容层**：同时导出 `lsd_net_mgmt.h` 的 7 个迁移兼容接口（`lsd_net_mgmt_set_init_config` / `lsd_network_mgmt_init` / `lsd_network_mgmt_deinit` / `lsd_net_register_switch_cb` / `lsd_netif_get` / `lsd_network_is_ready` / `lsd_net_send_event`），未调用时由 `--gc-sections` 自动裁剪。

## 预编译静态库交付说明

本组件以闭源预编译静态库（`.a` + 公开头文件 `include/bk_net_mgmt.h` / `include/lsd_net_mgmt.h` + `exports.sym`）交付，本仓库已预置三平台预编译库，克隆后即可直接参与固件构建。本组件不提供实现源码；公开头文件及构建胶水（`CMakeLists.txt`/`Kconfig`/`exports.sym`）采用 Apache-2.0，`prebuilt/` 下的 `.a` 采用专有二进制许可（`LicenseRef-Lierda-Binary-1.0`，全文见 [`LICENSE-PREBUILT`](LICENSE-PREBUILT)），非 OSI 开源许可，且不得与 GPL-3.0-or-later 固件（如 `bk_carplay`）混链分发：

```text
components/bk_net_mgmt/
├── include/
│   ├── bk_net_mgmt.h
│   └── lsd_net_mgmt.h
├── exports.sym
├── CMakeLists.txt
├── Kconfig
├── LICENSE-PREBUILT
└── prebuilt/
    ├── bk7259/{libbk_net_mgmt.a, abi_manifest.json}   # bk_avdk_smp v4.0.1.11 / GCC 14.3.1
    ├── bk7258/{libbk_net_mgmt.a, abi_manifest.json}   # bk_avdk_smp v3.1.1.10 / GCC 10.3.1
    └── bk7239n/{libbk_net_mgmt.a, abi_manifest.json}  # bk_idk v2.2.1.21      / GCC 10.3.1
```

如需独立校验全部预编译归档与 SHA-256 摘要，也可执行：

```bash
./tools/bk fetch-prebuilt --component bk_net_mgmt
```

> **ABI 与依赖约束**：`libbk_net_mgmt.a` 强依赖同版本的 `libbk_net_diag.a`，并绑定对应平台的 SDK 版本与 `abi_manifest.json` 中的关键 lwIP 宏（如 `CONFIG_LWIP_IPV6`）；构建脚本会在注入阶段自动校验一致性。

## 启用方式

在示例 `defconfig.fragment` 中开启：

```ini
CONFIG_BK_OF_PORT_ENABLE=y
CONFIG_BK_OF_CORE_EVENT_ENABLE=y
CONFIG_BK_OF_NET_DIAG_ENABLE=y
CONFIG_BK_OF_NET_MGMT_ENABLE=y
# 如需在源码构建中启用旧 ESP32 lsd_net_mgmt.h 兼容接口（预编译库已默认内置）：
# CONFIG_BK_OF_NET_MGMT_LSD_COMPAT=y
```

## 快速接入示例（Armino 目标板）

```c
#include "bk_net_mgmt.h"

static void on_net_switch(bk_net_mgmt_if_t new_if, bk_net_mgmt_if_t old_if, void *ctx)
{
    (void)ctx;
    BK_LOGI("app", "active netif: %s -> %s\r\n",
            bk_net_mgmt_if_name(old_if), bk_net_mgmt_if_name(new_if));
}

void app_net_mgmt_start(void *cellular_lwip_netif)
{
    /* 可选显式注册 4G 网卡句柄（USB ECM 传 &g_cdc_ecm_netif；UART NIC 传 bk_uart_nic_netif_get_lwip_netif(nic)） */
    if (cellular_lwip_netif != NULL) {
        bk_net_mgmt_armino_register_netif(BK_NET_MGMT_IF_4G, cellular_lwip_netif);
    }

    bk_net_mgmt_config_t cfg;
    bk_net_mgmt_config_default(&cfg);
    cfg.switch_cb = on_net_switch;

    bk_net_mgmt_handle_t mgr = NULL;
    bk_net_mgmt_create(&cfg, &mgr);

    /* 4G DHCP 就绪/掉线时通知： */
    bk_net_mgmt_notify_link(mgr, BK_NET_MGMT_IF_4G, BK_NET_MGMT_LINK_UP);
}
```

## 宿主机单元测试

```bash
cmake -S . -B build/host
cmake --build build/host --parallel
# 运行公开头文件自洽编译验证（test_net_mgmt_headers）
ctest --test-dir build/host -R test_net_mgmt --output-on-failure
```
