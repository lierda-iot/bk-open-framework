# 示例：ESP-NOW 802.11 Action 帧空口互通探针（`esp_now_probe`）

演示如何在 **BK7259** 上通过 `components/bk_esp_now` 直接构造/解析标准 **IEEE 802.11 Vendor-Specific Action Frame**（`FC=0xD0,0x00`、`Category=0x7F`、`OUI=18:FE:34`、`IE=0xDD`、`Type=0x04`），与真实 **ESP32 / ESP32-S3 / ESP32-C3 / ESP32-S31 / ESP8266** 进行无连接明文 ESP-NOW 双向空口通信。

## 适用板卡与硬件要求

- **已实机验证**：`bk7259_qfn128b_evb_v1`（与 `ESP32-S31` / ESP-IDF `master` 完成双向空口实测）
- **具备外设可适配**：`bk7259_robot`
- **硬件要求**：BK7259 开发板（板载 Wi-Fi 天线）+ 任意一块乐鑫 ESP32/ESP8266 开发板。

## 协议范围与工作模式说明

- **协议兼容**：
  - 发送端构造标准 ESP-NOW v1 明文帧（最大载荷 `250` 字节）。
  - 接收端兼容 **ESP-NOW v1（`ver=1`）** 以及 ESP-IDF 5.x/6.x 默认发出的 **单 IE ESP-NOW v2 短帧（`ver=2`、载荷 `<= 250` 字节）**。
  - **已知限制**：当前为明文 L2 探针，不支持 802.11 CCMP 加密帧（计入 `rx_ccmp`）及 `> 250` 字节的多 IE ESP-NOW v2 分片长帧（计入 `rx_badver`）。
- **RX/TX 模式与上游补丁 `0013`**：
  - 依赖 [`0013-wifi-ipc-filter-config-and-rx-action.patch`](../../sdk_patches/bk_avdk_smp/patches/0013-wifi-ipc-filter-config-and-rx-action.patch)（透出 AP↔CP `filter` 配置、打开 `rx_action` 硬件过滤、修复无 monitor VIF 时 `bmsg_tx_raw_handler()` 回退活动 VIF 及避免无 VIF 异常崩溃、静默处理 `VIF_MONITOR` 日志）。
  - **无 STA 离线场景（默认 `monitor`）**：开机默认打开 monitor VIF（自动关闭 Wi-Fi PM 并锁定信道 `1`），直接支持广播/单播收发；因 monitor 模式不回复 802.11 硬件 MAC ACK，内置 8 槽 500 ms 重传去重缓存（命中计入 `rx_dup`），避免对端单播重传刷屏或队列溢出。
  - **STA 共存场景（`espnow_sta` 自动切 `filter`）**：连接路由器前自动退出排他 `monitor` 模式并启用非排他 `filter`（`rx_action=1`），复用 STA VIF 收发 ESP-NOW 帧。

---

## 1. 无板 Host 单元测试

```bash
./tools/bk test --host-only --filter "esp_now"
```

---

## 2. 构建与烧录 BK7259 探针固件

> 首次引入或更新 `0013-wifi-ipc-filter-config-and-rx-action.patch` 后请执行一次 `--clean` 全量构建；后续仅改应用代码可用 `--no-clean-build` 增量编译。

```bash
# 全量构建（支持 bk7259_qfn128b_evb_v1 或 bk7259_robot）
./tools/bk build --board bk7259_qfn128b_evb_v1 --example esp_now_probe --clean

# 仅改业务代码时的快速增量构建
./tools/bk build --board bk7259_qfn128b_evb_v1 --example esp_now_probe --no-clean-build

# 烧录并验证启动 PASS
./tools/bk device ports
./tools/bk device flash --port <PORT>
./tools/bk device logs --port <PORT> --duration 15 --expect "PASS: example esp_now_probe ready"
```

---

## 3. BK7259 串口交互命令（`115200`，AP 侧前缀 `ap_cmd`）

> **注意**：`ap_cmd` 必须带子命令（例如 `ap_cmd <subcommand>`）。

| 命令 | 说明 |
| :--- | :--- |
| `ap_cmd espnow_info` | 查看本机 MAC、当前/硬件信道、RX 模式、STA 状态及分类计数（`tx_ok`/`rx_action`/`rx_ccmp`/`rx_badver`/`rx_dup`/`rx_espnow`/`rx_drop`/`echo`） |
| `ap_cmd espnow_ch <1..13>` | 切换监听与发送信道（默认信道 `1`） |
| `ap_cmd espnow_rx <filter\|monitor\|off>` | 手动切换接收模式（离线默认 `monitor`；STA 共存自动切为 `filter`） |
| `ap_cmd espnow_tx <broadcast\|aa:bb:cc:dd:ee:ff> <text...>` | 发送一帧标准 ESP-NOW 明文 Action 帧（支持空格，最大 `250` 字节） |
| `ap_cmd espnow_ping <broadcast\|aa:bb:cc:dd:ee:ff> [1..100]` | 发送 `PING:<seq>` 并统计对端 `PONG:<seq>` RTT 与丢包率 |
| `ap_cmd espnow_echo <on\|off>` | 开启/关闭自动回包（默认 `on`：收到 `PING:*` 自动单播回复 `PONG:*`） |
| `ap_cmd espnow_sta <ssid> [password]` | 自动切为 `filter` 模式并连接路由器测试 STA 共存（对端 ESP32 需同步切到该路由器信道） |
| `ap_cmd espnow_sta_stop` | 断开 STA（离线继续测试请切回 `espnow_rx monitor`） |

---

## 4. 对端 ESP32 最小验证代码（Arduino-ESP32 3.x / ESP-IDF 5.x+）

将以下草图烧录至任意 ESP32 / ESP32-S3 / ESP32-C3 / ESP32-S31，打开串口监视器（`115200`）。测试 STA 共存时只需修改顶部 `kChannel`：

```cpp
#include <WiFi.h>
#include <esp_now.h>
#include <esp_wifi.h>

static const uint8_t kChannel = 1;
static const uint8_t kBroadcast[6] = {0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF};
static uint32_t s_seq = 0;

void onRecv(const esp_now_recv_info_t *info, const uint8_t *data, int len) {
  char text[256] = {0};
  int n = (len < 255) ? len : 255;
  memcpy(text, data, n);
  Serial.printf("[ESP32 RX] from %02x:%02x:%02x:%02x:%02x:%02x len=%d text=\"%s\"\n",
                info->src_addr[0], info->src_addr[1], info->src_addr[2],
                info->src_addr[3], info->src_addr[4], info->src_addr[5], len, text);

  if (len >= 5 && memcmp(data, "PING:", 5) == 0) {
    if (!esp_now_is_peer_exist(info->src_addr)) {
      esp_now_peer_info_t peer = {};
      memcpy(peer.peer_addr, info->src_addr, 6);
      peer.channel = 0; // Follow current channel
      peer.encrypt = false;
      esp_now_add_peer(&peer);
    }
    uint8_t reply[250];
    int rlen = (len <= 250) ? len : 250;
    memcpy(reply, data, rlen);
    reply[1] = 'O'; // PING: -> PONG:
    esp_now_send(info->src_addr, reply, rlen);
  }
}

void setup() {
  Serial.begin(115200);
  WiFi.mode(WIFI_STA);
  esp_wifi_set_channel(kChannel, WIFI_SECOND_CHAN_NONE);
  esp_now_init();
  esp_now_register_recv_cb(onRecv);

  esp_now_peer_info_t bc = {};
  memcpy(bc.peer_addr, kBroadcast, 6);
  bc.channel = 0; // Follow current channel
  bc.encrypt = false;
  esp_now_add_peer(&bc);
  Serial.printf("ESP32 ready MAC=%s ch=%u\n", WiFi.macAddress().c_str(), kChannel);
}

void loop() {
  char msg[32];
  snprintf(msg, sizeof(msg), "PING:%lu", (unsigned long)++s_seq);
  esp_now_send(kBroadcast, (const uint8_t *)msg, strlen(msg));
  delay(2000);
}
```

---

## 5. 实机验证清单与故障排查

- [x] **用例 1（ESP32 → BK7259 广播与自动回包）**：ESP32 每 2 秒广播 `PING:<n>`，BK7259 在默认 `rx_mode=monitor` 下打印 `[RX] ... text="PING:<n>"` 并自动单播回 `PONG:<n>`，ESP32 正常收到回包（`bk7259_qfn128b_evb_v1 ↔ ESP32-S31` 实测通过）。
- [x] **用例 2（BK7259 → ESP32 双向 Ping）**：执行 `ap_cmd espnow_ping broadcast 10` 与 `ap_cmd espnow_ping <esp32_mac> 10`，连续 10 包收发成功率 `100%`（实测广播 RTT `6/11/32 ms`，单播 RTT `5/6/9 ms`）。
- [ ] **用例 3（STA 在线共存，需本地路由器）**：执行 `ap_cmd espnow_sta <ssid> <pwd>`（自动切为 `rx_mode=filter`）连上路由器，用 `ap_cmd espnow_info` 查看路由器信道 `hw=C`，将 ESP32 `kChannel` 改为 `C` 后互 Ping，确认 STA 不掉线且 ESP-NOW 正常收发。

### 常见故障排查

- **`rx_espnow=0`**：先执行 `ap_cmd espnow_info` 检查两侧 `hw` 信道是否一致，并观察分类计数：
  - `rx_ccmp > 0`：对端开启了加密（需设 `peer.encrypt = false`）。
  - `rx_badver > 0`：对端发送了 `> 250` 字节多 IE ESP-NOW v2 分片帧或未知版本帧。
  - `rx_raw=0` 且 `rx_mode=filter`、`sta=off`：当前无活动 VIF，请切回 `ap_cmd espnow_rx monitor` 或先连上 STA。
