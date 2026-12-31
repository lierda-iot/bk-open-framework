# SPDX-License-Identifier: Apache-2.0
"""Low-noise firmware build runner, log inspector, and host test runner for bk-open-framework."""

from __future__ import annotations

from datetime import datetime, timezone
import hashlib
import json
import os
from pathlib import Path
import re
import select
import shutil
import subprocess
import sys
import time
from typing import Any, Callable, Dict, List, Optional, TextIO, Tuple


DEFAULT_RUNS_REL = Path(".bk-runs")

ANSI_ESCAPE_RE = re.compile(r"\x1b\[[0-9;?]*[ -/]*[@-~]|\x1b\][^\x07]*\x07")
WARNING_RE = re.compile(r"(?i)(?::\s*warning:|^CMake Warning\b)")

ERROR_PATTERNS: List[Tuple[str, re.Pattern[str]]] = [
    (
        "docker_error",
        re.compile(
            r"Docker not started|You don't have docker installed|"
            r"Docker build image .* does not exist|"
            r"Docker image version is outdated|"
            r"permission denied while trying to connect to the Docker daemon|"
            r"does not belong to the docker group",
            re.IGNORECASE,
        ),
    ),
    ("cmake_error", re.compile(r"^CMake Error\b")),
    ("compile_error", re.compile(r":\d+(?::\d+)?:\s*(?:fatal\s+)?error:")),
    (
        "linker_error",
        re.compile(
            r"undefined reference to|multiple definition of|"
            r"ld returned 1 exit status|region .* overflowed by|cannot find -l"
        ),
    ),
    (
        "kconfig_error",
        re.compile(
            r"(?i)(?:(?<![a-z0-9_])(?:Kconfig|defconfig)(?![a-z0-9_])[^\n]*\berror(?:\s*:|\s+parsing)"
            r"|\berror\s+parsing\s+.*Kconfig)"
        ),
    ),
    ("script_error", re.compile(r"^ERROR:")),
]

_STAGE_LABELS: Dict[str, str] = {
    "env_check": "检查 Docker 与构建环境",
    "prepare": "准备 SDK 工作区与补丁",
    "ap_config": "配置 AP 核 (CMake / Kconfig)",
    "ap_compile": "编译 AP 核",
    "cp_config": "配置 CP 核 (CMake / Kconfig)",
    "cp_compile": "编译 CP 核",
    "ap_cp_config": "并行配置 AP/CP 核 (CMake / Kconfig)",
    "ap_cp_compile": "并行编译 AP/CP 核",
    "package": "打包合并固件 (all-app.bin)",
}
_COMPILE_STAGES = frozenset({"ap_compile", "cp_compile", "ap_cp_compile"})
_SPINNER_FRAMES = ("⠋", "⠙", "⠹", "⠸", "⠼", "⠴", "⠦", "⠧", "⠇", "⠏")
_PREPARE_STAGE_RE = re.compile(
    r"^(?:manifest=|sdk_checkout_verified=|\[UPDATE ONLY\]|\[INJECT\b|Prepared patched SDK workspace|Cloning into\b)"
)
_NINJA_LINE_RE = re.compile(r"^\[(\d+)/(\d+)\]\s*(.*)$")
_AP_TARGET_RE = re.compile(
    r"(?:^build\s+bk725\d_ap\b|for target\s+bk725\d_ap\b)", re.IGNORECASE
)
_CP_TARGET_RE = re.compile(
    r"(?:^build\s+bk725\d(?!_ap)\b|for target\s+bk725\d(?!_ap)\b)", re.IGNORECASE
)
_PACKAGE_STAGE_RE = re.compile(
    r"Enter Armino Package|\[bk_packager\|INFO\]|^do qspi package\b"
)


def _format_mmss(seconds: float) -> str:
    total = max(0, int(seconds))
    mins, secs = divmod(total, 60)
    return f"{mins:02d}:{secs:02d}"


def _format_bar(cur: int, total: int, width: int = 16) -> str:
    if total <= 0:
        return ""
    clamped = max(0, min(cur, total))
    pct = int(clamped * 100 / total)
    filled = int(clamped * width / total)
    return f"{'█' * filled}{'░' * (width - filled)} {pct:3d}%"


class BuildProgressTracker:
    """Track Armino AP/CP build stages and render bounded single-line TTY progress."""

    def __init__(
        self,
        stream: Optional[TextIO] = None,
        is_tty: Optional[bool] = None,
        clock: Callable[[], float] = time.monotonic,
        header: Optional[str] = None,
    ) -> None:
        self.stream = stream if stream is not None else sys.stderr
        if is_tty is None:
            self.is_tty = bool(getattr(self.stream, "isatty", lambda: False)())
        else:
            self.is_tty = is_tty
        self.clock = clock
        self._start_t = self.clock()
        self._stage = "env_check"
        self._stage_t = self._start_t
        self._ninja_cur = 0
        self._ninja_total = 0
        self._ninja_streams: Dict[int, int] = {}
        self._spinner_idx = 0
        self._last_render_t = 0.0
        self._live_drawn = False
        self.stages_history: List[Tuple[str, float]] = []

        if header:
            self.stream.write(f"{header}\n")
        if self.is_tty:
            self._render_live(force=True)
        else:
            self.stream.write(f"  -> {_STAGE_LABELS[self._stage]}...\n")
            self.stream.flush()

    @property
    def current_stage(self) -> str:
        return self._stage

    def _switch_stage(self, new_stage: str, keep_ninja: bool = False) -> None:
        if new_stage == self._stage:
            return
        now = self.clock()
        stage_elapsed = max(0.0, now - self._stage_t)
        self.stages_history.append((self._stage, round(stage_elapsed, 2)))
        prev_label = _STAGE_LABELS[self._stage]
        if self._ninja_total > 1 and self._stage in _COMPILE_STAGES:
            prev_detail = f" [{self._ninja_cur}/{self._ninja_total}]"
        else:
            prev_detail = ""
        if self.is_tty and self._live_drawn:
            self.stream.write("\r\x1b[2K")
            self._live_drawn = False
        self.stream.write(f"  ✓ {prev_label}{prev_detail} ({stage_elapsed:.1f}s)\n")

        self._stage = new_stage
        self._stage_t = now
        if not keep_ninja:
            self._ninja_cur = 0
            self._ninja_total = 0
            self._ninja_streams.clear()
        if self.is_tty:
            self._render_live(force=True)
        else:
            self.stream.write(f"  -> {_STAGE_LABELS[self._stage]}...\n")
            self.stream.flush()

    def feed_line(self, raw_line: str) -> None:
        line = strip_ansi(raw_line).strip()
        if not line:
            return
        if _PACKAGE_STAGE_RE.search(line):
            self._switch_stage("package")
            return
        if self._stage == "env_check" and _PREPARE_STAGE_RE.search(line):
            self._switch_stage("prepare")
            return
        if _AP_TARGET_RE.search(line):
            if self._stage in ("env_check", "prepare"):
                self._switch_stage("ap_config")
            elif self._stage == "cp_config":
                self._switch_stage("ap_cp_config")
            return
        if _CP_TARGET_RE.search(line):
            if self._stage in ("env_check", "prepare", "ap_compile"):
                self._switch_stage("cp_config")
            elif self._stage == "ap_config":
                self._switch_stage("ap_cp_config")
            return
        m = _NINJA_LINE_RE.match(line)
        if m:
            cur = int(m.group(1))
            total = int(m.group(2))
            desc = m.group(3)
            if cur == 0 and "Re-running CMake" in desc:
                return
            if total >= 1 and cur >= 1:
                if self._stage == "ap_cp_config":
                    self._switch_stage("ap_cp_compile")
                elif self._stage in ("env_check", "prepare", "ap_config"):
                    self._switch_stage("ap_compile")
                elif self._stage == "cp_config":
                    self._switch_stage("cp_compile")
                elif self._stage in ("ap_compile", "cp_compile") and self._ninja_streams and total not in self._ninja_streams:
                    # Interleaved Ninja totals while compiling -> upgrade cleanly to parallel AP/CP progress
                    self._stage = "ap_cp_compile"
                self._ninja_streams[total] = max(self._ninja_streams.get(total, 0), min(cur, total))
                self._ninja_cur = sum(self._ninja_streams.values())
                self._ninja_total = sum(self._ninja_streams.keys())
                if self.is_tty:
                    self._render_live(force=False)

    def tick(self) -> None:
        if self.is_tty:
            self._render_live(force=False)

    def _render_live(self, force: bool = False) -> None:
        now = self.clock()
        if not force and (now - self._last_render_t) < 0.12:
            return
        self._last_render_t = now
        spin = _SPINNER_FRAMES[self._spinner_idx % len(_SPINNER_FRAMES)]
        self._spinner_idx += 1
        label = _STAGE_LABELS[self._stage]
        total_mmss = _format_mmss(now - self._start_t)
        if self._ninja_total > 1 and self._stage in _COMPILE_STAGES:
            bar = _format_bar(self._ninja_cur, self._ninja_total)
            line = f"  {spin} {label} [{self._ninja_cur}/{self._ninja_total}] {bar}  {total_mmss}"
        else:
            line = f"  {spin} {label}...  {total_mmss}"
        self.stream.write(f"\r\x1b[2K{line}")
        self.stream.flush()
        self._live_drawn = True

    def finish(self, ok: bool) -> None:
        now = self.clock()
        stage_elapsed = max(0.0, now - self._stage_t)
        self.stages_history.append((self._stage, round(stage_elapsed, 2)))
        label = _STAGE_LABELS[self._stage]
        detail = ""
        if self._ninja_total > 1 and self._stage in _COMPILE_STAGES:
            detail = f" [{self._ninja_cur}/{self._ninja_total}]"
        if self.is_tty and self._live_drawn:
            self.stream.write("\r\x1b[2K")
            self._live_drawn = False
        mark = "✓" if ok else "✗"
        self.stream.write(f"  {mark} {label}{detail} ({stage_elapsed:.1f}s)\n")
        self.stream.flush()


def diagnose_build_failure(
    clean_text: str,
    category: Optional[str],
    first_error_text: Optional[str] = None,
) -> Optional[Dict[str, Any]]:
    """Map recognized build failures to plain Chinese root-cause & recovery hints."""
    if category is None:
        return None

    blob = f"{first_error_text or ''}\n{clean_text}"

    if re.search(r"You don't have docker installed", blob, re.IGNORECASE):
        return {
            "title": "未检测到 Docker",
            "cause": "当前环境 PATH 中没有 docker 命令，无法启动 Armino 编译容器。",
            "fixes": [
                "安装 Docker Desktop（macOS / Windows WSL2）或 Docker Engine（Linux）",
                "安装完成后拉取镜像：docker pull bekencorp/armino-idk:1.5",
            ],
        }
    if re.search(r"Docker not started", blob, re.IGNORECASE):
        return {
            "title": "Docker 服务未启动",
            "cause": "本机已安装 Docker，但 Docker 守护进程当前未运行。",
            "fixes": [
                "macOS / Windows：打开 Docker Desktop 并等待状态就绪",
                "Linux：运行 sudo systemctl start docker 后重试",
            ],
        }
    if re.search(
        r"does not belong to the docker group|permission denied while trying to connect to the Docker daemon",
        blob,
        re.IGNORECASE,
    ):
        return {
            "title": "当前用户无权访问 Docker",
            "cause": "Linux 当前账号不在 docker 用户组中。",
            "fixes": [
                "运行：sudo usermod -aG docker $USER",
                "重新登录终端（或执行 newgrp docker）后再重试构建",
            ],
        }
    if re.search(
        r"Docker build image .* does not exist|Docker image version is outdated",
        blob,
        re.IGNORECASE,
    ):
        return {
            "title": "缺少或过期 Armino 编译镜像",
            "cause": "本机未安装 bekencorp/armino-idk（要求版本 >= 1.5）。",
            "fixes": [
                "拉取官方镜像：docker pull bekencorp/armino-idk:1.5",
                "如国内拉取慢，可从 https://dl.bekencorp.com/tools/arminosdk/docker_img/armino-idk 下载离线包并用 docker load -i <文件> 导入",
            ],
        }
    if re.search(r"SDK directory not found", blob, re.IGNORECASE):
        m = re.search(r"\./tools/bk fetch --profile [^\s)'\"]+", blob)
        fetch_cmd = m.group(0) if m else "./tools/bk fetch --profile bk7259_minimal"
        return {
            "title": "未找到外置 SDK 目录",
            "cause": "尚未拉取当前目标所需版本的 Beken Armino SMP SDK。",
            "fixes": [
                f"先拉取 SDK：{fetch_cmd}",
                "如构建 bk7258_ai_kit 示例，请执行：./tools/bk fetch --profile bk7258_ai_kit",
            ],
        }
    if re.search(r"solution directory not found", blob, re.IGNORECASE):
        return {
            "title": "未找到 bk_solution_ai 目录",
            "cause": "robot Profile 需要外置 bk_solution_ai 仓库。",
            "fixes": ["./tools/bk fetch --profile bk7259_robot"],
        }
    if re.search(
        r"checkout HEAD mismatch|SDK workspace has uncommitted changes",
        blob,
        re.IGNORECASE,
    ):
        return {
            "title": "SDK 版本与锁定基线不一致或存在本地修改",
            "cause": "external/ 下的 SDK 提交号与 platforms/*.yaml 不符，或包含未提交改动。",
            "fixes": [
                "重新同步到锁定版本：./tools/bk fetch --profile <对应 profile>",
                "确认 external/ 下无手工修改（业务改动请放在本仓库 components/ 或 examples/）",
            ],
        }
    if re.search(
        r"missing prebuilt archive|undefined reference to `bk_(?:carplay|net_diag)_",
        blob,
        re.IGNORECASE,
    ):
        return {
            "title": "缺少预编译静态库组件",
            "cause": "当前示例依赖以 .a 形式交付的预编译组件，但本地尚未拉取。",
            "fixes": [
                "拉取并校验预编译库：./tools/bk fetch-prebuilt",
                "离线环境可使用：./tools/bk fetch-prebuilt --local-dir <目录>",
            ],
        }
    if re.search(
        r"(?:qrcode|esp_schedule|iot_button|aht20)\.h:\s*No such file or directory|Missing managed component directory",
        blob,
        re.IGNORECASE,
    ):
        return {
            "title": "缺少 Espressif 第三方组件",
            "cause": "managed_components/ 中缺少当前示例引用的 ESP 组件。",
            "fixes": ["./tools/bk esp-fetch"],
        }
    if re.search(r"region .* overflowed by", blob, re.IGNORECASE):
        return {
            "title": "固件体积或内存超出分区上限",
            "cause": "链接阶段检测到 Flash / RAM / IRAM 段溢出。",
            "fixes": [
                "确认 --board 与实际开发板 Flash/PSRAM 容量一致",
                "检查 boards/<board>/partitions/ 分区表或在示例 defconfig.fragment 中裁剪未使用的模块",
            ],
        }
    if category == "kconfig_error":
        return {
            "title": "Kconfig / defconfig 配置解析失败",
            "cause": "板级或示例配置项存在语法错误、依赖冲突或无效选项。",
            "fixes": [
                "根据上方摘录检查对应 defconfig / defconfig.fragment / Kconfig",
                "修复配置后请追加 --clean 执行一次全量刷新",
            ],
        }
    if category == "cmake_error":
        return {
            "title": "CMake 配置阶段失败",
            "cause": "工程或组件 CMakeLists.txt 解析出错，或工作区缓存与当前目标不匹配。",
            "fixes": [
                "查看上方首条 CMake Error 提示的缺失文件或组件名",
                "如刚切换板卡/示例或改过目录结构，尝试追加 --clean 重新构建",
            ],
        }
    if category == "linker_error":
        return {
            "title": "链接阶段失败",
            "cause": "存在未定义符号、重复定义或缺少静态库依赖。",
            "fixes": [
                "检查对应组件是否已加入 CMakeLists.txt 的 REQUIRES / PRIV_REQUIRES",
                "若涉及预编译组件，先执行 ./tools/bk fetch-prebuilt",
            ],
        }
    if category == "compile_error":
        return {
            "title": "C/C++ 源码编译失败",
            "cause": "编译器在源码中发现语法、头文件或类型错误。",
            "fixes": [
                "优先处理上方摘录中的第一条 error（后续错误往往由第一条引发）",
                "查看完整上下文：./tools/bk build-inspect --run latest --grep \"error:\"",
            ],
        }
    return {
        "title": "构建过程异常退出",
        "cause": "脚本或构建工具返回非零状态码。",
        "fixes": [
            "检索日志中的关键报错：./tools/bk build-inspect --run latest --grep \"ERROR|error|fatal\" -i"
        ],
    }


def strip_ansi(text: str) -> str:
    """Remove ANSI terminal escape sequences and normalize line endings."""
    cleaned = ANSI_ESCAPE_RE.sub("", text)
    cleaned = cleaned.replace("\r\n", "\n").replace("\r", "\n")
    return cleaned


def compute_sha256(path: Path) -> str:
    h = hashlib.sha256()
    with path.open("rb") as fh:
        for chunk in iter(lambda: fh.read(65536), b""):
            h.update(chunk)
    return h.hexdigest()


def analyze_build_log(
    clean_text: str,
    exit_code: int,
    context_before: int = 3,
    context_after: int = 12,
    max_excerpt_lines: int = 25,
) -> Dict[str, Any]:
    """Count warnings and extract the earliest recognized root-cause failure excerpt."""
    lines = clean_text.splitlines()
    warning_count = sum(1 for line in lines if WARNING_RE.search(line))

    if exit_code == 0:
        return {
            "warning_count": warning_count,
            "category": None,
            "first_error_line": None,
            "first_error_text": None,
            "excerpt": [],
            "guidance": None,
        }

    best_idx: Optional[int] = None
    best_cat: Optional[str] = None
    for idx, line in enumerate(lines):
        for cat, pat in ERROR_PATTERNS:
            if pat.search(line):
                best_idx = idx
                best_cat = cat
                break
        if best_idx is not None:
            break

    if best_idx is not None:
        start = max(0, best_idx - context_before)
        end = min(len(lines), best_idx + context_after + 1)
        if end - start > max_excerpt_lines:
            end = start + max_excerpt_lines
        excerpt = [f"{i + 1}: {lines[i]}" for i in range(start, end)]
        first_err = lines[best_idx].strip()
        return {
            "warning_count": warning_count,
            "category": best_cat,
            "first_error_line": best_idx + 1,
            "first_error_text": first_err,
            "excerpt": excerpt,
            "guidance": diagnose_build_failure(clean_text, best_cat, first_err),
        }

    tail_start = max(0, len(lines) - max_excerpt_lines)
    excerpt = [f"{i + 1}: {lines[i]}" for i in range(tail_start, len(lines))]
    first_err = lines[-1].strip() if lines else None
    return {
        "warning_count": warning_count,
        "category": "unknown_failure",
        "first_error_line": len(lines) if lines else None,
        "first_error_text": first_err,
        "excerpt": excerpt,
        "guidance": diagnose_build_failure(clean_text, "unknown_failure", first_err),
    }


def is_wsl_environment() -> bool:
    """Return True when running inside Windows Subsystem for Linux (WSL)."""
    if os.environ.get("WSL_DISTRO_NAME") or os.environ.get("WSL_INTEROP"):
        return True
    proc_ver = Path("/proc/version")
    if proc_ver.is_file():
        try:
            return "microsoft" in proc_ver.read_text(encoding="utf-8", errors="ignore").lower()
        except OSError:
            return False
    return False


def resolve_wsl_windows_path(
    path: Path,
    is_wsl: Optional[bool] = None,
    distro_name: Optional[str] = None,
    wslpath_bin: Optional[str] = None,
) -> Optional[str]:
    """Convert a POSIX path inside WSL to a Windows-accessible UNC/drive path."""
    if is_wsl is None:
        is_wsl = is_wsl_environment()
    if not is_wsl:
        return None
    tool = wslpath_bin if wslpath_bin is not None else shutil.which("wslpath")
    if tool:
        res = subprocess.run(
            [tool, "-w", str(path)],
            stdout=subprocess.PIPE,
            stderr=subprocess.DEVNULL,
            text=True,
            check=False,
        )
        converted = res.stdout.strip()
        if res.returncode == 0 and converted:
            return converted
    distro = distro_name if distro_name is not None else os.environ.get("WSL_DISTRO_NAME", "").strip()
    if distro:
        win_rel = str(path).lstrip("/").replace("/", "\\")
        return f"\\\\wsl.localhost\\{distro}\\{win_rel}"
    return None


def normalize_profile_and_board(
    profile: Optional[str],
    board: Optional[str],
) -> Tuple[Optional[str], Optional[str]]:
    """Mirror dbuild.sh full platform-name normalization so artifact/cache paths stay aligned."""
    norm_profile = profile
    norm_board = board
    if profile == "bk7259_minimal":
        norm_profile = "minimal"
    elif profile == "bk7259_robot":
        norm_profile = "robot"
    elif profile == "bk7259_usb_4g_ecm":
        norm_profile = "usb_4g_ecm"
    elif profile == "bk7258_ai_kit":
        norm_profile = "minimal"
        if not norm_board:
            norm_board = "bk7258_ai_kit"
    return norm_profile, norm_board


def resolve_expected_artifact(
    repo_root: Path,
    board: Optional[str] = None,
    example: Optional[str] = None,
    profile: Optional[str] = None,
    sdk_dir: Optional[str] = None,
) -> Path:
    """Resolve the expected all-app.bin output path matching dbuild.sh conventions."""
    norm_profile, norm_board = normalize_profile_and_board(profile, board)
    target_chip = "bk7258" if (norm_board or "").startswith("bk7258") else "bk7259"
    if norm_profile == "usb_4g_ecm" or norm_board or example:
        return (
            repo_root
            / ".build"
            / "sdk"
            / "bk_avdk_smp"
            / "build"
            / target_chip
            / "app"
            / "package"
            / "all-app.bin"
        )
    eff_profile = norm_profile or "robot"
    eff_sdk = Path(sdk_dir) if sdk_dir else (repo_root / "external" / "bk_avdk_smp")
    if eff_profile == "robot":
        return eff_sdk / "build" / "bk7259" / "beken_robot" / "package" / "all-app.bin"
    return eff_sdk / "build" / "bk7259" / "app" / "package" / "all-app.bin"


def _make_run_id() -> str:
    now = datetime.now(timezone.utc)
    return now.strftime("%Y%m%dT%H%M%SZ") + f"-{os.getpid()}"


def _update_latest_pointer(category_dir: Path, run_dir: Path) -> None:
    latest_link = category_dir / "latest"
    latest_txt = category_dir / "latest.txt"
    latest_txt.write_text(run_dir.name + "\n", encoding="utf-8")
    try:
        if latest_link.is_symlink() or latest_link.exists():
            latest_link.unlink()
        latest_link.symlink_to(run_dir.name)
    except OSError:
        # Symlink unsupported on this filesystem; latest.txt remains authoritative.
        pass


def resolve_run_dir(runs_root: Path, category: str, run: str = "latest") -> Path:
    """Resolve a stored run directory by name or 'latest'."""
    cat_dir = runs_root / category
    if run == "latest":
        latest_link = cat_dir / "latest"
        if latest_link.is_symlink() or latest_link.is_dir():
            resolved = latest_link.resolve()
            if resolved.is_dir():
                return resolved
        latest_txt = cat_dir / "latest.txt"
        if latest_txt.is_file():
            name = latest_txt.read_text(encoding="utf-8").strip()
            candidate = cat_dir / name
            if candidate.is_dir():
                return candidate
        raise FileNotFoundError(f"No stored '{category}' runs found under {cat_dir}")
    candidate = cat_dir / run
    if not candidate.is_dir():
        raise FileNotFoundError(f"Run directory not found: {candidate}")
    return candidate


def _load_build_state(build_runs_dir: Path) -> Dict[str, Any]:
    state_file = build_runs_dir / "state.json"
    if not state_file.is_file():
        return {}
    try:
        data = json.loads(state_file.read_text(encoding="utf-8"))
        return data if isinstance(data, dict) else {}
    except (OSError, json.JSONDecodeError):
        return {}


def _save_build_state(build_runs_dir: Path, payload: Dict[str, Any]) -> None:
    build_runs_dir.mkdir(parents=True, exist_ok=True)
    (build_runs_dir / "state.json").write_text(
        json.dumps(payload, indent=2, ensure_ascii=False) + "\n",
        encoding="utf-8",
    )


def _compute_config_fingerprint(
    repo_root: Path,
    board: Optional[str],
    example: Optional[str],
    profile: Optional[str],
) -> str:
    """Hash board/example/Kconfig/patch inputs so config edits invalidate incremental builds."""
    candidates: List[Path] = []
    if board:
        board_dir = repo_root / "boards" / board
        if board_dir.is_dir():
            candidates.extend(sorted(p for p in board_dir.rglob("*") if p.is_file()))
    if example:
        ex_dir = repo_root / "examples" / example
        for sub in ("app", "cp"):
            sub_dir = ex_dir / sub
            if sub_dir.is_dir():
                candidates.extend(sorted(p for p in sub_dir.glob("defconfig*") if p.is_file()))
                candidates.extend(sorted(p for p in sub_dir.glob("config*") if p.is_file()))
                cm_file = sub_dir / "CMakeLists.txt"
                if cm_file.is_file():
                    candidates.append(cm_file)
    if profile:
        for plat_name in (f"{profile}.yaml", f"bk7259_{profile}.yaml"):
            plat_file = repo_root / "platforms" / plat_name
            if plat_file.is_file():
                candidates.append(plat_file)
    prebuilt_manifest = repo_root / "prebuilt" / "manifest.yaml"
    if prebuilt_manifest.is_file():
        candidates.append(prebuilt_manifest)
    patch_dir = repo_root / "sdk_patches" / "bk_avdk_smp"
    patch_manifest = patch_dir / "manifest.yaml"
    if patch_manifest.is_file():
        candidates.append(patch_manifest)
    patches_subdir = patch_dir / "patches"
    if patches_subdir.is_dir():
        candidates.extend(sorted(p for p in patches_subdir.glob("*.patch") if p.is_file()))
    for kcfg_root in ("components", "product_components"):
        comp_dir = repo_root / kcfg_root
        if comp_dir.is_dir():
            candidates.extend(sorted(p for p in comp_dir.rglob("Kconfig") if p.is_file()))
            candidates.extend(
                sorted(
                    p
                    for p in comp_dir.glob("*/CMakeLists.txt")
                    if p.is_file()
                )
            )

    h = hashlib.sha256()
    seen = set()
    for p in candidates:
        rp = p.resolve()
        if rp in seen:
            continue
        seen.add(rp)
        try:
            rel = str(p.relative_to(repo_root))
        except ValueError:
            rel = str(p)
        h.update(rel.encode("utf-8"))
        h.update(b"\0")
        try:
            h.update(p.read_bytes())
        except OSError:
            continue
        h.update(b"\0")
    return h.hexdigest()[:16]


def decide_clean_mode(
    repo_root: Path,
    build_key: Dict[str, Any],
    clean: bool,
    incremental: bool,
    runs_root: Path,
) -> Tuple[bool, str]:
    """Choose clean vs incremental build safely."""
    if clean and incremental:
        raise ValueError("Cannot specify both --clean and --no-clean-build/--incremental")
    if clean:
        return True, "explicit --clean"
    if incremental:
        return False, "explicit --no-clean-build"

    state = _load_build_state(runs_root / "build")
    last_key = state.get("last_build_key")
    norm_profile, norm_board = normalize_profile_and_board(
        build_key.get("profile"),
        build_key.get("board"),
    )
    uses_workspace = bool(
        norm_board
        or build_key.get("example")
        or norm_profile == "usb_4g_ecm"
    )
    if uses_workspace:
        ws_git = repo_root / ".build" / "sdk" / "bk_avdk_smp" / ".git"
        if ws_git.exists() and last_key == build_key:
            return False, "auto incremental (matching target workspace)"
        if not ws_git.exists():
            return True, "auto clean (no existing .build workspace)"
        return True, "auto clean (target board/example/profile/config changed or unrecorded)"

    if last_key == build_key:
        return False, "auto incremental (matching profile)"
    return True, "auto clean (first recorded profile build or config changed)"


def _stream_build_with_progress(
    cmd: List[str],
    cwd: Path,
    raw_log_path: Path,
    tracker: BuildProgressTracker,
) -> int:
    """Run build command while mirroring raw bytes to log and feeding lines to tracker."""
    with raw_log_path.open("wb") as raw_fh:
        proc = subprocess.Popen(
            cmd,
            cwd=cwd,
            stdout=subprocess.PIPE,
            stderr=subprocess.STDOUT,
        )
        assert proc.stdout is not None
        buf = bytearray()
        use_select = os.name == "posix"
        fd = proc.stdout.fileno()
        try:
            while True:
                if use_select:
                    ready, _, _ = select.select([fd], [], [], 0.2)
                    if not ready:
                        tracker.tick()
                        if proc.poll() is not None:
                            # Drain any remaining buffered bytes once process exits
                            chunk = os.read(fd, 4096)
                            if not chunk:
                                break
                        else:
                            continue
                    else:
                        chunk = os.read(fd, 4096)
                        if not chunk:
                            break
                else:
                    chunk = proc.stdout.read(4096)
                    if not chunk:
                        break

                raw_fh.write(chunk)
                buf.extend(chunk)
                while True:
                    nl_idx = buf.find(b"\n")
                    cr_idx = buf.find(b"\r")
                    split_indices = [i for i in (nl_idx, cr_idx) if i != -1]
                    if not split_indices:
                        break
                    pos = min(split_indices)
                    line_bytes = bytes(buf[:pos])
                    if buf[pos : pos + 2] == b"\r\n":
                        del buf[: pos + 2]
                    else:
                        del buf[: pos + 1]
                    if line_bytes:
                        tracker.feed_line(line_bytes.decode("utf-8", errors="replace"))
            if buf:
                tracker.feed_line(buf.decode("utf-8", errors="replace"))
            returncode = proc.wait()
        except KeyboardInterrupt:
            proc.terminate()
            try:
                proc.wait(timeout=5)
            except subprocess.TimeoutExpired:
                proc.kill()
            tracker.finish(ok=False)
            raise
        finally:
            proc.stdout.close()
    tracker.finish(ok=(returncode == 0))
    return returncode


def run_low_noise_build(
    repo_root: Path,
    board: Optional[str] = None,
    example: Optional[str] = None,
    profile: Optional[str] = None,
    sdk_dir: Optional[str] = None,
    solution_dir: Optional[str] = None,
    config_mode: Optional[str] = None,
    clean: bool = False,
    incremental: bool = False,
    with_probe: bool = False,
    extra_probe_args: Optional[List[str]] = None,
    runs_root: Optional[Path] = None,
    dbuild_script: Optional[Path] = None,
    progress: bool = False,
    progress_stream: Optional[TextIO] = None,
    progress_tty: Optional[bool] = None,
) -> Dict[str, Any]:
    """Run dbuild.sh with full log capture and bounded diagnostic summary."""
    repo_root = repo_root.resolve()
    profile, board = normalize_profile_and_board(profile, board)
    if dbuild_script is None:
        if board == "bk7239n_wf29" or profile == "bk7239n_wf29":
            ex_hint = example or "<example>"
            raise ValueError(
                "Board 'bk7239n_wf29' uses the standalone bk_idk layout and is not supported by "
                f"'./tools/bk build'. Run './dbuild.sh --board bk7239n_wf29 --example {ex_hint}' directly."
            )
        if board:
            boards_root = repo_root / "boards"
            if boards_root.is_dir() and not (boards_root / board).is_dir():
                available = sorted(p.name for p in boards_root.iterdir() if p.is_dir())
                raise ValueError(
                    f"Unknown --board '{board}'. Available boards: {', '.join(available)}"
                )
        if example:
            examples_root = repo_root / "examples"
            if examples_root.is_dir():
                ex_dir = examples_root / example
                if not ex_dir.is_dir():
                    available = sorted(p.name for p in examples_root.iterdir() if p.is_dir())
                    raise ValueError(
                        f"Unknown --example '{example}'. Available examples: {', '.join(available)}"
                    )
                if not (ex_dir / "app").is_dir():
                    raise ValueError(
                        f"Example '{example}' does not have a target app/ directory ({ex_dir / 'app'})"
                    )
    runs_base = (runs_root or (repo_root / DEFAULT_RUNS_REL)).resolve()
    build_runs_dir = runs_base / "build"
    run_id = _make_run_id()
    run_dir = build_runs_dir / run_id
    run_dir.mkdir(parents=True, exist_ok=True)

    eff_config_mode = config_mode
    if eff_config_mode is None:
        eff_config_mode = "on" if (board or example) else "both"

    build_key: Dict[str, Any] = {
        "board": board,
        "example": example,
        "profile": profile,
        "config_mode": eff_config_mode,
        "sdk_dir": sdk_dir,
        "solution_dir": solution_dir,
        "with_probe": bool(with_probe),
        "extra_probe_args": list(extra_probe_args or []),
        "config_fingerprint": _compute_config_fingerprint(repo_root, board, example, profile),
    }
    do_clean, mode_reason = decide_clean_mode(
        repo_root=repo_root,
        build_key=build_key,
        clean=clean,
        incremental=incremental,
        runs_root=runs_base,
    )

    script = dbuild_script or (repo_root / "dbuild.sh")
    cmd: List[str] = [str(script)]
    if profile:
        cmd.extend(["--profile", profile])
    if board:
        cmd.extend(["--board", board])
    if example:
        cmd.extend(["--example", example])
    if sdk_dir:
        cmd.extend(["--sdk-dir", sdk_dir])
    if solution_dir:
        cmd.extend(["--solution-dir", solution_dir])
    cmd.extend(["--config-mode", eff_config_mode])
    if not with_probe:
        cmd.append("--no-probe")
    if not do_clean:
        cmd.append("--no-clean-build")
    if extra_probe_args:
        cmd.append("--")
        cmd.extend(extra_probe_args)

    t0 = time.monotonic()
    raw_log_path = run_dir / "raw.log"
    if progress:
        target_parts = []
        if board:
            target_parts.append(f"board={board}")
        if example:
            target_parts.append(f"example={example}")
        if profile and not (board or example):
            target_parts.append(f"profile={profile}")
        target_label = " ".join(target_parts) or "default"
        mode_tag = "clean" if do_clean else "incremental"
        tracker = BuildProgressTracker(
            stream=progress_stream,
            is_tty=progress_tty,
            header=f"BK BUILD: {target_label} ({mode_tag})",
        )
        returncode = _stream_build_with_progress(cmd, repo_root, raw_log_path, tracker)
    else:
        with raw_log_path.open("wb") as raw_fh:
            proc = subprocess.run(
                cmd,
                cwd=repo_root,
                stdout=raw_fh,
                stderr=subprocess.STDOUT,
                check=False,
            )
        returncode = proc.returncode
    elapsed_s = round(time.monotonic() - t0, 2)

    raw_text = raw_log_path.read_text(encoding="utf-8", errors="replace")
    clean_text = strip_ansi(raw_text)
    clean_log_path = run_dir / "clean.log"
    clean_log_path.write_text(clean_text, encoding="utf-8")

    diag = analyze_build_log(clean_text, returncode)
    artifact_path = resolve_expected_artifact(
        repo_root=repo_root,
        board=board,
        example=example,
        profile=profile,
        sdk_dir=sdk_dir,
    )
    artifact_info: Optional[Dict[str, Any]] = None
    if returncode == 0 and artifact_path.is_file():
        artifact_info = {
            "path": str(artifact_path),
            "size_bytes": artifact_path.stat().st_size,
            "sha256": compute_sha256(artifact_path),
        }
        win_path = resolve_wsl_windows_path(artifact_path)
        if win_path:
            artifact_info["windows_path"] = win_path

    meta: Dict[str, Any] = {
        "schema_version": 1,
        "run_id": run_id,
        "status": "OK" if returncode == 0 else "FAIL",
        "exit_code": returncode,
        "elapsed_s": elapsed_s,
        "build_mode": "clean" if do_clean else "incremental",
        "mode_reason": mode_reason,
        "command": cmd,
        "build_key": build_key,
        "warning_count": diag["warning_count"],
        "category": diag["category"],
        "first_error_line": diag["first_error_line"],
        "first_error_text": diag["first_error_text"],
        "excerpt": diag["excerpt"],
        "guidance": diag["guidance"],
        "artifact": artifact_info,
        "raw_log": str(raw_log_path),
        "clean_log": str(clean_log_path),
    }
    (run_dir / "meta.json").write_text(
        json.dumps(meta, indent=2, ensure_ascii=False) + "\n",
        encoding="utf-8",
    )
    _update_latest_pointer(build_runs_dir, run_dir)
    if returncode == 0:
        _save_build_state(build_runs_dir, {"last_build_key": build_key, "last_run_id": run_id})
    return meta


def format_build_summary(meta: Dict[str, Any]) -> str:
    """Format a compact human- and agent-friendly build summary."""
    lines = [
        f"BK LOW-NOISE BUILD: {meta['status']} (exit={meta['exit_code']}, "
        f"mode={meta['build_mode']}, elapsed={meta['elapsed_s']}s, warnings={meta['warning_count']})",
        f"run_id={meta['run_id']} ({meta['mode_reason']})",
        f"clean_log={meta['clean_log']}",
    ]
    if meta.get("artifact"):
        art = meta["artifact"]
        kb = art["size_bytes"] / 1024.0
        lines.append(
            f"artifact={art['path']} ({kb:.1f} KiB, sha256={art['sha256'][:16]}...)"
        )
        if art.get("windows_path"):
            lines.append(f"windows_artifact={art['windows_path']}")
    if meta["status"] != "OK":
        lines.append(
            f"category={meta.get('category')} first_error_line={meta.get('first_error_line')}"
        )
        if meta.get("excerpt"):
            lines.append("--- diagnostic excerpt ---")
            lines.extend(meta["excerpt"])
            lines.append("--- end excerpt ---")
        guidance = meta.get("guidance")
        if isinstance(guidance, dict) and guidance.get("title"):
            lines.append("--- 诊断与修复建议 ---")
            cause = guidance.get("cause", "")
            lines.append(f"原因: {guidance['title']}" + (f"（{cause}）" if cause else ""))
            for idx, fix in enumerate(guidance.get("fixes") or [], start=1):
                lines.append(f"  {idx}. {fix}")
        lines.append(
            f"hint: ./tools/bk build-inspect --run {meta['run_id']} --grep \"error:\""
        )
    return "\n".join(lines)


def inspect_build_log(
    repo_root: Path,
    run: str = "latest",
    grep: Optional[str] = None,
    context: int = 4,
    max_matches: int = 40,
    ignore_case: bool = False,
    full: bool = False,
    runs_root: Optional[Path] = None,
) -> Dict[str, Any]:
    """Inspect a stored build run progressively (summary, bounded grep, or full log)."""
    runs_base = (runs_root or (repo_root.resolve() / DEFAULT_RUNS_REL)).resolve()
    run_dir = resolve_run_dir(runs_base, "build", run)
    meta_path = run_dir / "meta.json"
    clean_path = run_dir / "clean.log"
    if not clean_path.is_file():
        raise FileNotFoundError(f"clean.log missing in {run_dir}")

    meta = json.loads(meta_path.read_text(encoding="utf-8")) if meta_path.is_file() else {}
    clean_text = clean_path.read_text(encoding="utf-8", errors="replace")

    if full:
        return {
            "mode": "full",
            "run_id": run_dir.name,
            "clean_log": str(clean_path),
            "content": clean_text,
        }

    if grep is not None:
        flags = re.IGNORECASE if ignore_case else 0
        pat = re.compile(grep, flags)
        lines = clean_text.splitlines()
        match_indices = [i for i, line in enumerate(lines) if pat.search(line)]
        total_matches = len(match_indices)
        truncated = total_matches > max_matches
        selected = match_indices[:max_matches]

        hunks: List[Dict[str, Any]] = []
        merged_ranges: List[Tuple[int, int]] = []
        for idx in selected:
            lo = max(0, idx - context)
            hi = min(len(lines) - 1, idx + context)
            if merged_ranges and lo <= merged_ranges[-1][1] + 1:
                merged_ranges[-1] = (merged_ranges[-1][0], max(merged_ranges[-1][1], hi))
            else:
                merged_ranges.append((lo, hi))
        for lo, hi in merged_ranges:
            hunks.append(
                {
                    "start_line": lo + 1,
                    "end_line": hi + 1,
                    "lines": [f"{i + 1}: {lines[i]}" for i in range(lo, hi + 1)],
                }
            )
        return {
            "mode": "grep",
            "run_id": run_dir.name,
            "clean_log": str(clean_path),
            "pattern": grep,
            "total_matches": total_matches,
            "truncated": truncated,
            "hunks": hunks,
        }

    return {
        "mode": "summary",
        "run_id": run_dir.name,
        "meta": meta,
    }


def _run_stage(name: str, cmd: List[str], cwd: Path, log_path: Path) -> Dict[str, Any]:
    t0 = time.monotonic()
    proc = subprocess.run(
        cmd,
        cwd=cwd,
        stdout=subprocess.PIPE,
        stderr=subprocess.STDOUT,
        text=True,
        errors="replace",
        check=False,
    )
    elapsed_s = round(time.monotonic() - t0, 2)
    clean_out = strip_ansi(proc.stdout)
    log_path.write_text(clean_out, encoding="utf-8")
    lines = clean_out.splitlines()
    excerpt = lines[-25:] if proc.returncode != 0 else []
    return {
        "name": name,
        "status": "OK" if proc.returncode == 0 else "FAIL",
        "exit_code": proc.returncode,
        "elapsed_s": elapsed_s,
        "command": cmd,
        "log": str(log_path),
        "excerpt": excerpt,
    }


def run_host_tests(
    repo_root: Path,
    host_only: bool = False,
    tools_only: bool = False,
    filter_regex: Optional[str] = None,
    build_dir: Optional[Path] = None,
    runs_root: Optional[Path] = None,
) -> Dict[str, Any]:
    """Run Python tool unit tests and/or Host CTest with low-noise summary."""
    if host_only and tools_only:
        raise ValueError("Cannot specify both --host-only and --tools-only")

    repo_root = repo_root.resolve()
    runs_base = (runs_root or (repo_root / DEFAULT_RUNS_REL)).resolve()
    test_runs_dir = runs_base / "test"
    run_id = _make_run_id()
    run_dir = test_runs_dir / run_id
    run_dir.mkdir(parents=True, exist_ok=True)

    eff_build_dir = (build_dir or (repo_root / "build" / "host")).resolve()
    stages: List[Dict[str, Any]] = []
    overall_ok = True

    if not host_only:
        tools_cmd = [sys.executable, "-m", "unittest", "discover", "-s", "tools/tests", "-v"]
        if filter_regex:
            tools_cmd.extend(["-k", filter_regex])
        st = _run_stage("tools_unittest", tools_cmd, repo_root, run_dir / "tools_unittest.log")
        stages.append(st)
        if st["exit_code"] != 0:
            overall_ok = False

    if not tools_only:
        if not shutil.which("cmake"):
            raise FileNotFoundError(
                "未检测到 cmake 命令，无法运行 Host CTest。\n"
                "请先安装 CMake 与 C 编译器：macOS 执行 'xcode-select --install && brew install cmake'，"
                "Ubuntu/Debian 执行 'sudo apt install cmake build-essential'。"
            )
        cfg_st = _run_stage(
            "host_cmake_configure",
            ["cmake", "-S", str(repo_root), "-B", str(eff_build_dir)],
            repo_root,
            run_dir / "host_cmake_configure.log",
        )
        stages.append(cfg_st)
        if cfg_st["exit_code"] != 0:
            overall_ok = False
        else:
            bld_st = _run_stage(
                "host_cmake_build",
                ["cmake", "--build", str(eff_build_dir), "--parallel"],
                repo_root,
                run_dir / "host_cmake_build.log",
            )
            stages.append(bld_st)
            if bld_st["exit_code"] != 0:
                overall_ok = False
            else:
                ctest_cmd = ["ctest", "--test-dir", str(eff_build_dir), "--output-on-failure"]
                if filter_regex:
                    ctest_cmd.extend(["-R", filter_regex])
                ct_st = _run_stage("host_ctest", ctest_cmd, repo_root, run_dir / "host_ctest.log")
                stages.append(ct_st)
                if ct_st["exit_code"] != 0:
                    overall_ok = False

    result = {
        "schema_version": 1,
        "run_id": run_id,
        "status": "OK" if overall_ok else "FAIL",
        "exit_code": 0 if overall_ok else 1,
        "build_dir": str(eff_build_dir),
        "stages": stages,
        "run_dir": str(run_dir),
    }
    (run_dir / "meta.json").write_text(
        json.dumps(result, indent=2, ensure_ascii=False) + "\n",
        encoding="utf-8",
    )
    _update_latest_pointer(test_runs_dir, run_dir)
    return result


def format_test_summary(result: Dict[str, Any]) -> str:
    """Format a compact test summary."""
    lines = [f"BK TEST: {result['status']} (run_id={result['run_id']})"]
    for st in result["stages"]:
        lines.append(
            f"  - {st['name']}: {st['status']} ({st['elapsed_s']}s) log={st['log']}"
        )
        if st["status"] != "OK" and st.get("excerpt"):
            lines.append("    --- failure tail ---")
            for row in st["excerpt"]:
                lines.append(f"    {row}")
            lines.append("    --- end tail ---")
    return "\n".join(lines)
