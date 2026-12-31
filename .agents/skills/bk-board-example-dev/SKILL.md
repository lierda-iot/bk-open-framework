---
name: bk-board-example-dev
description: Create or update examples/, boards/, and reusable components in bk-open-framework while preserving Host/Target dual builds, posix_sim CTest coverage, Kconfig isolation, docs/architecture.md sync, and license boundaries. Use when scaffolding a new example, adapting board pins/defconfig, or adding a component. Do not use solely for flashing hardware or inspecting serial logs.
---

# BK Board, Component & Example Development

Follow `bk-open-framework`'s `Board x Example` decoupling and Host-first testability rules when adding or modifying code.

## 1. Scaffolding a new example

Use the built-in scaffolder instead of hand-copying boilerplate:

```bash
# Preview planned files without writing
./tools/bk init-example <name> --with-target-app --dry-run

# Generate examples/<name>/
./tools/bk init-example <name> --with-target-app
```

Rules for `<name>`: lowercase letters, digits, and underscores only (`^[a-z][a-z0-9_]{1,47}$`).

Then complete the two explicit registration steps:
1. **Host CTest target in root `CMakeLists.txt`**:
   ```cmake
   add_executable(example_<name> examples/<name>/main.c)
   target_link_libraries(example_<name> PRIVATE bk_board bk_port)
   add_test(NAME example_<name> COMMAND example_<name>)
   ```
2. **Architecture doc sync in `docs/architecture.md`**:
   Add `` `<name>` `` to the `| `examples/` | ... |` table row so `python3 tools/check_architecture_doc.py` stays green.

## 2. Target app conventions (`examples/<name>/app/`)

- Target entry point in Armino SMP is `int main(void)` calling `bk_init()` and spawning an RTOS worker thread via `rtos_create_thread(...)` (not ESP-IDF `app_main()`).
- Keep `app/CMakeLists.txt` registering via `armino_component_register(SRCS ... INCLUDE_DIRS ... PRIV_REQUIRES ...)`.
- Keep `app/defconfig.fragment` minimal: enable only the `CONFIG_BK_OF_*` options required by this example.
- Print a clear `PASS: example <name> ...` log line on target startup verification so serial verification is deterministic.

## 3. Reusable component & board conventions

- **Components (`components/<comp>/`)**:
  - Provide dual-mode `CMakeLists.txt` (`if(COMMAND armino_component_register)` for target vs `add_library(...)` for Host `posix_sim`).
  - Gate target source files behind a dedicated `Kconfig` option so disabled components link zero extra symbols.
  - Provide a Host unit test under `components/<comp>/tests/` registered in root `CMakeLists.txt` (compiles under `-Wall -Wextra -Werror` and ASan/UBSan).
- **Boards (`boards/<board>/`)**:
  - Keep pin maps (`pins.h`, `usr_gpio_cfg.h`), `board.yaml`, and `partitions/` isolated under `boards/<board>/`; do not leak board-specific GPIO numbers into `components/`.
- **Architecture & compliance guardrails**:
  - Never add `bk_solution_ai` dependencies to `bk7259_minimal` or `bk7259_usb_4g_ecm` profiles.
  - Keep Apache-2.0 core components completely decoupled from GPL-3.0-or-later `components/bk_carplay`.
  - Never commit upstream SDK trees, proprietary `.a`/`.so` blobs, model weights, or private keys.

## 4. Required verification before handoff

```bash
# 1. Verify docs/architecture.md stays synced with examples/ and components/bk_port/
python3 tools/check_architecture_doc.py

# 2. Run Python tool tests + Host CMake/CTest
./tools/bk test

# 3. Validate platform manifests and SDK patches
./tools/bk doctor --profile bk7259_minimal
python3 tools/sdk_patch/apply_sdk_patches.py --manifest sdk_patches/bk_avdk_smp/manifest.yaml --validate-only
```

If target app or board files changed, follow up with a Docker firmware build for the affected `Board x Example` pair and state clearly in the handoff whether on-board testing was performed or skipped.
