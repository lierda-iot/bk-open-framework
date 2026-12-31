---
name: bk-device-verify
description: Flash built BK7259/BK7258 firmware with bk_loader, observe 115200 UART boot logs and ap_cmd interactive CLI output, verify example PASS markers, and decode crash PC addresses with arm-none-eabi-addr2line. Use for live hardware flashing, serial diagnosis, or crash stack decoding. Do not use for Host-only tests or Docker builds.
---

# BK Device Flash & Serial Verification

Use this workflow when flashing a real BK7259/BK7258 board, verifying runtime behavior over UART, or decoding a target crash dump.

## 1. Confirm artifact and serial port first

1. Discover available USB serial ports via `./tools/bk device ports` (do not guess when multiple USB-serial devices are attached):
   ```bash
   ./tools/bk device ports --json
   ```
   If no board is attached or `bk_loader` is unavailable, stop and report that hardware verification is blocked rather than simulating results.
2. Confirm the firmware binary matches the intended `Board x Example` or Profile (`./tools/bk device flash` defaults to the latest `./tools/bk build` artifact, or accepts explicit `--bin <path>`):
   - `Board x Example` / `usb_4g_ecm`: `.build/sdk/bk_avdk_smp/build/<chip>/app/package/all-app.bin`
   - `minimal` profile: `external/bk_avdk_smp/build/bk7259/app/package/all-app.bin`
   - `robot` profile: `external/bk_avdk_smp/build/bk7259/beken_robot/package/all-app.bin`

## 2. Flash firmware

Preview or execute flashing through `./tools/bk device flash` (wraps `bk_loader download -b 1500000 -r --reset_type 3` and archives logs in `.bk-runs/device/`):

```bash
# Preview exact bk_loader command without writing flash
./tools/bk device flash --port <SERIAL_PORT> --dry-run

# Flash latest built artifact (or pass --bin <PATH_TO_ALL_APP_BIN>)
./tools/bk device flash --port <SERIAL_PORT>
```

Check that `./tools/bk device flash` exits `0` (`BK DEVICE FLASH: OK`) before proceeding to serial observation. If flashing fails to sync, confirm the serial port is not held open by another monitor process and retry with the board's download/reset sequence.

## 3. Bounded UART observation & `ap_cmd` interaction

Use `./tools/bk device logs` for bounded `115200` baud UART capture (never leave an unbounded interactive monitor hanging indefinitely):

```bash
# Wait up to 15s for the example PASS marker and optionally send ap_cmd lines
./tools/bk device logs --port <SERIAL_PORT> --duration 15 \
  --cmd "ap_cmd prov_status" \
  --expect "PASS: example"
```

- AP-side interactive CLI commands use the prefix `ap_cmd <cmd>` (documented in `examples/<name>/README.md`).
- Full ANSI-stripped UART logs are stored under `.bk-runs/device/latest/serial.log`.
- Compare observed logs against the concrete expected markers in `examples/<name>/README.md`.

## 4. Crash stack decoding

When UART logs report a crash PC / backtrace address:
1. Locate the matching unstripped `app.elf` from the exact same build (for workspace builds: `.build/sdk/bk_avdk_smp/build/<chip>/app/<chip>_ap/app.elf` or the archived debug artifact for released binaries).
2. Decode addresses via `./tools/bk device crash-decode` (uses local `arm-none-eabi-addr2line` when present, or falls back to `bekencorp/armino-idk` Docker):
   ```bash
   ./tools/bk device crash-decode --elf <PATH_TO_APP_ELF> --pc <PC_HEX_1> <PC_HEX_2>
   ```
3. Never mix an `app.elf` from a different build or commit with a crash address; verify the build timestamp / binary match first.

## 5. Reporting requirements

Always report concrete observed facts:
- exact board model, example/profile, and firmware binary path,
- serial port used and whether `bk_loader` succeeded,
- verbatim key boot/PASS/error log lines (or decoded `addr2line` frames),
- and any checks that could not be completed on hardware.
