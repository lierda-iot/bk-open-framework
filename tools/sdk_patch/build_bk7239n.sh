#!/usr/bin/env bash
# SPDX-License-Identifier: Apache-2.0
set -euo pipefail

framework_dir=$(cd "$(dirname "$0")/../.." && pwd)
sdk_dir=$1
example=$2
board_dir="$framework_dir/boards/bk7239n_wf29"

if [[ -n "${BK_PYTHON:-}" ]]; then
    PYTHON_BIN="$BK_PYTHON"
elif python3 -c "import yaml" >/dev/null 2>&1; then
    PYTHON_BIN="python3"
elif [[ -x "$framework_dir/.venv/bin/python3" ]]; then
    PYTHON_BIN="$framework_dir/.venv/bin/python3"
else
    PYTHON_BIN="python3"
fi

"$PYTHON_BIN" - "$board_dir/board.yaml" "$example" <<'PYTHON'
import sys
from pathlib import Path

import yaml

board = yaml.safe_load(Path(sys.argv[1]).read_text(encoding="utf-8"))
if sys.argv[2] not in board["examples"]:
    raise SystemExit(f"Unsupported bk7239n_wf29 example: {sys.argv[2]!r}")
PYTHON
example_dir="$framework_dir/examples/$example/app"

if [[ ! -d "$sdk_dir" ]]; then
    echo "Missing BK7239N SDK: $sdk_dir (run ./tools/bk fetch --profile bk7239n_wf29)" >&2
    exit 1
fi
sdk_dir=$(cd "$sdk_dir" && pwd)
"$PYTHON_BIN" "$framework_dir/tools/bk" doctor --profile bk7239n_wf29 --sdk-dir "$sdk_dir"
if [[ -n "$(git -C "$sdk_dir" status --porcelain)" ]]; then
    echo "BK7239N SDK checkout has local changes: $sdk_dir" >&2
    exit 1
fi

build_mode="${BK_WF29_BUILD_MODE:-auto}"
case "$build_mode" in
    auto|clean|incremental) ;;
    *)
        echo "ERROR: invalid BK_WF29_BUILD_MODE '$build_mode' (expected auto, clean, or incremental)" >&2
        exit 2
        ;;
esac

if [[ "${BK_WF29_NATIVE:-0}" == 1 ]]; then
    build_backend="native"
    image=""
else
    build_backend="docker"
    image=${3:-}
    if [[ -z "$image" ]]; then
        echo "ERROR: missing Docker image argument for BK7239N build" >&2
        exit 2
    fi
fi

# A manifest belongs to the example that needs it. The platform only pins the SDK.
patch_manifest="examples/$example/sdk_patches.yaml"
if [[ ! -f "$framework_dir/$patch_manifest" ]]; then
    patch_manifest=""
fi

sdk_head=$(git -C "$sdk_dir" rev-parse HEAD)

# Fixed workspace under .build so repeated builds reuse the patched SDK checkout
# and incremental build tree instead of cloning the SDK on every run.
work_dir="$framework_dir/.build/bk7239n_wf29/work"
sdk_work="$work_dir/sdk"
project_root="$work_dir/project"
project_dir="$project_root/$example"
state_file="$work_dir/state.json"

# Keep the lock outside work/ so a clean build cannot unlink it.
mkdir -p "$framework_dir/.build/bk7239n_wf29"
exec 9>"$framework_dir/.build/bk7239n_wf29/build.lock"
"$PYTHON_BIN" -c 'import fcntl; fcntl.flock(9, fcntl.LOCK_EX)'

if [[ "$build_backend" == native ]]; then
    image="${BK_BUILD_IMAGE_ID:-native}"
    compiler=$(command -v arm-none-eabi-gcc || true)
    compiler=${compiler:-/opt/gcc-arm-none-eabi-10.3-2021.10/bin/arm-none-eabi-gcc}
    if [[ -x "$compiler" ]]; then
        image="$image:$compiler:$("$compiler" -dumpfullversion)"
    fi
fi

fingerprint=$("$PYTHON_BIN" - "$framework_dir" "$example" "$sdk_head" "$build_backend" "$image" "$patch_manifest" "${BK_EXTRA_DEFCONFIG_FRAGMENT:-}" "${BK_EXTRA_COMPONENTS:-}" "${BK_PREBUILT_DIR:-$framework_dir/external/bk_prebuilt}" <<'PYTHON'
import hashlib
import sys
from pathlib import Path

framework = Path(sys.argv[1])
example = sys.argv[2]
sdk_head = sys.argv[3]
backend = sys.argv[4]
image = sys.argv[5]
patch_manifest = sys.argv[6]
extra_fragment = sys.argv[7]
extra_components_raw = sys.argv[8]
prebuilt_dir = Path(sys.argv[9])

digest = hashlib.sha256()


def add_file(path: Path) -> None:
    try:
        rel = path.relative_to(framework).as_posix()
    except ValueError:
        rel = path.as_posix()
    digest.update(rel.encode("utf-8"))
    digest.update(b"\0")
    digest.update(path.read_bytes())
    digest.update(b"\0")


digest.update(f"example={example}\0backend={backend}\0image={image}\0sdk={sdk_head}\0extra_comps={extra_components_raw}\0".encode("utf-8"))

board_dir = framework / "boards" / "bk7239n_wf29"
for path in sorted(p for p in board_dir.rglob("*") if p.is_file()):
    if path.suffix.lower() not in (".md", ".markdown"):
        add_file(path)

add_file(framework / "tools/sdk_patch/build_bk7239n.sh")
wf29_example_components = {
    "wifi_scan": ("bk_board", "bk_core_event", "bk_net", "bk_port", "bk_kv_storage"),
    "peripheral_control": ("bk_board", "bk_button", "bk_led_effect", "bk_port"),
    "lan_device": ("bk_board", "bk_core_event", "bk_net", "bk_port", "bk_kv_storage"),
    "ble_wifi_provision": ("bk_board", "bk_core_event", "bk_net", "bk_port", "bk_kv_storage"),
    "ch390_eth": ("bk_ch390", "bk_port"),
}
wf29_components = list(wf29_example_components.get(example, ()))
for raw_c in extra_components_raw.replace(",", " ").split():
    if raw_c and raw_c not in wf29_components:
        wf29_components.append(raw_c)
for component in wf29_components:
    comp_path = framework / "components" / component
    if not comp_path.is_dir():
        continue
    for path in sorted(comp_path.rglob("Kconfig*")):
        if path.is_file():
            add_file(path)
    marker = prebuilt_dir / "bk7239n" / component / ".archive.sha256"
    if marker.is_file():
        add_file(marker)
    abi_file = prebuilt_dir / "bk7239n" / component / "abi_manifest.json"
    if abi_file.is_file():
        add_file(abi_file)
    in_comp_abi = comp_path / "prebuilt" / "bk7239n" / "abi_manifest.json"
    if in_comp_abi.is_file():
        add_file(in_comp_abi)
fragment = framework / "examples" / example / "app" / "defconfig.fragment"
if fragment.is_file():
    add_file(fragment)
board_fragment = framework / "examples" / example / "app" / "defconfig.bk7239n_wf29.fragment"
if board_fragment.is_file():
    add_file(board_fragment)
if extra_fragment:
    extra_frag_path = Path(extra_fragment)
    if extra_frag_path.is_file():
        add_file(extra_frag_path)

platform_file = framework / "platforms" / "bk7239n_wf29.yaml"
if platform_file.is_file():
    add_file(platform_file)

if patch_manifest:
    sys.path.insert(0, str(framework))
    from tools.sdk_patch.apply_sdk_patches import load_and_validate_patch_manifest

    manifest_path = framework / patch_manifest
    info = load_and_validate_patch_manifest(manifest_path)
    if info["base_peeled_commit_sha"] != sdk_head:
        raise SystemExit("Example patch manifest does not match the locked SDK")
    add_file(manifest_path)
    for _, _, checksum in info["patches"]:
        digest.update(checksum.encode("ascii"))

print(digest.hexdigest()[:16])
PYTHON
)

need_clean=0
if [[ "$build_mode" == "clean" ]]; then
    need_clean=1
    mode_reason="explicit clean build"
elif [[ ! -d "$sdk_work/.git" || ! -d "$project_dir" || ! -f "$state_file" ]]; then
    need_clean=1
    mode_reason="workspace not initialized"
else
    recorded_fingerprint=$("$PYTHON_BIN" - "$state_file" <<'PYTHON'
import json
import sys
from pathlib import Path

try:
    data = json.loads(Path(sys.argv[1]).read_text(encoding="utf-8"))
except (OSError, ValueError):
    data = {}
print(data.get("fingerprint", ""))
PYTHON
)
    workspace_head=$(git -C "$sdk_work" rev-parse HEAD 2>/dev/null || true)
    if [[ "$workspace_head" != "$sdk_head" ]]; then
        need_clean=1
        mode_reason="SDK checkout changed"
    elif [[ "$recorded_fingerprint" == "$fingerprint" ]]; then
        need_clean=0
        mode_reason="incremental (matching target workspace)"
    else
        need_clean=1
        mode_reason="auto clean (target, board, config, or patch changed)"
    fi
fi

if [[ "$need_clean" -eq 1 ]]; then
    echo "BK7239N build mode: clean ($mode_reason)"
    rm -rf "$work_dir"
    mkdir -p "$work_dir"
    git clone --quiet --no-checkout "$sdk_dir" "$sdk_work"
    git -C "$sdk_work" -c advice.detachedHead=false checkout --quiet --detach "$sdk_head"
    if [[ -n "$patch_manifest" ]]; then
        "$PYTHON_BIN" "$framework_dir/tools/sdk_patch/apply_sdk_patches.py" \
            --manifest "$framework_dir/$patch_manifest" --sdk-dir "$sdk_work" --apply
    fi
else
    echo "BK7239N build mode: incremental ($mode_reason)"
    echo "Reusing BK7239N workspace: $work_dir"
fi

# Sync board/example/component inputs into the fixed project directory, keeping
# unchanged files untouched so Ninja/CMake can rebuild incrementally.
# An interrupted sync or build must force a clean retry.
rm -f "$state_file"
"$PYTHON_BIN" - "$framework_dir" "$example" "$project_dir" "$board_dir" "$example_dir" "${BK_EXTRA_DEFCONFIG_FRAGMENT:-}" "${BK_EXTRA_COMPONENTS:-}" "${BK_PREBUILT_DIR:-$framework_dir/external/bk_prebuilt}" <<'PY_SYNC'
import json
import pathlib
import re
import shutil
import sys

framework = pathlib.Path(sys.argv[1])
example = sys.argv[2]
project_dir = pathlib.Path(sys.argv[3])
board_dir = pathlib.Path(sys.argv[4])
example_dir = pathlib.Path(sys.argv[5])
extra_fragment = sys.argv[6]
extra_components_raw = sys.argv[7]
prebuilt_dir = pathlib.Path(sys.argv[8])

config_dir = project_dir / "config" / "bk7239n"
main_dir = project_dir / "main"


def write_if_changed(path: pathlib.Path, data: bytes) -> None:
    path.parent.mkdir(parents=True, exist_ok=True)
    if path.is_file() and path.read_bytes() == data:
        return
    path.write_bytes(data)


def sync_file(src: pathlib.Path, dst: pathlib.Path) -> None:
    write_if_changed(dst, src.read_bytes())


def sync_tree(src_dir: pathlib.Path, dst_dir: pathlib.Path) -> None:
    if dst_dir.exists():
        for dst in sorted(p for p in dst_dir.rglob("*") if p.is_file()):
            if not (src_dir / dst.relative_to(dst_dir)).is_file():
                dst.unlink()
    for src in sorted(p for p in src_dir.rglob("*") if p.is_file()):
        sync_file(src, dst_dir / src.relative_to(src_dir))


main_dir.mkdir(parents=True, exist_ok=True)
config_dir.mkdir(parents=True, exist_ok=True)

settings = {}
pattern = re.compile(r"(CONFIG_[A-Za-z0-9_]+)=.*|# (CONFIG_[A-Za-z0-9_]+) is not set")
cfg_sources = [board_dir / "defconfig", example_dir / "defconfig.fragment"]
board_fragment = example_dir / "defconfig.bk7239n_wf29.fragment"
if board_fragment.is_file():
    cfg_sources.append(board_fragment)
if extra_fragment:
    extra_frag_path = pathlib.Path(extra_fragment)
    if not extra_frag_path.is_file():
        raise SystemExit(f"Missing BK_EXTRA_DEFCONFIG_FRAGMENT: {extra_frag_path}")
    cfg_sources.append(extra_frag_path)
for name in cfg_sources:
    layer = {}
    for raw in name.read_text(encoding="utf-8").splitlines():
        line = raw.strip()
        if not line:
            continue
        match = pattern.fullmatch(line)
        if not match:
            if line.startswith("#"):
                continue
            raise SystemExit(f"Invalid Kconfig setting in {name}: {line}")
        key = match[1] or match[2]
        if key in layer and layer[key] != line:
            raise SystemExit(f"Conflicting settings for {key} in {name}")
        layer[key] = line
    settings.update(layer)
write_if_changed(config_dir / "config", ("\n".join(settings.values()) + "\n").encode("utf-8"))

sync_file(board_dir / "pins.h", main_dir / "board_pins.h")
sync_file(board_dir / "partitions" / "auto_partitions.csv", config_dir / "auto_partitions.csv")

expected_main = {"CMakeLists.txt", "board_pins.h"}
for src in sorted(p for p in example_dir.iterdir() if p.is_file() and p.suffix in (".c", ".h")):
    sync_file(src, main_dir / src.name)
    expected_main.add(src.name)
for dst in sorted(main_dir.iterdir()):
    if dst.is_file() and dst.suffix in (".c", ".h") and dst.name not in expected_main:
        dst.unlink()
sync_file(example_dir / "CMakeLists.txt", main_dir / "CMakeLists.txt")

sync_components = []
sync_example_components = {
    "wifi_scan": ("bk_board", "bk_core_event", "bk_net", "bk_port", "bk_kv_storage"),
    "peripheral_control": ("bk_board", "bk_button", "bk_led_effect", "bk_port"),
    "lan_device": ("bk_board", "bk_core_event", "bk_net", "bk_port", "bk_kv_storage"),
    "ble_wifi_provision": ("bk_board", "bk_core_event", "bk_net", "bk_port", "bk_kv_storage"),
    "ch390_eth": ("bk_ch390", "bk_port"),
}
sync_components.extend(sync_example_components.get(example, ()))
if settings.get("CONFIG_BK_OF_NET_DIAG_ENABLE") == "CONFIG_BK_OF_NET_DIAG_ENABLE=y":
    for c in ("bk_port", "bk_net_diag"):
        if c not in sync_components:
            sync_components.append(c)
if settings.get("CONFIG_BK_OF_NET_MGMT_ENABLE") == "CONFIG_BK_OF_NET_MGMT_ENABLE=y":
    for c in ("bk_port", "bk_core_event", "bk_net_diag", "bk_net_mgmt"):
        if c not in sync_components:
            sync_components.append(c)
for raw_c in extra_components_raw.replace(",", " ").split():
    if raw_c and raw_c not in sync_components:
        sync_components.append(raw_c)

prebuilt_targets = {}
prebuilt_manifest_path = framework / "prebuilt" / "manifest.yaml"
if prebuilt_manifest_path.is_file():
    sys.path.insert(0, str(framework))
    from tools.bk_prebuilt import get_manifest_targets, load_prebuilt_manifest
    prebuilt_targets = get_manifest_targets(load_prebuilt_manifest(prebuilt_manifest_path))
bk7239n_prebuilt_comps = prebuilt_targets.get("bk7239n", {}).get("components", {})

if sync_components:
    comp_root = project_dir / "components"
    comp_root.mkdir(parents=True, exist_ok=True)
    for existing in list(comp_root.iterdir()):
        if existing.name not in sync_components:
            shutil.rmtree(existing)
    for component in sync_components:
        src_comp = framework / "components" / component
        dst_comp = comp_root / component
        sync_tree(src_comp, dst_comp)
        if not (src_comp / "src").is_dir():
            pb_lib = prebuilt_dir / "bk7239n" / component / f"lib{component}.a"
            pb_abi = prebuilt_dir / "bk7239n" / component / "abi_manifest.json"
            in_comp_lib = dst_comp / "prebuilt" / "bk7239n" / f"lib{component}.a"
            in_comp_abi = dst_comp / "prebuilt" / "bk7239n" / "abi_manifest.json"
            active_abi = None
            if pb_lib.is_file():
                sync_file(pb_lib, in_comp_lib)
                if pb_abi.is_file():
                    sync_file(pb_abi, in_comp_abi)
                    active_abi = pb_abi
                print(f"[INJECT PREBUILT] {pb_lib} -> {in_comp_lib}")
            elif in_comp_lib.is_file():
                if in_comp_abi.is_file():
                    active_abi = in_comp_abi
                print(f"[INJECT PREBUILT] using in-component {in_comp_lib}")
            elif component in bk7239n_prebuilt_comps:
                raise SystemExit(
                    f"ERROR: component '{component}' has no src/ and missing prebuilt archive at {pb_lib}\n"
                    f"HINT: run './tools/bk fetch-prebuilt --soc bk7239n --component {component}' first."
                )
            if active_abi is not None:
                abi = json.loads(active_abi.read_text(encoding="utf-8"))
                macros = abi.get("compile_macros") or {}
                for key in ("CONFIG_LWIP_IPV6", "CONFIG_IPV6"):
                    built_on = str(macros.get(key, "")).strip() in ("1", "y")
                    active_on = settings.get(key) == f"{key}=y"
                    if built_on != active_on:
                        raise SystemExit(
                            f"ERROR: Prebuilt '{component}' (bk7239n) ABI mismatch for {key}: "
                            f"prebuilt built with {int(built_on)}, current config has {int(active_on)}"
                        )
else:
    stale_components = project_dir / "components"
    if stale_components.exists():
        shutil.rmtree(stale_components)

write_if_changed(
    project_dir / "Makefile",
    b"""ifeq ($(strip $(ARMINO_SDK_PATH)),)
$(error ARMINO_SDK_PATH is required)
endif
SDK_DIR := $(abspath $(ARMINO_SDK_PATH))
export LC_ALL := C
include $(SDK_DIR)/tools/build_tools/build_files/project_main.mk
""",
)
write_if_changed(
    project_dir / "CMakeLists.txt",
    f"""cmake_minimum_required(VERSION 3.5)
include($ENV{{ARMINO_PATH}}/tools/build_tools/cmake/project.cmake)
project({example})
""".encode("utf-8"),
)
PY_SYNC

echo "BK7239N project directory: $project_dir"
if [[ "$build_backend" == "native" ]]; then
    ARMINO_SDK_PATH="$sdk_work" ARMINO_PATH="$sdk_work" make -C "$project_dir" bk7239n
else
    docker_options=()
    if [[ -n "${DOCKER_OPTION:-}" ]]; then
        read -r -a docker_options <<<"${DOCKER_OPTION}"
    fi
    docker run ${docker_options[@]+"${docker_options[@]}"} --rm \
        --mount "type=bind,src=$sdk_work,dst=/work/sdk" \
        --mount "type=bind,src=$project_dir,dst=/work/projects/$example" \
        --workdir "/work/projects/$example" \
        --user "$(id -u):$(id -g)" \
        --env ARMINO_SDK_PATH=/work/sdk --env ARMINO_PATH=/work/sdk \
        "$image" make bk7239n
fi

firmware="$project_dir/build/bk7239n/$example/package/all-app.bin"
if [[ ! -s "$firmware" ]]; then
    echo "Build exited without producing a firmware image: $firmware" >&2
    exit 1
fi
checksum=$("$PYTHON_BIN" - "$firmware" <<'PY_SHA'
import hashlib
import sys
from pathlib import Path

p = Path(sys.argv[1])
print(f"{hashlib.sha256(p.read_bytes()).hexdigest()}  {p}")
PY_SHA
)
"$PYTHON_BIN" - "$state_file" "$fingerprint" "$example" "$build_backend" "$sdk_head" <<'PY_STATE'
import json
import sys
from pathlib import Path

state = Path(sys.argv[1])
pending = state.with_suffix(".tmp")
pending.write_text(
    json.dumps(
        {
            "fingerprint": sys.argv[2],
            "example": sys.argv[3],
            "backend": sys.argv[4],
            "sdk_head": sys.argv[5],
        },
        indent=2,
    )
    + "\n",
    encoding="utf-8",
)
pending.replace(state)
PY_STATE

echo "Firmware: $firmware"
echo "$checksum"
