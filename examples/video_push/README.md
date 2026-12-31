# 示例：扫码 / 局域网网页视频推送与在线播放 (`video_push`)

实现「扫码 / 局域网网页推送」在线视频播放完整链路：设备接入 Wi-Fi 后在 `bk7259_robot` 屏幕显示推送二维码，手机扫码打开设备托管网页，粘贴 MP4 直链（或含 MP4 直链的分享文案，设备会自动提取链接）并投屏；设备通过 `bk_http_vfs` 分块拉流并挂载虚拟文件，驱动 `bk_video_player`（硬件 H.264 + AAC 音频）解码播放，支持手机端进度/暂停/跳转/音量控制与本机触控退播、重配网。

## 适用板卡

- **目标板卡**：`bk7259_robot`（MIPI DSI `JD9855` `320×385` 屏，横屏 `385×320` 显示）
- **Host 仿真**：支持 `bk_http_vfs` / `bk_video_push` CTest 单元测试与 localhost HTTP 端到端测试

## Host 端编译与测试

```bash
./tools/bk test --host-only --filter "test_http_vfs|test_video_push|example_video_push"
```

## 目标板编译与烧录（`bk7259_robot`）

```bash
# 首次构建（修改 defconfig.fragment / 新增组件时）
./tools/bk build --board bk7259_robot --example video_push --clean

# 日常增量构建
./tools/bk build --board bk7259_robot --example video_push
```

## HTTPS 与证书校验

默认 `CONFIG_BK_OF_HTTP_VFS_ALLOW_INSECURE_TLS=n`：`https://` 视频源必须通过服务器证书校验；示例未内置浏览器根证书库，默认只能直接播放 `http://` 局域网直链。如需在本地演示中播放任意第三方 HTTPS CDN 源，可在 [`app/defconfig.fragment`](app/defconfig.fragment) 中把该项改为 `y`（跳过证书校验，仅限演示/受信网络，生产固件请配置 CA 并保持为 `n`）。

## 常用串口命令（AP 侧 `ap_cmd`）

> **注意**：`ap_cmd` 必须带子命令（例如 `ap_cmd <subcommand>`）。

| 命令 | 说明 |
|---|---|
| `ap_cmd wifi <ssid> [psk]` | 连接指定 Wi-Fi 并保存凭证 |
| `ap_cmd play <url>` | 直接播放指定 MP4 直链 |
| `ap_cmd push_stop` | 停止当前视频播放并返回二维码待机页 |
| `ap_cmd push_info` | 查看设备 IP、端口、配对码、httpfs 缓存统计与剩余堆内存 |
| `ap_cmd push_reset_token` | 轮换配对码并刷新屏幕二维码 |
