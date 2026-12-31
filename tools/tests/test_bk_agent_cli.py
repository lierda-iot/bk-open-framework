# SPDX-License-Identifier: Apache-2.0
import io
import json
from pathlib import Path
import stat
import subprocess
import sys
import tempfile
import unittest

import yaml

REPO_ROOT = Path(__file__).resolve().parents[2]
if str(REPO_ROOT) not in sys.path:
    sys.path.insert(0, str(REPO_ROOT))

from tools.bk_build import (
    BuildProgressTracker,
    analyze_build_log,
    diagnose_build_failure,
    format_build_summary,
    inspect_build_log,
    resolve_expected_artifact,
    resolve_wsl_windows_path,
    run_low_noise_build,
    strip_ansi,
)
from tools.bk_init import create_example_scaffold, validate_example_name

BK_CLI = REPO_ROOT / "tools" / "bk"


def _write_executable(path: Path, content: str) -> None:
    path.write_text(content, encoding="utf-8")
    path.chmod(path.stat().st_mode | stat.S_IXUSR)


class TestBkLowNoiseBuildAndInit(unittest.TestCase):
    def test_strip_ansi_and_analyze_compile_root_cause(self):
        noisy = (
            "\x1b[32m[12/100] Building C object foo.c.obj\x1b[0m\r\n"
            "components/bk_demo/src/demo.c:10:5: warning: unused variable 'x'\n"
            "components/bk_demo/src/demo.c:24:12: error: 'BK_BAD_SYMBOL' undeclared\n"
            "   24 |     return BK_BAD_SYMBOL;\n"
            "ninja: build stopped: subcommand failed.\n"
            "ERROR: build failed\n"
        )
        clean = strip_ansi(noisy)
        self.assertNotIn("\x1b[", clean)
        self.assertNotIn("\r", clean)

        diag = analyze_build_log(clean, exit_code=1)
        self.assertEqual(diag["warning_count"], 1)
        # Earliest root cause must be compile_error (line 3), not trailing script_error (line 6)
        self.assertEqual(diag["category"], "compile_error")
        self.assertEqual(diag["first_error_line"], 3)
        self.assertIn("BK_BAD_SYMBOL", diag["first_error_text"])
        self.assertTrue(any("BK_BAD_SYMBOL" in line for line in diag["excerpt"]))

    def test_analyze_linker_and_docker_errors(self):
        linker_log = "arm-none-eabi-ld: main.c: undefined reference to `bk_missing_fn'\ncollect2: error: ld returned 1 exit status\n"
        self.assertEqual(analyze_build_log(linker_log, 1)["category"], "linker_error")

        docker_log = "Docker not started, please read the user manual to start Docker.\n"
        self.assertEqual(analyze_build_log(docker_log, 1)["category"], "docker_error")

        ok_log = "foo.c:1:1: warning: test\nDone.\n"
        ok_diag = analyze_build_log(ok_log, 0)
        self.assertEqual(ok_diag["warning_count"], 1)
        self.assertIsNone(ok_diag["category"])
        self.assertEqual(ok_diag["excerpt"], [])

    def test_resolve_expected_artifact_paths(self):
        root = Path("/tmp/fake_repo")
        self.assertEqual(
            resolve_expected_artifact(root, board="bk7259_robot", example="audio_player"),
            root / ".build/sdk/bk_avdk_smp/build/bk7259/app/package/all-app.bin",
        )
        self.assertEqual(
            resolve_expected_artifact(root, board="bk7258_ai_kit", example="usb_4g_ecm"),
            root / ".build/sdk/bk_avdk_smp/build/bk7258/app/package/all-app.bin",
        )
        self.assertEqual(
            resolve_expected_artifact(root, profile="minimal"),
            root / "external/bk_avdk_smp/build/bk7259/app/package/all-app.bin",
        )
        self.assertEqual(
            resolve_expected_artifact(root, profile="robot"),
            root / "external/bk_avdk_smp/build/bk7259/beken_robot/package/all-app.bin",
        )

    def test_low_noise_build_auto_incremental_switching_and_inspect(self):
        with tempfile.TemporaryDirectory() as tmp:
            fake_repo = Path(tmp) / "repo"
            fake_repo.mkdir()
            ws_git = fake_repo / ".build" / "sdk" / "bk_avdk_smp" / ".git"
            ws_git.mkdir(parents=True)
            artifact = fake_repo / ".build/sdk/bk_avdk_smp/build/bk7259/app/package/all-app.bin"
            args_log = fake_repo / "dbuild_calls.log"
            mock_dbuild = fake_repo / "dbuild.sh"
            _write_executable(
                mock_dbuild,
                f"""#!/usr/bin/env bash
set -euo pipefail
printf '%s\\n' "$*" >> "{args_log}"
if [[ "$*" == *"fail_example"* ]]; then
  printf '\\033[31mapp/ap_main.c:42:9: error: expected semicolon\\033[0m\\n'
  printf 'trailing line after error\\n'
  exit 1
fi
mkdir -p "{artifact.parent}"
printf 'FAKE_BIN_PAYLOAD' > "{artifact}"
printf '\\033[33mfoo.c:1:1: warning: demo warning\\033[0m\\n'
printf 'BUILD_SUCCESS_MARKER\\n'
""",
            )

            # 1) First run -> auto clean (unrecorded target)
            meta1 = run_low_noise_build(
                repo_root=fake_repo,
                board="bk7259_robot",
                example="audio_player",
                dbuild_script=mock_dbuild,
            )
            self.assertEqual(meta1["status"], "OK")
            self.assertEqual(meta1["build_mode"], "clean")
            self.assertEqual(meta1["warning_count"], 1)
            self.assertIsNotNone(meta1["artifact"])
            self.assertEqual(meta1["artifact"]["size_bytes"], len(b"FAKE_BIN_PAYLOAD"))

            # 2) Same board/example -> auto incremental (--no-clean-build)
            meta2 = run_low_noise_build(
                repo_root=fake_repo,
                board="bk7259_robot",
                example="audio_player",
                dbuild_script=mock_dbuild,
            )
            self.assertEqual(meta2["status"], "OK")
            self.assertEqual(meta2["build_mode"], "incremental")

            # 2b) Editing example defconfig.fragment -> auto clean (prevents stale sdkconfig.h)
            frag = fake_repo / "examples" / "audio_player" / "app" / "defconfig.fragment"
            frag.parent.mkdir(parents=True, exist_ok=True)
            frag.write_text("CONFIG_DEMO_OPT=y\n", encoding="utf-8")
            meta2b = run_low_noise_build(
                repo_root=fake_repo,
                board="bk7259_robot",
                example="audio_player",
                dbuild_script=mock_dbuild,
            )
            self.assertEqual(meta2b["status"], "OK")
            self.assertEqual(meta2b["build_mode"], "clean")

            # 3) Switching example -> auto clean again
            meta3 = run_low_noise_build(
                repo_root=fake_repo,
                board="bk7259_robot",
                example="wifi_scan",
                dbuild_script=mock_dbuild,
            )
            self.assertEqual(meta3["status"], "OK")
            self.assertEqual(meta3["build_mode"], "clean")

            calls = args_log.read_text(encoding="utf-8").splitlines()
            self.assertEqual(len(calls), 4)
            self.assertIn("--no-probe", calls[0])
            self.assertNotIn("--no-clean-build", calls[0])
            self.assertIn("--no-clean-build", calls[1])
            self.assertNotIn("--no-clean-build", calls[2])
            self.assertNotIn("--no-clean-build", calls[3])

            from tools.bk_build import resolve_expected_artifact

            self.assertTrue(
                str(resolve_expected_artifact(fake_repo, profile="bk7259_robot")).endswith(
                    "external/bk_avdk_smp/build/bk7259/beken_robot/package/all-app.bin"
                )
            )
            self.assertTrue(
                str(resolve_expected_artifact(fake_repo, profile="bk7259_usb_4g_ecm")).endswith(
                    ".build/sdk/bk_avdk_smp/build/bk7259/app/package/all-app.bin"
                )
            )
            self.assertTrue(
                str(resolve_expected_artifact(fake_repo, profile="bk7258_ai_kit")).endswith(
                    ".build/sdk/bk_avdk_smp/build/bk7258/app/package/all-app.bin"
                )
            )

            # 4) Failure run + progressive build-inspect
            meta4 = run_low_noise_build(
                repo_root=fake_repo,
                board="bk7259_robot",
                example="fail_example",
                dbuild_script=mock_dbuild,
            )
            self.assertEqual(meta4["status"], "FAIL")
            self.assertEqual(meta4["category"], "compile_error")

            summary = inspect_build_log(fake_repo, run="latest")
            self.assertEqual(summary["mode"], "summary")
            self.assertEqual(summary["meta"]["run_id"], meta4["run_id"])

            grepped = inspect_build_log(fake_repo, run="latest", grep="expected semicolon", context=1)
            self.assertEqual(grepped["total_matches"], 1)
            self.assertEqual(len(grepped["hunks"]), 1)

            full = inspect_build_log(fake_repo, run="latest", full=True)
            self.assertIn("expected semicolon", full["content"])
            self.assertNotIn("\x1b[", full["content"])

            # 5) Conflicting --clean + --incremental raises ValueError
            with self.assertRaises(ValueError):
                run_low_noise_build(
                    repo_root=fake_repo,
                    board="bk7259_robot",
                    example="wifi_scan",
                    clean=True,
                    incremental=True,
                    dbuild_script=mock_dbuild,
                )

    def test_init_example_validation_dry_run_and_write(self):
        for bad in ("A", "BadName", "1demo", "a-b", "x"):
            with self.assertRaises(ValueError):
                validate_example_name(bad)

        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            dry = create_example_scaffold(root, "sensor_hub", with_target_app=True, dry_run=True)
            self.assertEqual(len(dry["files"]), 5)
            self.assertFalse((root / "examples" / "sensor_hub").exists())

            res = subprocess.run(
                [
                    sys.executable,
                    str(BK_CLI),
                    "init-example",
                    "sensor_hub",
                    "--with-target-app",
                    "--out-root",
                    str(root),
                    "--json",
                ],
                cwd=REPO_ROOT,
                capture_output=True,
                text=True,
                check=True,
            )
            payload = json.loads(res.stdout)
            self.assertEqual(payload["name"], "sensor_hub")
            ex_dir = root / "examples" / "sensor_hub"
            self.assertTrue((ex_dir / "main.c").is_file())
            self.assertTrue((ex_dir / "README.md").is_file())
            self.assertTrue((ex_dir / "app" / "CMakeLists.txt").is_file())
            self.assertTrue((ex_dir / "app" / "defconfig.fragment").is_file())
            ap_main = (ex_dir / "app" / "ap_main.c").read_text(encoding="utf-8")
            self.assertIn("bk_init();", ap_main)
            self.assertIn("int main(void)", ap_main)

            # Second creation refuses to overwrite
            dup = subprocess.run(
                [
                    sys.executable,
                    str(BK_CLI),
                    "init-example",
                    "sensor_hub",
                    "--out-root",
                    str(root),
                ],
                cwd=REPO_ROOT,
                capture_output=True,
                text=True,
                check=False,
            )
            self.assertNotEqual(dup.returncode, 0)
            self.assertIn("already exists", dup.stderr)

    def test_bk_test_cli_rejects_conflicting_flags(self):
        res = subprocess.run(
            [sys.executable, str(BK_CLI), "test", "--host-only", "--tools-only"],
            cwd=REPO_ROOT,
            capture_output=True,
            text=True,
            check=False,
        )
        self.assertNotEqual(res.returncode, 0)
        self.assertIn("Cannot specify both", res.stderr)

    def test_bk_build_cli_rejects_conflicting_progress_quiet(self):
        res = subprocess.run(
            [sys.executable, str(BK_CLI), "build", "--progress", "--quiet"],
            cwd=REPO_ROOT,
            capture_output=True,
            text=True,
            check=False,
        )
        self.assertNotEqual(res.returncode, 0)
        self.assertIn("Cannot specify both --progress and --quiet", res.stderr)

    def test_build_progress_tracker_ap_cp_package_stages(self):
        fake_time = [100.0]

        def clock() -> float:
            fake_time[0] += 0.5
            return fake_time[0]

        # 1) TTY mode
        tty_buf = io.StringIO()
        tracker = BuildProgressTracker(
            stream=tty_buf,
            is_tty=True,
            clock=clock,
            header="BK BUILD: board=bk7259_robot example=audio_player (incremental)",
        )
        sample_lines = [
            "[UPDATE ONLY] Reusing existing workspace",
            "build bk7259_ap",
            "[0/1] Re-running CMake...",
            "[1/54] Building C object a.c.obj",
            "[54/54] Linking C executable app.elf",
            "build bk7259",
            "-- Building Beken ARMINO components for target bk7259",
            "[1/614] Building C object b.c.obj",
            "[614/614] Generating binary image",
            "[bk_build_package.py|INFO] Enter Armino Package",
        ]
        for ln in sample_lines:
            tracker.feed_line(ln)
        tracker.finish(ok=True)

        stages = [name for name, _ in tracker.stages_history]
        self.assertEqual(
            stages,
            ["env_check", "prepare", "ap_config", "ap_compile", "cp_config", "cp_compile", "package"],
        )
        tty_out = tty_buf.getvalue()
        self.assertIn("编译 AP 核 [54/54]", tty_out)
        self.assertIn("编译 CP 核 [614/614]", tty_out)
        self.assertIn("✓ 打包合并固件 (all-app.bin)", tty_out)

        # 2) Non-TTY mode (explicit --progress) emits clean lines without ANSI clears
        plain_buf = io.StringIO()
        plain = BuildProgressTracker(stream=plain_buf, is_tty=False, clock=clock)
        plain.feed_line("build bk7258_ap")
        plain.feed_line("[1/10] Building")
        plain.finish(ok=False)
        plain_out = plain_buf.getvalue()
        self.assertNotIn("\x1b[", plain_out)
        self.assertIn("✗ 编译 AP 核 [1/10]", plain_out)

        # 3) Early Docker error stays in env_check stage instead of blaming SDK workspace prep
        docker_buf = io.StringIO()
        docker_tr = BuildProgressTracker(stream=docker_buf, is_tty=False, clock=clock)
        docker_tr.feed_line("The current user does not belong to the docker group.")
        docker_tr.finish(ok=False)
        self.assertIn("✗ 检查 Docker 与构建环境", docker_buf.getvalue())

        # 4) Parallel AP+CP configure and interleaved Ninja compilation stay monotonic
        par_buf = io.StringIO()
        par = BuildProgressTracker(stream=par_buf, is_tty=False, clock=clock)
        for ln in (
            "Prepared patched SDK workspace: .build/sdk/bk_avdk_smp",
            "build bk7259_ap",
            "build bk7259",
            "-- Building Beken ARMINO components for target bk7259_ap",
            "-- Building Beken ARMINO components for target bk7259",
            "[100/726] Building AP",
            "[120/648] Building CP",
            "[726/726] Linking AP",
            "[648/648] Linking CP",
            "[bk_build_package.py|INFO] Enter Armino Package",
        ):
            par.feed_line(ln)
        par.finish(ok=True)
        par_stages = [name for name, _ in par.stages_history]
        self.assertEqual(
            par_stages,
            ["env_check", "prepare", "ap_config", "ap_cp_config", "ap_cp_compile", "package"],
        )
        self.assertIn("并行编译 AP/CP 核 [1374/1374]", par_buf.getvalue())

    def test_analyze_build_log_does_not_misclassify_gcc_sdkconfig_flag_as_kconfig_error(self):
        log = (
            "FAILED: foo.c.obj\n"
            "arm-none-eabi-gcc -Wall -Werror -includesdkconfig.h -Wno-error -c foo.c\n"
            "foo.c:12:5: error: 'GPIO_MODE_DEF_INPUT' undeclared\n"
        )
        diag = analyze_build_log(log, exit_code=2)
        self.assertEqual(diag["category"], "compile_error")
        self.assertEqual(diag["first_error_line"], 3)

    def test_run_low_noise_build_validates_board_and_example_upfront(self):
        with self.assertRaises(ValueError) as ctx_b:
            run_low_noise_build(repo_root=REPO_ROOT, board="nonexistent_board", example="audio_player")
        self.assertIn("Unknown --board", str(ctx_b.exception))
        self.assertIn("bk7259_robot", str(ctx_b.exception))

        with self.assertRaises(ValueError) as ctx_e:
            run_low_noise_build(repo_root=REPO_ROOT, board="bk7259_robot", example="nonexistent_example")
        self.assertIn("Unknown --example", str(ctx_e.exception))
        self.assertIn("audio_player", str(ctx_e.exception))

    def test_run_low_noise_build_streaming_progress_preserves_logs(self):
        with tempfile.TemporaryDirectory() as tmp:
            fake_repo = Path(tmp) / "repo"
            fake_repo.mkdir()
            artifact = fake_repo / ".build/sdk/bk_avdk_smp/build/bk7259/app/package/all-app.bin"
            mock_dbuild = fake_repo / "dbuild.sh"
            _write_executable(
                mock_dbuild,
                f"""#!/usr/bin/env bash
set -euo pipefail
echo "build bk7259_ap"
echo "[1/2] Building ap.c"
echo "[2/2] Linking ap.elf"
echo "[bk_build_package.py|INFO] Enter Armino Package"
mkdir -p "{artifact.parent}"
printf 'BIN' > "{artifact}"
""",
            )
            pbuf = io.StringIO()
            meta = run_low_noise_build(
                repo_root=fake_repo,
                board="bk7259_robot",
                example="audio_player",
                dbuild_script=mock_dbuild,
                progress=True,
                progress_stream=pbuf,
                progress_tty=False,
            )
            self.assertEqual(meta["status"], "OK")
            self.assertIsNone(meta["guidance"])
            clean_log = Path(meta["clean_log"]).read_text(encoding="utf-8")
            self.assertIn("Enter Armino Package", clean_log)
            self.assertIn("编译 AP 核 [2/2]", pbuf.getvalue())
            self.assertIn("✓ 打包合并固件", pbuf.getvalue())

    def test_diagnose_build_failure_chinese_playbook_and_summary(self):
        cases = [
            (
                "Docker not started, please read the user manual to start Docker.\n",
                "docker_error",
                "Docker 服务未启动",
                "Docker Desktop",
            ),
            (
                "Docker image version is outdated. The minimum version is 1.5\n",
                "docker_error",
                "缺少或过期 Armino 编译镜像",
                "docker load",
            ),
            (
                "ERROR: SDK directory not found: external/bk_avdk_smp (run './tools/bk fetch --profile bk7259_minimal' first)\n",
                "script_error",
                "未找到外置 SDK 目录",
                "./tools/bk fetch --profile bk7259_minimal",
            ),
            (
                "ERROR: component 'bk_net_diag' has no src/ and missing prebuilt archive at external/bk_prebuilt\n",
                "script_error",
                "缺少预编译静态库组件",
                "./tools/bk fetch-prebuilt",
            ),
            (
                "app/ap_main.c:3:10: fatal error: qrcode.h: No such file or directory\n",
                "compile_error",
                "缺少 Espressif 第三方组件",
                "./tools/bk esp-fetch",
            ),
            (
                "arm-none-eabi-ld: region `FLASH' overflowed by 4096 bytes\n",
                "linker_error",
                "固件体积或内存超出分区上限",
                "分区表",
            ),
            (
                "Kconfig:12: error parsing Kconfig\n",
                "kconfig_error",
                "Kconfig / defconfig 配置解析失败",
                "--clean",
            ),
        ]
        for log_text, expected_cat, expected_title, expected_fix in cases:
            diag = analyze_build_log(log_text, exit_code=1)
            self.assertEqual(diag["category"], expected_cat, msg=log_text)
            guidance = diag["guidance"]
            self.assertIsNotNone(guidance, msg=log_text)
            self.assertEqual(guidance["title"], expected_title)
            self.assertTrue(
                any(expected_fix in f for f in guidance["fixes"]),
                msg=f"{expected_fix} not in {guidance['fixes']}",
            )

        self.assertIsNone(diagnose_build_failure("ok\n", None))

        fake_meta = {
            "run_id": "20261222T000000Z-1",
            "status": "FAIL",
            "exit_code": 1,
            "build_mode": "incremental",
            "mode_reason": "test",
            "elapsed_s": 1.2,
            "warning_count": 0,
            "clean_log": "/tmp/clean.log",
            "category": "docker_error",
            "first_error_line": 1,
            "excerpt": ["1: Docker not started"],
            "guidance": diagnose_build_failure("Docker not started", "docker_error"),
        }
        rendered = format_build_summary(fake_meta)
        self.assertIn("--- 诊断与修复建议 ---", rendered)
        self.assertIn("Docker 服务未启动", rendered)

    def test_wsl_windows_artifact_path_resolution_and_summary(self):
        sample = Path("/home/user/bk-open-framework/.build/sdk/bk_avdk_smp/build/bk7259/app/package/all-app.bin")
        self.assertIsNone(resolve_wsl_windows_path(sample, is_wsl=False))
        unc = resolve_wsl_windows_path(sample, is_wsl=True, distro_name="Ubuntu", wslpath_bin="")
        self.assertEqual(
            unc,
            r"\\wsl.localhost\Ubuntu\home\user\bk-open-framework\.build\sdk\bk_avdk_smp\build\bk7259\app\package\all-app.bin",
        )
        ok_meta = {
            "run_id": "20261222T000001Z-1",
            "status": "OK",
            "exit_code": 0,
            "build_mode": "incremental",
            "mode_reason": "test",
            "elapsed_s": 10.0,
            "warning_count": 0,
            "clean_log": "/tmp/clean.log",
            "artifact": {
                "path": str(sample),
                "size_bytes": 102400,
                "sha256": "a" * 64,
                "windows_path": unc,
            },
        }
        summary = format_build_summary(ok_meta)
        self.assertIn(f"windows_artifact={unc}", summary)

    def test_repo_agent_skills_and_export_hygiene(self):
        self.assertTrue((REPO_ROOT / "AGENTS.md").is_file())
        self.assertTrue((REPO_ROOT / "CLAUDE.md").is_file())
        skills_root = REPO_ROOT / ".agents" / "skills"
        self.assertTrue((skills_root / "README.md").is_file())

        expected_skills = {
            "bk-low-noise-build",
            "bk-board-example-dev",
            "bk-device-verify",
        }
        discovered = {p.name for p in skills_root.iterdir() if p.is_dir()}
        self.assertEqual(discovered, expected_skills)

        forbidden_literals = [
            "/Users/",
            "584b947920c414230f9909375f008e7d6a2c6c6b",
            "a1e865e156e8dc31dfb360219c33a6a6d908ea98",
        ]
        for skill_name in sorted(expected_skills):
            skill_md = skills_root / skill_name / "SKILL.md"
            text = skill_md.read_text(encoding="utf-8")
            self.assertTrue(text.startswith("---\n"), f"{skill_md} missing YAML frontmatter")
            fm_end = text.index("\n---\n", 4)
            frontmatter = yaml.safe_load(text[4:fm_end])
            self.assertEqual(frontmatter.get("name"), skill_name)
            self.assertTrue(isinstance(frontmatter.get("description"), str) and frontmatter["description"].strip())
            for bad in forbidden_literals:
                self.assertNotIn(bad, text, f"Forbidden literal {bad!r} found in {skill_md}")
            # Enforce skill independence: no cross-skill name references
            for peer in expected_skills - {skill_name}:
                self.assertNotIn(peer, text, f"Skill {skill_name} must remain independent of {peer}")

        gitignore = (REPO_ROOT / ".gitignore").read_text(encoding="utf-8")
        self.assertIn(".bk-runs/", gitignore)


if __name__ == "__main__":
    unittest.main()
