# Changelog

All notable changes to `bk-open-framework` will be documented in this file.

The format is based on [Keep a Changelog](https://keepachangelog.com/en/1.1.0/).

## [Unreleased]

### Changed
- `examples/video_push`: portal and URL validation now accept direct `.mp4` URLs only (`ok_hosts: ["*.mp4"]`), with tests and README updated.
- Fonts: regenerated LVGL font assets from OFL-licensed Noto Sans SC Regular / Noto Sans Bold; added `tools/fonts/` regeneration script, `OFL-1.1.txt` and `NOTICE` attribution.
- `components/bk_net_diag`, `components/bk_net_mgmt`: public headers remain Apache-2.0; prebuilt `.a` libraries and `prebuilt/archives/*.tar.gz` are distributed under `LicenseRef-Lierda-Binary-1.0` (`prebuilt/LICENSE-PREBUILT`, copied into each archive); updated `prebuilt/manifest.yaml`, `README.md`, `README_EN.md`, `NOTICE`, `CONTRIBUTING.md` and component READMEs.
- `components/bk_carplay` / `examples/carplay`: authentication is provided externally only; no credentials or test keys ship in the repository.

### Fixed
- `examples/face_recognition`: SoftAP demo uses an explicit demo credential and rejects empty passwords at startup.
- `tools/tests/test_architecture_doc.py`, `tools/tests/test_sdk_patch.py`: synced fixtures with current architecture wording and 15-patch manifest.

## [0.3.0] - 2026-12-28

### Added
- **Multi-network management & in-component prebuilt delivery (`bk_net_mgmt` & `bk_net_diag`)**:
  - Added `components/bk_net_mgmt` (Wi-Fi STA + 4G USB ECM/UART NIC link quality scoring, automatic failover, DNS sync, and Wi-Fi preferred failback) collaborating with `bk_net_diag` (`SO_BINDTODEVICE` TCP/ICMP probes), plus optional legacy `lsd_net_mgmt.h` migration shim.
  - Upgraded `prebuilt/manifest.yaml` to multi-SoC `schema_version: 2` (`bk7259` / `bk7258` / `bk7239n`) and bundled verified `libbk_net_diag.a` / `libbk_net_mgmt.a` + `abi_manifest.json` directly under `components/<comp>/prebuilt/<soc>/`.
- **BK7239N / WF29A DK01 support**:
  - Added the `bk7239n_wf29` platform profile (official standalone `bk_idk` layout), board definition under `boards/bk7239n_wf29/` (`board.yaml`, `pins.h`, `defconfig`, partition table) and the `hello_world`, `gpio_led_blink`, `uart_echo` examples; `wifi_scan` is reused on this board.
  - Extended `tools/bk` (`fetch`/`doctor`/build guard routing), `tools/bk_manifest.py` and `tools/bk_fetch.py` for `armino_standalone` profiles; added `tools/tests/test_wf29.py` and `tools/sdk_patch/build_bk7239n.sh`. Target builds use `./dbuild.sh --board bk7239n_wf29 --example <name>` (or `tools\bk.ps1 build` on Windows).
  - `build_bk7239n.sh` / `dbuild.sh`: BK7239N builds reuse a fixed workspace under `.build/bk7239n_wf29/work` (auto incremental for the same example, auto clean on target/config/patch change, explicit `--clean` / `--no-clean-build`), eliminating per-build SDK clones and leftover `run.*` directories.
  - Documented DK01 hardware pinout/resources, build, flashing and example compatibility in `boards/bk7239n_wf29/README_CN.md`, corrected KEY1 to GPIO1 (active-low, shared with UART1 RX) in `pins.h`/`board.yaml`/tests, split detailed Windows PowerShell / WSL2 setup instructions into `docs/getting-started-windows.md`.
- **Network management & prebuilt delivery**: added `bk_net_mgmt` (multi-Wi-Fi/4G quality scoring, automatic failover, DNS synchronization and Wi-Fi-first switchback with `lsd_net_mgmt` compatibility shim), extended `bk_net_diag`/prebuilt packaging to `bk7259` / `bk7258` / `bk7239n` (prebuilt manifest schema v2).
- **Windows Docker workflow**: added `tools/bk.ps1`, `tools/test.ps1`, `tools/build.ps1` support with two-image split (local compile image `bk-open-framework/armino-idk-deps` = official image + `xxd` + `pandas`; host tools image `bk-open-framework/armino-host:24.04`), and documented manual BKFIL flashing/serial logs limitation on Windows.

### Fixed
- **Build & SMP portability**: `hello_world` now calls `user_app_main()` directly from `main()` and logs via `BK_LOGI`, so it runs on BK7259/BK7258 SMP AP as well as single-core `bk_idk`; `prepare_sdk_workspace.sh` only validates prebuilt ABI macros for components enabled in the active defconfig, avoiding false `bk_net_diag` / `CONFIG_IPV6` mismatch on unrelated examples.
- **Audit Hardening (Embedded Runtime, SDK Patches, GPL-3.0 Compliance & CI)**:
  - `bk_esp_compat` & `bk_port`: aligned `bk_port_sem_create()` `INT_MAX` bound across Host/BK7259 and fixed `UINT32_MAX` failures in `xTaskCreate()` / `uart_driver_install()`; converted `bk_esp_queue` ring protection to critical sections and blocked mutex calls in `*FromISR` paths; deduplicated Armino task slot registration and freed self-exiting tasks; bounded `heap_caps_aligned_alloc` tracking table failure, blocked unsafe `heap_caps_realloc` OOB reads, routed Armino `MALLOC_CAP_SPIRAM` to PSRAM, locked NVS index operations, and implemented real critical-section locking + `GPIO_INTR_DISABLE`/`GPIO_INTR_ANYEDGE` handling in `bk_esp_gpio`.
  - `bk_xiaozhi` / `bk_carplay` / `bk_http_vfs` / `bk_video_frame_pool` / `bk_core_event` / `bk_net` / `bk_modem_ecm`: serialized `bk_ws_transport` `close_stream()` under `io_lock` and bounded `stream_read_exact()` deadline; checked all `bk_cp_video_queue` mutex lock return values; blocked 30x loopback/link-local SSRF redirects and added optional `ca_pem` verification in `bk_http_tiny`; removed post-invalidate CPU `memset` in `bk_video_frame_pool`; added inflight-handler sync on `bk_event_unsubscribe` and multi-waiter drain on `bk_event_loop_deinit`; added full HTTP request framing + atomic listen-FD close + generic portal copy in `bk_softap_prov`; replaced `CLOCK_REALTIME` condvar in `modem_at.c` with monotonic `bk_port_sem_t`; added CRLF/status bounds checks in `bk_xiaozhi_ota`; unified cross-SoC target guards to `BK_OF_TARGET_BUILD`.
  - `sdk_patches`: removed hard-coded GPL `bk_cp_ntb16_parse()` call from Apache-2.0 patch `0006` and added RX thread exit handshake on NCM disconnect; guarded `INVALID_VIF_IDX` and `argc`/`args[0]` bounds in patch `0013` (15 patches validated).
  - Open-source compliance & CI: shipped GPL-3.0-or-later `bk_carplay` as full source (never as a sourceless prebuilt archive), added canonical `components/bk_carplay/COPYING` and `THIRD_PARTY_NOTICES.md`, excluded firmware that combines GPL `carplay` with proprietary SDK binaries from Releases, added vendored `managed_components` and CherryUSB attributions to root `NOTICE`, cleaned upstream GitLab CI files from `espressif__esp-modbus`, added `tree_sha256` verification to `bk_esp_registry.py`, added `--no-probe` clean production build mode to `dbuild.sh`/`probe.sh`, auto-discovered components in `prepare_sdk_workspace.sh` with macOS `shasum` fallback, isolated `bk_loader` `cwd` to run dir, added `requirements.txt`, pinned Docker image digest, and added BK7258 CI build coverage.
- **Runtime & Memory Safety**:
  - `bk_modem_uart`: moved `parse_one_line()` scratch buffers off 4 KB RX task stack onto heap; eliminated stack use-after-return in UART NIC NAT/SPIC handshake; activated `modem->mutex`; guarded NIC RX callback teardown with inflight refcount; validated IPv4 literal against AT command injection.
  - `bk_net` (`bk_softap_prov`): fixed `handle_scan_route()` JSON buffer overflow, `send_http_resp()` short-write truncation, stack semaphore UAF in Wi-Fi scan callback, and stop-sync race.
  - `bk_ota`: guarded `offset + len` unsigned overflow, rejected re-entrant `bk_ota_begin()`, and restored `media_quiesce_fn(false)` on CRC/signature failure.
  - `bk_http_vfs` & `bk_net_diag`: guarded chunked-hex & cache-size integer overflows, blocked HTTP CRLF header injection, stripped `Cookie` header on cross-host redirects, moved ~5 KB HTTP check buffers off stack, and replaced `inet_ntoa()`.
  - `bk_carplay`: fixed `airplay_bplist_get_bool()` type check (`info.type != 1U`), fixed RTSP server stop-semaphore UAF, guarded H.264 prefix overflow + 128 B tail D-cache flush, and guarded `heap_caps_realloc()` against unknown allocations.
  - `bk_xiaozhi`: coalesced WebSocket frame header + payload for atomic sends under `io_lock` with mbedTLS `WANT_WRITE`/`WANT_READ` backoff; guarded `mbedtls_ssl_close_notify()` until BIO is bound in `bk_xiaozhi_ota`.
  - `bk_video_push`: checked all mutex lock return values, invoked `on_urgent_cmd` outside `srv->lock` to prevent self-deadlock, moved 2 KB command struct off HTTP task stack, and bounded JSON int parsing.
  - Examples (`xiaozhi_robot`, `face_recognition`, `video_push`, `key_mate`): fixed handle-swap destroy order, MJPEG pending-client FD leak, unchecked player mutex locks, odd-width NV12 chroma boundary read, `km_mic` RTOS task priority direction, and DMA buffer D-cache clean before start.
- **Core Base Layer**:
  - Added canonical target build macros (`BK_OF_TARGET_ARMINO` / `BK_OF_TARGET_BUILD`) and fixed inverted `usb_modem_at.c` target macro guard.
  - Added cross-platform counting semaphores (`bk_port_sem_*`), cache-line tail padding, `psram_cache_malloc` routing with alloc-time D-cache invalidation, atomic double-free guard, and lock-free ISR/SMP-safe 64-bit monotonic time in `bk_port`.
  - Replaced 1 ms busy-wait polling in `bk_core_event` with multi-producer semaphore wakeups and guarded `bk_event_loop_deinit()` against worker self-join deadlock.
  - Added append-log compaction (GC) including >50% single-key atomic overwrite, pre-commit RAM entry allocation, and decrypt error checking in `bk_kv_storage`.
  - Fixed ESP-IDF `nvs_get_blob(..., NULL, &len)` size-query contract, added FreeRTOS-safe critical-section locking and include-order fix in `bk_esp_compat` / `bk_esp_i2c`, and declared `PRIV_REQUIRES driver`.
  - Gated `bk_http_vfs` and `bk_xiaozhi` on `VFS` / `PSA_MBEDTLS`, and gated `bk_carplay` private SDK dependencies when `CONFIG_BK_OF_CARPLAY_ENABLE=n` so BK7258 (`v3.1.1.10`) builds cleanly.
- **Build, Tooling & Board Configs**:
  - Fixed `tools/bk_fetch.py` clobbering `external/bk_avdk_smp` when fetching `bk7258_ai_kit` (now isolated under `external/v311/bk_avdk_smp`).
  - Unified `probe.sh` clean and incremental `PROJECT_DIR` under `.probe_work/<profile>` so `--no-clean-build` works immediately after a clean build, and added config/Kconfig/patch fingerprinting to `tools/bk_build.py`.
  - Added flash subprocess timeout (`--timeout`), $O(N)$ serial regex matching, and Apple Silicon Docker `--platform linux/amd64` fallback in `tools/bk_device.py`.
  - Cleaned `usb_4g_ecm`-only Kconfig options from `boards/bk7259_qfn128b_evb_v1/defconfig`, scoped GPIO32 conflict check and skipped candidate `*_ota.csv` injection in `prepare_sdk_workspace.sh`, reconciled `boards/bk7259_robot` metadata/docs, and documented all 13 SDK patches.
- **Tests & Governance**:
  - Fixed `test_bk7259_target_adapter.c` 2-arg `bk_dcache_addr_is_cacheable` ABI mismatch via shared stub header, upgraded RTOS thread/semaphore stubs to real async pthread primitives, and enabled `CONFIG_SOC_BK7259=1`.
  - Added `test_bk_port`, `SECURITY.md`, `CODE_OF_CONDUCT.md`, `CHANGELOG.md`, GitHub issue/PR templates, and `README.md` example-matrix sync validation.

## [0.2.0]

### Added
- Agent-native `./tools/bk` CLI (`test`, `build`, `build-inspect`, `preview`, `device`, `init-example`, `fetch-prebuilt`) and `.agents/skills/`.
- `examples/video_push`, `components/bk_http_vfs`, `components/bk_push_server`, and SDK patches `0011`–`0012`.
- `examples/key_mate` (USB UAC + HID composite mic/keyboard, BT HID host bridge, EVB Dual-SPI USB Low-Speed passive sniffer) and SDK patch `0010`.
- `examples/face_recognition` (Ethos-U65 NPU face lock + custom Chinese bitmap OSD + SoftAP 720p hardware JPEG stream).
- Dual-mode prebuilt `.a + .h` packaging for closed-source components (`prebuilt/`).
- `components/bk_net_diag` and `components/bk_modem_uart` (UART NIC data plane + lwIP netif bridge).

## [0.1.0]

### Added
- Initial `bk-open-framework` architecture with external locked SDK (`bk_avdk_smp` `release/v4.0.1.11` & `v3.1.1.10`), `Board x Example` overlays, Host ASan/UBSan CTest suite, `bk_modem_ecm`, `bk_ai_agent`, `bk_esp_compat`, and core hardware examples.
