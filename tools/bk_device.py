# SPDX-License-Identifier: Apache-2.0
"""Device tooling for bk-open-framework: port discovery, bk_loader flashing, bounded UART logs, and crash decoding."""

from __future__ import annotations

from datetime import datetime, timezone
import glob
import json
import os
from pathlib import Path
import platform
import re
import select
import shutil
import subprocess
import sys
import time
from typing import Any, Dict, List, Optional

from tools.bk_build import (
    DEFAULT_RUNS_REL,
    compute_sha256,
    resolve_run_dir,
    strip_ansi,
)

try:
    import termios
except ImportError:  # pragma: no cover - non-POSIX
    termios = None  # type: ignore[assignment]


HEX_ADDR_RE = re.compile(r"^(?:0x)?[0-9a-fA-F]{1,16}$")

MACOS_IGNORED_PORT_SUBSTRINGS = (
    "Bluetooth-Incoming-Port",
    "debug-console",
    "wlan-debug",
)

POSIX_BAUD_MAP = (
    {
        9600: getattr(termios, "B9600", None),
        19200: getattr(termios, "B19200", None),
        38400: getattr(termios, "B38400", None),
        57600: getattr(termios, "B57600", None),
        115200: getattr(termios, "B115200", None),
        230400: getattr(termios, "B230400", None),
    }
    if termios is not None
    else {}
)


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
        pass


def list_serial_ports(include_all: bool = False) -> List[Dict[str, str]]:
    """List candidate serial ports using pyserial if installed, else POSIX globbing."""
    ports: List[Dict[str, str]] = []
    try:
        from serial.tools import list_ports  # type: ignore[import-untyped]

        for info in sorted(list_ports.comports(), key=lambda p: p.device):
            dev = str(info.device)
            if not include_all and any(tok in dev for tok in MACOS_IGNORED_PORT_SUBSTRINGS):
                continue
            desc = str(info.description or "serial")
            hwid = str(info.hwid or "")
            ports.append(
                {
                    "device": dev,
                    "description": desc,
                    "hwid": hwid,
                    "source": "pyserial",
                }
            )
        return ports
    except Exception:
        pass

    patterns = (
        ["/dev/cu.*"]
        if include_all and sys.platform == "darwin"
        else [
            "/dev/cu.usb*",
            "/dev/cu.SLAB*",
            "/dev/cu.wch*",
            "/dev/ttyUSB*",
            "/dev/ttyACM*",
        ]
    )
    seen = set()
    for pat in patterns:
        for dev in sorted(glob.glob(pat)):
            if dev in seen:
                continue
            if not include_all and any(tok in dev for tok in MACOS_IGNORED_PORT_SUBSTRINGS):
                continue
            seen.add(dev)
            ports.append(
                {
                    "device": dev,
                    "description": "POSIX serial device",
                    "hwid": "",
                    "source": "glob",
                }
            )
    return ports


def resolve_flash_binary(
    repo_root: Path,
    bin_path: Optional[str] = None,
    runs_root: Optional[Path] = None,
) -> Path:
    """Resolve firmware binary from explicit path, latest bk build meta, or default .build path."""
    repo_root = repo_root.resolve()
    if bin_path:
        candidate = Path(bin_path)
        if not candidate.is_absolute():
            candidate = (repo_root / candidate).resolve()
        if not candidate.is_file():
            raise FileNotFoundError(f"Firmware binary not found: {candidate}")
        return candidate

    runs_base = (runs_root or (repo_root / DEFAULT_RUNS_REL)).resolve()
    try:
        latest_build = resolve_run_dir(runs_base, "build", "latest")
        meta_file = latest_build / "meta.json"
        if meta_file.is_file():
            meta = json.loads(meta_file.read_text(encoding="utf-8"))
            art = meta.get("artifact") or {}
            art_path = art.get("path")
            if art_path and Path(art_path).is_file():
                return Path(art_path).resolve()
    except (FileNotFoundError, OSError, json.JSONDecodeError):
        pass

    for chip in ("bk7259", "bk7258"):
        fallback = repo_root / ".build" / "sdk" / "bk_avdk_smp" / "build" / chip / "app" / "package" / "all-app.bin"
        if fallback.is_file():
            return fallback.resolve()

    raise FileNotFoundError(
        "No firmware binary found. Pass --bin <path/to/all-app.bin> or run './tools/bk build' first."
    )


def flash_device(
    repo_root: Path,
    port: str,
    bin_path: Optional[str] = None,
    baud: int = 1500000,
    reset_type: int = 3,
    loader_bin: Optional[str] = None,
    dry_run: bool = False,
    timeout: float = 180.0,
    runs_root: Optional[Path] = None,
) -> Dict[str, Any]:
    """Flash all-app.bin to a BK7259/BK7258 board via bk_loader."""
    if not port.strip():
        raise ValueError("Serial port must not be empty")
    if baud <= 0:
        raise ValueError(f"Invalid baud rate: {baud}")
    if timeout <= 0:
        raise ValueError(f"timeout must be > 0, got {timeout}")

    repo_root = repo_root.resolve()
    resolved_bin = resolve_flash_binary(repo_root, bin_path=bin_path, runs_root=runs_root)
    resolved_loader = loader_bin or shutil.which("bk_loader")
    if not resolved_loader:
        if dry_run:
            resolved_loader = "bk_loader"
        else:
            raise FileNotFoundError(
                "bk_loader not found in PATH. Install Beken bk_loader or pass --loader-bin <path>."
            )

    cmd = [
        resolved_loader,
        "download",
        "-p",
        port,
        "-b",
        str(baud),
        "-r",
        "--reset_type",
        str(reset_type),
        "-i",
        str(resolved_bin),
    ]
    bin_size = resolved_bin.stat().st_size
    bin_sha256 = compute_sha256(resolved_bin)

    if dry_run:
        return {
            "schema_version": 1,
            "action": "flash",
            "dry_run": True,
            "status": "PLANNED",
            "exit_code": 0,
            "port": port,
            "baud": baud,
            "binary": str(resolved_bin),
            "binary_size_bytes": bin_size,
            "binary_sha256": bin_sha256,
            "command": cmd,
        }

    runs_base = (runs_root or (repo_root / DEFAULT_RUNS_REL)).resolve()
    dev_runs_dir = runs_base / "device"
    run_id = _make_run_id()
    run_dir = dev_runs_dir / run_id
    run_dir.mkdir(parents=True, exist_ok=True)

    t0 = time.monotonic()
    timed_out = False
    try:
        proc = subprocess.run(
            cmd,
            cwd=run_dir,
            stdout=subprocess.PIPE,
            stderr=subprocess.STDOUT,
            text=True,
            errors="replace",
            timeout=timeout,
            check=False,
        )
        raw_out = proc.stdout or ""
        exit_code = proc.returncode
    except subprocess.TimeoutExpired as exc:
        timed_out = True
        exit_code = 124
        partial = exc.stdout or ""
        if isinstance(partial, bytes):
            partial = partial.decode("utf-8", errors="replace")
        raw_out = partial + f"\nERROR: bk_loader timed out after {timeout}s\n"
    elapsed_s = round(time.monotonic() - t0, 2)
    clean_out = strip_ansi(raw_out)
    log_path = run_dir / "flash.log"
    log_path.write_text(clean_out, encoding="utf-8")
    lines = clean_out.splitlines()

    meta: Dict[str, Any] = {
        "schema_version": 1,
        "action": "flash",
        "dry_run": False,
        "run_id": run_id,
        "status": "OK" if exit_code == 0 else "FAIL",
        "exit_code": exit_code,
        "timed_out": timed_out,
        "elapsed_s": elapsed_s,
        "port": port,
        "baud": baud,
        "binary": str(resolved_bin),
        "binary_size_bytes": bin_size,
        "binary_sha256": bin_sha256,
        "command": cmd,
        "log": str(log_path),
        "tail": lines[-20:],
    }
    (run_dir / "meta.json").write_text(
        json.dumps(meta, indent=2, ensure_ascii=False) + "\n",
        encoding="utf-8",
    )
    _update_latest_pointer(dev_runs_dir, run_dir)
    return meta


def _capture_via_pyserial(
    port: str,
    baud: int,
    duration: float,
    expect_re: Optional[re.Pattern[str]],
    commands: List[str],
    cmd_delay: float,
) -> Dict[str, Any]:
    import serial  # type: ignore[import-untyped]

    chunks: List[str] = []
    match_window = ""
    matched = False
    match_line: Optional[str] = None
    sent_cmds: List[str] = []
    next_cmd_idx = 0
    t0 = time.monotonic()
    next_cmd_at = t0 + cmd_delay
    deadline = t0 + duration

    with serial.Serial(port=port, baudrate=baud, timeout=0.05, write_timeout=1.0) as ser:
        while True:
            now = time.monotonic()
            if next_cmd_idx < len(commands) and now >= next_cmd_at:
                cmd_str = commands[next_cmd_idx]
                ser.write((cmd_str + "\r\n").encode("utf-8"))
                ser.flush()
                sent_cmds.append(cmd_str)
                next_cmd_idx += 1
                next_cmd_at = now + max(cmd_delay, 0.05)

            data = ser.read(max(1, getattr(ser, "in_waiting", 0)))
            if data:
                text = data.decode("utf-8", errors="replace")
                chunks.append(text)
                if expect_re is not None:
                    match_window = strip_ansi(match_window + text)
                    if len(match_window) > 16384:
                        match_window = match_window[-8192:]
                    m = expect_re.search(match_window)
                    if m:
                        matched = True
                        for line in match_window.splitlines():
                            if expect_re.search(line):
                                match_line = line
                                break
                        break

            if time.monotonic() >= deadline:
                break

    return {
        "backend": "pyserial",
        "raw_text": "".join(chunks),
        "matched": matched,
        "match_line": match_line,
        "sent_commands": sent_cmds,
        "elapsed_s": round(time.monotonic() - t0, 2),
    }


def _configure_posix_fd(fd: int, baud: int) -> None:
    if termios is None:
        return
    try:
        attrs = termios.tcgetattr(fd)
    except termios.error:
        return
    # Put descriptor in raw non-echo mode while tolerating pty devices.
    attrs[0] &= ~(termios.IGNBRK | termios.BRKINT | termios.PARMRK | termios.ISTRIP | termios.INLCR | termios.IGNCR | termios.ICRNL | termios.IXON)
    attrs[1] &= ~termios.OPOST
    attrs[2] &= ~(termios.CSIZE | termios.PARENB)
    attrs[2] |= termios.CS8 | termios.CREAD | termios.CLOCAL
    attrs[3] &= ~(termios.ECHO | termios.ECHONL | termios.ICANON | termios.ISIG | termios.IEXTEN)
    attrs[6][termios.VMIN] = 0
    attrs[6][termios.VTIME] = 0
    baud_const = POSIX_BAUD_MAP.get(baud)
    if baud_const is not None:
        attrs[4] = baud_const
        attrs[5] = baud_const
    try:
        termios.tcsetattr(fd, termios.TCSANOW, attrs)
    except termios.error:
        # Virtual pty or restricted tty may reject baud ioctl; continue with existing attributes.
        pass


def _capture_via_posix(
    port: str,
    baud: int,
    duration: float,
    expect_re: Optional[re.Pattern[str]],
    commands: List[str],
    cmd_delay: float,
) -> Dict[str, Any]:
    fd = os.open(port, os.O_RDWR | os.O_NOCTTY | os.O_NONBLOCK)
    chunks: List[str] = []
    match_window = ""
    matched = False
    match_line: Optional[str] = None
    sent_cmds: List[str] = []
    next_cmd_idx = 0
    t0 = time.monotonic()
    next_cmd_at = t0 + cmd_delay
    deadline = t0 + duration

    try:
        _configure_posix_fd(fd, baud)
        while True:
            now = time.monotonic()
            if next_cmd_idx < len(commands) and now >= next_cmd_at:
                cmd_str = commands[next_cmd_idx]
                os.write(fd, (cmd_str + "\r\n").encode("utf-8"))
                sent_cmds.append(cmd_str)
                next_cmd_idx += 1
                next_cmd_at = now + max(cmd_delay, 0.05)

            remaining = deadline - time.monotonic()
            if remaining <= 0:
                break
            wait_s = min(0.05, remaining)
            rlist, _, _ = select.select([fd], [], [], wait_s)
            if rlist:
                try:
                    data = os.read(fd, 4096)
                except BlockingIOError:
                    data = b""
                except OSError:
                    break
                if data:
                    text = data.decode("utf-8", errors="replace")
                    chunks.append(text)
                    if expect_re is not None:
                        match_window = strip_ansi(match_window + text)
                        if len(match_window) > 16384:
                            match_window = match_window[-8192:]
                        if expect_re.search(match_window):
                            matched = True
                            for line in match_window.splitlines():
                                if expect_re.search(line):
                                    match_line = line
                                    break
                            break
    finally:
        os.close(fd)

    return {
        "backend": "posix",
        "raw_text": "".join(chunks),
        "matched": matched,
        "match_line": match_line,
        "sent_commands": sent_cmds,
        "elapsed_s": round(time.monotonic() - t0, 2),
    }


def capture_serial_logs(
    repo_root: Path,
    port: str,
    baud: int = 115200,
    duration: float = 10.0,
    expect: Optional[str] = None,
    commands: Optional[List[str]] = None,
    cmd_delay: float = 0.2,
    save_path: Optional[str] = None,
    backend: str = "auto",
    runs_root: Optional[Path] = None,
) -> Dict[str, Any]:
    """Capture bounded UART logs, optionally sending ap_cmd lines and matching --expect regex."""
    if not port.strip():
        raise ValueError("Serial port must not be empty")
    if duration <= 0:
        raise ValueError(f"duration must be > 0, got {duration}")
    if backend not in {"auto", "pyserial", "posix"}:
        raise ValueError(f"Invalid serial backend: {backend}")

    expect_re = re.compile(expect) if expect else None
    cmd_list = list(commands or [])

    if backend == "posix":
        cap = _capture_via_posix(port, baud, duration, expect_re, cmd_list, cmd_delay)
    elif backend == "pyserial":
        cap = _capture_via_pyserial(port, baud, duration, expect_re, cmd_list, cmd_delay)
    else:
        try:
            cap = _capture_via_pyserial(port, baud, duration, expect_re, cmd_list, cmd_delay)
        except Exception:
            cap = _capture_via_posix(port, baud, duration, expect_re, cmd_list, cmd_delay)

    clean_text = strip_ansi(cap["raw_text"])
    lines = clean_text.splitlines()

    repo_root = repo_root.resolve()
    runs_base = (runs_root or (repo_root / DEFAULT_RUNS_REL)).resolve()
    dev_runs_dir = runs_base / "device"
    run_id = _make_run_id()
    run_dir = dev_runs_dir / run_id
    run_dir.mkdir(parents=True, exist_ok=True)

    log_path = run_dir / "serial.log"
    log_path.write_text(clean_text, encoding="utf-8")
    saved_copy: Optional[str] = None
    if save_path:
        dest = Path(save_path)
        if not dest.is_absolute():
            dest = (repo_root / dest).resolve()
        dest.parent.mkdir(parents=True, exist_ok=True)
        dest.write_text(clean_text, encoding="utf-8")
        saved_copy = str(dest)

    ok = True if expect_re is None else bool(cap["matched"])
    meta: Dict[str, Any] = {
        "schema_version": 1,
        "action": "logs",
        "run_id": run_id,
        "status": "OK" if ok else "FAIL",
        "exit_code": 0 if ok else 1,
        "port": port,
        "baud": baud,
        "backend": cap["backend"],
        "duration_limit_s": duration,
        "elapsed_s": cap["elapsed_s"],
        "expect": expect,
        "matched": cap["matched"] if expect_re is not None else None,
        "match_line": cap["match_line"],
        "sent_commands": cap["sent_commands"],
        "line_count": len(lines),
        "byte_count": len(clean_text.encode("utf-8")),
        "log": str(log_path),
        "saved_copy": saved_copy,
        "tail": lines[-25:],
    }
    (run_dir / "meta.json").write_text(
        json.dumps(meta, indent=2, ensure_ascii=False) + "\n",
        encoding="utf-8",
    )
    _update_latest_pointer(dev_runs_dir, run_dir)
    return meta


def normalize_hex_addresses(addresses: List[str]) -> List[str]:
    if not addresses:
        raise ValueError("At least one PC address is required")
    normalized: List[str] = []
    for raw in addresses:
        tok = raw.strip().rstrip(",")
        if not HEX_ADDR_RE.match(tok):
            raise ValueError(f"Invalid hex address: {raw!r}")
        normalized.append(tok if tok.lower().startswith("0x") else f"0x{tok}")
    return normalized


def parse_addr2line_output(addresses: List[str], stdout: str) -> List[Dict[str, str]]:
    """Parse `arm-none-eabi-addr2line -f -i -e <elf>` paired function/location lines."""
    raw_lines = [line.strip() for line in stdout.splitlines() if line.strip()]
    frames: List[Dict[str, str]] = []
    idx = 0
    addr_idx = 0
    while idx + 1 < len(raw_lines):
        fn = raw_lines[idx]
        loc = raw_lines[idx + 1]
        addr = addresses[min(addr_idx, len(addresses) - 1)]
        frames.append({"address": addr, "function": fn, "location": loc})
        idx += 2
        if addr_idx + 1 < len(addresses):
            addr_idx += 1
    return frames


def decode_crash_addresses(
    elf_path: Path,
    addresses: List[str],
    addr2line_bin: Optional[str] = None,
    use_docker: bool = False,
    docker_image: str = "bekencorp/armino-idk:1.5",
) -> Dict[str, Any]:
    """Decode crash PC addresses against an unstripped app.elf using local or Docker addr2line."""
    resolved_elf = Path(elf_path).resolve()
    if not resolved_elf.is_file():
        raise FileNotFoundError(f"ELF file not found: {resolved_elf}")
    norm_addrs = normalize_hex_addresses(addresses)

    local_tool = None if use_docker else (addr2line_bin or shutil.which("arm-none-eabi-addr2line"))
    runner_mode = "local"
    if local_tool:
        cmd = [local_tool, "-f", "-i", "-e", str(resolved_elf), *norm_addrs]
    else:
        docker_bin = shutil.which("docker")
        if not docker_bin:
            raise FileNotFoundError(
                "Neither arm-none-eabi-addr2line nor docker was found in PATH. "
                "Install arm-none-eabi-addr2line or start Docker with bekencorp/armino-idk."
            )
        runner_mode = "docker"
        cmd = [docker_bin, "run", "--rm"]
        if platform.machine().lower() not in {"x86_64", "amd64"}:
            cmd.extend(["--platform", "linux/amd64"])
        cmd.extend([
            "-v",
            f"{resolved_elf.parent}:/elf:ro",
            docker_image,
            "arm-none-eabi-addr2line",
            "-f",
            "-i",
            "-e",
            f"/elf/{resolved_elf.name}",
            *norm_addrs,
        ])

    proc = subprocess.run(
        cmd,
        stdout=subprocess.PIPE,
        stderr=subprocess.PIPE,
        text=True,
        errors="replace",
        check=False,
    )
    if proc.returncode != 0:
        raise RuntimeError(
            f"addr2line failed (exit={proc.returncode}): {(proc.stderr or proc.stdout).strip()}"
        )

    frames = parse_addr2line_output(norm_addrs, proc.stdout)
    return {
        "schema_version": 1,
        "action": "crash-decode",
        "status": "OK",
        "exit_code": 0,
        "runner": runner_mode,
        "elf": str(resolved_elf),
        "addresses": norm_addrs,
        "frames": frames,
        "command": cmd,
    }


def format_device_summary(result: Dict[str, Any]) -> str:
    action = result.get("action")
    if action == "flash":
        if result.get("dry_run"):
            return (
                f"BK DEVICE FLASH: PLANNED (port={result['port']}, baud={result['baud']})\n"
                f"binary={result['binary']} (sha256={result['binary_sha256'][:16]}...)\n"
                f"command={' '.join(result['command'])}"
            )
        lines = [
            f"BK DEVICE FLASH: {result['status']} (exit={result['exit_code']}, elapsed={result['elapsed_s']}s)",
            f"port={result['port']} baud={result['baud']} binary={result['binary']}",
            f"log={result['log']}",
        ]
        if result["status"] != "OK" and result.get("tail"):
            lines.append("--- flash tail ---")
            lines.extend(result["tail"])
            lines.append("--- end tail ---")
        return "\n".join(lines)

    if action == "logs":
        expect_desc = (
            f" expect={result['expect']!r} matched={result['matched']}"
            if result.get("expect")
            else ""
        )
        lines = [
            f"BK DEVICE LOGS: {result['status']} (elapsed={result['elapsed_s']}s, "
            f"lines={result['line_count']}, backend={result['backend']}{expect_desc})",
            f"port={result['port']} baud={result['baud']} log={result['log']}",
        ]
        if result.get("match_line"):
            lines.append(f"match_line={result['match_line']}")
        if result.get("tail"):
            lines.append("--- log tail ---")
            lines.extend(result["tail"])
            lines.append("--- end tail ---")
        return "\n".join(lines)

    if action == "crash-decode":
        lines = [
            f"BK CRASH DECODE: OK (runner={result['runner']}, elf={result['elf']})",
        ]
        for frame in result.get("frames", []):
            lines.append(f"  {frame['address']} -> {frame['function']} at {frame['location']}")
        return "\n".join(lines)

    return json.dumps(result, indent=2, ensure_ascii=False)
