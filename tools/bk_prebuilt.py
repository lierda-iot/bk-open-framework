# SPDX-License-Identifier: Apache-2.0
"""Prebuilt static library (.a + abi_manifest.json) manifest validation and fetch logic."""

from __future__ import annotations

import hashlib
import json
import os
from pathlib import Path
import re
import shutil
import tarfile
import tempfile
from typing import Any, Dict, Iterable, List, Optional, Set, Tuple
import urllib.error
from urllib.parse import quote, unquote, urlparse
import urllib.request

import yaml

from tools.bk_manifest import ManifestValidationError

GITHUB_AUTH_HOSTS = frozenset({"github.com", "api.github.com"})

FULL_SHA_RE = re.compile(r"^[0-9a-f]{40}$")
SHA256_RE = re.compile(r"^[0-9a-f]{64}$")
SOC_RE = re.compile(r"^[a-z0-9_]+$")

DEFAULT_MANIFEST_REL = Path("prebuilt/manifest.yaml")
DEFAULT_PREBUILT_DIR_REL = Path("external/bk_prebuilt")
FETCH_MARKER_NAME = ".archive.sha256"


def compute_file_sha256(path: Path) -> str:
    h = hashlib.sha256()
    with path.open("rb") as fh:
        for chunk in iter(lambda: fh.read(65536), b""):
            h.update(chunk)
    return h.hexdigest()


def _validate_component_entry(
    comp_name: Any,
    entry: Any,
    require_soc: bool,
    expected_soc: Optional[str] = None,
) -> None:
    if not isinstance(comp_name, str) or not comp_name.strip():
        raise ManifestValidationError(f"Invalid component name in prebuilt manifest: {comp_name!r}")
    if not isinstance(entry, dict):
        raise ManifestValidationError(f"Component '{comp_name}' entry must be a mapping")
    required_fields = ("version", "soc", "archive", "url", "sha256") if require_soc else ("version", "archive", "url", "sha256")
    for field in required_fields:
        val = entry.get(field)
        if not isinstance(val, str) or not val.strip():
            raise ManifestValidationError(f"Component '{comp_name}' missing non-empty field '{field}'")
    if expected_soc is not None and "soc" in entry:
        if not isinstance(entry["soc"], str) or entry["soc"].lower() != expected_soc.lower():
            raise ManifestValidationError(
                f"Component '{comp_name}' soc ({entry['soc']!r}) does not match target '{expected_soc}'"
            )
    if not SHA256_RE.match(entry["sha256"]):
        raise ManifestValidationError(
            f"Component '{comp_name}' field 'sha256' must be 64-char lowercase hex: {entry['sha256']!r}"
        )
    if "requires_sdk_patches" in entry and not isinstance(entry["requires_sdk_patches"], bool):
        raise ManifestValidationError(
            f"Component '{comp_name}' field 'requires_sdk_patches' must be a boolean"
        )
    if "license" in entry:
        lic = entry["license"]
        if not isinstance(lic, str) or not lic.strip() or "\n" in lic or "\r" in lic:
            raise ManifestValidationError(
                f"Component '{comp_name}' field 'license' must be a non-empty single-line string"
            )
    if "depends_abi" in entry:
        dep_abi = entry["depends_abi"]
        if not isinstance(dep_abi, dict) or not all(
            isinstance(k, str) and k.strip() and isinstance(v, str) and v.strip()
            for k, v in dep_abi.items()
        ):
            raise ManifestValidationError(
                f"Component '{comp_name}' field 'depends_abi' must be a mapping of component -> version"
            )


def _validate_target_block(target_label: str, target: Any, require_entry_soc: bool = False, soc_key: Optional[str] = None) -> None:
    if not isinstance(target, dict):
        raise ManifestValidationError(f"{target_label} must be a YAML mapping")

    sdk_sha = target.get("sdk_peeled_commit_sha")
    if not isinstance(sdk_sha, str) or not FULL_SHA_RE.match(sdk_sha):
        raise ManifestValidationError(
            f"{target_label} 'sdk_peeled_commit_sha' must be 40-char lowercase hex: {sdk_sha!r}"
        )

    patches_sha = target.get("sdk_patches_manifest_sha256")
    if patches_sha is not None and (not isinstance(patches_sha, str) or not SHA256_RE.match(patches_sha)):
        raise ManifestValidationError(
            f"{target_label} 'sdk_patches_manifest_sha256' must be 64-char lowercase hex: {patches_sha!r}"
        )

    sdk_repo = target.get("sdk_repository")
    if sdk_repo is not None and (not isinstance(sdk_repo, str) or not sdk_repo.strip()):
        raise ManifestValidationError(f"{target_label} 'sdk_repository' must be a non-empty string")

    toolchain_ver = target.get("toolchain_version")
    if not isinstance(toolchain_ver, str) or not toolchain_ver.strip():
        raise ManifestValidationError(f"{target_label} requires non-empty 'toolchain_version'")

    components = target.get("components")
    if not isinstance(components, dict) or not components:
        raise ManifestValidationError(f"{target_label} requires non-empty 'components' mapping")

    for comp_name, entry in components.items():
        _validate_component_entry(
            comp_name,
            entry,
            require_soc=require_entry_soc,
            expected_soc=soc_key,
        )


def load_prebuilt_manifest(path: Path) -> Dict[str, Any]:
    path = Path(path)
    if not path.is_file():
        raise ManifestValidationError(f"Prebuilt manifest not found: {path}")
    data = yaml.safe_load(path.read_text(encoding="utf-8"))
    if not isinstance(data, dict):
        raise ManifestValidationError(f"Prebuilt manifest must be a YAML mapping: {path}")

    schema = data.get("schema_version")
    if schema == 1:
        _validate_target_block("prebuilt manifest", data, require_entry_soc=True)
        return data
    if schema == 2:
        targets = data.get("targets")
        if not isinstance(targets, dict) or not targets:
            raise ManifestValidationError("prebuilt manifest (v2) requires non-empty 'targets' mapping")
        for soc_name, target in targets.items():
            if not isinstance(soc_name, str) or not SOC_RE.match(soc_name):
                raise ManifestValidationError(
                    f"Invalid target SoC key in prebuilt manifest: {soc_name!r} (expected lowercase alphanumeric)"
                )
            _validate_target_block(
                f"prebuilt manifest target '{soc_name}'",
                target,
                require_entry_soc=False,
                soc_key=soc_name,
            )
        return data

    raise ManifestValidationError(f"Unsupported prebuilt manifest schema_version: {schema!r}")


def get_manifest_targets(manifest: Dict[str, Any]) -> Dict[str, Dict[str, Any]]:
    """Normalize schema v1 or v2 prebuilt manifest into {soc: target_meta} mapping."""
    if manifest.get("schema_version") == 2:
        normalized: Dict[str, Dict[str, Any]] = {}
        for soc, target in manifest["targets"].items():
            soc_l = soc.lower()
            comps: Dict[str, Dict[str, Any]] = {}
            for comp_name, entry in target["components"].items():
                e_copy = dict(entry)
                e_copy.setdefault("soc", soc_l)
                comps[comp_name] = e_copy
            normalized[soc_l] = {
                "soc": soc_l,
                "sdk_repository": target.get("sdk_repository"),
                "sdk_peeled_commit_sha": target["sdk_peeled_commit_sha"],
                "sdk_patches_manifest_sha256": target.get("sdk_patches_manifest_sha256"),
                "toolchain_version": target["toolchain_version"],
                "components": comps,
            }
        return normalized

    targets: Dict[str, Dict[str, Any]] = {}
    for comp_name, entry in manifest["components"].items():
        soc_l = entry["soc"].lower()
        tgt = targets.setdefault(
            soc_l,
            {
                "soc": soc_l,
                "sdk_repository": manifest.get("sdk_repository"),
                "sdk_peeled_commit_sha": manifest["sdk_peeled_commit_sha"],
                "sdk_patches_manifest_sha256": manifest.get("sdk_patches_manifest_sha256"),
                "toolchain_version": manifest["toolchain_version"],
                "components": {},
            },
        )
        e_copy = dict(entry)
        e_copy["soc"] = soc_l
        tgt["components"][comp_name] = e_copy
    return targets


def get_sealed_component_names(manifest: Dict[str, Any]) -> Set[str]:
    """Return the set of all sealed component names across all targets."""
    names: Set[str] = set()
    for target in get_manifest_targets(manifest).values():
        names.update(target["components"].keys())
    return names


def get_manifest_socs(manifest: Dict[str, Any]) -> List[str]:
    """Return sorted list of SoC names present in the prebuilt manifest."""
    return sorted(get_manifest_targets(manifest).keys())


def _select_target_components(
    manifest: Dict[str, Any],
    components: Optional[Iterable[str]] = None,
    socs: Optional[Iterable[str]] = None,
) -> List[Tuple[str, str, Dict[str, Any], Dict[str, Any]]]:
    """Return [(soc, comp_name, entry, target_meta)] filtered by optional socs & components."""
    targets = get_manifest_targets(manifest)
    if socs:
        selected_socs: List[str] = []
        for raw_soc in socs:
            soc_l = str(raw_soc).strip().lower()
            if soc_l not in targets:
                raise ManifestValidationError(
                    f"Unknown prebuilt target SoC '{raw_soc}' (available: {', '.join(sorted(targets))})"
                )
            if soc_l not in selected_socs:
                selected_socs.append(soc_l)
    else:
        selected_socs = sorted(targets.keys())

    requested_comps: Optional[List[str]] = None
    if components:
        available_in_selected: Set[str] = set()
        for soc in selected_socs:
            available_in_selected.update(targets[soc]["components"].keys())
        requested_comps = []
        for name in components:
            if name not in available_in_selected:
                raise ManifestValidationError(
                    f"Unknown prebuilt component '{name}' for SoC(s) {','.join(selected_socs)} "
                    f"(available: {', '.join(sorted(available_in_selected))})"
                )
            if name not in requested_comps:
                requested_comps.append(name)

    items: List[Tuple[str, str, Dict[str, Any], Dict[str, Any]]] = []
    for soc in selected_socs:
        target = targets[soc]
        comp_order = requested_comps if requested_comps is not None else sorted(target["components"].keys())
        for comp_name in comp_order:
            if comp_name in target["components"]:
                items.append((soc, comp_name, target["components"][comp_name], target))
    return items


def resolve_archive_source(
    entry: Dict[str, Any],
    local_dir: Optional[Path] = None,
    mirror_base: Optional[str] = None,
    bundled_dir: Optional[Path] = None,
) -> tuple[str, str]:
    """Return (kind, location) where kind is 'local' or 'url'."""
    if local_dir is not None:
        return ("local", str(Path(local_dir) / entry["archive"]))
    mirror = mirror_base if mirror_base is not None else os.environ.get("BK_PREBUILT_MIRROR", "").strip()
    if mirror:
        return ("url", f"{mirror.rstrip('/')}/{entry['archive']}")
    if bundled_dir is not None:
        bundled_file = Path(bundled_dir) / entry["archive"]
        if bundled_file.is_file():
            return ("local", str(bundled_file))
    return ("url", entry["url"])


def _is_github_auth_url(url: str) -> bool:
    parsed = urlparse(url)
    return parsed.scheme == "https" and (parsed.hostname or "").lower() in GITHUB_AUTH_HOSTS


def _parse_github_release_download_url(url: str) -> Optional[tuple[str, str, str, str]]:
    """Parse https://github.com/<owner>/<repo>/releases/download/<tag>/<asset>."""
    parsed = urlparse(url)
    if parsed.scheme.lower() != "https" or (parsed.hostname or "").lower() != "github.com":
        return None
    parts = [p for p in parsed.path.split("/") if p]
    if len(parts) < 6 or parts[2] != "releases" or parts[3] != "download":
        return None
    owner = unquote(parts[0])
    repo = unquote(parts[1])
    tag = unquote("/".join(parts[4:-1]))
    asset_name = unquote(parts[-1])
    if not (owner and repo and tag and asset_name):
        return None
    return owner, repo, tag, asset_name


class _StripAuthRedirectHandler(urllib.request.HTTPRedirectHandler):
    """Strip Authorization header whenever redirecting across hosts/schemes/ports."""

    def redirect_request(self, req, fp, code, msg, headers, newurl):
        new_req = super().redirect_request(req, fp, code, msg, headers, newurl)
        if new_req is None:
            return None
        old_p = urlparse(req.full_url)
        new_p = urlparse(new_req.full_url)
        same_origin = (
            old_p.scheme.lower() == new_p.scheme.lower()
            and (old_p.hostname or "").lower() == (new_p.hostname or "").lower()
            and old_p.port == new_p.port
        )
        if not same_origin:
            for key in list(new_req.headers.keys()):
                if key.lower() == "authorization":
                    del new_req.headers[key]
            for key in list(new_req.unredirected_hdrs.keys()):
                if key.lower() == "authorization":
                    del new_req.unredirected_hdrs[key]
        return new_req


def build_download_request(url: str, token: Optional[str] = None) -> urllib.request.Request:
    headers = {"User-Agent": "bk-open-framework-fetch/1"}
    if token and _is_github_auth_url(url):
        headers["Authorization"] = f"Bearer {token}"
        if "/releases/assets/" in url:
            headers["Accept"] = "application/octet-stream"
    return urllib.request.Request(url, headers=headers)


def _resolve_github_release_asset_api_url(
    owner: str,
    repo: str,
    tag: str,
    asset_name: str,
    token: str,
    opener: Optional[urllib.request.OpenerDirector] = None,
) -> str:
    """Resolve a private GitHub Release asset to its REST API download URL."""
    release_api_url = (
        f"https://api.github.com/repos/{quote(owner, safe='')}/{quote(repo, safe='')}"
        f"/releases/tags/{quote(tag, safe='/')}"
    )
    req = urllib.request.Request(
        release_api_url,
        headers={
            "User-Agent": "bk-open-framework-fetch/1",
            "Authorization": f"Bearer {token}",
            "Accept": "application/vnd.github+json",
            "X-GitHub-Api-Version": "2022-11-28",
        },
    )
    client = opener or urllib.request.build_opener(_StripAuthRedirectHandler())
    with client.open(req, timeout=60) as resp:
        release = json.loads(resp.read().decode("utf-8"))
    if not isinstance(release, dict):
        raise ManifestValidationError(f"Unexpected GitHub Release API response from {release_api_url}")

    assets = release.get("assets")
    if not isinstance(assets, list):
        raise ManifestValidationError(f"GitHub Release '{tag}' in {owner}/{repo} has no assets list")

    for asset in assets:
        if isinstance(asset, dict) and asset.get("name") == asset_name:
            asset_url = asset.get("url")
            if (
                isinstance(asset_url, str)
                and _is_github_auth_url(asset_url)
                and "/releases/assets/" in asset_url
            ):
                return asset_url
            raise ManifestValidationError(
                f"Refusing unexpected GitHub Release asset API URL for '{asset_name}': {asset_url!r}"
            )

    raise ManifestValidationError(
        f"Asset '{asset_name}' not found in GitHub Release '{tag}' of {owner}/{repo}"
    )


def _download_direct(
    url: str,
    dest_file: Path,
    token: Optional[str] = None,
    opener: Optional[urllib.request.OpenerDirector] = None,
) -> None:
    req = build_download_request(url, token=token)
    client = opener or urllib.request.build_opener(_StripAuthRedirectHandler())
    with client.open(req, timeout=60) as resp, dest_file.open("wb") as out:
        shutil.copyfileobj(resp, out)


def _download_url(
    url: str,
    dest_file: Path,
    token: Optional[str] = None,
    opener: Optional[urllib.request.OpenerDirector] = None,
) -> None:
    try:
        _download_direct(url, dest_file, token=token, opener=opener)
    except urllib.error.HTTPError as exc:
        if exc.code in (401, 403, 404) and token:
            gh_release = _parse_github_release_download_url(url)
            if gh_release is not None:
                asset_api_url = _resolve_github_release_asset_api_url(
                    *gh_release,
                    token=token,
                    opener=opener,
                )
                _download_direct(asset_api_url, dest_file, token=token, opener=opener)
                return
        raise


def _safe_extract_tar(archive_path: Path, target_dir: Path) -> None:
    target_resolved = target_dir.resolve()
    with tarfile.open(archive_path, "r:*") as tf:
        members = tf.getmembers()
        for member in members:
            member_path = (target_dir / member.name).resolve()
            if not member_path.is_relative_to(target_resolved):
                raise ManifestValidationError(f"Unsafe tar member path escapes destination: {member.name!r}")
            if member.issym() or member.islnk():
                raise ManifestValidationError(f"Refusing symlink/hardlink in prebuilt archive: {member.name!r}")
        for member in members:
            if member.isdir():
                (target_dir / member.name).mkdir(parents=True, exist_ok=True)
            elif member.isfile():
                dest_file = target_dir / member.name
                dest_file.parent.mkdir(parents=True, exist_ok=True)
                src = tf.extractfile(member)
                if src is None:
                    raise ManifestValidationError(f"Failed to read tar member: {member.name}")
                with src, dest_file.open("wb") as out:
                    shutil.copyfileobj(src, out)


def verify_extracted_component(
    comp_name: str,
    entry: Dict[str, Any],
    manifest_or_target: Dict[str, Any],
    comp_dir: Path,
    expected_soc: Optional[str] = None,
) -> Dict[str, Any]:
    lib_path = comp_dir / f"lib{comp_name}.a"
    abi_path = comp_dir / "abi_manifest.json"
    if not lib_path.is_file():
        raise ManifestValidationError(f"Missing prebuilt library: {lib_path}")
    if not abi_path.is_file():
        raise ManifestValidationError(f"Missing ABI manifest: {abi_path}")

    try:
        abi = json.loads(abi_path.read_text(encoding="utf-8"))
    except json.JSONDecodeError as exc:
        raise ManifestValidationError(f"Invalid JSON in {abi_path}: {exc}") from exc

    soc = (expected_soc or entry.get("soc") or manifest_or_target.get("soc") or "").lower()
    expected_sdk_sha = manifest_or_target.get("sdk_peeled_commit_sha")
    if expected_sdk_sha is None and manifest_or_target.get("schema_version") == 2 and soc:
        expected_sdk_sha = manifest_or_target["targets"][soc]["sdk_peeled_commit_sha"]

    if abi.get("component") != comp_name:
        raise ManifestValidationError(
            f"ABI manifest component mismatch in {abi_path}: expected '{comp_name}', got {abi.get('component')!r}"
        )
    if str(abi.get("soc", "")).lower() != soc:
        raise ManifestValidationError(
            f"ABI manifest soc mismatch in {abi_path}: expected '{soc}', got {abi.get('soc')!r}"
        )
    if abi.get("sdk_peeled_commit_sha") != expected_sdk_sha:
        raise ManifestValidationError(
            f"ABI manifest SDK SHA mismatch for '{comp_name}' ({soc}): "
            f"expected {expected_sdk_sha}, got {abi.get('sdk_peeled_commit_sha')!r}"
        )

    expected_lib_sha = abi.get("library_sha256")
    if not isinstance(expected_lib_sha, str) or not SHA256_RE.match(expected_lib_sha):
        raise ManifestValidationError(f"ABI manifest missing valid 'library_sha256': {abi_path}")
    actual_lib_sha = compute_file_sha256(lib_path)
    if actual_lib_sha != expected_lib_sha:
        raise ManifestValidationError(
            f"Library SHA-256 mismatch for '{comp_name}' ({soc}): expected {expected_lib_sha}, got {actual_lib_sha}"
        )
    return abi


def fetch_prebuilt_components(
    manifest_path: Path,
    dest_root: Path,
    components: Optional[Iterable[str]] = None,
    socs: Optional[Iterable[str]] = None,
    local_dir: Optional[Path] = None,
    dry_run: bool = False,
    repo_root: Optional[Path] = None,
    force: bool = False,
) -> List[str]:
    manifest_path = Path(manifest_path)
    manifest = load_prebuilt_manifest(manifest_path)
    selected = _select_target_components(manifest, components=components, socs=socs)
    dest_root = Path(dest_root)
    bundled_dir = manifest_path.parent / "archives"
    token = os.environ.get("GITHUB_TOKEN") or os.environ.get("GH_TOKEN") or None
    messages: List[str] = []

    for soc, comp_name, entry, target_meta in selected:
        expected_sha = entry["sha256"]
        comp_dir = dest_root / soc / comp_name
        marker_path = comp_dir / FETCH_MARKER_NAME
        src_kind, src_loc = resolve_archive_source(
            entry,
            local_dir=local_dir,
            bundled_dir=bundled_dir,
        )

        summary = (
            f"[prebuilt:{comp_name}] soc={soc} version={entry['version']} "
            f"sha256={expected_sha[:12]} source={src_loc} dest={comp_dir}"
        )
        if dry_run:
            messages.append(summary)
            continue

        if (
            not force
            and local_dir is None
            and repo_root is not None
            and (Path(repo_root) / "components" / comp_name / "src").is_dir()
        ):
            messages.append(
                f"[prebuilt:{comp_name}] soc={soc} skipped (local source exists at components/{comp_name}/src; pass --force to download)"
            )
            continue

        if marker_path.is_file() and marker_path.read_text(encoding="utf-8").strip() == expected_sha:
            try:
                verify_extracted_component(comp_name, entry, target_meta, comp_dir, expected_soc=soc)
                messages.append(f"{summary} (cached)")
                continue
            except ManifestValidationError:
                pass

        with tempfile.TemporaryDirectory(prefix=f"bk_prebuilt_{soc}_{comp_name}_") as tmp_str:
            tmp_dir = Path(tmp_str)
            archive_path = tmp_dir / entry["archive"]
            if src_kind == "local":
                local_file = Path(src_loc)
                if not local_file.is_file():
                    raise ManifestValidationError(f"Local prebuilt archive not found: {local_file}")
                shutil.copy2(local_file, archive_path)
            else:
                try:
                    _download_url(src_loc, archive_path, token=token)
                except Exception as exc:
                    hint = ""
                    if (
                        isinstance(exc, urllib.error.HTTPError)
                        and exc.code == 404
                        and not token
                        and _parse_github_release_download_url(src_loc) is not None
                    ):
                        hint = " (if the release repository is private, set GH_TOKEN or GITHUB_TOKEN)"
                    raise ManifestValidationError(
                        f"Failed to download prebuilt '{comp_name}' ({soc}) from {src_loc}: {exc}{hint}"
                    ) from exc

            actual_sha = compute_file_sha256(archive_path)
            if actual_sha != expected_sha:
                raise ManifestValidationError(
                    f"Archive SHA-256 mismatch for '{comp_name}' ({soc}): expected {expected_sha}, got {actual_sha}"
                )

            extract_stage = tmp_dir / "extracted"
            extract_stage.mkdir(parents=True, exist_ok=True)
            _safe_extract_tar(archive_path, extract_stage)
            verify_extracted_component(comp_name, entry, target_meta, extract_stage, expected_soc=soc)

            if comp_dir.exists():
                shutil.rmtree(comp_dir)
            comp_dir.parent.mkdir(parents=True, exist_ok=True)
            shutil.move(str(extract_stage), str(comp_dir))
            marker_path.write_text(expected_sha + "\n", encoding="utf-8")

        messages.append(f"{summary} (fetched)")

    return messages


def verify_prebuilt_state(
    repo_root: Path,
    manifest_path: Path,
    dest_root: Path,
    platform_manifest: Optional[Dict[str, Any]] = None,
    require_extracted_for_sourceless: bool = True,
) -> List[str]:
    """Validate prebuilt manifest alignment with repo SDK/patches and verify extracted .a files."""
    manifest = load_prebuilt_manifest(manifest_path)
    targets = get_manifest_targets(manifest)

    platform_soc = None
    if platform_manifest is not None:
        platform_soc = str(platform_manifest.get("chip", "")).lower() or None

    matching_socs = [
        soc for soc in sorted(targets.keys())
        if platform_soc is None or soc == platform_soc
    ]
    if platform_manifest is not None and not matching_socs:
        return []

    verified: List[str] = []
    for soc in matching_socs:
        target_meta = targets[soc]
        if platform_manifest is not None:
            plat_sdk_sha = platform_manifest["sdk"]["peeled_commit_sha"]
            if target_meta["sdk_peeled_commit_sha"] != plat_sdk_sha:
                raise ManifestValidationError(
                    f"Prebuilt manifest target '{soc}' sdk_peeled_commit_sha "
                    f"({target_meta['sdk_peeled_commit_sha']}) does not match platform manifest ({plat_sdk_sha})"
                )

        expected_patches_sha = target_meta.get("sdk_patches_manifest_sha256")
        if expected_patches_sha is not None:
            patch_rel = None
            if platform_manifest is not None and isinstance(platform_manifest.get("sdk_patches"), dict):
                patch_rel = platform_manifest["sdk_patches"].get("manifest")
            patch_manifest_path = (
                repo_root / patch_rel
                if patch_rel
                else (repo_root / "sdk_patches" / "bk_avdk_smp" / "manifest.yaml")
            )
            if not patch_manifest_path.is_file():
                raise ManifestValidationError(f"Missing SDK patch manifest: {patch_manifest_path}")
            actual_patches_sha = compute_file_sha256(patch_manifest_path)
            if actual_patches_sha != expected_patches_sha:
                raise ManifestValidationError(
                    f"Prebuilt manifest target '{soc}' sdk_patches_manifest_sha256 ({expected_patches_sha}) "
                    f"does not match {patch_manifest_path.relative_to(repo_root)} ({actual_patches_sha})"
                )

        for comp_name, entry in sorted(target_meta["components"].items()):
            comp_src_dir = repo_root / "components" / comp_name / "src"
            comp_prebuilt_dir = Path(dest_root) / soc / comp_name
            in_comp_prebuilt_dir = repo_root / "components" / comp_name / "prebuilt" / soc
            has_src = comp_src_dir.is_dir()
            has_ext_prebuilt = (comp_prebuilt_dir / f"lib{comp_name}.a").is_file()
            has_in_comp_prebuilt = (in_comp_prebuilt_dir / f"lib{comp_name}.a").is_file()

            if has_ext_prebuilt:
                verify_extracted_component(comp_name, entry, target_meta, comp_prebuilt_dir, expected_soc=soc)
                verified.append(f"{comp_name}@{entry['version']}({soc})")
            elif has_in_comp_prebuilt:
                verify_extracted_component(comp_name, entry, target_meta, in_comp_prebuilt_dir, expected_soc=soc)
                verified.append(f"{comp_name}@{entry['version']}({soc})")
            elif require_extracted_for_sourceless and not has_src:
                verify_extracted_component(comp_name, entry, target_meta, comp_prebuilt_dir, expected_soc=soc)
                verified.append(f"{comp_name}@{entry['version']}({soc})")

    return verified
