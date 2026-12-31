import io
from pathlib import Path
import subprocess
import sys
import tempfile
import unittest

REPO_ROOT = Path(__file__).resolve().parents[2]
if str(REPO_ROOT) not in sys.path:
    sys.path.insert(0, str(REPO_ROOT))

from tools.bk_doctor import format_env_doctor_report, run_env_doctor
from tools.bk_fetch import execute_fetch_plan

BK_CLI = REPO_ROOT / "tools" / "bk"


def _init_git_repo_with_head(directory: Path) -> str:
    subprocess.run(["git", "init", "-q"], cwd=directory, check=True)
    subprocess.run(["git", "config", "user.email", "test@example.com"], cwd=directory, check=True)
    subprocess.run(["git", "config", "user.name", "Test"], cwd=directory, check=True)
    (directory / "README.md").write_text("test\n", encoding="utf-8")
    subprocess.run(["git", "add", "README.md"], cwd=directory, check=True)
    subprocess.run(["git", "commit", "-q", "-m", "init"], cwd=directory, check=True)
    res = subprocess.run(
        ["git", "rev-parse", "HEAD"],
        cwd=directory,
        check=True,
        capture_output=True,
        text=True,
    )
    return res.stdout.strip()


class TestBkDoctorAndFetchCli(unittest.TestCase):
    def test_list_profiles(self):
        res = subprocess.run(
            [sys.executable, str(BK_CLI), "list-profiles"],
            cwd=REPO_ROOT,
            capture_output=True,
            text=True,
            check=True,
        )
        self.assertIn("bk7259_minimal", res.stdout)
        self.assertIn("bk7259_robot", res.stdout)

    def test_doctor_minimal_manifest_only(self):
        res = subprocess.run(
            [sys.executable, str(BK_CLI), "doctor", "--profile", "bk7259_minimal"],
            cwd=REPO_ROOT,
            capture_output=True,
            text=True,
            check=True,
        )
        self.assertIn("profile=minimal", res.stdout)
        self.assertIn("solution_dependency=none", res.stdout)
        self.assertIn("cp_template=sdk:projects/app/cp", res.stdout)

    def test_doctor_profile_json_and_ambiguous_profile_rejection(self):
        import json as _json

        res_json = subprocess.run(
            [sys.executable, str(BK_CLI), "doctor", "--profile", "bk7259_minimal", "--json"],
            cwd=REPO_ROOT,
            capture_output=True,
            text=True,
            check=True,
        )
        payload = _json.loads(res_json.stdout)
        self.assertEqual(payload["status"], "OK")
        self.assertEqual(payload["name"], "bk7259_minimal")

        res_ambig = subprocess.run(
            [sys.executable, str(BK_CLI), "fetch", "--profile", "minimal", "--dry-run"],
            cwd=REPO_ROOT,
            capture_output=True,
            text=True,
            check=False,
        )
        self.assertNotEqual(res_ambig.returncode, 0)
        self.assertIn("Ambiguous profile 'minimal'", res_ambig.stderr)

    def test_doctor_minimal_rejects_solution_dir_argument(self):
        with tempfile.TemporaryDirectory() as tmp:
            res = subprocess.run(
                [
                    sys.executable,
                    str(BK_CLI),
                    "doctor",
                    "--profile",
                    "bk7259_minimal",
                    "--solution-dir",
                    tmp,
                ],
                cwd=REPO_ROOT,
                capture_output=True,
                text=True,
            )
            self.assertNotEqual(res.returncode, 0)
            self.assertIn("minimal profile forbids --solution-dir", res.stderr)

    def test_doctor_detects_mismatched_sdk_checkout_sha(self):
        with tempfile.TemporaryDirectory() as tmp:
            sdk_dir = Path(tmp) / "sdk"
            sdk_dir.mkdir()
            _init_git_repo_with_head(sdk_dir)
            res = subprocess.run(
                [
                    sys.executable,
                    str(BK_CLI),
                    "doctor",
                    "--profile",
                    "bk7259_minimal",
                    "--sdk-dir",
                    str(sdk_dir),
                ],
                cwd=REPO_ROOT,
                capture_output=True,
                text=True,
            )
            self.assertNotEqual(res.returncode, 0)
            self.assertIn("SDK checkout HEAD mismatch", res.stderr)

    def test_fetch_dry_run_minimal_does_not_fetch_solution(self):
        res = subprocess.run(
            [
                sys.executable,
                str(BK_CLI),
                "fetch",
                "--profile",
                "bk7259_minimal",
                "--dry-run",
            ],
            cwd=REPO_ROOT,
            capture_output=True,
            text=True,
            check=True,
        )
        self.assertIn("584b947920c414230f9909375f008e7d6a2c6c6b", res.stdout)
        self.assertNotIn("bk_solution_ai", res.stdout)

    def test_fetch_dry_run_robot_fetches_both_sdk_and_solution(self):
        res = subprocess.run(
            [
                sys.executable,
                str(BK_CLI),
                "fetch",
                "--profile",
                "bk7259_robot",
                "--dry-run",
            ],
            cwd=REPO_ROOT,
            capture_output=True,
            text=True,
            check=True,
        )
        self.assertIn("584b947920c414230f9909375f008e7d6a2c6c6b", res.stdout)
        self.assertIn("a1e865e156e8dc31dfb360219c33a6a6d908ea98", res.stdout)

    def test_fetch_dry_run_bk7258_uses_v311_subdir(self):
        res = subprocess.run(
            [
                sys.executable,
                str(BK_CLI),
                "fetch",
                "--profile",
                "bk7258_ai_kit",
                "--dry-run",
            ],
            cwd=REPO_ROOT,
            capture_output=True,
            text=True,
            check=True,
        )
        self.assertIn(str(Path("external") / "v311" / "bk_avdk_smp"), res.stdout)
        self.assertNotIn(str(Path("external") / "bk_avdk_smp"), res.stdout)

    def test_execute_fetch_plan_shallow_clone_local_reuse_and_workspace_compat(self):
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            upstream = root / "upstream"
            upstream.mkdir()
            _init_git_repo_with_head(upstream)
            (upstream / "second.txt").write_text("v2\n", encoding="utf-8")
            subprocess.run(["git", "add", "second.txt"], cwd=upstream, check=True)
            subprocess.run(["git", "commit", "-q", "-m", "second"], cwd=upstream, check=True)
            subprocess.run(
                ["git", "tag", "-a", "release/v4.0.1.11", "-m", "annotated release"],
                cwd=upstream,
                check=True,
            )
            peeled = subprocess.check_output(
                ["git", "rev-parse", "release/v4.0.1.11^{commit}"],
                cwd=upstream,
                text=True,
            ).strip()
            tag_sha = subprocess.check_output(
                ["git", "rev-parse", "release/v4.0.1.11"],
                cwd=upstream,
                text=True,
            ).strip()

            dest_shallow = root / "sdk_shallow"
            plan = [
                {
                    "role": "sdk",
                    "repository": f"file://{upstream}",
                    "ref": "release/v4.0.1.11",
                    "tag_object_sha": tag_sha,
                    "peeled_commit_sha": peeled,
                    "dest": str(dest_shallow),
                }
            ]

            pbuf = io.StringIO()
            msgs = execute_fetch_plan(plan, dry_run=False, progress=True, progress_stream=pbuf)
            self.assertEqual(len(msgs), 1)
            self.assertIn("浅克隆", pbuf.getvalue())
            self.assertIn("已就绪", pbuf.getvalue())
            count_shallow = int(
                subprocess.check_output(
                    ["git", "rev-list", "--count", "HEAD"],
                    cwd=dest_shallow,
                    text=True,
                ).strip()
            )
            self.assertEqual(count_shallow, 1)

            # Verify downstream workspace clone (--no-hardlinks) and worktree add work on shallow clone
            ws = root / "ws"
            subprocess.run(
                ["git", "clone", "--no-hardlinks", str(dest_shallow), str(ws)],
                check=True,
                stdout=subprocess.DEVNULL,
                stderr=subprocess.DEVNULL,
            )
            wt = root / "wt"
            subprocess.run(
                ["git", "-C", str(dest_shallow), "worktree", "add", "--detach", str(wt), "HEAD"],
                check=True,
                stdout=subprocess.DEVNULL,
                stderr=subprocess.DEVNULL,
            )
            subprocess.run(
                ["git", "-C", str(dest_shallow), "worktree", "remove", "--force", str(wt)],
                check=True,
                stdout=subprocess.DEVNULL,
                stderr=subprocess.DEVNULL,
            )

            # Second fetch reuses local commit without network
            pbuf2 = io.StringIO()
            execute_fetch_plan(plan, dry_run=False, progress=True, progress_stream=pbuf2)
            self.assertIn("已命中本地锁定版本", pbuf2.getvalue())

            # Full history opt-in retains all commits
            dest_full = root / "sdk_full"
            plan_full = [dict(plan[0], dest=str(dest_full))]
            execute_fetch_plan(plan_full, dry_run=False, full_history=True, progress=False)
            count_full = int(
                subprocess.check_output(
                    ["git", "rev-list", "--count", "HEAD"],
                    cwd=dest_full,
                    text=True,
                ).strip()
            )
            self.assertEqual(count_full, 2)

            # Non-git existing directory fails cleanly
            bad_dir = root / "not_a_git_dir"
            bad_dir.mkdir()
            plan_bad = [dict(plan[0], dest=str(bad_dir))]
            with self.assertRaises(RuntimeError):
                execute_fetch_plan(plan_bad, dry_run=False, progress=False)

    def test_env_doctor_detects_linux_docker_group_and_image_readiness(self):
        with tempfile.TemporaryDirectory() as tmp:
            fake_root = Path(tmp)
            # 1) Linux user missing docker group -> FAIL with exact fix
            rep_grp = run_env_doctor(
                repo_root=fake_root,
                which_fn=lambda name: "/usr/bin/docker" if name == "docker" else None,
                run_cmd=lambda cmd: (0, "lsd sudo") if cmd == ["id", "-nG"] else (0, ""),
                os_name="Linux",
                euid=1000,
                is_wsl=False,
                free_bytes=20 * (1024 ** 3),
            )
            self.assertEqual(rep_grp["status"], "FAIL")
            grp_item = next(c for c in rep_grp["checks"] if c["id"] == "docker_group")
            self.assertEqual(grp_item["status"], "fail")
            self.assertIn("sudo usermod -aG docker", grp_item["fix"])
            rendered = format_env_doctor_report(rep_grp)
            self.assertIn("BK DOCTOR: FAIL", rendered)
            self.assertIn("[✗] Linux docker 用户组权限", rendered)

            # 2) Healthy Linux docker + armino-idk:1.5 -> OK (optional warns allowed)
            def fake_ok_cmd(cmd):
                if cmd == ["id", "-nG"]:
                    return 0, "lsd docker"
                if cmd == ["docker", "info"]:
                    return 0, "Server Version: 27.0"
                if cmd[:2] == ["docker", "images"]:
                    return 0, "bekencorp/armino-idk 1.5\n"
                return 0, ""

            rep_ok = run_env_doctor(
                repo_root=fake_root,
                which_fn=lambda name: f"/usr/bin/{name}" if name in ("docker", "bk_loader") else None,
                run_cmd=fake_ok_cmd,
                os_name="Linux",
                euid=1000,
                is_wsl=False,
                free_bytes=50 * (1024 ** 3),
            )
            self.assertEqual(rep_ok["status"], "OK")
            self.assertEqual(rep_ok["exit_code"], 0)

            # 3) Missing armino-idk image -> FAIL with pull & CDN load hint
            def fake_no_img_cmd(cmd):
                if cmd == ["docker", "info"]:
                    return 0, "ok"
                if cmd[:2] == ["docker", "images"]:
                    return 0, "ubuntu latest\n"
                return 0, ""

            rep_img = run_env_doctor(
                repo_root=fake_root,
                which_fn=lambda name: "/usr/local/bin/docker" if name == "docker" else None,
                run_cmd=fake_no_img_cmd,
                os_name="Darwin",
                euid=501,
                is_wsl=False,
                free_bytes=20 * (1024 ** 3),
            )
            self.assertEqual(rep_img["status"], "FAIL")
            img_item = next(c for c in rep_img["checks"] if c["id"] == "docker_image")
            self.assertEqual(img_item["status"], "fail")
            self.assertIn("docker load", img_item["fix"])

            # 4) Missing PyYAML -> reported cleanly as FAIL (never crashes at import)
            rep_no_yaml = run_env_doctor(
                repo_root=fake_root,
                which_fn=lambda name: f"/usr/bin/{name}" if name in ("docker", "bk_loader") else None,
                run_cmd=fake_ok_cmd,
                os_name="Linux",
                euid=1000,
                is_wsl=False,
                free_bytes=50 * (1024 ** 3),
                has_yaml=False,
            )
            self.assertEqual(rep_no_yaml["status"], "FAIL")
            py_item = next(c for c in rep_no_yaml["checks"] if c["id"] == "python")
            self.assertEqual(py_item["status"], "fail")
            self.assertIn("pip install pyyaml", py_item["fix"])

    def test_env_doctor_container_mode_skips_host_checks(self):
        with tempfile.TemporaryDirectory() as tmp:
            fake_root = Path(tmp)
            rep = run_env_doctor(
                repo_root=fake_root,
                which_fn=lambda name: None,
                run_cmd=lambda cmd: (1, ""),
                os_name="Linux",
                euid=1000,
                is_wsl=False,
                container_mode=True,
            )
            self.assertEqual(rep["status"], "OK")
            self.assertEqual(rep["exit_code"], 0)
            ids = {c["id"] for c in rep["checks"]}
            self.assertIn("host_checks", ids)
            self.assertIn("sdk_bk7239n_wf29", ids)
            self.assertNotIn("docker_cli", ids)
            self.assertNotIn("docker_image", ids)
            self.assertNotIn("disk_space", ids)
            self.assertNotIn("bk_loader", ids)


if __name__ == "__main__":
    unittest.main()
