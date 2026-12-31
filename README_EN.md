# BK Open Framework

[简体中文](README.md) | **English**

[![License: Apache-2.0](https://img.shields.io/badge/License-Apache--2.0-blue.svg)](LICENSE)
[![Optional CarPlay: GPL-3.0](https://img.shields.io/badge/bk__carplay-GPL--3.0--or--later-orange.svg)](components/bk_carplay/NOTICE)
[![Chips](https://img.shields.io/badge/Chips-BK7259%20%7C%20BK7258%20%7C%20BK7239N-brightgreen.svg)](#supported-boards)

An open-source embedded application framework for **Beken BK7259 / BK7258 / BK7239N** SoCs, designed as a **non-invasive overlay** on top of Beken Armino SMP (`bk_avdk_smp`) and standalone `bk_idk`.

## Why BK Open Framework?

| Native Armino SDK Pain Point | BK Open Framework Solution |
| --- | --- |
| Board pinouts & Kconfig coupled with application logic | `Board × Example` overlays + SHA-pinned `platforms/*.yaml` + minimal `sdk_patches/` |
| Slow hardware-only debug loop for business logic | Host-first `posix_sim` CTest (`-Werror`, ASan/UBSan) + hardware-free `./tools/bk preview` |
| Limited reusable ecosystem packages & end-to-end references | `bk_esp_compat` (ESP-IDF v5 shim) + 21 real-hardware examples (Bring-up, 4G, NPU, LVGL, AI, CarPlay) |
| Repetitive Docker/CMake/flash commands & noisy build logs | Unified `./tools/bk` CLI (incremental builds, `bk doctor`, bounded serial logs) + `AGENTS.md` |

## 1-Minute Quick Start (No Hardware / No Docker)

Requires `Python 3`, `cmake >= 3.20`, and a C11 compiler (`gcc`/`clang`):

```bash
git clone https://github.com/lierda-iot/bk-open-framework.git
cd bk-open-framework

./tools/bk test --host-only
./tools/bk preview --emotion sheet
```

## Build Target Firmware (4 Steps)

> Windows PowerShell users can run Docker-based builds directly via `tools\bk.ps1` without installing WSL Ubuntu or local Python (see [`docs/getting-started-windows.md`](docs/getting-started-windows.md)).

1. **Prepare Docker**: Pull the official compile base image `bekencorp/armino-idk:1.5` (`docker pull bekencorp/armino-idk:1.5`). The first BK7239N (`bk7239n_wf29`) firmware build automatically creates the local compile image `bk-open-framework/armino-idk-deps:1.5` (official image + `xxd` + `pandas`; ~84 MB extra over the shared base layer; BK7259 / BK7258 Armino SMP builds use the base image directly). Non-build commands and tests automatically build and use the host tools image `bk-open-framework/armino-host:24.04` (Ubuntu 24.04 + Python 3.12 + CMake 3.28 + gcc 13 + libopus-dev + binutils-arm-none-eabi). No host ARM cross-compiler is required (BK7259 uses ARM GCC 14.3.1; BK7258/BK7239N use ARM GCC 10.3.1 inside the build container).
2. **Setup Python & check environment** (requires >= 30 GB free disk for Docker images, SDK checkouts and build cache):
   ```bash
   python3 -m venv .venv && . .venv/bin/activate
   python -m pip install -r requirements.txt
   ./tools/bk doctor
   ```
3. **Fetch locked upstream SDK** (public GitHub repo, shallow clone by default):
   ```bash
   ./tools/bk fetch --profile bk7259_minimal
   # For BK7258:  ./tools/bk fetch --profile bk7258_ai_kit
   # For BK7239N: ./tools/bk fetch --profile bk7239n_wf29
   ```
4. **Build & flash**:
   ```bash
   # BK7259 / BK7258 (Armino SMP layout):
   ./tools/bk build --board bk7259_robot --example audio_player

   # BK7239N (bk7239n_wf29) uses the standalone bk_idk layout:
   ./dbuild.sh --board bk7239n_wf29 --example hello_world
   # On Windows PowerShell, build any board with tools\build.ps1:
   # powershell -ExecutionPolicy Bypass -File tools\build.ps1 -board bk7239n_wf29 -example hello_world

   # Flash via browser: https://connect.aclsemi.com/download (select all-app.bin @ 0x0)
   # Or via CLI on Linux / macOS / WSL (requires bk_loader):
   ./tools/bk device flash --port <PORT>
   ./tools/bk device logs --port <PORT> --duration 15 --expect "PASS:"
   ```

> **Prebuilt components (`bk_net_diag`, `bk_net_mgmt`)**: This repository bundles static libraries (`components/<comp>/prebuilt/<soc>/lib<comp>.a` + `abi_manifest.json`) for BK7259 / BK7258 / BK7239N in-tree, ready to build out of the box without extra downloads. Public headers and build glue (`CMakeLists.txt`, `Kconfig`, `exports.sym`) are Apache-2.0; the prebuilt `.a` binaries are **closed-source proprietary** under `LicenseRef-Lierda-Binary-1.0` (see [`prebuilt/LICENSE-PREBUILT`](prebuilt/LICENSE-PREBUILT)), with no source code provided.

> **Windows option 1 (Docker Desktop, no WSL Ubuntu and no host Python)**: run from PowerShell in the repository root:
> - Build: `powershell -ExecutionPolicy Bypass -File tools\build.ps1 -board <board> -example <example>`
> - Other CLI commands: `powershell -ExecutionPolicy Bypass -File tools\bk.ps1 <command> ...`
> - Tests: `powershell -ExecutionPolicy Bypass -File tools\test.ps1`
> - `device ports/flash/logs` are not supported through Docker Desktop on Windows (Windows `COMx` ports cannot be exposed to Linux containers). Flash manually with BKFIL (desktop app or BKFIL Web) and view logs with a serial terminal; `device crash-decode` works normally.
> - **BKFIL version note**: for BK7239N / WF29 on Windows, use BKFIL 4.0.2's bundled `bk_loader.exe` with `--reset_type 1`: `bk_loader.exe download -p COM4 -b 1500000 --reset_type 1 -r -i all-app.bin`. The older `bk_loader` 2.1.11 may fail with `GetBus fail`; BKFIL GUI 4.0.2 is recommended as well.

## Supported Boards

| `--board` | SoC / Memory | Highlights | Reference Examples |
| --- | --- | --- | --- |
| `bk7259_robot` | BK7259 · 32 MB PSRAM / 8 MB Flash | MIPI DSI `320×385` touch LCD, dual DMIC + PA, CSI camera, SD-NAND, UART 4G | `display_lvgl`, `audio_player`, `face_recognition`, `xiaozhi_robot`, `key_mate`, `video_push` |
| `bk7259_qfn128b_evb_v1` | BK7259 · 32 MB PSRAM / 8 MB Flash | USB-A Host (VBUS control), Wi-Fi / BLE EVB | `wifi_scan`, `usb_4g_ecm`, `carplay` |
| `bk7239n_wf29` | BK7239N · 4 MiB Flash / 512 KB SRAM | WF29A DK01 (`bk_idk` standalone), KEY1/LED1, UART, dual-band Wi-Fi 6 + BLE 5.2 | `hello_world`, `gpio_led_blink`, `uart_echo`, `wifi_scan`, `peripheral_control`, `lan_device`, `ble_wifi_provision`, `ch390_eth` |
| `bk7258_ai_kit` | BK7258 · QFN88 | Dual QSPI `160×160` LCD, DVP camera, NFC, G-Sensor, USB 4G | `peripheral_control`, `usb_4g_ecm` |

See [`examples/README.md`](examples/README.md) for the complete categorized catalog of all 21 examples, and [`README.md`](README.md) / [`docs/architecture.md`](docs/architecture.md) for full documentation.

## License & Compliance

- **Core framework and Apache-2.0 components/examples**: **Apache-2.0** (see [`LICENSE`](LICENSE) and [`NOTICE`](NOTICE)).
- **Optional `components/bk_carplay` & `examples/carplay`**: **GPL-3.0-or-later**, isolated via opt-in `-DBK_OF_ENABLE_GPL_CARPLAY=ON` on Host and only injected on Target when building `examples/carplay` (see [`components/bk_carplay/NOTICE`](components/bk_carplay/NOTICE)).
- **Closed-source prebuilt components (`bk_net_diag`, `bk_net_mgmt`)**: public headers and build glue are Apache-2.0; the `.a` libraries under `components/*/prebuilt/` and `prebuilt/archives/` are proprietary binaries under `LicenseRef-Lierda-Binary-1.0` (see [`prebuilt/LICENSE-PREBUILT`](prebuilt/LICENSE-PREBUILT)), provided without source code and not OSI-approved. They must not be linked into redistributed GPL-3.0-or-later firmware.
- **Trademarks**: Apple, CarPlay, AirPlay, iAP2, MFi, and iPhone are trademarks of Apple Inc.; Espressif, ESP-IDF, and ESP-NOW are trademarks of Espressif Systems; Beken and Armino are trademarks of Beken Corporation; Agora is a trademark of Agora, Inc. This project is an independent open-source effort with no official affiliation or endorsement.
