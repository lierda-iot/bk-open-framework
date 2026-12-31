# SPDX-License-Identifier: Apache-2.0
"""Host UI frame preview generator (zero external image dependencies; stdlib PNG encoder)."""

from __future__ import annotations

from pathlib import Path
import re
import struct
import subprocess
import tempfile
from typing import Any, Dict, List, Optional, Tuple
import zlib

from tools.bk_build import DEFAULT_RUNS_REL, compute_sha256


VALID_EMOTIONS = (
    "neutral",
    "listening",
    "thinking",
    "speaking",
    "happy",
    "low_battery",
    "sad",
    "surprised",
    "sleepy",
)

SHEET_EMOTIONS = (
    ("neutral", 100, False),
    ("happy", 100, False),
    ("thinking", 100, False),
    ("speaking", 200, True),
)

FRAME_LINE_RE = re.compile(
    r"FRAME:\s+emotion=(\S+)\s+tick_ms=(\d+)\s+eye_l=(\d+)\s+eye_r=(\d+)\s+"
    r"gaze=\((-?\d+),(-?\d+)\)\s+mouth=(\d+)\s+brow=(-?\d+)\s+out=(.+)"
)


def parse_ppm(data: bytes) -> Tuple[int, int, bytes]:
    """Parse a binary P6 PPM buffer into (width, height, rgb_bytes)."""
    if not data.startswith(b"P6"):
        raise ValueError("Unsupported PPM format (expected P6)")
    tokens: List[bytes] = []
    idx = 2
    n = len(data)
    while len(tokens) < 3 and idx < n:
        while idx < n and data[idx] in b" \t\r\n":
            idx += 1
        if idx < n and data[idx] == ord("#"):
            while idx < n and data[idx] != ord("\n"):
                idx += 1
            continue
        start = idx
        while idx < n and data[idx] not in b" \t\r\n":
            idx += 1
        if idx > start:
            tokens.append(data[start:idx])
    if len(tokens) < 3:
        raise ValueError("Truncated PPM header")
    width = int(tokens[0])
    height = int(tokens[1])
    maxval = int(tokens[2])
    if maxval != 255 or width <= 0 or height <= 0:
        raise ValueError(f"Unsupported PPM parameters: {width}x{height} maxval={maxval}")
    if idx >= n or data[idx] not in b" \t\r\n":
        raise ValueError("Missing whitespace separator after PPM header")
    idx += 1
    rgb = data[idx:]
    expected = width * height * 3
    if len(rgb) != expected:
        raise ValueError(f"PPM payload length mismatch: got {len(rgb)}, expected {expected}")
    return width, height, rgb


def _png_chunk(chunk_type: bytes, payload: bytes) -> bytes:
    crc = zlib.crc32(chunk_type + payload) & 0xFFFFFFFF
    return struct.pack(">I", len(payload)) + chunk_type + payload + struct.pack(">I", crc)


def encode_rgb_png(width: int, height: int, rgb: bytes) -> bytes:
    """Encode an RGB888 buffer into a valid PNG byte stream using only Python stdlib."""
    expected = width * height * 3
    if len(rgb) != expected:
        raise ValueError(f"RGB length mismatch: got {len(rgb)}, expected {expected}")
    stride = width * 3
    raw_rows = bytearray()
    for y in range(height):
        raw_rows.append(0)  # Filter type 0 (None)
        raw_rows.extend(rgb[y * stride : (y + 1) * stride])
    ihdr = struct.pack(">IIBBBBB", width, height, 8, 2, 0, 0, 0)
    idat = zlib.compress(bytes(raw_rows), level=6)
    return (
        b"\x89PNG\r\n\x1a\n"
        + _png_chunk(b"IHDR", ihdr)
        + _png_chunk(b"IDAT", idat)
        + _png_chunk(b"IEND", b"")
    )


def compose_grid_2x2(
    tiles: List[Tuple[int, int, bytes]],
    gap: int = 12,
    bg_rgb: Tuple[int, int, int] = (5, 9, 20),
) -> Tuple[int, int, bytes]:
    """Compose 4 equal-sized RGB tiles into a 2x2 contact sheet."""
    if len(tiles) != 4:
        raise ValueError(f"Expected 4 tiles for 2x2 grid, got {len(tiles)}")
    tw, th = tiles[0][0], tiles[0][1]
    for w, h, _ in tiles:
        if (w, h) != (tw, th):
            raise ValueError("All grid tiles must share identical dimensions")

    out_w = tw * 2 + gap * 3
    out_h = th * 2 + gap * 3
    canvas = bytearray(bytes(bg_rgb) * (out_w * out_h))

    positions = [
        (gap, gap),
        (gap * 2 + tw, gap),
        (gap, gap * 2 + th),
        (gap * 2 + tw, gap * 2 + th),
    ]
    for (ox, oy), (_, _, rgb) in zip(positions, tiles):
        for y in range(th):
            src_lo = y * tw * 3
            src_hi = src_lo + tw * 3
            dst_lo = ((oy + y) * out_w + ox) * 3
            canvas[dst_lo : dst_lo + tw * 3] = rgb[src_lo:src_hi]

    return out_w, out_h, bytes(canvas)


def ensure_display_lvgl_host_binary(
    repo_root: Path,
    build_dir: Optional[Path] = None,
    rebuild: bool = False,
) -> Path:
    import shutil

    repo_root = repo_root.resolve()
    eff_build = (build_dir or (repo_root / "build" / "host")).resolve()
    binary = eff_build / "example_display_lvgl"
    if binary.is_file() and not rebuild:
        return binary

    if not shutil.which("cmake"):
        raise FileNotFoundError(
            "未检测到 cmake 命令，无法编译无板 Host 预览程序。\n"
            "请先安装 CMake 与 C 编译器：macOS 执行 'xcode-select --install && brew install cmake'，"
            "Ubuntu/Debian 执行 'sudo apt install cmake build-essential'。"
        )

    try:
        subprocess.run(
            ["cmake", "-S", str(repo_root), "-B", str(eff_build)],
            cwd=repo_root,
            check=True,
            stdout=subprocess.PIPE,
            stderr=subprocess.STDOUT,
            text=True,
        )
        subprocess.run(
            ["cmake", "--build", str(eff_build), "--target", "example_display_lvgl", "--parallel"],
            cwd=repo_root,
            check=True,
            stdout=subprocess.PIPE,
            stderr=subprocess.STDOUT,
            text=True,
        )
    except subprocess.CalledProcessError as exc:
        tail = "\n".join((exc.stdout or "").splitlines()[-15:])
        raise RuntimeError(
            f"编译 Host 预览程序 example_display_lvgl 失败 (exit={exc.returncode}):\n{tail}"
        ) from exc
    if not binary.is_file():
        raise FileNotFoundError(f"Built binary not found: {binary}")
    return binary


def _dump_single_ppm(
    binary: Path,
    emotion: str,
    tick_ms: int,
    speaking: bool,
    ppm_path: Path,
) -> Dict[str, Any]:
    cmd = [
        str(binary),
        "--dump-frame",
        str(ppm_path),
        "--emotion",
        emotion,
        "--tick-ms",
        str(tick_ms),
    ]
    if speaking:
        cmd.append("--speaking")
    proc = subprocess.run(
        cmd,
        stdout=subprocess.PIPE,
        stderr=subprocess.PIPE,
        text=True,
        check=False,
    )
    if proc.returncode != 0:
        raise RuntimeError(f"example_display_lvgl failed (exit={proc.returncode}): {proc.stderr.strip()}")
    match = FRAME_LINE_RE.search(proc.stdout)
    telemetry: Dict[str, Any] = {"emotion": emotion, "tick_ms": tick_ms, "speaking": speaking}
    if match:
        telemetry.update(
            {
                "emotion": match.group(1),
                "tick_ms": int(match.group(2)),
                "eye_l": int(match.group(3)),
                "eye_r": int(match.group(4)),
                "gaze_x": int(match.group(5)),
                "gaze_y": int(match.group(6)),
                "mouth": int(match.group(7)),
                "brow": int(match.group(8)),
            }
        )
    return telemetry


def render_robot_face_preview(
    repo_root: Path,
    emotion: str = "sheet",
    tick_ms: int = 100,
    speaking: bool = False,
    out_path: Optional[Path] = None,
    build_dir: Optional[Path] = None,
    rebuild: bool = False,
    runs_root: Optional[Path] = None,
) -> Dict[str, Any]:
    """Render a single emotion or a 2x2 contact sheet PNG from the Host display_lvgl binary."""
    if emotion != "sheet" and emotion not in VALID_EMOTIONS:
        raise ValueError(
            f"Unknown emotion {emotion!r}. Expected 'sheet' or one of: {', '.join(VALID_EMOTIONS)}"
        )

    repo_root = repo_root.resolve()
    binary = ensure_display_lvgl_host_binary(repo_root, build_dir=build_dir, rebuild=rebuild)

    if out_path is None:
        runs_base = (runs_root or (repo_root / DEFAULT_RUNS_REL)).resolve()
        filename = "robot_face_sheet.png" if emotion == "sheet" else f"robot_face_{emotion}.png"
        dest = runs_base / "preview" / filename
    else:
        dest = Path(out_path)
        if not dest.is_absolute():
            dest = (repo_root / dest).resolve()
    dest.parent.mkdir(parents=True, exist_ok=True)

    frames_meta: List[Dict[str, Any]] = []
    with tempfile.TemporaryDirectory() as tmp:
        tmp_dir = Path(tmp)
        if emotion == "sheet":
            tiles: List[Tuple[int, int, bytes]] = []
            for emo_name, emo_tick, emo_speak in SHEET_EMOTIONS:
                ppm_file = tmp_dir / f"{emo_name}.ppm"
                meta = _dump_single_ppm(binary, emo_name, emo_tick, emo_speak, ppm_file)
                frames_meta.append(meta)
                tiles.append(parse_ppm(ppm_file.read_bytes()))
            width, height, rgb = compose_grid_2x2(tiles)
        else:
            ppm_file = tmp_dir / f"{emotion}.ppm"
            meta = _dump_single_ppm(binary, emotion, tick_ms, speaking, ppm_file)
            frames_meta.append(meta)
            width, height, rgb = parse_ppm(ppm_file.read_bytes())

    png_bytes = encode_rgb_png(width, height, rgb)
    dest.write_bytes(png_bytes)

    return {
        "schema_version": 1,
        "status": "OK",
        "exit_code": 0,
        "mode": "sheet" if emotion == "sheet" else "single",
        "output": str(dest),
        "width": width,
        "height": height,
        "size_bytes": len(png_bytes),
        "sha256": compute_sha256(dest),
        "frames": frames_meta,
    }
