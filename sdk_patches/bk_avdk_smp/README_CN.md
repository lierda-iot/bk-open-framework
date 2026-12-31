# `bk_avdk_smp` SDK Patches (`release/v4.0.1.11`)

<!-- SPDX-License-Identifier: Apache-2.0 -->

本目录保存用于 `bk_avdk_smp`（`release/v4.0.1.11`，peeled commit `584b947920c414230f9909375f008e7d6a2c6c6b`）的只读增量补丁集合。所有补丁均按 `manifest.yaml` 顺序与 SHA-256 校验后施加到临时工作区 `.build/sdk/bk_avdk_smp`，不修改上游原始仓库。

> **注意**：`prebuilt/manifest.yaml` 通过 `sdk_patches_manifest_sha256` 锁定本目录 `manifest.yaml` 的摘要。增删或修改任何 `.patch` 文件前，必须同步规划预编译库的重新发布。

## 许可与上游归属

- 本目录中的补丁文件及脚本遵循仓库根协议 **Apache-2.0**。
- 目标修改文件归属上游 [bekencorp/bk_avdk_smp](https://github.com/bekencorp/bk_avdk_smp) 及其内置 CherryUSB（Apache-2.0）与多媒体组件。

## 补丁说明与使用限制（共 15 项）

### USB Host 4G CDC-ECM 与 MUSB 稳定性（0001–0005）
1. `0001-usb-build-enable-cdc-ecm.patch`：在 `bk_usb` 中接入 `CONFIG_USBH_CDC_ECM` 与 `CONFIG_USB_HOST_FIFO_LAYOUT_4BULK`（默认均关闭，不影响其他工程）。
2. `0002-usb-musb-urb-lifetime.patch`：修复 MUSB Host 端口 URB 生命周期、slot owner 取消、disconnect submit gate、短包 pipe 复用及 RISC-V bridge 看门狗恢复。
3. `0003-usb-musb-4bulk-fifo.patch`：启用 `CONFIG_USB_HOST_FIFO_LAYOUT_4BULK=y` 时分配 4 个 MPS-512 bulk slot（ECM IN/OUT + AT IN/OUT），并拒绝 1024B bulk endpoint。**限制：该布局与 UVC/UAC 大等时端点互斥。**
4. `0004-usb-cdc-ecm-lwip-teardown.patch`：使用 `netifapi_*` 保证 lwIP 线程安全、支持 disconnect 反向回滚、并在 RX 路径使用 32B 对齐的 PSRAM custom pbuf。
5. `0005-usb-cdc-ecm-no-string-descriptor.patch`：为无 MAC 字符串描述符的 4G 模组生成 locally administered MAC（`02:00:5E:00:00:<dev_addr>`），并将 connection notification 改为有限等待。

### USB CDC-NCM / CarPlay 与多媒体显示/解码（0006–0012）
6. `0006-usb-host-apple-carplay-ncm.patch`：启用 `CONFIG_USBH_CDC_NCM` 与 `CONFIG_USBH_APPLE_CARPLAY`（由示例 `defconfig.fragment` 按需开启），支持 iPhone NCM 枚举与端点分配。
7. `0007-h264d-zerocopy-skip-nv12-flush-dcache.patch`：为 H.264 零拷贝硬件解码器的 NV12 输出帧池避免每次多余的整帧 D-cache flush，仅在分配/切换边界维护缓存一致性。
8. `0008-hx8399c-panel-fps-30.patch`：将 HX8399C `1080x1920` MIPI-DSI 屏默认帧率由 36 fps 调整为 30 fps，降低 DPU 扫描 PSRAM1 带宽占用约 17%（约 75 -> 63 MB/s）。**注意：属于全局驱动常量调整，若其他工程需要 36 fps 需按需覆盖。**
9. `0009-usb-musb-ncm-rx-stability.patch`：加固 CherryUSB `usbh_cdc_ncm` RX 循环与 MUSB NCM 接收状态处理，避免异常 NTB 长度导致的 RX 卡死。
10. `0010-usb-device-uac-hid-musb-fifo.patch`：在 `bk_usb` 接入 `CONFIG_USBD_UAC` / `CONFIG_USBD_HID` 编译项及 MUSB Device FIFO 分配（用于 `key_mate` USB 复合键麦设备）。
11. `0011-vp-h264-zerocopy-bframe-disp-depth.patch`：调整 `bk_video_player` H.264 零拷贝解码器 HD 显示重排深度（`VP_H264_FZC_DISP_DEPTH_HD=4`）与非阻塞出队超时，避免带 B 帧视频卡顿与丢帧。
12. `0012-vp-video-decode-keep-idr-drop-active.patch`：修复 `bk_video_player` 音视频同步追帧逻辑，在等待下一个 IDR 关键帧期间保持 `uniform_drop_active`，防止过早退出追帧导致花屏。

### Wi-Fi 802.11 Action 帧过滤与跨核 IPC（0013）
13. `0013-wifi-ipc-filter-config-and-rx-action.patch`：在 AP↔CP Wi-Fi IPC 中透出 `bk_wifi_filter_set_config()` / `bk_wifi_filter_get_config()`、修复 `bk_wifi_filter_register_cb(NULL)` 未真正注销 CP 回调的问题；在 CP 侧 `wifi_filter_set_config()` 启用 `rx_action` 时打开 `NXMAC_ACCEPT_OTHER_MGMT_FRAMES_BIT | NXMAC_ACCEPT_OTHER_BSSID_BIT | NXMAC_ACCEPT_BROADCAST_BIT`；修复 CP 侧 `bmsg_tx_raw_handler()` 无 monitor VIF 时回退活动 VIF（`rwm_first_vif_idx()`）、无活动 VIF 早退、改用 `alloc_skb_for_tx_mgmt()` 避免 `rwnx_start_xmit_mgmt` 异常路径 `vPortFree_cm` 崩溃及 OOM 泄漏；并在 `wifi_netif_vif_to_netif_type()` 中静默处理 `VIF_MONITOR` 避免 monitor 模式刷屏 `unknow netif type`。

### BLE 配网断开后重开广播（0014）
14. `0014-ble-boarding-rearm-adv-on-disconnect.patch`：修复 `ble_boarding` 服务在手机断开 BLE（`BLE_5_DISCONNECT_EVENT`）后不重新开启广播的问题（此前只要手机断开，设备在重新调用 `wifi_boarding_adv_start()` 前无法再被扫描到）。补丁在 `ble_boarding_adv_start()` / `ble_boarding_adv_start_with_scan_rsp()` 中缓存最近一次广播载荷，`ble_boarding_adv_stop()` 清空缓存以禁用自动重启，并在断开事件里通过一个专用工作线程（先清理残留广播活动，再重新下发缓存的广播数据）重新开启广播。只影响启用 `ble_boarding`（`CONFIG_BLE`）的工程；`ble_boarding_adv_only_start_csi()` 不经过缓存路径，行为不变。

### 重连成功时同样持久化凭据（0015）
15. `0015-save-credentials-on-reconnect-success.patch`：`bk_nw_pro_netif_event_cb()` 在拿到 IPv4 时，仅当 SDK 状态仍为 `RUNNING` 才调用 `save_network_auto_restart_info()` 保存凭据；而手机在设备已在线或认证失败后重新下发凭据，SDK 状态已不是 `RUNNING`，成功后走 `RECONNECT_SUCCEED` 分支且不落盘，导致断电重启后无法用新凭据自动重连。补丁在 `RECONNECT_SUCCEED` 分支同样保存一次凭据，使所有成功拿到 IP 的路径都能在重启后自动重连（开机自连时重复保存相同内容，无副作用）。
