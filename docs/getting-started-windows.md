# Windows 编译与环境配置指南

本文档面向 Windows 11 / Windows 10 x64 开发者，提供两种编译 **BK7259 / BK7258 / BK7239N** 固件的方式，任选其一即可：

- **方式一（推荐）**：Windows PowerShell + Docker Desktop 直接编译（无需安装 Ubuntu / Python / PyYAML，所有命令经 `tools\bk.ps1` 在容器内执行）。
- **方式二（可选）**：WSL2 + Ubuntu 24.04 LTS + Docker Desktop（适合习惯 Linux Bash 终端或需要通过 `usbipd-win` 挂载串口的开发者）。

> 硬件建议：内存 ≥ 16 GB（WSL2 上限设 6 GB 即可完成编译）；空闲磁盘 ≥ 30 GB（官方编译镜像约 5.5 GB、BK7239N 扩展层约 +84 MB、宿主机工具镜像约 0.8 GB、外置 SDK 约 1.3–2.8 GB/平台、构建缓存约 5 GB）。

---

## 方式一：Docker Desktop 直接编译（推荐，无需安装 Ubuntu）

以下以 BK7259 EVB 的 `wifi_scan` 为例。已有本地仓库的用户可直接进入仓库根目录，从第 3 步开始。请在同一个 PowerShell 窗口中依次执行，任一步报错时先排除问题再继续。

1. 安装 [Git for Windows](https://git-scm.com/download/win) 和 [Docker Desktop](https://docs.docker.com/desktop/setup/install/windows-install/)。启动 Docker Desktop，使用 WSL 2 后端和 Linux 容器，无需单独安装 Ubuntu。

2. 在本地工作目录（如 `D:\work`）打开 PowerShell，克隆仓库并进入项目目录：

   ```powershell
   git clone https://github.com/lierda-iot/bk-open-framework.git
   cd bk-open-framework
   ```

3. 执行 `docker version`，确认输出包含 `Client` 和 `Server`，再拉取官方镜像并运行通用体检：

   ```powershell
   docker version
   docker pull bekencorp/armino-idk:1.5
   powershell -ExecutionPolicy Bypass -File tools\bk.ps1 doctor
   ```

   首次体检会自动构建宿主机工具镜像 `bk-open-framework/armino-host:24.04`（约 0.8 GB）。此时尚未下载 SDK，提示可选 SDK 未就位属于正常情况。

4. 选择板卡并获取 SDK。下方命令默认使用第一行；使用其他板卡时，将四个变量一起替换为对应行的值：

   | 板卡 | `$sdkProfile` | `$sdkDir` | `$board` | `$example` |
   | --- | --- | --- | --- | --- |
   | BK7259 EVB | `bk7259_minimal` | `external/bk_avdk_smp` | `bk7259_qfn128b_evb_v1` | `wifi_scan` |
   | BK7259 Robot | `bk7259_minimal` | `external/bk_avdk_smp` | `bk7259_robot` | `audio_player` |
   | BK7239N WF29 | `bk7239n_wf29` | `external/bk_idk` | `bk7239n_wf29` | `hello_world` |
   | BK7258 AI Kit | `bk7258_ai_kit` | `external/v311/bk_avdk_smp` | `bk7258_ai_kit` | `peripheral_control` |

   ```powershell
   $sdkProfile = "bk7259_minimal"
   $sdkDir = "external/bk_avdk_smp"
   $board = "bk7259_qfn128b_evb_v1"
   $example = "wifi_scan"
   powershell -ExecutionPolicy Bypass -File tools\bk.ps1 fetch --profile $sdkProfile
   ```

5. 检查目标平台。首次构建 BK7239N 时会自动构建本地扩展镜像 `bk-open-framework/armino-idk-deps:1.5`（约 +84 MB）。确认本地 SDK 版本校验通过，且 `toolchain_arm_none_eabi_gcc` 显示编译器路径：

   ```powershell
   powershell -ExecutionPolicy Bypass -File tools\bk.ps1 doctor --profile $sdkProfile --sdk-dir $sdkDir
   ```

6. 编译选定的示例（`bk7239n_wf29` 同样统一通过 `tools\bk.ps1 build` 调度）：

   ```powershell
   powershell -ExecutionPolicy Bypass -File tools\bk.ps1 build --board $board --example $example
   ```

7. 找到终端中 `Windows artifact:` 打印的 `all-app.bin`（默认回写至 `.build\sdk\bk_avdk_smp\build\<chip>\app\package\all-app.bin`，BK7239N 位于 `.build\bk7239n_wf29\work\project\<example>\build\bk7239n\<example>\package\all-app.bin`）。使用 Beken 官方 BKFIL 桌面版，或在 Chrome / Edge 打开 [BKFIL Web](https://connect.aclsemi.com/download)，按板卡说明选择串口，起始地址填 `0x0` 烧录。烧录完成后释放串口，用串口助手查看启动日志。

> **串口说明**：Docker Desktop 无法将 Windows `COMx` 串口直通到 Linux 容器，因此 `tools\bk.ps1` 当前不支持 `device ports/flash/logs`（属环境限制），但支持在容器内运行 `device crash-decode` 解码崩溃地址。

### 方式一常用进阶命令

- **增量与全量构建**：首次全量编译，后续默认按配置复用缓存；`build --clean` 强制全量，`build --no-clean-build` 请求增量（WF29 配置变更时自动重建）。
- **查看命名卷工作区**：构建工作区位于 Docker 卷 `bk-framework-build-<hash>`，产物会自动回写到仓库 `.build` 目录。如需进入卷内排查，在交互式 PowerShell 中执行：
  ```powershell
  powershell -ExecutionPolicy Bypass -File tools\build.ps1 -explore
  ```
- **运行宿主机测试（容器内 Ubuntu 24.04 + GCC 13 + libopus，与 CI 一致）**：
  ```powershell
  powershell -ExecutionPolicy Bypass -File tools\bk.ps1 test --host-only
  powershell -ExecutionPolicy Bypass -File tools\bk.ps1 test --tools-only --filter test_fetch
  ```
  > 仅当 Host CTest 反复出现 `AddressSanitizer:DEADLYSIGNAL` 时，可显式追加 `--asan-workaround`（会启动特权容器将 Docker VM 当前会话的 `vm.mmap_rnd_bits` 调至 28，默认关闭）。全量 `test` 包含真实克隆测试，Windows 挂载盘耗时较长，日常建议加 `--host-only` / `--tools-only` / `--filter`。
- **其他工具子命令**：
  ```powershell
  powershell -ExecutionPolicy Bypass -File tools\bk.ps1 list-profiles
  powershell -ExecutionPolicy Bypass -File tools\bk.ps1 esp-fetch
  powershell -ExecutionPolicy Bypass -File tools\bk.ps1 fetch-prebuilt
  powershell -ExecutionPolicy Bypass -File tools\bk.ps1 device crash-decode --elf "path/to/app.elf" --pc 0x02001234
  ```

---

## 方式二：WSL2 + Ubuntu 24.04 LTS + Docker Desktop（可选）

### 1. 开启 WSL2 功能（管理员 PowerShell）

```powershell
dism.exe /online /enable-feature /featurename:Microsoft-Windows-Subsystem-Linux /all /norestart
dism.exe /online /enable-feature /featurename:VirtualMachinePlatform /all /norestart
```

执行完成后**重启电脑**。

### 2. 确认 WSL 为新版（PowerShell）

```powershell
wsl --version
```

能打印版本号（如 3.x）即可；若不识别 `--version` / `--location`，先从 <https://github.com/microsoft/WSL/releases> 安装最新 `wsl.*.x64.msi` 后重试。

### 3. 安装 Ubuntu 24.04 LTS（管理员 PowerShell）

```powershell
wsl --install -d Ubuntu-24.04
```

- 默认安装到系统盘；如需指定目录：`wsl --install -d Ubuntu-24.04 --location <安装目录> --web-download`（不要放到移动盘；备份前先执行 `wsl --shutdown` 再复制 `ext4.vhdx`）。
- **仓库请克隆在 Ubuntu 主目录 `~/` 下**（如 `~/work/bk-open-framework`），**不要放在 `/mnt/c/`、`/mnt/d/` 等 Windows 挂载目录中**，否则权限异常且编译读写极慢。

### 4. 限制 WSL2 资源占用（强烈建议）

用 `notepad "$env:USERPROFILE\.wslconfig"` 创建或编辑 `C:\Users\<你的用户名>\.wslconfig`：

```ini
[wsl2]
memory=6GB
swap=2GB
processors=8
```

保存后在 PowerShell 执行 `wsl --shutdown` 再重开 Ubuntu 终端（若编译报内存不足，可调至 `8GB`）。

### 5. Ubuntu 基础配置（Ubuntu 终端）

```bash
printf '[user]\ndefault=%s\n\n[boot]\nsystemd=true\n\n[interop]\nenabled=true\nappendWindowsPath=true\n' "$USER" | sudo tee /etc/wsl.conf
```

在 PowerShell 执行 `wsl --shutdown` 重开 Ubuntu 终端后，安装基础依赖：

```bash
sudo apt update && sudo apt install -y git python3 python3-yaml ca-certificates curl
```

### 6. 安装并配置 Docker Desktop 的 WSL 集成

从 <https://www.docker.com/products/docker-desktop/> 安装 Docker Desktop（勾选 WSL 2 后端）。如需自定义安装与数据目录，可在安装包所在目录执行：

```powershell
Start-Process -Wait -FilePath ".\Docker Desktop Installer.exe" -ArgumentList 'install','--accept-license','--backend=wsl-2','--installation-dir=<程序目录>','--wsl-default-data-root=<数据目录>'
```

启动 Docker Desktop 后开启 WSL 集成：
- 新版界面（4.x）：`Settings → WSL integration` → 打开 `Enable integration with my default WSL distro` 并勾选 `Ubuntu-24.04` → `Apply & restart`。
- 旧版界面：`Settings → Resources → WSL Integration` → 勾选 `Ubuntu-24.04` → `Apply`。
- 若界面缺失该入口，先完全退出 Docker Desktop，再在 PowerShell 执行：
  ```powershell
  $p = "$env:APPDATA\Docker\settings-store.json"
  $j = Get-Content $p -Raw | ConvertFrom-Json
  $j | Add-Member -NotePropertyName EnableIntegrationWithDefaultWslDistro -NotePropertyValue $true -Force
  $j | Add-Member -NotePropertyName IntegratedWslDistros -NotePropertyValue @("Ubuntu-24.04") -Force
  $j | ConvertTo-Json -Depth 10 | Set-Content $p -Encoding ascii
  ```

> **Docker Desktop 常用设置参考**（其余保持默认）：
>
> | 位置 | 建议 | 说明 |
> | --- | --- | --- |
> | General → Virtual Machine Manager (VMM) | `WSL 2` | Windows 推荐后端 |
> | General → Expose daemon on tcp://localhost:2375 without TLS | 关闭 | 避免暴露守护进程 |
> | WSL integration | 启用默认发行版 + `Ubuntu-24.04` | 未开启时 Ubuntu 找不到 `docker` |
> | VM resources → Disk image location | 非系统盘（如 `D:\Docker\wsl`） | 内存/CPU 上限由 `.wslconfig` 控制 |
> | Resource saver | 保持开启 | 编译启动容器时自动唤醒 |
> | Docker engine → daemon configuration file | 按需加 `registry-mirrors` | 拉镜像慢时配置并 Apply & restart |
> | AI / Beta / Kubernetes / Extensions | 保持关闭 | 节省宿主机内存 |

### 7. 配置 Ubuntu 用户 docker 权限并验证

```bash
sudo usermod -aG docker $USER
```

回到 PowerShell 执行 `wsl --shutdown`，再重开 Ubuntu 终端验证（WSL 中仅 `newgrp docker` 往往不生效）：

```bash
docker version          # 需同时输出 Client 与 Server 两段
docker run --rm hello-world
```

完成后返回 [README.md](../README.md#从源码编译固件4-步跑通) 从第 2 步起按 Linux/Bash 流程克隆、拉取 SDK 并编译即可。

---

## Windows 常见环境问题排查

| 现象 | 原因与处理 |
| --- | --- |
| `wsl` 不识别 `--version` / `--location` | 系统内置 WSL 过旧：安装新版 `wsl.*.x64.msi` 后重试 |
| `wsl -l -v` 中 VERSION 为 1 | 执行 `wsl --set-version Ubuntu-24.04 2` |
| Ubuntu 中 `docker` 报 `permission denied` | 执行 `sudo usermod -aG docker $USER`，再到 PowerShell 运行 `wsl --shutdown` 后重开终端 |
| `docker version` 只有 Client 或提示 `could not be found in this WSL 2 distro` | 确认 Docker Desktop 已运行且已开启 `Ubuntu-24.04` 的 WSL 集成并重启 |
| `bk.ps1` 报 `Docker image 'bekencorp/armino-idk:1.5' not found` | 先执行 `docker pull bekencorp/armino-idk:1.5`（国内网络可配置 `registry-mirrors` 或离线 `docker load`） |
| 首次运行 `tools\bk.ps1` 构建本地扩展/工具镜像 apt 超时 | 国内网络可设 `$env:BK_APT_MIRROR = "https://mirrors.tuna.tsinghua.edu.cn/ubuntu/"` 后重跑 |
| `-explore` 报 `requires an interactive terminal` | 在交互式 PowerShell 窗口直接执行，不要重定向输出 |
| Windows 方式一执行 `python tools\bk ...` 报找不到 Python | 方式一无需本机 Python，统一用 `powershell -ExecutionPolicy Bypass -File tools\bk.ps1 <子命令>` |
| `tools\bk.ps1 device ports/flash/logs` 报不支持 | 预期限制：Docker Desktop 无法将 Windows `COMx` 暴露给 Linux 容器；请使用 BKFIL 桌面版 / BKFIL Web 烧录，WSL2 方式二如需命令行串口请先用 `usbipd-win` 挂载 |
| Windows clone 后脚本/补丁行尾变成 CRLF | 仓库已由 `.gitattributes` 保护；建议仍执行 `git config --global core.autocrlf false`，已克隆仓库可执行 `git add --renormalize .` 修复 |
| 修改框架后编译报宏重复定义或符号缺失 | 删除 `.build/sdk/bk_avdk_smp`（BK7239N 删除 `.build/bk7239n_wf29/work` 或加 `--clean`）后重试 |
