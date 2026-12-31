---
name: bk-low-noise-build
description: Run low-noise BK7259/BK7258 Docker firmware builds via ./tools/bk build with archived logs, safe incremental-vs-clean selection, and bounded failure inspection. Use for target firmware builds, compile/link/Kconfig/Docker failure diagnosis, and verifying all-app.bin output. Do not use for Host-only CTest runs, board flashing, or serial log capture.
---

# BK Low-Noise Firmware Build

Use `./tools/bk build` (wrapper over `./dbuild.sh`) as the default target firmware build path so verbose Docker/CMake/GCC output is archived under `.bk-runs/build/` instead of flooding context.

**Windows hosts (Docker Desktop, no WSL Ubuntu)**: run the same build from the repository root in PowerShell: `powershell -ExecutionPolicy Bypass -File tools\build.ps1 -board <board> -example <example> [-clean|-incremental]`. The script mounts the repo at `/work/framework`, keeps `.build` in a per-repo Docker named volume (`bk-framework-build-<hash>`, ext4 in the Docker VM), copies `all-app.bin` back to `.build\sdk\bk_avdk_smp\build\<chip>\app\package\all-app.bin`, and supports `-explore` to open a shell with that volume mounted. For standalone `bk7239n_wf29` the same entry runs `./dbuild.sh --board bk7239n_wf29 --example <example>` inside the container (using the local extension image `bk-open-framework/armino-idk-deps:<official-image-tag>` = official image + `xxd` + `pandas`, built automatically on first BK7239N build from `tools\docker\Dockerfile.armino-idk-deps`; BK7259/BK7258 use the official image directly) and copies the artifact back to `.build\bk7239n_wf29\work\project\<example>\build\bk7239n\<example>\package\all-app.bin`. `--profile robot` still builds in place under `external\bk_avdk_smp` (not volume-accelerated).

**Standalone layouts are the exception**: boards whose platform manifest uses `project_layout: armino_standalone` (for example `bk7239n_wf29`, built on the official `bk_idk` SDK) are not supported by `./tools/bk build`. Build them directly with `./dbuild.sh --board bk7239n_wf29 --example <example>` and follow the flashing instructions in `boards/bk7239n_wf29/README_CN.md`. The script reuses a fixed workspace under `.build/bk7239n_wf29/work`: repeated builds of the same example are incremental automatically, while switching example or changing board/example config or SDK patches triggers a clean rebuild (`--clean` forces clean, `--no-clean-build` requests incremental only when the workspace fingerprint matches).

## 1. Pre-build checks

1. Inspect locked profiles and manifests dynamically instead of assuming SDK commits:
   ```bash
   ./tools/bk list-profiles
   ./tools/bk doctor --profile <profile> --sdk-dir external/bk_avdk_smp
   ```
2. For `bk7258*` boards, ensure the matching profile checkout (for example `external/v311/bk_avdk_smp`) is fetched via `./tools/bk fetch --profile <board_profile>`.
3. If sealed components (`components/bk_net_diag`, `components/bk_carplay`) are sourceless in the current checkout, verify prebuilt libraries are fetched via `./tools/bk fetch-prebuilt`.

## 2. Choose incremental vs clean build

- **Default (`./tools/bk build --board <board> --example <example>`)**:
  - Automatically reuses `--no-clean-build` (~10–15s) when `.build/sdk/bk_avdk_smp/.git` exists and the recorded target `(board, example, profile, config_mode)` matches the previous successful run.
  - Automatically runs a clean build on the first run or when switching board/example/profile.
- **Force incremental (`--no-clean-build` / `--incremental`)**:
  - Use when iterating only on C/H business logic under `components/`, `product_components/`, or `examples/` for the same already-configured target workspace.
- **Force clean (`--clean`)**:
  - Required after modifying `defconfig.fragment`, `Kconfig`, `boards/*/partitions/`, or `sdk_patches/` so `sdkconfig.h` and patches regenerate cleanly.

Example commands:
```bash
# Board x Example build (defaults --config-mode to 'on')
./tools/bk build --board bk7259_robot --example audio_player

# Explicit full rebuild after Kconfig / defconfig / patch changes
./tools/bk build --board bk7259_robot --example audio_player --clean

# Machine-readable summary
./tools/bk build --board bk7259_qfn128b_evb_v1 --example wifi_scan --json
```

## 3. Progressive failure diagnosis

Do not re-run raw `./dbuild.sh` or dump full logs first. Inspect the stored `clean.log` progressively:

```bash
# Re-read concise summary and earliest root-cause excerpt
./tools/bk build-inspect --run latest

# Search targeted lines with bounded context
./tools/bk build-inspect --run latest --grep "undefined reference|error:" --context 4

# Read full clean.log only when bounded grep is insufficient
./tools/bk build-inspect --run latest --full
```

## 4. Upstream SDK patch discipline

- Never treat direct edits under `.build/sdk/bk_avdk_smp/` as a final deliverable.
- If a fix requires modifying upstream SDK files, capture it as a minimal patch under `sdk_patches/bk_avdk_smp/patches/`, update `sdk_patches/bk_avdk_smp/manifest.yaml`, validate with:
  ```bash
  python3 tools/sdk_patch/apply_sdk_patches.py --manifest sdk_patches/bk_avdk_smp/manifest.yaml --validate-only
  ```
  and verify with one `--clean` build.

## 5. Exit criteria

Treat a build as successful only when `./tools/bk build` exits `0` and prints `BK LOW-NOISE BUILD: OK`. Report:
- build mode (`clean` or `incremental`) and elapsed time,
- warning count,
- `all-app.bin` artifact path, size, and SHA-256 prefix (when produced),
- `clean.log` path,
- and explicitly note that target compilation does not substitute for on-board verification.
