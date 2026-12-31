# SPDX-License-Identifier: Apache-2.0
import json
from pathlib import Path
import struct
import subprocess
import sys
import tempfile
import unittest

REPO_ROOT = Path(__file__).resolve().parents[2]
if str(REPO_ROOT) not in sys.path:
    sys.path.insert(0, str(REPO_ROOT))

from tools.bk_preview import compose_grid_2x2, encode_rgb_png, parse_ppm

BK_CLI = REPO_ROOT / "tools" / "bk"


class TestBkPreview(unittest.TestCase):
    def test_ppm_parse_and_png_encoding_roundtrip_header(self):
        rgb = bytes([0x0B, 0x13, 0x2B, 0x5B, 0xC0, 0xBE, 0x6F, 0xFF, 0xE9, 0xE0, 0xFB, 0xFC])
        ppm = b"P6\n# comment\n2 2\n255\n" + rgb
        w, h, parsed = parse_ppm(ppm)
        self.assertEqual((w, h), (2, 2))
        self.assertEqual(parsed, rgb)

        png = encode_rgb_png(w, h, parsed)
        self.assertTrue(png.startswith(b"\x89PNG\r\n\x1a\n"))
        ihdr_w, ihdr_h = struct.unpack(">II", png[16:24])
        self.assertEqual((ihdr_w, ihdr_h), (2, 2))

        gw, gh, grid_rgb = compose_grid_2x2([(2, 2, rgb)] * 4, gap=2)
        self.assertEqual((gw, gh), (10, 10))
        self.assertEqual(len(grid_rgb), 10 * 10 * 3)

    def test_bk_preview_cli_renders_sheet_and_single_png(self):
        with tempfile.TemporaryDirectory() as tmp:
            build_dir = Path(tmp) / "host_build"
            out_sheet = Path(tmp) / "sheet.png"
            res = subprocess.run(
                [
                    sys.executable,
                    str(BK_CLI),
                    "preview",
                    "--emotion",
                    "sheet",
                    "--rebuild",
                    "--build-dir",
                    str(build_dir),
                    "--out",
                    str(out_sheet),
                    "--json",
                ],
                cwd=REPO_ROOT,
                capture_output=True,
                text=True,
                check=False,
            )
            self.assertEqual(res.returncode, 0, res.stderr + res.stdout)
            payload = json.loads(res.stdout)
            self.assertEqual(payload["status"], "OK")
            self.assertEqual(payload["mode"], "sheet")
            self.assertEqual(len(payload["frames"]), 4)
            self.assertTrue(out_sheet.is_file())
            raw_png = out_sheet.read_bytes()
            self.assertTrue(raw_png.startswith(b"\x89PNG\r\n\x1a\n"))
            self.assertEqual(struct.unpack(">II", raw_png[16:24]), (payload["width"], payload["height"]))

            # Single blink frame at 3900ms (inside 3850..3999ms periodic blink window)
            out_blink = Path(tmp) / "blink.png"
            res2 = subprocess.run(
                [
                    sys.executable,
                    str(BK_CLI),
                    "preview",
                    "--emotion",
                    "happy",
                    "--tick-ms",
                    "3900",
                    "--build-dir",
                    str(build_dir),
                    "--out",
                    str(out_blink),
                    "--json",
                ],
                cwd=REPO_ROOT,
                capture_output=True,
                text=True,
                check=True,
            )
            p2 = json.loads(res2.stdout)
            self.assertEqual((p2["width"], p2["height"]), (320, 385))
            self.assertEqual(p2["frames"][0]["eye_l"], 0)
            self.assertEqual(p2["frames"][0]["eye_r"], 0)


if __name__ == "__main__":
    unittest.main()
