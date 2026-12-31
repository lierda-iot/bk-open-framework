#!/usr/bin/env bash
set -euo pipefail

# Compile BK Open Framework + BK7259 SDK/Solution using the official Beken Docker container
# (bekencorp/armino-idk), wrapping tools/spikes/bk7259_component_probe/probe.sh.

DOCKER_IMAGE=${DOCKER_IMAGE:-bekencorp/armino-idk}
DOCKER_IMAGE_VERSION=${DOCKER_IMAGE_VERSION:-}
DOCKER_IMAGE_LOWEST_VERSION=${DOCKER_IMAGE_LOWEST_VERSION:-1.5}
DOCKER_OPTION=${DOCKER_OPTION:-}

FRAMEWORK_DIR=$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)
BK_DEPS_ROOT=${BK_DEPS_ROOT:-"$FRAMEWORK_DIR/external"}
SDK_DIR_EXPLICIT=0
if [ -n "${SDK_DIR:-}" ]; then
    SDK_DIR_EXPLICIT=1
fi
SDK_DIR=${SDK_DIR:-"$BK_DEPS_ROOT/bk_avdk_smp"}
SOLUTION_DIR_EXPLICIT=${SOLUTION_DIR:+1}
SOLUTION_DIR=${SOLUTION_DIR:-"$BK_DEPS_ROOT/bk_solution_ai"}
PROFILE=${BK_PROFILE:-}
BOARD=${BK_BOARD:-}
EXAMPLE=${BK_EXAMPLE:-}
CONFIG_MODE=${BK_CONFIG_MODE:-both}
CONFIG_MODE_EXPLICIT=${BK_CONFIG_MODE:+1}
CLEAN_BUILD=${BK_CLEAN_BUILD:-1}
CLEAN_EXPLICIT=0
NO_PROBE=${BK_NO_PROBE:-0}
IN_CONTAINER=${BK_IN_CONTAINER:-0}
EXTRA_PROBE_ARGS=()
BUILD_IMAGE=""

usage() {
    cat <<'EOF'
Usage: dbuild.sh [options] [-- extra probe.sh args]

Options:
  --profile NAME              Target profile (minimal|robot|usb_4g_ecm or full platform name like bk7259_minimal)
  --board NAME                Board overlay under boards/ (e.g. bk7259_qfn128b_evb_v1)
  --example NAME              Example app under examples/ (e.g. wifi_scan, usb_4g_ecm)
  --sdk-dir PATH              Path to bk_avdk_smp checkout (default: $BK_DEPS_ROOT/bk_avdk_smp)
  --solution-dir PATH         Path to bk_solution_ai checkout (default: $BK_DEPS_ROOT/bk_solution_ai)
  --config-mode on|off|both   Kconfig probe mode passed to probe.sh (default: both)
  --clean                     Force a clean build (for bk7239n_wf29: rebuild instead of auto incremental)
  --no-clean-build            Reuse existing workspace/build tree (incremental build)
  --no-probe                  Build clean production firmware without injecting bk_probe_comp
  -h, --help                  Show this help message

Environment variables:
  BK_DEPS_ROOT                Root directory containing bk_avdk_smp / bk_solution_ai
  DOCKER_IMAGE                Docker image repository (default: bekencorp/armino-idk)
  DOCKER_IMAGE_VERSION        Explicit Docker image tag (auto-detects >= 1.5 if unset)
  DOCKER_OPTION               Extra options passed to 'docker run'
  BK_WF29_NATIVE             Set to 1 for a native WF29 build on Linux with the required SDK tools
  BK_DOCKER_SKIP_GROUP_CHECK  Set to 1 to skip Linux docker group membership check
  BK_IN_CONTAINER             Set to 1 when already inside the build container (runs prepare + probe directly)
EOF
}

parse_args() {
    while [ "$#" -gt 0 ]; do
        case "$1" in
            --profile)
                PROFILE=${2:?missing value for --profile}
                shift 2
                ;;
            --board)
                BOARD=${2:?missing value for --board}
                shift 2
                ;;
            --example)
                EXAMPLE=${2:?missing value for --example}
                shift 2
                ;;
            --sdk-dir)
                SDK_DIR=${2:?missing value for --sdk-dir}
                SDK_DIR_EXPLICIT=1
                shift 2
                ;;
            --solution-dir)
                SOLUTION_DIR=${2:?missing value for --solution-dir}
                SOLUTION_DIR_EXPLICIT=1
                shift 2
                ;;
            --config-mode)
                CONFIG_MODE=${2:?missing value for --config-mode}
                CONFIG_MODE_EXPLICIT=1
                shift 2
                ;;
            --clean)
                CLEAN_BUILD=1
                CLEAN_EXPLICIT=1
                shift
                ;;
            --no-clean-build)
                CLEAN_BUILD=0
                shift
                ;;
            --no-probe)
                NO_PROBE=1
                shift
                ;;
            -h|--help)
                usage
                exit 0
                ;;
            --)
                shift
                EXTRA_PROBE_ARGS+=("$@")
                break
                ;;
            *)
                echo "ERROR: unknown argument: $1" >&2
                usage >&2
                exit 2
                ;;
        esac
    done

    if [ -z "$PROFILE" ]; then
        if [ -n "$BOARD" ] || [ -n "$EXAMPLE" ]; then
            if [ "$EXAMPLE" = "usb_4g_ecm" ]; then
                PROFILE="usb_4g_ecm"
            else
                PROFILE="minimal"
            fi
        else
            PROFILE="robot"
        fi
    fi

    case "$PROFILE" in
        bk7259_minimal) PROFILE="minimal" ;;
        bk7259_robot) PROFILE="robot" ;;
        bk7259_usb_4g_ecm) PROFILE="usb_4g_ecm" ;;
        bk7258_ai_kit)
            PROFILE="minimal"
            if [ -z "$BOARD" ]; then
                BOARD="bk7258_ai_kit"
            fi
            ;;
    esac

    if [ "$SDK_DIR_EXPLICIT" -eq 0 ] && [[ "${BOARD:-}" == bk7258* ]]; then
        SDK_DIR="$BK_DEPS_ROOT/v311/bk_avdk_smp"
    fi

    if [ -n "$BOARD" ] && [ ! -d "$FRAMEWORK_DIR/boards/$BOARD" ]; then
        echo "ERROR: unknown --board '$BOARD' (check available directories under boards/)" >&2
        exit 2
    fi
    if [ -n "$EXAMPLE" ] && [ ! -d "$FRAMEWORK_DIR/examples/$EXAMPLE" ]; then
        echo "ERROR: unknown --example '$EXAMPLE' (check available directories under examples/)" >&2
        exit 2
    fi

    case "$PROFILE" in
        minimal|robot|usb_4g_ecm) ;;
        *)
            echo "ERROR: unsupported --profile '$PROFILE' (expected minimal, robot, usb_4g_ecm, or platform manifest name)" >&2
            exit 2
            ;;
    esac

    case "$CONFIG_MODE" in
        on|off|both) ;;
        *)
            echo "ERROR: invalid --config-mode '$CONFIG_MODE' (expected on, off, or both)" >&2
            exit 2
            ;;
    esac
}

nodocker() {
    cat <<'EOF' >&2

You don't have docker installed in your path.
Please install Docker and pull bekencorp/armino-idk (version >= 1.5):
  docker pull bekencorp/armino-idk:1.5

EOF
}

check_docker_exist() {
    if ! command -v docker >/dev/null 2>&1; then
        nodocker
        exit 1
    fi
}

check_linux_user_group() {
    if [ "${BK_DOCKER_SKIP_GROUP_CHECK:-0}" = "1" ]; then
        return
    fi
    local os_name
    os_name=$(uname -s)
    if [ "$os_name" != "Linux" ]; then
        return
    fi
    if [ "$(id -u)" -eq 0 ]; then
        return
    fi
    if ! id -nG | grep -qw "docker"; then
        echo "The current user does not belong to the docker group. Please add the group and try again" >&2
        exit 1
    fi
}

check_docker_run() {
    if ! docker info >/dev/null 2>&1; then
        echo "Docker not started, please read the user manual to start Docker." >&2
        exit 1
    fi
    docker --version
}

compare_versions() {
    local version1=$1
    local version2=$2
    local major1 minor1 major2 minor2
    major1=$(echo "$version1" | cut -d. -f1)
    minor1=$(echo "$version1" | cut -d. -f2)
    major2=$(echo "$version2" | cut -d. -f1)
    minor2=$(echo "$version2" | cut -d. -f2)

    if [ "$major1" -gt "$major2" ]; then
        echo 1
    elif [ "$major1" -lt "$major2" ]; then
        echo -1
    elif [ "$minor1" -gt "$minor2" ]; then
        echo 1
    elif [ "$minor1" -lt "$minor2" ]; then
        echo -1
    else
        echo 0
    fi
}

find_max_version() {
    local max_version=$1
    local version result
    for version in "$@"; do
        result=$(compare_versions "$max_version" "$version")
        if [ "$result" -eq -1 ]; then
            max_version=$version
        fi
    done
    echo "$max_version"
}

check_image_exist() {
    if [ -n "$DOCKER_IMAGE_VERSION" ]; then
        return
    fi
    local images_info
    images_info=$(docker images --format "{{.Repository}} {{.Tag}}" | awk -v img="$DOCKER_IMAGE" '$1 == img && $2 ~ /^[0-9]+\.[0-9]+/ {print $2}')
    if [ -z "$images_info" ]; then
        echo "Docker build image ($DOCKER_IMAGE) does not exist, please install image:" >&2
        echo "  docker pull bekencorp/armino-idk:1.5" >&2
        echo "  or download from https://dl.bekencorp.com/tools/arminosdk/docker_img/armino-idk" >&2
        exit 1
    fi

    local -a images_info_arr
    read -r -a images_info_arr <<< "$(echo "$images_info" | tr '\n' ' ')"
    local max_version result
    max_version=$(find_max_version "${images_info_arr[@]}")
    result=$(compare_versions "$max_version" "$DOCKER_IMAGE_LOWEST_VERSION")
    if [ "$result" -ge 0 ]; then
        DOCKER_IMAGE_VERSION=$max_version
    else
        echo "Docker image version is outdated. The minimum version is $DOCKER_IMAGE_LOWEST_VERSION" >&2
        exit 1
    fi
}

check_checkouts() {
    if [ ! -f "$SDK_DIR/Makefile" ] && [ ! -f "$SDK_DIR/dbuild.sh" ]; then
        local fetch_profile="bk7259_${PROFILE}"
        if [[ "${BOARD:-}" == bk7258* ]]; then
            fetch_profile="$BOARD"
        fi
        echo "ERROR: SDK directory not found: $SDK_DIR (run './tools/bk fetch --profile ${fetch_profile}' first)" >&2
        exit 1
    fi
    SDK_DIR=$(cd "$SDK_DIR" && pwd)

    if [ "$PROFILE" = "robot" ]; then
        if [ ! -d "$SOLUTION_DIR/projects/beken_robot" ]; then
            echo "ERROR: solution directory not found: $SOLUTION_DIR/projects/beken_robot (run './tools/bk fetch --profile bk7259_robot' first)" >&2
            exit 1
        fi
        SOLUTION_DIR=$(cd "$SOLUTION_DIR" && pwd)
    fi
}

ensure_build_image() {
    local base_image="${DOCKER_IMAGE}:${DOCKER_IMAGE_VERSION}"
    local build_image="bk-open-framework/armino-idk-deps:${DOCKER_IMAGE_VERSION}"
    local dockerfile="$FRAMEWORK_DIR/tools/docker/Dockerfile.armino-idk-deps"
    local -a build_cmd=(docker build -t "$build_image" -q)
    if [ "$(uname -m)" != "x86_64" ]; then
        build_cmd+=(--platform linux/amd64)
    fi
    # Re-evaluate FROM and instructions on every run. Docker reuses unchanged layers.
    # Keep timestamped BuildKit attestations out of the local cache identity.
    BUILD_IMAGE=$(BUILDX_NO_DEFAULT_ATTESTATIONS=1 "${build_cmd[@]}" --build-arg "BASE_IMAGE=$base_image" -f "$dockerfile" "$FRAMEWORK_DIR/tools/docker" | tail -n 1)
    if [[ -z "$BUILD_IMAGE" ]]; then
        echo "Could not resolve compile image for $base_image" >&2
        exit 1
    fi
}

set_docker_option() {
    local arch
    arch=$(uname -m)
    if [ "$arch" != "x86_64" ]; then
        DOCKER_OPTION="${DOCKER_OPTION} --platform linux/amd64"
    fi
    if [ -n "${FLASH_CAPACITY:-}" ]; then
        DOCKER_OPTION="${DOCKER_OPTION} -e FLASH_CAPACITY=${FLASH_CAPACITY}"
    fi
    if [ -n "${PSRAM_CAPACITY:-}" ]; then
        DOCKER_OPTION="${DOCKER_OPTION} -e PSRAM_CAPACITY=${PSRAM_CAPACITY}"
    fi
}

docker_run_build() {
    local effective_sdk_dir="$SDK_DIR"
    local probe_profile="$PROFILE"
    local target_chip="bk7259"

    if [[ "${BOARD:-}" == bk7258* ]]; then
        target_chip="bk7258"
    fi

    if [ "$PROFILE" = "usb_4g_ecm" ] || [ -n "$BOARD" ] || [ -n "$EXAMPLE" ]; then
        local ws_board="${BOARD:-bk7259_qfn128b_evb_v1}"
        local ws_example="${EXAMPLE:-usb_4g_ecm}"
        local ws_profile="bk7259_minimal"
        if [ "$target_chip" = "bk7258" ]; then
            ws_profile="$ws_board"
        elif [ "$ws_example" = "usb_4g_ecm" ] || [ "$PROFILE" = "usb_4g_ecm" ]; then
            ws_profile="bk7259_usb_4g_ecm"
        fi
        local -a prep_cmd=(
            "$FRAMEWORK_DIR/tools/sdk_patch/prepare_sdk_workspace.sh"
            --sdk-dir "$SDK_DIR"
            --profile "$ws_profile"
            --board "$ws_board"
            --example "$ws_example"
        )
        if [ "$CLEAN_BUILD" -eq 0 ] && [ -d "$FRAMEWORK_DIR/.build/sdk/bk_avdk_smp/.git" ]; then
            prep_cmd+=(--update-only)
        fi
        "${prep_cmd[@]}"
        effective_sdk_dir="$FRAMEWORK_DIR/.build/sdk/bk_avdk_smp"
        probe_profile="minimal"
    fi

    local -a volume_args=(
        -v "$FRAMEWORK_DIR:/work/framework:ro"
        -v "$effective_sdk_dir:/work/sdk"
    )
    local container_sdk_dir="/work/sdk"
    if [ "$IN_CONTAINER" = "1" ]; then
        container_sdk_dir="$effective_sdk_dir"
    fi
    local -a probe_cmd=(
        ./tools/spikes/bk7259_component_probe/probe.sh
        --profile "$probe_profile"
        --sdk-dir "$container_sdk_dir"
        --config-mode "$CONFIG_MODE"
        --build
    )
    if [ "$target_chip" != "bk7259" ]; then
        probe_cmd+=(--chip "$target_chip")
    fi

    if [ "$PROFILE" = "robot" ]; then
        if [ "$IN_CONTAINER" = "1" ]; then
            probe_cmd+=(--solution-dir "$SOLUTION_DIR")
        else
            volume_args+=(-v "$SOLUTION_DIR:/work/solution:ro")
            probe_cmd+=(--solution-dir /work/solution)
        fi
    fi

    if [ "$CLEAN_BUILD" -eq 1 ]; then
        probe_cmd+=(--clean-build)
    fi

    if [ "$NO_PROBE" -eq 1 ]; then
        probe_cmd+=(--no-probe)
    fi

    if [ "${#EXTRA_PROBE_ARGS[@]}" -gt 0 ]; then
        probe_cmd+=("${EXTRA_PROBE_ARGS[@]}")
    fi

    if [ "$IN_CONTAINER" = "1" ]; then
        (cd "$FRAMEWORK_DIR" && "${probe_cmd[@]}")
        return
    fi

    # shellcheck disable=SC2086
    docker run $DOCKER_OPTION --rm \
        "${volume_args[@]}" \
        -w /work/framework \
        -u "$(id -u)" \
        "${DOCKER_IMAGE}:${DOCKER_IMAGE_VERSION}" \
        "${probe_cmd[@]}"
}

main() {
    parse_args "$@"
    if [[ "$BOARD" == bk7239n_wf29 ]]; then
        if [[ -z "$EXAMPLE" ]]; then
            echo "ERROR: bk7239n_wf29 requires --example <name> (e.g. hello_world, gpio_led_blink, uart_echo, wifi_scan)" >&2
            exit 2
        fi
        if [[ "$PROFILE" != minimal || -n "$CONFIG_MODE_EXPLICIT" || -n "$SOLUTION_DIR_EXPLICIT" ||
              "${#EXTRA_PROBE_ARGS[@]}" -gt 0 ]]; then
            echo "ERROR: bk7239n_wf29 requires a standalone build without AP/CP probe options" >&2
            exit 2
        fi
        if [[ "$SDK_DIR_EXPLICIT" -eq 0 ]]; then
            SDK_DIR="$BK_DEPS_ROOT/bk_idk"
        fi
        if [[ "$CLEAN_BUILD" -eq 0 ]]; then
            export BK_WF29_BUILD_MODE="incremental"
        elif [[ "$CLEAN_EXPLICIT" -eq 1 ]]; then
            export BK_WF29_BUILD_MODE="clean"
        else
            export BK_WF29_BUILD_MODE="auto"
        fi
        if [[ "$IN_CONTAINER" == "1" ]]; then
            export BK_WF29_NATIVE=1
        fi
        if [[ "${BK_WF29_NATIVE:-0}" == 1 ]]; then
            bash "$FRAMEWORK_DIR/tools/sdk_patch/build_bk7239n.sh" "$SDK_DIR" "$EXAMPLE"
        else
            check_docker_exist
            check_linux_user_group
            check_docker_run
            check_image_exist
            set_docker_option
            export DOCKER_OPTION
            ensure_build_image
            bash "$FRAMEWORK_DIR/tools/sdk_patch/build_bk7239n.sh" "$SDK_DIR" "$EXAMPLE" "$BUILD_IMAGE"
        fi
        return
    fi
    if [ "$IN_CONTAINER" != "1" ]; then
        check_docker_exist
        check_linux_user_group
        check_docker_run
        check_image_exist
        set_docker_option
    fi
    check_checkouts
    docker_run_build
}

main "$@"
