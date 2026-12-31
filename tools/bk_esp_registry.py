# SPDX-License-Identifier: Apache-2.0
"""Espressif Component Registry (https://components.espressif.com/) fetcher & lockfile manager.

Reads standard ESP-IDF `idf_component.yml` manifests, resolves SemVer version
constraints and transitive dependencies, downloads official component archives,
and extracts them unmodified into `managed_components/<namespace>__<name>/`.
"""

from __future__ import annotations

import hashlib
import io
import json
from pathlib import Path
import re
import shutil
import subprocess
from typing import Any, Callable
import urllib.request
import zipfile

import yaml

DEFAULT_REGISTRY_API = "https://components.espressif.com/api"

# Components natively provided or shimmed by bk_esp_compat (skip remote download)
BUILTIN_SHIMMED_COMPONENTS = frozenset({
    "idf",
    "cmake_utilities",
    "espressif/cmake_utilities",
    "i2c_bus",
    "espressif/i2c_bus",
    "led_indicator",
    "espressif/led_indicator",
})

SEMVER_RE = re.compile(r"^v?(\d+)\.(\d+)\.(\d+)(?:[-+].*)?$")


class RegistryError(RuntimeError):
    """Raised when component resolution, download, or extraction fails."""


def parse_semver(version: str) -> tuple[int, int, int] | None:
    m = SEMVER_RE.match(version.strip())
    if not m:
        return None
    return (int(m.group(1)), int(m.group(2)), int(m.group(3)))


def _match_single_constraint(ver: tuple[int, int, int], clause: str) -> bool:
    clause = clause.strip()
    if not clause or clause == "*":
        return True
    if clause.endswith(".*"):
        prefix = clause[:-2]
        parts = [int(p) for p in prefix.split(".") if p.isdigit()]
        return ver[: len(parts)] == tuple(parts)
    if clause.startswith("^"):
        base = parse_semver(clause[1:])
        if base is None:
            return False
        if base[0] > 0:
            upper = (base[0] + 1, 0, 0)
        elif base[1] > 0:
            upper = (0, base[1] + 1, 0)
        else:
            upper = (0, 0, base[2] + 1)
        return base <= ver < upper
    if clause.startswith("~"):
        base = parse_semver(clause[1:])
        if base is None:
            return False
        upper = (base[0], base[1] + 1, 0)
        return base <= ver < upper
    for op, fn in (
        (">=", lambda a, b: a >= b),
        ("<=", lambda a, b: a <= b),
        ("!=", lambda a, b: a != b),
        ("==", lambda a, b: a == b),
        (">", lambda a, b: a > b),
        ("<", lambda a, b: a < b),
        ("=", lambda a, b: a == b),
    ):
        if clause.startswith(op):
            target = parse_semver(clause[len(op) :])
            return target is not None and fn(ver, target)
    target = parse_semver(clause)
    return target is not None and ver == target


def satisfies_spec(version: str, spec: str) -> bool:
    """Return True if SemVer `version` satisfies comma-separated ESP-IDF `spec`."""
    parsed = parse_semver(version)
    if parsed is None:
        return False
    spec = (spec or "*").strip()
    if not spec or spec == "*":
        return True
    clauses = [c.strip() for c in spec.split(",") if c.strip()]
    return all(_match_single_constraint(parsed, c) for c in clauses)


def normalize_component_id(raw_name: str) -> tuple[str, str]:
    """Normalize 'espressif/aht20' or 'aht20' -> ('espressif', 'aht20')."""
    cleaned = raw_name.strip().lower()
    if "/" in cleaned:
        ns, name = cleaned.split("/", 1)
        return ns.strip(), name.strip()
    return "espressif", cleaned


def parse_idf_component_yml(yml_path: Path) -> dict[str, str]:
    """Parse dependencies { 'ns/name': 'spec' } from an idf_component.yml file."""
    data = yaml.safe_load(yml_path.read_text(encoding="utf-8")) or {}
    if not isinstance(data, dict):
        raise RegistryError(f"Invalid YAML root in {yml_path}")
    raw_deps = data.get("dependencies") or {}
    if not isinstance(raw_deps, dict):
        raise RegistryError(f"Invalid 'dependencies' mapping in {yml_path}")
    deps: dict[str, str] = {}
    for raw_name, raw_val in raw_deps.items():
        if raw_name == "idf":
            continue
        if isinstance(raw_val, str):
            spec = raw_val
        elif isinstance(raw_val, dict):
            if "rules" in raw_val and raw_val.get("version") is None:
                continue
            spec = str(raw_val.get("version", "*"))
        else:
            spec = "*"
        ns, name = normalize_component_id(str(raw_name))
        deps[f"{ns}/{name}"] = spec
    return deps


def _default_fetch_json(url: str) -> dict[str, Any]:
    last_exc: Exception | None = None
    for _ in range(3):
        try:
            req = urllib.request.Request(url, headers={"User-Agent": "bk-open-framework/1.0"})
            with urllib.request.urlopen(req, timeout=30) as resp:
                return json.loads(resp.read().decode("utf-8"))
        except Exception as exc:
            last_exc = exc
    raise RegistryError(f"Failed to fetch {url}: {last_exc}") from last_exc


def _default_download_bytes(url: str) -> bytes:
    last_exc: Exception | None = None
    for _ in range(3):
        try:
            req = urllib.request.Request(url, headers={"User-Agent": "bk-open-framework/1.0"})
            with urllib.request.urlopen(req, timeout=60) as resp:
                return resp.read()
        except Exception as exc:
            last_exc = exc
    curl_bin = shutil.which("curl")
    if curl_bin:
        try:
            return subprocess.check_output(
                [curl_bin, "-fsSL", "--retry", "3", "-A", "bk-open-framework/1.0", url],
                timeout=90,
            )
        except Exception as exc:
            last_exc = exc
    raise RegistryError(f"Failed to download {url}: {last_exc}") from last_exc


def _safe_extract_zip(archive_bytes: bytes, dest_dir: Path) -> int:
    """Safely extract zip archive into dest_dir with zip-slip and symlink protection."""
    if dest_dir.exists():
        shutil.rmtree(dest_dir)
    dest_dir.mkdir(parents=True, exist_ok=True)
    dest_resolved = dest_dir.resolve()
    count = 0
    with zipfile.ZipFile(io.BytesIO(archive_bytes)) as zf:
        for info in zf.infolist():
            mode = (info.external_attr >> 16) & 0o170000
            if mode == 0o120000:
                raise RegistryError(f"Symlink entry refused in archive: {info.filename}")
            if info.is_dir():
                continue
            target = (dest_dir / info.filename).resolve()
            try:
                target.relative_to(dest_resolved)
            except ValueError:
                raise RegistryError(f"Unsafe path in archive: {info.filename}") from None
            target.parent.mkdir(parents=True, exist_ok=True)
            with zf.open(info) as src, open(target, "wb") as dst:
                shutil.copyfileobj(src, dst)
            count += 1
    return count


def compute_dir_tree_sha256(comp_dir: Path) -> str:
    """Compute a deterministic SHA-256 over all regular files under comp_dir."""
    h = hashlib.sha256()
    root = comp_dir.resolve()
    for path in sorted(root.rglob("*"), key=lambda p: p.relative_to(root).as_posix()):
        if not path.is_file():
            continue
        rel = path.relative_to(root).as_posix()
        if rel.endswith((".pyc", ".pyo")) or "__pycache__" in path.parts or path.name == ".DS_Store":
            continue
        h.update(rel.encode("utf-8"))
        h.update(b"\0")
        h.update(hashlib.sha256(path.read_bytes()).digest())
    return h.hexdigest()


def _select_version(meta: dict[str, Any], spec: str, comp_id: str) -> dict[str, Any]:
    versions = meta.get("versions") or []
    candidates: list[tuple[tuple[int, int, int], dict[str, Any]]] = []
    for entry in versions:
        ver_str = str(entry.get("version", ""))
        if entry.get("yanked_at"):
            continue
        parsed = parse_semver(ver_str)
        if parsed is not None and satisfies_spec(ver_str, spec):
            candidates.append((parsed, entry))
    if not candidates:
        raise RegistryError(f"No matching version found for {comp_id} matching spec '{spec}'")
    candidates.sort(key=lambda item: item[0], reverse=True)
    return candidates[0][1]


def fetch_esp_components(
    manifest_path: Path,
    managed_dir: Path,
    lockfile_path: Path | None = None,
    api_base: str = DEFAULT_REGISTRY_API,
    dry_run: bool = False,
    verify_only: bool = False,
    fetch_json_fn: Callable[[str], dict[str, Any]] = _default_fetch_json,
    download_bytes_fn: Callable[[str], bytes] = _default_download_bytes,
) -> dict[str, Any]:
    """Resolve and fetch all dependencies from `manifest_path` into `managed_dir`."""
    if not manifest_path.is_file():
        raise FileNotFoundError(f"Manifest not found: {manifest_path}")

    root_deps = parse_idf_component_yml(manifest_path)
    lock_path = lockfile_path or (manifest_path.parent / "dependencies.lock.yaml")
    existing_lock: dict[str, Any] = {}
    if lock_path.is_file():
        existing_lock = yaml.safe_load(lock_path.read_text(encoding="utf-8")) or {}

    if verify_only:
        locked = existing_lock.get("components") or {}
        if not locked:
            raise RegistryError(f"Lockfile missing or has no components: {lock_path}")
        verified: list[str] = []
        for comp_id, info in sorted(locked.items()):
            ns, name = normalize_component_id(comp_id)
            comp_dir = managed_dir / f"{ns}__{name}"
            if not (comp_dir / "CMakeLists.txt").is_file():
                raise RegistryError(f"Missing managed component directory: {comp_dir}")
            expected_archive_sha = str(info.get("sha256") or "")
            if len(expected_archive_sha) != 64 or any(c not in "0123456789abcdef" for c in expected_archive_sha.lower()):
                raise RegistryError(f"Invalid archive sha256 in lockfile for {comp_id}: {expected_archive_sha!r}")
            expected_tree_sha = info.get("tree_sha256")
            if expected_tree_sha:
                actual_tree_sha = compute_dir_tree_sha256(comp_dir)
                if actual_tree_sha != str(expected_tree_sha):
                    raise RegistryError(
                        f"Integrity mismatch for managed component {comp_id}: "
                        f"expected tree_sha256={expected_tree_sha}, got {actual_tree_sha}"
                    )
            verified.append(f"{comp_id}@{info.get('version')}")
        return {"mode": "verify_only", "verified": verified, "skipped_builtin": []}

    queue: list[tuple[str, str]] = list(root_deps.items())
    resolved: dict[str, dict[str, Any]] = {}
    skipped_builtin: list[str] = []

    while queue:
        comp_id, spec = queue.pop(0)
        ns, name = normalize_component_id(comp_id)
        canonical = f"{ns}/{name}"
        if canonical in BUILTIN_SHIMMED_COMPONENTS or name in BUILTIN_SHIMMED_COMPONENTS:
            if canonical not in skipped_builtin:
                skipped_builtin.append(canonical)
            continue
        if canonical in resolved:
            if not satisfies_spec(resolved[canonical]["version"], spec):
                raise RegistryError(
                    f"Version conflict for {canonical}: resolved {resolved[canonical]['version']} "
                    f"does not satisfy '{spec}'"
                )
            continue

        meta = fetch_json_fn(f"{api_base.rstrip('/')}/components/{ns}/{name}")
        chosen = _select_version(meta, spec, canonical)
        ver_str = str(chosen["version"])
        url = str(chosen["url"])
        resolved[canonical] = {
            "namespace": ns,
            "name": name,
            "version": ver_str,
            "spec": spec,
            "url": url,
            "dir_name": f"{ns}__{name}",
            "dependencies": [],
        }

        for dep in chosen.get("dependencies") or []:
            dep_name = dep.get("name")
            if not dep_name:
                continue
            dep_ns = dep.get("namespace") or "espressif"
            dep_spec = str(dep.get("spec") or "*")
            dep_id = f"{dep_ns.lower()}/{str(dep_name).lower()}"
            resolved[canonical]["dependencies"].append(dep_id)
            queue.append((dep_id, dep_spec))

    actions: list[str] = []
    lock_entries: dict[str, Any] = {}
    existing_locked_comps = existing_lock.get("components") or {}
    for canonical, info in sorted(resolved.items()):
        dest_dir = managed_dir / info["dir_name"]
        if dry_run:
            actions.append(f"PLAN {canonical}@{info['version']} -> {dest_dir}")
            continue
        archive_bytes = download_bytes_fn(info["url"])
        sha256 = hashlib.sha256(archive_bytes).hexdigest()
        prev_entry = existing_locked_comps.get(canonical)
        if (
            isinstance(prev_entry, dict)
            and str(prev_entry.get("version") or "") == info["version"]
            and prev_entry.get("sha256")
            and str(prev_entry["sha256"]).lower() != sha256.lower()
        ):
            raise RegistryError(
                f"SHA-256 mismatch for locked {canonical}@{info['version']}: "
                f"lockfile={prev_entry['sha256']} downloaded={sha256}"
            )
        file_count = _safe_extract_zip(archive_bytes, dest_dir)
        tree_sha256 = compute_dir_tree_sha256(dest_dir)
        lock_entries[canonical] = {
            "version": info["version"],
            "url": info["url"],
            "sha256": sha256,
            "tree_sha256": tree_sha256,
            "dir": info["dir_name"],
            "files": file_count,
            "dependencies": sorted(info["dependencies"]),
        }
        actions.append(f"FETCHED {canonical}@{info['version']} ({file_count} files, sha256={sha256[:12]})")

    if not dry_run:
        lock_doc = {
            "schema_version": 1,
            "registry_api": api_base,
            "manifest": manifest_path.name,
            "components": lock_entries,
        }
        lock_path.write_text(yaml.safe_dump(lock_doc, sort_keys=False), encoding="utf-8")

    return {
        "mode": "dry_run" if dry_run else "fetch",
        "managed_dir": str(managed_dir),
        "lockfile": str(lock_path),
        "resolved_count": len(resolved),
        "skipped_builtin": sorted(skipped_builtin),
        "actions": actions,
    }
