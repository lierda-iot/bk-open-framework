# SPDX-License-Identifier: Apache-2.0
import os
import re
import shutil
import tempfile
import subprocess
import sys
import unittest
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]


class TestWF29(unittest.TestCase):
    def test_wf29_pin_header_exposes_led_and_uart_resources(self):
        pins = (ROOT / "boards/bk7239n_wf29/pins.h").read_text(encoding="utf-8")
        expected = {
            "BOARD_LED1_GPIO": 15,
            "BOARD_LED1_ACTIVE_LOW": 1,
            "BOARD_KEY1_GPIO": 1,
            "BOARD_UART0_TX_GPIO": 11,
            "BOARD_UART0_RX_GPIO": 10,
            "BOARD_UART1_ID": 1,
            "BOARD_UART1_TX_GPIO": 0,
            "BOARD_UART1_RX_GPIO": 1,
        }
        for name, value in expected.items():
            with self.subTest(name=name):
                self.assertRegex(pins, rf"(?m)^#define {name} +{value}$")
        self.assertNotRegex(pins, r"(?m)^#define WF29_")

    def test_fetch_dry_run_uses_separate_official_sdk_checkout(self):
        result = subprocess.run(
            [sys.executable, str(ROOT / "tools/bk"), "fetch",
             "--profile", "bk7239n_wf29", "--dry-run"],
            cwd=ROOT, capture_output=True, text=True,
        )
        self.assertEqual(result.returncode, 0, result.stderr)
        self.assertIn("github.com/bekencorp/bk_idk.git", result.stdout)
        self.assertIn(str(ROOT / "external/bk_idk"), result.stdout)
        self.assertNotIn("bk_avdk_smp", result.stdout)

    @unittest.skipIf(sys.platform == "win32", "requires POSIX bash")
    def test_incremental_build_requires_a_successful_matching_workspace(self):
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            for folder in ("boards/bk7239n_wf29", "examples/hello_world", "tools/sdk_patch"):
                shutil.copytree(ROOT / folder, root / folder)
            # Isolate the cache decision from SDK provisioning and the ARM compiler.
            (root / "tools/bk").write_text("", encoding="utf-8")
            sdk = root / "sdk"
            subprocess.run(["git", "init", "-q", str(sdk)], check=True)
            subprocess.run(
                ["git", "-C", str(sdk), "-c", "user.name=test", "-c", "user.email=test@example.org",
                 "commit", "--allow-empty", "-qm", "baseline"], check=True,
            )
            make = root / "make"
            make.write_text(
                '#!/bin/sh\nset -eu\ntest -z "$FAKE_FAILURE"\n'
                'dir="$2/build/bk7239n/hello_world/package"\n'
                'mkdir -p "$dir"\necho ok > "$dir/all-app.bin"\n',
                encoding="utf-8",
            )
            make.chmod(0o755)

            def build(mode, fail=False):
                result = subprocess.run(
                    ["bash", "tools/sdk_patch/build_bk7239n.sh", str(sdk), "hello_world"],
                    cwd=root, capture_output=True, text=True,
                    env=dict(os.environ, PATH=f"{root}:{os.environ['PATH']}", BK_WF29_NATIVE="1",
                             BK_PYTHON=sys.executable,
                             BK_WF29_BUILD_MODE="incremental", FAKE_FAILURE="1" if fail else ""),
                )
                self.assertEqual(result.returncode != 0, fail, result.stderr)
                self.assertIn(f"build mode: {mode}", result.stdout)

            build("clean")
            (root / "boards/bk7239n_wf29/README_CN.md").write_text("docs", encoding="utf-8")
            build("incremental")
            fragment = root / "examples/hello_world/app/defconfig.fragment"
            with fragment.open("a", encoding="utf-8") as stream:
                stream.write("\nCONFIG_CACHE_TEST=y\n")
            build("clean")
            build("incremental", fail=True)
            self.assertFalse((root / ".build/bk7239n_wf29/work/state.json").exists())
            build("clean")

    def test_fetch_verify_tag_updates_existing_shallow_checkout(self):
        from tools.bk_fetch import execute_fetch_plan

        with tempfile.TemporaryDirectory() as tmp:
            tmp_path = Path(tmp)
            remote = tmp_path / "remote_idk"
            subprocess.run(["git", "init", "-q", str(remote)], check=True)
            git_env = dict(
                os.environ,
                GIT_AUTHOR_NAME="test",
                GIT_AUTHOR_EMAIL="test@example.org",
                GIT_COMMITTER_NAME="test",
                GIT_COMMITTER_EMAIL="test@example.org",
            )
            (remote / "README.md").write_text("v1\n", encoding="utf-8")
            subprocess.run(["git", "-C", str(remote), "add", "README.md"], check=True, env=git_env)
            subprocess.run(["git", "-C", str(remote), "commit", "-qm", "v1"], check=True, env=git_env)
            subprocess.run(["git", "-C", str(remote), "tag", "-a", "v1.0", "-m", "v1.0"], check=True, env=git_env)

            (remote / "README.md").write_text("v2\n", encoding="utf-8")
            subprocess.run(["git", "-C", str(remote), "add", "README.md"], check=True, env=git_env)
            subprocess.run(["git", "-C", str(remote), "commit", "-qm", "v2"], check=True, env=git_env)
            subprocess.run(["git", "-C", str(remote), "tag", "-a", "v2.0", "-m", "v2.0"], check=True, env=git_env)

            v1_tag = subprocess.check_output(
                ["git", "-C", str(remote), "rev-parse", "refs/tags/v1.0"], text=True
            ).strip()
            v1_commit = subprocess.check_output(
                ["git", "-C", str(remote), "rev-parse", "refs/tags/v1.0^{commit}"], text=True
            ).strip()
            v2_tag = subprocess.check_output(
                ["git", "-C", str(remote), "rev-parse", "refs/tags/v2.0"], text=True
            ).strip()
            v2_commit = subprocess.check_output(
                ["git", "-C", str(remote), "rev-parse", "refs/tags/v2.0^{commit}"], text=True
            ).strip()

            dest = tmp_path / "external" / "bk_idk"
            remote_url = remote.resolve().as_uri()
            plan_v1 = [
                {
                    "role": "sdk",
                    "repository": remote_url,
                    "ref": "v1.0",
                    "tag_object_sha": v1_tag,
                    "peeled_commit_sha": v1_commit,
                    "dest": str(dest),
                    "verify_tag": "1",
                }
            ]
            execute_fetch_plan(plan_v1, dry_run=False, full_history=False, progress=False)

            plan_v2 = [
                {
                    "role": "sdk",
                    "repository": remote_url,
                    "ref": "v2.0",
                    "tag_object_sha": v2_tag,
                    "peeled_commit_sha": v2_commit,
                    "dest": str(dest),
                    "verify_tag": "1",
                }
            ]
            execute_fetch_plan(plan_v2, dry_run=False, full_history=False, progress=False)
            head = subprocess.check_output(["git", "-C", str(dest), "rev-parse", "HEAD"], text=True).strip()
            self.assertEqual(head, v2_commit)
