---
name: Bug Report
about: Report a runtime bug, build failure, or hardware issue in bk-open-framework
title: "[Bug]: "
labels: ["bug"]
---

## Environment
- **Chip / Board**: (e.g. `bk7259_robot`, `bk7259_qfn128b_evb_v1`, `bk7258_ai_kit`, `bk7239n_wf29`, or `Host posix_sim`)
- **Example / Profile**: (e.g. `audio_player`, `usb_4g_ecm`, `bk7259_minimal`)
- **Repository commit SHA**: (`git rev-parse --short HEAD`)
- **Upstream SDK ref / SHA**: (output of `./tools/bk doctor --profile <profile>`)
- **Host OS & Docker image** (if target build): (e.g. macOS arm64 / Ubuntu 22.04, `bekencorp/armino-idk:1.5`)

## Description
A clear and concise description of what went wrong.

## Reproduction Steps
1. Command run (e.g. `./tools/bk test --host-only` or `./tools/bk build --board ... --example ...`):
2. Hardware wiring / runtime trigger (if on board):
3. Observed behavior vs. expected behavior:

## Logs / Crash Trace
- For build failures, paste `./tools/bk build-inspect --run latest` output.
- For hardware crashes, paste UART log excerpt and `./tools/bk device crash-decode --elf <app.elf> --pc <hex>` output if available.
