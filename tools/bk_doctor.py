# SPDX-License-Identifier: Apache-2.0
"""Read-only environment doctor for bk-open-framework (Docker, image, disk, SDKs, serial)."""

from __future__ import annotations

import importlib.util
import os
from pathlib import Path
import platform
import re
import shutil
import subprocess
import sys
from typing import Any, Callable, Dict, List, Optional, Tuple

from tools.bk_build import is_wsl_environment


MIN_DOCKER_IMAGE_VERSION = (1, 5)
DOCKER_IMAGE_REPO = "bekencorp/armino-idk"
MIN_FREE_DISK_GIB = 8.0
_VERSION_TAG_RE = re.compile(r"^(\d+)\.(\d+)(?:\.\d+)*$")


def _pyyaml_fix_hint(os_name: Optional[str] = None) -> str:
    eff_os = os_name or platform.system()
    if eff_os == "Windows":
        return "python -m pip install -r requirements.txt (or pip install pyyaml)"
    return (
        "python3 -m venv .venv && . .venv/bin/activate && python -m pip install -r requirements.txt"
        "（或 pip install pyyaml；Linux 如缺少 venv，先执行 sudo apt install python3-venv）"
    )


def _parse_major_minor(tag: str) -> Optional[Tuple[int, int]]:
    m = _VERSION_TAG_RE.match(tag.strip())
    if not m:
        return None
    return int(m.group(1)), int(m.group(2))


def _default_run_cmd(cmd: List[str]) -> Tuple[int, str]:
    try:
        proc = subprocess.run(
            cmd,
            stdout=subprocess.PIPE,
            stderr=subprocess.STDOUT,
            text=True,
            errors="replace",
            timeout=10,
            check=False,
        )
        return proc.returncode, proc.stdout.strip()
    except (OSError, subprocess.TimeoutExpired) as exc:
        return 127, str(exc)


def _check_linux_docker_group(
    os_name: str,
    euid: int,
    run_cmd: Callable[[List[str]], Tuple[int, str]],
) -> Optional[Dict[str, Any]]:
    if os_name != "Linux" or euid == 0:
        return None
    if os.environ.get("BK_DOCKER_SKIP_GROUP_CHECK") == "1":
        return {
            "id": "docker_group",
            "status": "ok",
            "title": "Linux docker 用户组权限",
            "detail": "已通过 BK_DOCKER_SKIP_GROUP_CHECK=1 跳过",
            "fix": None,
        }
    rc, out = run_cmd(["id", "-nG"])
    groups = out.split() if rc == 0 else []
    if "docker" in groups:
        return {
            "id": "docker_group",
            "status": "ok",
            "title": "Linux docker 用户组权限",
            "detail": "当前用户已加入 docker 组",
            "fix": None,
        }
    return {
        "id": "docker_group",
        "status": "fail",
        "title": "Linux docker 用户组权限",
        "detail": "当前用户不在 docker 组，执行编译会报权限错误",
        "fix": "sudo usermod -aG docker $USER && newgrp docker（或重新登录终端）",
    }


def _check_sdk_checkout(
    repo_root: Path,
    profile_file: str,
    rel_sdk_dir: str,
    label: str,
    has_yaml: bool = True,
    os_name: Optional[str] = None,
) -> Dict[str, Any]:
    manifest_path = repo_root / "platforms" / profile_file
    sdk_dir = repo_root / rel_sdk_dir
    profile_name = profile_file[:-5] if profile_file.endswith(".yaml") else profile_file
    if not manifest_path.is_file():
        return {
            "id": f"sdk_{profile_name}",
            "status": "warn",
            "title": label,
            "detail": f"未找到 manifest: {profile_file}",
            "fix": None,
        }
    if not sdk_dir.exists():
        return {
            "id": f"sdk_{profile_name}",
            "status": "warn",
            "title": label,
            "detail": f"尚未拉取 ({rel_sdk_dir})",
            "fix": f"./tools/bk fetch --profile {profile_name}",
        }
    if not has_yaml:
        return {
            "id": f"sdk_{profile_name}",
            "status": "warn",
            "title": label,
            "detail": f"已检测到目录 ({rel_sdk_dir})，安装 PyYAML 后可校验锁定提交号",
            "fix": _pyyaml_fix_hint(os_name),
        }
    from tools.bk_manifest import ManifestValidationError, load_manifest, verify_git_checkout_sha

    manifest = load_manifest(manifest_path)
    expected_sha = manifest["sdk"]["peeled_commit_sha"]
    try:
        verify_git_checkout_sha(sdk_dir, expected_sha, "SDK")
        return {
            "id": f"sdk_{profile_name}",
            "status": "ok",
            "title": label,
            "detail": f"已就绪 ({rel_sdk_dir} @ {expected_sha[:8]})",
            "fix": None,
        }
    except ManifestValidationError as exc:
        return {
            "id": f"sdk_{profile_name}",
            "status": "fail",
            "title": label,
            "detail": str(exc),
            "fix": f"./tools/bk fetch --profile {profile_name}",
        }


def run_env_doctor(
    repo_root: Path,
    which_fn: Callable[[str], Optional[str]] = shutil.which,
    run_cmd: Callable[[List[str]], Tuple[int, str]] = _default_run_cmd,
    os_name: Optional[str] = None,
    euid: Optional[int] = None,
    is_wsl: Optional[bool] = None,
    free_bytes: Optional[int] = None,
    has_yaml: Optional[bool] = None,
    container_mode: Optional[bool] = None,
) -> Dict[str, Any]:
    """Run read-only environment readiness checks for building and flashing firmware."""
    repo_root = Path(repo_root).resolve()
    eff_os = os_name or platform.system()
    eff_euid = euid if euid is not None else (os.geteuid() if hasattr(os, "geteuid") else 1000)
    eff_wsl = is_wsl if is_wsl is not None else is_wsl_environment()
    eff_has_yaml = has_yaml if has_yaml is not None else (importlib.util.find_spec("yaml") is not None)
    eff_container = (
        container_mode
        if container_mode is not None
        else os.environ.get("BK_DOCTOR_CONTAINER_MODE") == "1"
    )
    checks: List[Dict[str, Any]] = []

    # 1. Python & PyYAML
    py_ver = f"Python {sys.version_info.major}.{sys.version_info.minor}.{sys.version_info.micro}"
    if eff_has_yaml:
        checks.append(
            {
                "id": "python",
                "status": "ok",
                "title": "Python 与 PyYAML",
                "detail": f"{py_ver} (PyYAML 已就绪)",
                "fix": None,
            }
        )
    else:
        checks.append(
            {
                "id": "python",
                "status": "fail",
                "title": "Python 与 PyYAML",
                "detail": f"{py_ver} 缺少 PyYAML（拉取 SDK 与固件编译需要）",
                "fix": _pyyaml_fix_hint(eff_os),
            }
        )

    # 2. Docker CLI + Linux group + Daemon + Armino image
    if eff_container:
        checks.append(
            {
                "id": "host_checks",
                "status": "ok",
                "title": "Host-level checks (Docker/disk/bk_loader)",
                "detail": "Skipped inside container; tools\\bk.ps1 verifies Docker Desktop and image before launch",
                "fix": None,
            }
        )
    else:
        docker_path = which_fn("docker")
        if not docker_path:
            checks.append(
                {
                    "id": "docker_cli",
                    "status": "fail",
                    "title": "Docker",
                    "detail": "PATH 中未找到 docker 命令",
                    "fix": "安装 Docker Desktop（macOS / Windows WSL2）或 Docker Engine（Linux）",
                }
            )
        else:
            checks.append(
                {
                    "id": "docker_cli",
                    "status": "ok",
                    "title": "Docker CLI",
                    "detail": docker_path,
                    "fix": None,
                }
            )
            grp_check = _check_linux_docker_group(eff_os, eff_euid, run_cmd)
            if grp_check is not None:
                checks.append(grp_check)

            if grp_check is None or grp_check["status"] == "ok":
                rc_info, _ = run_cmd(["docker", "info"])
                if rc_info != 0:
                    checks.append(
                        {
                            "id": "docker_daemon",
                            "status": "fail",
                            "title": "Docker 服务",
                            "detail": "Docker 守护进程未运行或无法连接",
                            "fix": "启动 Docker Desktop（macOS/Windows）或执行 sudo systemctl start docker（Linux）",
                        }
                    )
                else:
                    checks.append(
                        {
                            "id": "docker_daemon",
                            "status": "ok",
                            "title": "Docker 服务",
                            "detail": "运行正常",
                            "fix": None,
                        }
                    )
                    rc_img, img_out = run_cmd(
                        ["docker", "images", "--format", "{{.Repository}} {{.Tag}}"]
                    )
                    versions: List[Tuple[Tuple[int, int], str]] = []
                    if rc_img == 0:
                        for line in img_out.splitlines():
                            parts = line.strip().split()
                            if len(parts) >= 2 and parts[0] == DOCKER_IMAGE_REPO:
                                parsed = _parse_major_minor(parts[1])
                                if parsed is not None:
                                    versions.append((parsed, parts[1]))
                    if not versions:
                        checks.append(
                            {
                                "id": "docker_image",
                                "status": "fail",
                                "title": f"编译镜像 ({DOCKER_IMAGE_REPO})",
                                "detail": "未安装 bekencorp/armino-idk（要求 >= 1.5）",
                                "fix": (
                                    "docker pull bekencorp/armino-idk:1.5"
                                    "（国内慢可从 https://dl.bekencorp.com/tools/arminosdk/docker_img/armino-idk 下载后 docker load -i 导入）"
                                ),
                            }
                        )
                    else:
                        versions.sort(key=lambda item: item[0], reverse=True)
                        best_ver, best_tag = versions[0]
                        if best_ver >= MIN_DOCKER_IMAGE_VERSION:
                            checks.append(
                                {
                                    "id": "docker_image",
                                    "status": "ok",
                                    "title": f"编译镜像 ({DOCKER_IMAGE_REPO})",
                                    "detail": f"已就绪 ({DOCKER_IMAGE_REPO}:{best_tag})",
                                    "fix": None,
                                }
                            )
                        else:
                            checks.append(
                                {
                                    "id": "docker_image",
                                    "status": "fail",
                                    "title": f"编译镜像 ({DOCKER_IMAGE_REPO})",
                                    "detail": f"当前版本过低 ({best_tag}，要求 >= 1.5)",
                                    "fix": "docker pull bekencorp/armino-idk:1.5",
                                }
                            )

        # 3. Disk space
        try:
            avail = free_bytes if free_bytes is not None else shutil.disk_usage(repo_root).free
            avail_gib = avail / (1024.0 ** 3)
            if avail_gib < MIN_FREE_DISK_GIB:
                checks.append(
                    {
                        "id": "disk_space",
                        "status": "warn",
                        "title": "磁盘剩余空间",
                        "detail": f"当前仅剩 {avail_gib:.1f} GiB（建议 >= {int(MIN_FREE_DISK_GIB)} GiB）",
                        "fix": "清理磁盘空间以免 SDK 解包或全量编译中途失败",
                    }
                )
            else:
                checks.append(
                    {
                        "id": "disk_space",
                        "status": "ok",
                        "title": "磁盘剩余空间",
                        "detail": f"可用 {avail_gib:.1f} GiB",
                        "fix": None,
                    }
                )
        except OSError:
            pass

    # 4. WSL2 slow-mount warning
    if eff_wsl and re.match(r"^/mnt/[a-zA-Z]/", str(repo_root)):
        checks.append(
            {
                "id": "wsl_path",
                "status": "warn",
                "title": "WSL2 仓库目录位置",
                "detail": f"当前位于 Windows 挂载盘 ({repo_root})，跨系统 IO 会导致拉取和编译显著变慢",
                "fix": "建议将仓库克隆到 WSL2 Linux 主目录（如 ~/bk-open-framework）",
            }
        )

    # 5. External SDK checkouts (informational/warn when not fetched yet, fail if SHA mismatched)
    checks.append(
        _check_sdk_checkout(
            repo_root,
            "bk7259_minimal.yaml",
            "external/bk_avdk_smp",
            "BK7259 SDK (release/v4.0.1.11)",
            has_yaml=eff_has_yaml,
            os_name=eff_os,
        )
    )
    checks.append(
        _check_sdk_checkout(
            repo_root,
            "bk7258_ai_kit.yaml",
            "external/v311/bk_avdk_smp",
            "BK7258 SDK (release/v3.1.1.10, 按需)",
            has_yaml=eff_has_yaml,
            os_name=eff_os,
        )
    )

    checks.append(
        _check_sdk_checkout(
            repo_root,
            "bk7239n_wf29.yaml",
            "external/bk_idk",
            "BK7239N SDK (WF29, optional)",
            has_yaml=eff_has_yaml,
            os_name=eff_os,
        )
    )

    # 6. Host build toolchain (optional; required for `./tools/bk test --host-only`)
    git_path = which_fn("git")
    checks.append(
        {
            "id": "git_cli",
            "status": "ok" if git_path else "warn",
            "title": "Git（拉取上游 SDK 与补丁应用）",
            "detail": git_path if git_path else "PATH 中未找到 git 命令",
            "fix": None if git_path else "安装 git（macOS: xcode-select --install; Ubuntu: sudo apt install git）",
        }
    )
    cmake_path = which_fn("cmake")
    cc_path = which_fn("cc") or which_fn("gcc") or which_fn("clang")
    if cmake_path and cc_path:
        checks.append(
            {
                "id": "host_toolchain",
                "status": "ok",
                "title": "Host 测试工具链 (cmake / C 编译器)",
                "detail": f"{cmake_path}, {cc_path}",
                "fix": None,
            }
        )
    else:
        missing = [name for name, val in (("cmake", cmake_path), ("gcc/clang", cc_path)) if not val]
        checks.append(
            {
                "id": "host_toolchain",
                "status": "warn",
                "title": "Host 测试工具链 (cmake / C 编译器, 按需)",
                "detail": f"缺少 {', '.join(missing)}（仅运行 ./tools/bk test --host-only 时需要）",
                "fix": "macOS: xcode-select --install && brew install cmake；Ubuntu: sudo apt install cmake build-essential",
            }
        )

    # 7. Flash tool (optional; browser BKFIL Web works without bk_loader)
    if not eff_container:
        loader_path = which_fn("bk_loader")
        if loader_path:
            checks.append(
                {
                    "id": "bk_loader",
                    "status": "ok",
                    "title": "命令行烧录工具 (bk_loader)",
                    "detail": loader_path,
                    "fix": None,
                }
            )
        else:
            checks.append(
                {
                    "id": "bk_loader",
                    "status": "warn",
                    "title": "命令行烧录工具 (bk_loader, 可选)",
                    "detail": "PATH 中未安装 bk_loader",
                    "fix": "可直接用 Chrome/Edge 打开 https://connect.aclsemi.com/download 零安装烧录，或按文档安装 bk_loader",
                }
            )

    fail_count = sum(1 for c in checks if c["status"] == "fail")
    warn_count = sum(1 for c in checks if c["status"] == "warn")
    return {
        "schema_version": 1,
        "status": "OK" if fail_count == 0 else "FAIL",
        "exit_code": 0 if fail_count == 0 else 1,
        "fail_count": fail_count,
        "warn_count": warn_count,
        "checks": checks,
    }


def format_env_doctor_report(report: Dict[str, Any]) -> str:
    icons = {"ok": "✓", "warn": "!", "fail": "✗"}
    lines = [
        f"BK DOCTOR: {report['status']} (fail={report['fail_count']}, warn={report['warn_count']})"
    ]
    for item in report["checks"]:
        icon = icons.get(item["status"], "?")
        lines.append(f"  [{icon}] {item['title']}: {item['detail']}")
        if item.get("fix"):
            lines.append(f"      -> {item['fix']}")
    return "\n".join(lines)
