# SPDX-License-Identifier: Apache-2.0
"""Minimal example scaffolder for bk-open-framework (`./tools/bk init-example`)."""

from __future__ import annotations

from pathlib import Path
import re
from typing import Dict, List


EXAMPLE_NAME_RE = re.compile(r"^[a-z][a-z0-9_]{1,47}$")


def validate_example_name(name: str) -> str:
    if not EXAMPLE_NAME_RE.match(name):
        raise ValueError(
            f"Invalid example name '{name}': must match {EXAMPLE_NAME_RE.pattern} "
            "(lowercase letters, digits, underscores; start with a letter; 2-48 chars)"
        )
    return name


def _render_host_main(name: str) -> str:
    return f"""/* SPDX-License-Identifier: Apache-2.0 */
#include "bk_board.h"

#include "../../tests/host_check.h"
#include <stdio.h>

int main(void)
{{
    CHECK(bk_board_init(BK_BOARD_PROFILE_MINIMAL) == BK_OK);
    bk_board_deinit();

    printf("PASS: example {name} host test\\n");
    return 0;
}}
"""


def _render_readme(name: str, with_target_app: bool) -> str:
    target_section = ""
    if with_target_app:
        target_section = f"""
## 目标板编译与烧录（以 `bk7259_qfn128b_evb_v1` 为例）

```bash
# 首次全量构建
./tools/bk build --board bk7259_qfn128b_evb_v1 --example {name} --clean

# 仅修改业务代码后的增量构建
./tools/bk build --board bk7259_qfn128b_evb_v1 --example {name}

# 串口烧录（推荐 Chrome/Edge 打开 https://connect.aclsemi.com/download 选 all-app.bin @ 0x0；或命令行）：
./tools/bk device flash --port <PORT>
./tools/bk device logs --port <PORT> --duration 15 --expect "PASS:"
```
"""

    return f"""# 示例：`{name}`

最小示例工程模板（基于 `bk_board` 与 `posix_sim` Host CTest）。

## Host 仿真测试

```bash
./tools/bk test --host-only --filter example_{name}
```
{target_section}"""


def _render_target_cmake() -> str:
    return """set(incs .)
set(srcs ap_main.c)

set(priv_req bk_board bk_cli)

armino_component_register(SRCS "${srcs}" INCLUDE_DIRS "${incs}" PRIV_REQUIRES "${priv_req}")
"""


def _render_target_defconfig() -> str:
    return """CONFIG_BK_OF_PORT_ENABLE=y
CONFIG_BK_OF_BOARD_ENABLE=y
"""


def _render_target_ap_main(name: str) -> str:
    tag = name[:16]
    return f"""/* SPDX-License-Identifier: Apache-2.0 */
#include "bk_private/bk_init.h"
#include <components/log.h>
#include <os/os.h>

#include "bk_board.h"

#define TAG "{tag}"
#define LOGI(...) BK_LOGI(TAG, ##__VA_ARGS__)
#define LOGE(...) BK_LOGE(TAG, ##__VA_ARGS__)

static void {name}_task(void *arg)
{{
    (void)arg;
    bk_err_t ret = bk_board_init(BK_BOARD_PROFILE_MINIMAL);
    if (ret != BK_OK) {{
        LOGE("bk_board_init failed: %d\\r\\n", ret);
        goto out;
    }}

    LOGI("PASS: example {name} target startup complete\\r\\n");

out:
    rtos_delete_thread(NULL);
}}

int main(void)
{{
    bk_init();

    beken_thread_t thread = NULL;
    if (rtos_create_thread(&thread, BEKEN_DEFAULT_WORKER_PRIORITY, "{tag}",
                           (beken_thread_function_t){name}_task, 4096, NULL) != BK_OK) {{
        LOGE("create {name} task failed\\r\\n");
        return -1;
    }}
    return 0;
}}
"""


def build_example_scaffold(name: str, with_target_app: bool = False) -> Dict[str, str]:
    """Return relative-path -> file-content mapping for a new example."""
    validate_example_name(name)
    files: Dict[str, str] = {
        "main.c": _render_host_main(name),
        "README.md": _render_readme(name, with_target_app=with_target_app),
    }
    if with_target_app:
        files["app/CMakeLists.txt"] = _render_target_cmake()
        files["app/defconfig.fragment"] = _render_target_defconfig()
        files["app/ap_main.c"] = _render_target_ap_main(name)
    return files


def create_example_scaffold(
    repo_root: Path,
    name: str,
    with_target_app: bool = False,
    dry_run: bool = False,
) -> Dict[str, object]:
    """Create examples/<name> without overwriting existing directories."""
    validate_example_name(name)
    target_dir = repo_root.resolve() / "examples" / name
    if target_dir.exists():
        raise FileExistsError(f"Example directory already exists: {target_dir}")

    files = build_example_scaffold(name, with_target_app=with_target_app)
    written: List[str] = []
    for rel_path, content in files.items():
        full_path = target_dir / rel_path
        written.append(str(full_path))
        if not dry_run:
            full_path.parent.mkdir(parents=True, exist_ok=True)
            full_path.write_text(content, encoding="utf-8")

    cmake_snippet = (
        f"add_executable(example_{name} examples/{name}/main.c)\n"
        f"target_link_libraries(example_{name} PRIVATE bk_board bk_port)\n"
        f"add_test(NAME example_{name} COMMAND example_{name})"
    )
    return {
        "name": name,
        "target_dir": str(target_dir),
        "dry_run": dry_run,
        "with_target_app": with_target_app,
        "files": written,
        "next_steps": [
            f"Register Host test target in CMakeLists.txt:\n{cmake_snippet}",
            f"Add `{name}` to the `examples/` row in docs/architecture.md and the example matrix in README.md (verified by tools/check_architecture_doc.py).",
            f"Run: ./tools/bk test --filter example_{name}",
        ],
    }
