# SPDX-License-Identifier: Apache-2.0
"""Offline unit tests for tools/bk_esp_registry.py (idf_component.yml resolver & fetcher)."""

from __future__ import annotations

import io
from pathlib import Path
import shutil
import subprocess
import tempfile
import unittest
import zipfile

from tools.bk_esp_registry import (
    RegistryError,
    fetch_esp_components,
    parse_idf_component_yml,
    satisfies_spec,
)


def _make_zip_bytes(files: dict[str, str]) -> bytes:
    buf = io.BytesIO()
    with zipfile.ZipFile(buf, "w", compression=zipfile.ZIP_DEFLATED) as zf:
        for name, content in files.items():
            zf.writestr(name, content)
    return buf.getvalue()


class TestBkEspRegistry(unittest.TestCase):
    def test_satisfies_spec(self) -> None:
        self.assertTrue(satisfies_spec("2.0.3", "^2.0.0"))
        self.assertFalse(satisfies_spec("3.0.0", "^2.0.0"))
        self.assertTrue(satisfies_spec("0.2.5", "^0.2.0"))
        self.assertFalse(satisfies_spec("0.3.0", "^0.2.0"))
        self.assertTrue(satisfies_spec("1.2.9", "~1.2.0"))
        self.assertFalse(satisfies_spec("1.3.0", "~1.2.0"))
        self.assertTrue(satisfies_spec("2.1.0", ">=2.0.0,<3.0.0"))
        self.assertTrue(satisfies_spec("3.1.4", "3.*"))
        self.assertTrue(satisfies_spec("4.2.3", "==4.2.3"))
        self.assertFalse(satisfies_spec("4.2.2", "==4.2.3"))

    def test_fetch_transitive_skips_builtin_and_verifies_lock(self) -> None:
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            manifest = root / "idf_component.yml"
            manifest.write_text(
                "dependencies:\n"
                "  idf: '>=5.0'\n"
                "  espressif/sensor_a: '^1.0.0'\n",
                encoding="utf-8",
            )
            deps = parse_idf_component_yml(manifest)
            self.assertEqual(deps, {"espressif/sensor_a": "^1.0.0"})

            fake_api = {
                "https://mock/components/espressif/sensor_a": {
                    "versions": [
                        {
                            "version": "1.2.0",
                            "url": "https://mock/sensor_a.zip",
                            "dependencies": [
                                {"namespace": "espressif", "name": "cmake_utilities", "spec": "*"},
                                {"namespace": "espressif", "name": "i2c_bus", "spec": "^1.0.0"},
                                {"namespace": "espressif", "name": "base_lib", "spec": "^2.0.0"},
                            ],
                        }
                    ]
                },
                "https://mock/components/espressif/base_lib": {
                    "versions": [
                        {"version": "2.1.0", "url": "https://mock/base_lib.zip", "dependencies": []}
                    ]
                },
            }
            fake_zips = {
                "https://mock/sensor_a.zip": _make_zip_bytes({
                    "CMakeLists.txt": 'idf_component_register(SRCS "a.c" INCLUDE_DIRS "include")\n',
                    "idf_component.yml": "version: 1.2.0\n",
                }),
                "https://mock/base_lib.zip": _make_zip_bytes({
                    "CMakeLists.txt": 'idf_component_register(INCLUDE_DIRS "include")\n',
                    "idf_component.yml": "version: 2.1.0\n",
                }),
            }

            managed_dir = root / "managed_components"
            res = fetch_esp_components(
                manifest_path=manifest,
                managed_dir=managed_dir,
                api_base="https://mock",
                fetch_json_fn=lambda u: fake_api[u],
                download_bytes_fn=lambda u: fake_zips[u],
            )
            self.assertEqual(res["resolved_count"], 2)
            self.assertIn("espressif/cmake_utilities", res["skipped_builtin"])
            self.assertIn("espressif/i2c_bus", res["skipped_builtin"])
            self.assertTrue((managed_dir / "espressif__sensor_a" / "CMakeLists.txt").is_file())
            self.assertTrue((managed_dir / "espressif__base_lib" / "CMakeLists.txt").is_file())
            self.assertTrue((root / "dependencies.lock.yaml").is_file())

            # Offline verify-only must pass without network
            ver = fetch_esp_components(
                manifest_path=manifest,
                managed_dir=managed_dir,
                verify_only=True,
            )
            self.assertEqual(len(ver["verified"]), 2)

            # Tampering a managed component file must fail tree_sha256 verification
            (managed_dir / "espressif__sensor_a" / "CMakeLists.txt").write_text(
                "# tampered\n", encoding="utf-8"
            )
            with self.assertRaises(RegistryError):
                fetch_esp_components(
                    manifest_path=manifest,
                    managed_dir=managed_dir,
                    verify_only=True,
                )

    def test_zip_slip_rejected(self) -> None:
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            manifest = root / "idf_component.yml"
            manifest.write_text("dependencies:\n  espressif/evil: '1.0.0'\n", encoding="utf-8")
            bad_zip = _make_zip_bytes({"../escape.txt": "boom"})
            with self.assertRaises(RegistryError):
                fetch_esp_components(
                    manifest_path=manifest,
                    managed_dir=root / "managed_components",
                    api_base="https://mock",
                    fetch_json_fn=lambda _u: {
                        "versions": [{"version": "1.0.0", "url": "https://mock/evil.zip", "dependencies": []}]
                    },
                    download_bytes_fn=lambda _u: bad_zip,
                )

    def test_armino_early_expansion_with_injected_managed_components(self) -> None:
        """Verify real Armino Phase-1 component_get_requirements.cmake parses all injected components across SDKs (BK7259 v4.0.1 & BK7258 v3.1.1)."""
        repo_root = Path(__file__).resolve().parents[2]
        managed_src = repo_root / "components/bk_esp_compat/managed_components"
        if not managed_src.is_dir():
            self.skipTest("managed_components not present")

        sdk_candidates = [
            ("bk7259", repo_root / "external/bk_avdk_smp"),
            ("bk7258", repo_root / "external/v311/bk_avdk_smp"),
        ]
        tested_sdks = 0
        for soc, sdk_root in sdk_candidates:
            req_script = sdk_root / "tools/build_tools/cmake/scripts/component_get_requirements.cmake"
            if not req_script.is_file():
                continue
            tested_sdks += 1
            with tempfile.TemporaryDirectory() as tmp:
                tmp_path = Path(tmp)
                ap_comps = tmp_path / "ap_components"
                ap_comps.mkdir()
                shutil.copytree(
                    repo_root / "components/bk_esp_compat",
                    ap_comps / "bk_esp_compat",
                    ignore=shutil.ignore_patterns("managed_components"),
                )

                injected_names: list[str] = []
                preamble = 'include("${CMAKE_CURRENT_LIST_DIR}/../bk_esp_compat/cmake/bk_esp_idf_compat.cmake")\n'
                for mdir in sorted(managed_src.iterdir()):
                    if not mdir.is_dir() or not (mdir / "CMakeLists.txt").is_file():
                        continue
                    dst = ap_comps / mdir.name
                    shutil.copytree(mdir, dst)
                    cm = dst / "CMakeLists.txt"
                    cm.write_text(preamble + cm.read_text(encoding="utf-8"), encoding="utf-8")
                    injected_names.append(mdir.name)

                self.assertGreaterEqual(len(injected_names), 9)

                armino_tools = sdk_root / "tools"
                build_props = tmp_path / "build_props.cmake"
                comp_props = tmp_path / "comp_props.cmake"
                out_reqs = tmp_path / "comp_reqs.cmake"

                targets = [f"___armino_{name}" for name in injected_names]
                build_props.write_text(
                    f'set(ARMINO_SOC "{soc}")\n'
                    f'set(ARMINO_PATH "{sdk_root / "ap"}")\n'
                    f'set(ARMINO_TOOLS_PATH "{armino_tools}")\n'
                    f'set(__COMPONENT_REQUIRES_COMMON "")\n'
                    f'set(__COMPONENT_TARGETS "{";".join(targets)}")\n',
                    encoding="utf-8",
                )
                prop_lines: list[str] = []
                for name, tgt in zip(injected_names, targets):
                    prop_lines.append(f'set(__component_{tgt}_COMPONENT_DIR "{ap_comps / name}")')
                    prop_lines.append(f'set(__component_{tgt}_COMPONENT_NAME "{name}")')
                    prop_lines.append(f'set(__component_{tgt}_COMPONENT_ALIAS "armino::{name}")')
                comp_props.write_text("\n".join(prop_lines) + "\n", encoding="utf-8")

                res = subprocess.run(
                    [
                        "cmake",
                        "-DBEKEN_PLATFORM=1",
                        f"-DBUILD_PROPERTIES_FILE={build_props}",
                        f"-DCOMPONENT_PROPERTIES_FILE={comp_props}",
                        f"-DCOMPONENT_REQUIRES_FILE={out_reqs}",
                        "-P",
                        str(req_script),
                    ],
                    capture_output=True,
                    text=True,
                    check=False,
                )
                self.assertEqual(res.returncode, 0, f"[{soc}] stderr:\n{res.stderr}\nstdout:\n{res.stdout}")
                req_text = out_reqs.read_text(encoding="utf-8")
                for tgt in targets:
                    self.assertIn(f"__component_set_property({tgt} __COMPONENT_REGISTERED 1)", req_text)
                    self.assertIn("bk_esp_compat", req_text)
                self.assertIn(
                    '__component_set_property(___armino_espressif__esp_io_expander_tca9554 REQUIRES "bk_esp_compat;espressif__esp_io_expander',
                    req_text,
                )
                self.assertIn(
                    '__component_set_property(___armino_espressif__esp_schedule REQUIRES "bk_esp_compat;espressif__esp_daylight',
                    req_text,
                )
        if tested_sdks == 0:
            self.skipTest("No local Armino SDK checkout present")

    def test_prepare_sdk_workspace_contains_managed_injector(self) -> None:
        repo_root = Path(__file__).resolve().parents[2]
        script = (repo_root / "tools/sdk_patch/prepare_sdk_workspace.sh").read_text(encoding="utf-8")
        self.assertIn("inject_esp_managed_dir()", script)
        self.assertIn('inject_esp_managed_dir "$REPO_ROOT/components/bk_esp_compat/managed_components"', script)
        self.assertIn('inject_esp_managed_dir "$EXAMPLE_DIR/managed_components"', script)


if __name__ == "__main__":
    unittest.main()
