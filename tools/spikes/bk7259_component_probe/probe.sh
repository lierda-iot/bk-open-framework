#!/usr/bin/env bash
set -euo pipefail

script_dir="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
default_probe_comp="$script_dir/fixture/bk_probe_comp"
probe_symbol="bk_open_framework_probe_marker"

usage() {
  cat <<'USAGE'
Usage: probe.sh [--profile minimal|robot] --sdk-dir PATH [--solution-dir PATH]
                [--probe-component PATH] [--config-mode on|off|both]
                [--build] [--clean-build]

Profiles:
  minimal  Validate/build against pure SDK project (bk_avdk_smp/projects/app). Does NOT use bk_solution_ai.
  robot    Validate/build against robot solution project (bk_solution_ai/projects/beken_robot). Default if --solution-dir is given.

Options:
  --probe-component PATH     External component fixture to inject into AP and CP (default: fixture/bk_probe_comp).
  --config-mode on|off|both  Verify Kconfig enabled ('on'), disabled ('off'), or both sequentially (default: both).
  --build                    Execute AP/CP builds using an isolated temporary PROJECT_DIR copy, verify all-app.bin,
                             and run nm symbol checks on AP (bk7259_ap) and CP (bk7259).
  --clean-build              Allow removing an existing <SDK_DIR>/build/bk7259/<project> directory before probing.
  --no-probe                 Production build mode: skip injecting bk_probe_comp and probe symbol checks.
USAGE
}

profile=""
chip="bk7259"
solution_dir=""
sdk_dir=""
probe_comp_dir="$default_probe_comp"
config_mode="both"
run_build=0
clean_build=0
no_probe=0

while [ "$#" -gt 0 ]; do
  case "$1" in
    --profile) profile=${2:?missing value}; shift 2 ;;
    --chip) chip=${2:?missing value}; shift 2 ;;
    --solution-dir) solution_dir=${2:?missing value}; shift 2 ;;
    --sdk-dir) sdk_dir=${2:?missing value}; shift 2 ;;
    --probe-component) probe_comp_dir=${2:?missing value}; shift 2 ;;
    --config-mode) config_mode=${2:?missing value}; shift 2 ;;
    --build) run_build=1; shift ;;
    --clean-build) clean_build=1; shift ;;
    --no-probe) no_probe=1; shift ;;
    -h|--help) usage; exit 0 ;;
    *) echo "ERROR: unknown argument: $1" >&2; usage >&2; exit 2 ;;
  esac
done

case "$config_mode" in
  on|off|both) ;;
  *) echo "ERROR: invalid --config-mode '$config_mode' (expected on, off, or both)" >&2; exit 2 ;;
esac

if [ -z "$profile" ]; then
  if [ -n "$solution_dir" ]; then
    profile="robot"
  else
    profile="minimal"
  fi
fi

if [ "$no_probe" -eq 0 ]; then
for comp_req in \
  "$probe_comp_dir/Kconfig" \
  "$probe_comp_dir/CMakeLists.txt" \
  "$probe_comp_dir/include/bk_probe_comp.h" \
  "$probe_comp_dir/src/bk_probe_comp.c"; do
  if [ ! -f "$comp_req" ]; then
    echo "ERROR: missing probe component fixture file: $comp_req" >&2
    exit 3
  fi
done
fi

case "$profile" in
  minimal)
    if [ -z "$sdk_dir" ]; then
      echo "ERROR: --sdk-dir is required for minimal profile" >&2
      exit 2
    fi
    project_name="app"
    project_dir="$sdk_dir/projects/app"
    ;;
  robot)
    if [ -z "$solution_dir" ]; then
      echo "ERROR: --solution-dir is required for robot profile" >&2
      exit 2
    fi
    project_name="beken_robot"
    project_dir="$solution_dir/projects/beken_robot"
    ;;
  *)
    echo "ERROR: unsupported --profile '$profile' (expected minimal or robot)" >&2
    exit 2
    ;;
esac

config_name="defconfig"
if [ "$chip" = "bk7258" ]; then
  config_name="config"
fi
ap_defconfig="$project_dir/ap/config/${chip}_ap/${config_name}"
cp_defconfig="$project_dir/cp/config/${chip}/${config_name}"

for required in \
  "$project_dir/Makefile" \
  "$project_dir/CMakeLists.txt" \
  "$project_dir/ap/CMakeLists.txt" \
  "$project_dir/cp/CMakeLists.txt" \
  "$ap_defconfig" \
  "$cp_defconfig" \
  "$project_dir/cp/config/${chip}/usr_gpio_cfg.h"; do
  if [ ! -f "$required" ]; then
    echo "ERROR: missing required entry point or board file: $required" >&2
    exit 3
  fi
done

sdk_build_root="${sdk_dir:-<SDK_DIR>}"
build_dir="$sdk_build_root/build/${chip}/$project_name"
artifact="$build_dir/package/all-app.bin"

printf '%s\n' \
  "Profile: $profile" \
  "Chip: $chip" \
  "Probe component: $probe_comp_dir (symbol: $probe_symbol)" \
  "Config mode: $config_mode" \
  "Source AP entry (read-only): $project_dir/ap/CMakeLists.txt" \
  "Source CP entry (read-only): $project_dir/cp/CMakeLists.txt" \
  "Isolated injection mode: temporary PROJECT_DIR copy (never modifies SDK/solution source tree)" \
  "Expected AP build dir: $build_dir/${chip}_ap" \
  "Expected CP build dir: $build_dir/${chip}" \
  "Expected artifact: $artifact"

if [ "$run_build" -eq 0 ]; then
  printf '%s\n' "PASS: entry-point and probe fixture inspection completed for profile '$profile'"
  exit 0
fi

if [ -z "$sdk_dir" ]; then
  echo "ERROR: --sdk-dir is required with --build" >&2
  exit 4
fi
if [ ! -d "$sdk_dir" ]; then
  echo "ERROR: SDK directory does not exist: $sdk_dir" >&2
  exit 5
fi

if [ -e "$build_dir" ] && [ "$clean_build" -eq 0 ]; then
  echo "Incremental mode: reusing existing build directory: $build_dir"
fi

nm_tool=""
for candidate in arm-none-eabi-nm llvm-nm nm; do
  if command -v "$candidate" >/dev/null 2>&1; then
    nm_tool="$candidate"
    break
  fi
done
if [ -z "$nm_tool" ]; then
  echo "ERROR: no nm tool (arm-none-eabi-nm / llvm-nm / nm) found in PATH" >&2
  exit 5
fi

work_root="$sdk_dir/.probe_work/$profile"
work_project_dir="$work_root/projects/$project_name"

if [ "$clean_build" -eq 1 ]; then
  rm -rf "$work_root"
fi
mkdir -p "$work_root/projects"

if [ "$profile" = "robot" ] && [ -d "$solution_dir/components" ] && [ ! -e "$work_root/components" ]; then
  ln -s "$solution_dir/components" "$work_root/components"
fi

cp "$ap_defconfig" "$work_root/ap_defconfig.orig"
cp "$cp_defconfig" "$work_root/cp_defconfig.orig"

# Sync project tree and injected probe component preserving mtimes of unchanged files
# so incremental Ninja/CMake builds do not spuriously reconfigure on --no-clean-build.
python3 - "$project_dir" "$work_project_dir" "$probe_comp_dir" "${chip}" "${config_name}" "${no_probe}" <<'PY_SYNC'
import os, pathlib, shutil, sys

src_root, dst_root, probe_src, chip, cfg_name, no_probe_flag = sys.argv[1:7]
no_probe = (no_probe_flag == "1")
skip_rels = {
    os.path.normpath(f"ap/config/{chip}_ap/{cfg_name}"),
    os.path.normpath(f"cp/config/{chip}/{cfg_name}"),
}
if not no_probe:
    skip_rels.add(os.path.normpath("ap/CMakeLists.txt"))
    skip_rels.add(os.path.normpath("cp/CMakeLists.txt"))

def sync_tree(s_root: str, d_root: str, skip: set) -> None:
    for dirpath, _, filenames in os.walk(s_root):
        rel_dir = os.path.relpath(dirpath, s_root)
        dst_dir = os.path.join(d_root, rel_dir) if rel_dir != "." else d_root
        os.makedirs(dst_dir, exist_ok=True)
        for fn in filenames:
            rel_file = os.path.normpath(fn if rel_dir == "." else os.path.join(rel_dir, fn))
            if rel_file in skip:
                continue
            sp = os.path.join(dirpath, fn)
            dp = os.path.join(dst_dir, fn)
            if os.path.exists(dp):
                with open(sp, "rb") as f1, open(dp, "rb") as f2:
                    if f1.read() == f2.read():
                        continue
            shutil.copy2(sp, dp)

sync_tree(src_root, dst_root, skip_rels)

if no_probe:
    for side in ("ap", "cp"):
        stale_probe = pathlib.Path(dst_root) / side / "components" / "bk_probe_comp"
        if stale_probe.exists():
            shutil.rmtree(stale_probe)
else:
    # Per bk_avdk_smp/tools/build_tools/cmake/project.cmake:266-277:
    # EXTRA_COMPONENTS_DIRS is only scanned when sub_sys == "ap", whereas
    # ${PROJECT_DIR}/${sub_sys}/components is scanned for both "ap" and "cp".
    for side in ("ap", "cp"):
        sync_tree(probe_src, os.path.join(dst_root, side, "components", "bk_probe_comp"), set())
        src_cmake = pathlib.Path(src_root) / side / "CMakeLists.txt"
        dst_cmake = pathlib.Path(dst_root) / side / "CMakeLists.txt"
        text = src_cmake.read_text(encoding="utf-8")
        if "PRIV_REQUIRES" in text:
            patched = text.replace(
                "armino_component_register(",
                "list(APPEND priv_req bk_probe_comp)\narmino_component_register(",
                1,
            )
        else:
            patched = text.replace(
                "armino_component_register(",
                'list(APPEND priv_req bk_probe_comp)\narmino_component_register(PRIV_REQUIRES "${priv_req}" ',
                1,
            )
        if not dst_cmake.exists() or dst_cmake.read_text(encoding="utf-8") != patched:
            dst_cmake.parent.mkdir(parents=True, exist_ok=True)
            dst_cmake.write_text(patched, encoding="utf-8")
PY_SYNC

work_ap_defconfig="$work_project_dir/ap/config/${chip}_ap/${config_name}"
work_cp_defconfig="$work_project_dir/cp/config/${chip}/${config_name}"
mkdir -p "$(dirname "$work_ap_defconfig")" "$(dirname "$work_cp_defconfig")"

check_symbol_in_side() {
  local side_build_dir="$1"
  local expect_present="$2"
  local side_name="$3"

  if [ ! -d "$side_build_dir" ]; then
    echo "ERROR: missing $side_name build directory: $side_build_dir" >&2
    exit 6
  fi

  local found_in_elf=0
  local found_in_any=0
  while IFS= read -r -d '' elf_file; do
      # Do not use grep -q here: with pipefail, grep's early exit sends SIGPIPE
      # to nm and makes a present symbol look absent.
      if "$nm_tool" "$elf_file" 2>/dev/null | grep "$probe_symbol" >/dev/null; then
      found_in_elf=1
      found_in_any=1
      break
    fi
  done < <(find "$side_build_dir" -name "*.elf" -print0)

  if [ "$found_in_any" -eq 0 ]; then
    while IFS= read -r -d '' obj_file; do
      if "$nm_tool" "$obj_file" 2>/dev/null | grep "$probe_symbol" >/dev/null; then
        found_in_any=1
        break
      fi
    done < <(find "$side_build_dir" \( -name "libbk_probe_comp.a" -o -name "*bk_probe_comp*.o" -o -name "*bk_probe_comp*.obj" \) -print0)
  fi

  if [ "$expect_present" -eq 1 ] && [ "$found_in_elf" -eq 0 ]; then
    echo "ERROR: symbol '$probe_symbol' missing in $side_name ELF under $side_build_dir when CONFIG_BK_OPEN_FRAMEWORK_PROBE=y" >&2
    exit 7
  fi
  if [ "$expect_present" -eq 0 ] && [ "$found_in_any" -eq 1 ]; then
    echo "ERROR: symbol '$probe_symbol' still present in $side_name build ($side_build_dir) when CONFIG_BK_OPEN_FRAMEWORK_PROBE=n" >&2
    exit 8
  fi
}

run_single_mode() {
  local mode="$1"
  local probe_line
  if [ "$mode" = "on" ]; then
    probe_line='CONFIG_BK_OPEN_FRAMEWORK_PROBE=y'
    expect_sym=1
  else
    probe_line='# CONFIG_BK_OPEN_FRAMEWORK_PROBE is not set'
    expect_sym=0
  fi

  for cfg_pair in "$work_root/ap_defconfig.orig:$work_ap_defconfig" "$work_root/cp_defconfig.orig:$work_cp_defconfig"; do
    local orig="${cfg_pair%%:*}"
    local dst="${cfg_pair#*:}"
    local tmp_cfg="${dst}.tmp"
    cp "$orig" "$tmp_cfg"
    if [ "$no_probe" -eq 0 ]; then
      printf '\n%s\n' "$probe_line" >> "$tmp_cfg"
    fi
    if [ ! -f "$dst" ] || ! cmp -s "$tmp_cfg" "$dst"; then
      mv "$tmp_cfg" "$dst"
    else
      rm -f "$tmp_cfg"
    fi
  done

  if [ "$clean_build" -eq 1 ]; then
    rm -rf "$build_dir"
  fi
  make -C "$sdk_dir" "$chip" PROJECT="$project_name" PROJECT_DIR="$work_project_dir"

  if [ ! -f "$artifact" ]; then
    echo "ERROR: [$mode] build completed without expected artifact: $artifact" >&2
    exit 6
  fi

  if [ "$no_probe" -eq 0 ]; then
    # Per tools/build_tools/build.sh, AP target is ${chip}_ap and CP target is ${chip}
    check_symbol_in_side "$build_dir/${chip}_ap" "$expect_sym" "AP (${chip}_ap)"
    check_symbol_in_side "$build_dir/${chip}" "$expect_sym" "CP (${chip})"
    printf '%s\n' "PASS: [$mode] AP/CP component probe, symbol check ($nm_tool), and $artifact verified"
  else
    printf '%s\n' "PASS: [no-probe] clean production AP/CP build and $artifact verified"
  fi
}

if [ "$no_probe" -eq 1 ]; then
  run_single_mode "on"
  printf '%s\n' "PASS: clean production AP/CP build and all-app.bin artifact verified for profile '$profile'"
elif [ "$config_mode" = "both" ]; then
  run_single_mode "on"
  run_single_mode "off"
  printf '%s\n' "PASS: AP/CP build, Kconfig on/off gating, and all-app.bin artifact verified for profile '$profile'"
else
  run_single_mode "$config_mode"
  printf '%s\n' "PASS: AP/CP build, Kconfig on/off gating, and all-app.bin artifact verified for profile '$profile'"
fi
