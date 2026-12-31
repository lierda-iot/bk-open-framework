#Requires -Version 5.1
<#
.SYNOPSIS
    Windows entry point for the bk-open-framework Python CLI, executed inside the host tools Docker image.

.DESCRIPTION
    Runs `python3 tools/bk <command> ...` inside the local host tools image
    `bk-open-framework/armino-host:24.04` (Ubuntu 24.04 + Python 3.12 + CMake 3.28
    + gcc 13 + libopus-dev + binutils-arm-none-eabi, shared with tools\test.ps1)
    with the repository mounted at /work/framework, so Windows needs no host
    Python/PyYAML installation.

    * `build ...` delegates to tools\build.ps1 (BK7259/BK7258 use official
      `bekencorp/armino-idk`; `bk7239n_wf29` uses `bk-open-framework/armino-idk-deps:<image-tag>`).
    * `test ...` delegates to tools\test.ps1 (Python tool tests + Host CTest in the same host image).
    * `doctor --profile ...` runs in the official `bekencorp/armino-idk` image (validates the real firmware
      build environment: ARM GCC toolchain path + SDK); `doctor` without `--profile`
      runs in the host tools image.
    * `preview` defaults `--build-dir` to /tmp/host_build inside the container so the
      CMake build stays off the slow Windows bind mount.
    * `device crash-decode` runs in the container with binutils-arm-none-eabi's
      arm-none-eabi-addr2line. `device ports|flash|logs` are not supported through
      Docker Desktop on Windows (Windows COM ports cannot be exposed to Linux
      containers); use BKFIL Web in a browser or the WSL2 flow instead.

    Path arguments (e.g. --out, --elf, --sdk-dir) may be repository-relative or
    absolute paths under the repository root; they are translated to /work/framework
    inside the container.

.EXAMPLE
    powershell -ExecutionPolicy Bypass -File tools\bk.ps1 list-profiles
.EXAMPLE
    powershell -ExecutionPolicy Bypass -File tools\bk.ps1 doctor
.EXAMPLE
    powershell -ExecutionPolicy Bypass -File tools\bk.ps1 fetch --profile bk7259_minimal
.EXAMPLE
    powershell -ExecutionPolicy Bypass -File tools\bk.ps1 preview --emotion sheet
#>
# No param() block: plain $args keeps double-dash options like `--out` from
# colliding with PowerShell common parameters (-OutVariable/-OutBuffer).
$CliArgs = @($args)

$ErrorActionPreference = "Stop"
$hostBaseImage = if ($env:BK_HOST_BASE_IMAGE) { $env:BK_HOST_BASE_IMAGE } else { "ubuntu:24.04" }
$hostImage = "bk-open-framework/armino-host:24.04"

if (-not $CliArgs -or $CliArgs.Count -eq 0 -or $CliArgs[0] -in @("-h", "--help", "help")) {
    Write-Host @"
Usage: powershell -ExecutionPolicy Bypass -File tools\bk.ps1 <command> [options]

All commands run inside the host tools Docker image (no host Python required):
  list-profiles            List locked platform profiles
  doctor [--profile P]     Environment / profile / SDK checks
  fetch --profile P        Fetch locked SDK (and solution for robot profile)
  fetch-prebuilt           Fetch/verify prebuilt component archives
  esp-fetch                Fetch Espressif Registry components
  build ...                Delegates to tools\build.ps1
  test ...                 Delegates to tools\test.ps1 (Python tests + Host CTest)
  build-inspect ...        Inspect stored build logs (.bk-runs/build)
  init-example ...         Scaffold a new example under examples/
  preview ...              Render Host UI preview PNG (cmake 3.28 in host image)
  device crash-decode ...  Decode crash PCs with arm-none-eabi-addr2line
  device ports|flash|logs  Not supported via Docker on Windows (use BKFIL Web / WSL2)
"@
    exit 0
}

$sub = $CliArgs[0]
$rest = @()
if ($CliArgs.Count -gt 1) {
    $rest = @($CliArgs[1..($CliArgs.Count - 1)])
}

function Exit-WithError([string]$msg) {
    Write-Error $msg
    exit 2
}

# Delegate build/test to their dedicated wrappers so they keep volume/artifact handling.
if ($sub -eq "build") {
    $p = @{}
    $i = 0
    while ($i -lt $rest.Count) {
        $a = $rest[$i]
        if ($a -in @("--board", "--example", "--profile")) {
            if ($i + 1 -ge $rest.Count) { Exit-WithError "Missing value for $a" }
            $p[$a.Substring(2)] = $rest[$i + 1]
            $i += 2
        } elseif ($a -eq "--clean") {
            $p["clean"] = $true; $i += 1
        } elseif ($a -in @("--incremental", "--no-clean-build")) {
            $p["incremental"] = $true; $i += 1
        } else {
            Exit-WithError "Unsupported option '$a' for Windows build. Run tools\build.ps1 directly for the full option set."
        }
    }
    & (Join-Path $PSScriptRoot "build.ps1") @p
    exit $LASTEXITCODE
}

if ($sub -eq "test") {
    $p = @{}
    $i = 0
    while ($i -lt $rest.Count) {
        $a = $rest[$i]
        if ($a -eq "--filter") {
            if ($i + 1 -ge $rest.Count) { Exit-WithError "Missing value for --filter" }
            $p["filter"] = $rest[$i + 1]; $i += 2
        } elseif ($a -eq "--host-only") {
            $p["hostOnly"] = $true; $i += 1
        } elseif ($a -eq "--asan-workaround") {
            $p["asanWorkaround"] = $true; $i += 1
        } elseif ($a -eq "--tools-only") {
            $p["toolsOnly"] = $true; $i += 1
        } else {
            Exit-WithError "Unsupported option '$a' for Windows test. Run tools\test.ps1 directly."
        }
    }
    & (Join-Path $PSScriptRoot "test.ps1") @p
    exit $LASTEXITCODE
}

if ($sub -eq "device") {
    $devSub = if ($rest.Count -gt 0) { $rest[0] } else { "" }
    if ($devSub -in @("ports", "flash", "logs")) {
        $msg = @(
            "device $devSub is not supported via Docker on Windows: Docker Desktop cannot expose Windows COM ports to Linux containers."
            "  Use BKFIL Web (https://connect.aclsemi.com/download) in Chrome/Edge to flash, or run the WSL2 flow (./tools/bk device ...) for serial capture."
        ) -join "`n"
        Write-Error $msg
        exit 2
    }
}

# ---- Docker preconditions ---------------------------------------------------
if (-not (Get-Command docker -ErrorAction SilentlyContinue)) {
    Write-Error "docker command not found. Please install and start Docker Desktop."
    exit 1
}

function Test-DockerDaemon {
    $prev = $ErrorActionPreference
    $ErrorActionPreference = "Continue"
    try {
        & docker version --format "{{.Server.Version}}" *> $null
        return ($LASTEXITCODE -eq 0)
    } catch {
        return $false
    } finally {
        $ErrorActionPreference = $prev
    }
}

function Test-DockerImage([string]$name) {
    $prev = $ErrorActionPreference
    $ErrorActionPreference = "Continue"
    try {
        & docker image inspect $name *> $null
        return ($LASTEXITCODE -eq 0)
    } catch {
        return $false
    } finally {
        $ErrorActionPreference = $prev
    }
}

if (-not (Test-DockerDaemon)) {
    Write-Error "Docker daemon is not running. Please start Docker Desktop and retry."
    exit 1
}

$repoRoot = (Resolve-Path (Join-Path $PSScriptRoot "..")).Path

# ---- Translate Windows path arguments to container paths --------------------
$pathOptions = @{
    "doctor"         = @("--sdk-dir", "--solution-dir", "--prebuilt-manifest", "--prebuilt-dir")
    "fetch"          = @("--dest-dir")
    "fetch-prebuilt" = @("--manifest", "--dest-dir", "--local-dir")
    "esp-fetch"      = @("--manifest", "--managed-dir", "--lockfile")
    "init-example"   = @("--out-root")
    "preview"        = @("--out", "--build-dir")
    "device"         = @("--elf", "--addr2line-bin", "--bin", "--save")
}
$allowedPaths = @()
if ($pathOptions.ContainsKey($sub)) { $allowedPaths = $pathOptions[$sub] }

function Convert-ToContainerPath([string]$p) {
    if (-not $p) { return $p }
    $root = $repoRoot.TrimEnd('\')
    if ($p -ieq $root) { return "/work/framework" }
    $rootSlash = $root + '\'
    if ($p.StartsWith($rootSlash, [System.StringComparison]::OrdinalIgnoreCase)) {
        $rel = $p.Substring($rootSlash.Length) -replace '\\', '/'
        return "/work/framework/$rel"
    }
    if ($p -match '^[A-Za-z]:[\\/]') {
        Exit-WithError "Path '$p' is outside the repository and is not mounted in the container. Use a repository-relative path (e.g. external/bk_avdk_smp)."
    }
    return ($p -replace '\\', '/')
}

$subArgs = @()
$i = 0
while ($i -lt $rest.Count) {
    $a = $rest[$i]
    $matchedOpt = $null
    foreach ($opt in $allowedPaths) {
        if ($a -eq $opt) { $matchedOpt = $opt; break }
        if ($a.StartsWith($opt + "=", [System.StringComparison]::OrdinalIgnoreCase)) { $matchedOpt = $opt; break }
    }
    if ($matchedOpt -and $a -eq $matchedOpt) {
        if ($i + 1 -ge $rest.Count) { Exit-WithError "Missing value for $a" }
        $subArgs += $a
        $subArgs += (Convert-ToContainerPath $rest[$i + 1])
        $i += 2
    } elseif ($matchedOpt) {
        $val = $a.Substring($matchedOpt.Length + 1)
        $subArgs += ($matchedOpt + "=" + (Convert-ToContainerPath $val))
        $i += 1
    } else {
        $subArgs += $a
        $i += 1
    }
}

if ($sub -eq "preview") {
    $hasBuildDir = $false
    foreach ($a in $subArgs) {
        if ($a -eq "--build-dir" -or $a.StartsWith("--build-dir=")) { $hasBuildDir = $true; break }
    }
    if (-not $hasBuildDir) {
        $subArgs += @("--build-dir", "/tmp/host_build")
    }
}

$isEnvDoctor = $false
$isProfileDoctor = $false
if ($sub -eq "doctor") {
    $hasProfile = $false
    foreach ($a in $subArgs) {
        if ($a -eq "--profile" -or $a.StartsWith("--profile=")) { $hasProfile = $true; break }
    }
    if ($hasProfile) { $isProfileDoctor = $true } else { $isEnvDoctor = $true }
}

# ---- Ensure the Docker image for this command ------------------------------
# `doctor --profile` validates the firmware build environment, so it runs in the
# compile image (official image + xxd + pandas, real ARM GCC path); every other
# non-build command runs in the host tools image.
if ($isProfileDoctor) {
    $compileBase = if ($env:BK_IMAGE) { $env:BK_IMAGE } else { "bekencorp/armino-idk:1.5" }
    if (-not (Test-DockerImage $compileBase)) {
        Write-Error "Docker image '$compileBase' not found. Run: docker pull $compileBase"
        exit 1
    }
    $runImage = $compileBase
} else {
    $needHostImage = -not (Test-DockerImage $hostImage)
    if (-not $needHostImage) {
        $prev = $ErrorActionPreference
        $ErrorActionPreference = "Continue"
        & docker run --rm $hostImage bash -c "test -f /opt/bk-host-image" *> $null
        if ($LASTEXITCODE -ne 0) { $needHostImage = $true }
        $ErrorActionPreference = $prev
    }
    if ($needHostImage) {
        Write-Host "Building local host tools image '$hostImage' (Ubuntu 24.04 + Python 3.12 + CMake + gcc, needs network once)..."
        $dockerfile = Join-Path $repoRoot "tools\docker\Dockerfile.host"
        $buildArgs = @("build", "-t", $hostImage, "--build-arg", "BASE_IMAGE=$hostBaseImage")
        if ($env:BK_APT_MIRROR) {
            $buildArgs += @("--build-arg", "APT_MIRROR=$($env:BK_APT_MIRROR)")
        }
        $buildArgs += @("-f", $dockerfile, (Join-Path $repoRoot "tools\docker"))
        & docker @buildArgs
        if ($LASTEXITCODE -ne 0) {
            Write-Error "Failed to build host tools image '$hostImage' from $dockerfile. Check network access."
            exit 1
        }
    }
    $runImage = $hostImage
}

$containerUser = "1000:1000"
$gitconfigPath = Join-Path $repoRoot "tools\docker\gitconfig"
$dockerArgs = @(
    "run", "--rm",
    "--user", $containerUser,
    "-e", "HOME=/tmp",
    "-e", "PYTHONDONTWRITEBYTECODE=1",
    "-e", "BK_IN_CONTAINER=1",
    "-v", "${repoRoot}:/work/framework",
    "-v", "${gitconfigPath}:/tmp/.gitconfig:ro",
    "-w", "/work/framework"
)
if ($isEnvDoctor) {
    $dockerArgs += @("-e", "BK_DOCTOR_CONTAINER_MODE=1")
}
if (-not [Console]::IsOutputRedirected) {
    $dockerArgs += "-t"
}
$dockerArgs += $runImage
$dockerArgs += @("python3", "tools/bk", $sub)
$dockerArgs += $subArgs

if ($isEnvDoctor) {
    Write-Host "Host Docker Desktop: OK (host tools image $hostImage)"
}
Write-Host "BK Windows Docker CLI: python3 tools/bk $sub $($subArgs -join ' ')"
& docker @dockerArgs
exit $LASTEXITCODE
