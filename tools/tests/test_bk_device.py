# SPDX-License-Identifier: Apache-2.0
import json
import os
from pathlib import Path
import pty
import select
import stat
import subprocess
import sys
import tempfile
import threading
import time
import unittest

REPO_ROOT = Path(__file__).resolve().parents[2]
if str(REPO_ROOT) not in sys.path:
    sys.path.insert(0, str(REPO_ROOT))

from tools.bk_device import (
    capture_serial_logs,
    decode_crash_addresses,
    flash_device,
    normalize_hex_addresses,
    resolve_flash_binary,
)

BK_CLI = REPO_ROOT / "tools" / "bk"


def _write_executable(path: Path, content: str) -> None:
    path.write_text(content, encoding="utf-8")
    path.chmod(path.stat().st_mode | stat.S_IXUSR)


class TestBkDeviceTooling(unittest.TestCase):
    def test_device_ports_cli_json_succeeds_without_hardware(self):
        res = subprocess.run(
            [sys.executable, str(BK_CLI), "device", "ports", "--json"],
            cwd=REPO_ROOT,
            capture_output=True,
            text=True,
            check=True,
        )
        data = json.loads(res.stdout)
        self.assertIn("ports", data)
        self.assertIsInstance(data["ports"], list)

    def test_resolve_flash_binary_from_latest_build_and_flash_mock_loader(self):
        with tempfile.TemporaryDirectory() as tmp:
            fake_repo = Path(tmp) / "repo"
            fake_repo.mkdir()
            fw = fake_repo / "out" / "all-app.bin"
            fw.parent.mkdir(parents=True)
            fw.write_bytes(b"BK7259_FAKE_FIRMWARE_IMAGE")

            # Seed .bk-runs/build/latest/meta.json
            run_dir = fake_repo / ".bk-runs" / "build" / "20260101T000000Z-1"
            run_dir.mkdir(parents=True)
            (run_dir / "meta.json").write_text(
                json.dumps({"artifact": {"path": str(fw)}}),
                encoding="utf-8",
            )
            (fake_repo / ".bk-runs" / "build" / "latest.txt").write_text(
                run_dir.name + "\n", encoding="utf-8"
            )

            self.assertEqual(resolve_flash_binary(fake_repo), fw.resolve())

            # Dry-run plan does not require executing loader
            plan = flash_device(
                repo_root=fake_repo,
                port="/dev/cu.usbserial-mock",
                dry_run=True,
            )
            self.assertEqual(plan["status"], "PLANNED")
            self.assertEqual(plan["binary"], str(fw.resolve()))
            self.assertIn("--reset_type", plan["command"])

            # Real execution via mock bk_loader
            invoked_args = fake_repo / "loader_args.txt"
            mock_loader = fake_repo / "bk_loader"
            _write_executable(
                mock_loader,
                f"""#!/usr/bin/env bash
set -euo pipefail
printf '%s\\n' "$*" > "{invoked_args}"
echo "Writing flash... 100%"
echo "Download success"
""",
            )
            res = flash_device(
                repo_root=fake_repo,
                port="/dev/cu.usbserial-mock",
                loader_bin=str(mock_loader),
            )
            self.assertEqual(res["status"], "OK")
            self.assertEqual(res["exit_code"], 0)
            self.assertIn("Download success", Path(res["log"]).read_text(encoding="utf-8"))
            self.assertIn(str(fw.resolve()), invoked_args.read_text(encoding="utf-8"))

            # Hung loader must time out cleanly instead of blocking forever
            hang_loader = fake_repo / "bk_loader_hang"
            _write_executable(
                hang_loader,
                "#!/usr/bin/env bash\necho 'Syncing...'\nsleep 5\n",
            )
            res_to = flash_device(
                repo_root=fake_repo,
                port="/dev/cu.usbserial-mock",
                loader_bin=str(hang_loader),
                timeout=0.2,
            )
            self.assertEqual(res_to["status"], "FAIL")
            self.assertEqual(res_to["exit_code"], 124)
            self.assertTrue(res_to["timed_out"])

    def test_serial_logs_pty_command_and_expect_match_for_both_backends(self):
        for backend in ("posix", "auto"):
            with self.subTest(backend=backend):
                master_fd, slave_fd = pty.openpty()
                slave_name = os.ttyname(slave_fd)
                received = []

                def fake_board() -> None:
                    try:
                        deadline = time.monotonic() + 3.0
                        buf = b""
                        while time.monotonic() < deadline:
                            r, _, _ = select.select([master_fd], [], [], 0.05)
                            if r:
                                chunk = os.read(master_fd, 1024)
                                if not chunk:
                                    break
                                buf += chunk
                                if b"ap_cmd prov_status" in buf:
                                    received.append(buf.decode("utf-8", errors="replace"))
                                    os.write(
                                        master_fd,
                                        b"\x1b[32mbooting bk7259...\x1b[0m\r\n"
                                        b"bk_net state=3\r\nPASS: example wifi_scan ok\r\n",
                                    )
                                    break
                    finally:
                        pass

                worker = threading.Thread(target=fake_board, daemon=True)
                worker.start()
                try:
                    with tempfile.TemporaryDirectory() as tmp:
                        fake_repo = Path(tmp)
                        extra_save = fake_repo / "saved_uart.log"
                        res = capture_serial_logs(
                            repo_root=fake_repo,
                            port=slave_name,
                            baud=115200,
                            duration=3.0,
                            expect=r"PASS: example wifi_scan",
                            commands=["ap_cmd prov_status"],
                            cmd_delay=0.05,
                            save_path=str(extra_save),
                            backend=backend,
                        )
                        worker.join(timeout=2.0)
                        self.assertEqual(res["status"], "OK", res)
                        self.assertEqual(res["exit_code"], 0)
                        self.assertTrue(res["matched"])
                        self.assertIn("PASS: example wifi_scan", res["match_line"])
                        self.assertEqual(res["sent_commands"], ["ap_cmd prov_status"])
                        self.assertTrue(extra_save.is_file())
                        log_text = extra_save.read_text(encoding="utf-8")
                        self.assertNotIn("\x1b[", log_text)
                        self.assertIn("booting bk7259...", log_text)
                        self.assertTrue(received)
                finally:
                    os.close(slave_fd)
                    os.close(master_fd)

    def test_serial_logs_pty_expect_timeout_returns_fail(self):
        master_fd, slave_fd = pty.openpty()
        slave_name = os.ttyname(slave_fd)
        try:
            os.write(master_fd, b"still initializing...\r\n")
            with tempfile.TemporaryDirectory() as tmp:
                res = capture_serial_logs(
                    repo_root=Path(tmp),
                    port=slave_name,
                    duration=0.25,
                    expect=r"PASS: never_arrives",
                    backend="posix",
                )
                self.assertEqual(res["status"], "FAIL")
                self.assertEqual(res["exit_code"], 1)
                self.assertFalse(res["matched"])
                self.assertIn("still initializing...", Path(res["log"]).read_text(encoding="utf-8"))
        finally:
            os.close(slave_fd)
            os.close(master_fd)

    def test_crash_decode_with_mock_addr2line_and_hex_validation(self):
        self.assertEqual(normalize_hex_addresses(["02001234", "0x02005678,"]), ["0x02001234", "0x02005678"])
        with self.assertRaises(ValueError):
            normalize_hex_addresses(["not_hex"])

        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            fake_elf = root / "app.elf"
            fake_elf.write_bytes(b"\x7fELF_FAKE")
            mock_a2l = root / "arm-none-eabi-addr2line"
            _write_executable(
                mock_a2l,
                """#!/usr/bin/env bash
printf 'bk_audio_session_start\\ncomponents/bk_audio_session/src/bk_audio_session.c:142\\n'
printf 'ap_main_task\\nexamples/audio_player/app/ap_main.c:88\\n'
""",
            )
            res = decode_crash_addresses(
                elf_path=fake_elf,
                addresses=["0x02001234", "02005678"],
                addr2line_bin=str(mock_a2l),
            )
            self.assertEqual(res["status"], "OK")
            self.assertEqual(res["runner"], "local")
            self.assertEqual(len(res["frames"]), 2)
            self.assertEqual(res["frames"][0]["function"], "bk_audio_session_start")
            self.assertIn("bk_audio_session.c:142", res["frames"][0]["location"])


if __name__ == "__main__":
    unittest.main()
