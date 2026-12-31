# SPDX-License-Identifier: Apache-2.0
"""Fetch or print deterministic checkout commands for locked SDK/solution repositories."""

from __future__ import annotations

from pathlib import Path
import subprocess
import sys
import time
from typing import Any, Dict, List, Optional, TextIO

from tools.bk_manifest import verify_git_checkout_sha


def build_fetch_plan(manifest: Dict[str, Any], dest_root: Path) -> List[Dict[str, str]]:
    dest_root = Path(dest_root)
    sdk = manifest["sdk"]
    chip = str(manifest.get("chip", "")).lower()
    # Keep BK7258 v3.1.1.10 SDK isolated under <dest_root>/v311/bk_avdk_smp so it never
    # overwrites the default BK7259 v4.0.1.11 checkout (matches dbuild.sh & README.md).
    standalone = manifest.get("project_layout") == "armino_standalone"
    if standalone:
        sdk_dest = dest_root / "bk_idk"
    elif chip == "bk7258" or str(sdk.get("ref", "")).startswith("release/v3.1."):
        sdk_dest = dest_root / "v311" / "bk_avdk_smp"
    else:
        sdk_dest = dest_root / "bk_avdk_smp"
    plan = [
        {
            "role": "sdk",
            "repository": sdk["repository"],
            "ref": sdk["ref"],
            "tag_object_sha": sdk["tag_object_sha"],
            "peeled_commit_sha": sdk["peeled_commit_sha"],
            "dest": str(sdk_dest),
        }
    ]
    if standalone:
        plan[0]["verify_tag"] = "1"
    if manifest["profile"] == "robot" and manifest.get("solution") is not None:
        sol = manifest["solution"]
        plan.append(
            {
                "role": "solution",
                "repository": sol["repository"],
                "ref": sol["ref"],
                "tag_object_sha": sol["tag_object_sha"],
                "peeled_commit_sha": sol["peeled_commit_sha"],
                "dest": str(dest_root / "bk_solution_ai"),
            }
        )
    return plan


def _git_commit_exists(repo_dir: Path, sha: str) -> bool:
    res = subprocess.run(
        ["git", "rev-parse", "--verify", "--quiet", f"{sha}^{{commit}}"],
        cwd=repo_dir,
        stdout=subprocess.DEVNULL,
        stderr=subprocess.DEVNULL,
        check=False,
    )
    return res.returncode == 0


def _git_head_sha(repo_dir: Path) -> Optional[str]:
    res = subprocess.run(
        ["git", "rev-parse", "--verify", "--quiet", "HEAD"],
        cwd=repo_dir,
        stdout=subprocess.PIPE,
        stderr=subprocess.DEVNULL,
        text=True,
        check=False,
    )
    if res.returncode != 0:
        return None
    return res.stdout.strip()


def execute_fetch_plan(
    plan: List[Dict[str, str]],
    dry_run: bool = False,
    full_history: bool = False,
    progress: bool = True,
    progress_stream: Optional[TextIO] = None,
) -> List[str]:
    messages: List[str] = []
    stream = progress_stream if progress_stream is not None else sys.stderr
    total = len(plan)
    git_verbosity = ["--progress"] if progress else ["--quiet"]

    for idx, item in enumerate(plan, start=1):
        dest = Path(item["dest"])
        repo = item["repository"]
        ref = item["ref"]
        peeled = item["peeled_commit_sha"]
        role_upper = item["role"].upper()
        mode_desc = "完整历史" if full_history else "浅克隆"
        summary = (
            f"[{item['role']}] repo={repo} ref={ref} "
            f"peeled_commit_sha={peeled} dest={dest}"
        )
        messages.append(summary)
        if dry_run:
            continue

        t0 = time.monotonic()
        reused_local = False

        try:
            if not dest.exists():
                dest.parent.mkdir(parents=True, exist_ok=True)
                if progress:
                    stream.write(
                        f"[{idx}/{total}] 正在拉取 {role_upper} ({ref}, {mode_desc}) -> {dest}\n"
                    )
                    stream.flush()
                if full_history:
                    subprocess.run(
                        [
                            "git",
                            "-c",
                            "advice.detachedHead=false",
                            "clone",
                            "--no-checkout",
                            *git_verbosity,
                            repo,
                            str(dest),
                        ],
                        check=True,
                    )
                    subprocess.run(
                        ["git", "fetch", "--tags", *git_verbosity, "origin", ref],
                        cwd=dest,
                        check=True,
                    )
                else:
                    subprocess.run(
                        [
                            "git",
                            "-c",
                            "advice.detachedHead=false",
                            "clone",
                            "--depth",
                            "1",
                            "--branch",
                            ref,
                            "--single-branch",
                            *git_verbosity,
                            repo,
                            str(dest),
                        ],
                        check=True,
                    )
            else:
                if not (dest / ".git").exists():
                    raise RuntimeError(
                        f"Destination exists but is not a git repository: {dest} (remove it and retry)"
                    )
                if item.get("verify_tag"):
                    origin = subprocess.run(
                        ["git", "remote", "get-url", "origin"], cwd=dest,
                        capture_output=True, text=True, check=False,
                    )
                    if origin.returncode != 0 or origin.stdout.strip() != repo:
                        raise RuntimeError(f"SDK origin does not match the platform manifest: {dest}")
                    if subprocess.check_output(["git", "status", "--porcelain"], cwd=dest, text=True):
                        raise RuntimeError(f"SDK checkout has local changes: {dest}")
                tag_ready = True
                if item.get("verify_tag"):
                    tag_check = subprocess.run(
                        ["git", "rev-parse", "--verify", f"refs/tags/{ref}"],
                        cwd=dest, capture_output=True, text=True, check=False,
                    )
                    tag_ready = (
                        tag_check.returncode == 0
                        and tag_check.stdout.strip() == item["tag_object_sha"]
                    )
                if _git_commit_exists(dest, peeled) and tag_ready:
                    reused_local = True
                else:
                    if progress:
                        stream.write(
                            f"[{idx}/{total}] 正在更新 {role_upper} ({ref}, {mode_desc}) -> {dest}\n"
                        )
                        stream.flush()
                    fetch_cmd = ["git", "fetch"]
                    if full_history:
                        fetch_cmd.append("--tags")
                    else:
                        fetch_cmd.extend(["--depth", "1", "--no-tags"])
                    fetch_refspec = f"refs/tags/{ref}:refs/tags/{ref}" if item.get("verify_tag") else ref
                    fetch_cmd.extend([*git_verbosity, "origin", fetch_refspec])
                    subprocess.run(fetch_cmd, cwd=dest, check=True)

            if item.get("verify_tag"):
                tag = subprocess.run(
                    ["git", "rev-parse", "--verify", f"refs/tags/{ref}"],
                    cwd=dest, capture_output=True, text=True, check=False,
                )
                if tag.returncode != 0 or tag.stdout.strip() != item["tag_object_sha"]:
                    raise RuntimeError(f"SDK tag does not match the platform manifest: {ref}")
                tag_commit = subprocess.check_output(
                    ["git", "rev-parse", f"refs/tags/{ref}^{{commit}}"], cwd=dest, text=True,
                ).strip()
                if tag_commit != peeled:
                    raise RuntimeError(f"SDK tag points to unexpected commit: {ref}")

            if _git_head_sha(dest) != peeled:
                checkout_cmd = ["git", "-c", "advice.detachedHead=false", "checkout", "--detach"]
                if not progress:
                    checkout_cmd.append("--quiet")
                checkout_cmd.append(peeled)
                subprocess.run(checkout_cmd, cwd=dest, check=True)
        except subprocess.CalledProcessError as exc:
            raise RuntimeError(
                f"拉取 {role_upper} 失败 (exit={exc.returncode}): {repo} ({ref})。\n"
                f"请检查网络或代理配置后重试；如目标目录残留不完整，可先删除 {dest} 再重新执行。"
            ) from exc

        verify_git_checkout_sha(dest, peeled, role_upper)
        elapsed = time.monotonic() - t0
        if progress:
            if reused_local:
                stream.write(
                    f"[{idx}/{total}] ✓ {role_upper} 已命中本地锁定版本 {peeled[:8]} ({elapsed:.1f}s)\n"
                )
            else:
                stream.write(
                    f"[{idx}/{total}] ✓ {role_upper} 已就绪 ({peeled[:8]}, 耗时 {elapsed:.1f}s)\n"
                )
            stream.flush()
    return messages
