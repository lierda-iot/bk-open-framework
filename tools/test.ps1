#Requires -Version 5.1
<#
.SYNOPSIS
    Windows entry point: run the Python tool tests and Host CTest inside the host tools container.

.DESCRIPTION
    Builds (once, needs network) and runs the local host tools image
    `bk-open-framework/armino-host:24.04` (Ubuntu 24.04 + Python 3.12 + CMake 3.28
    + gcc 13 + libopus-dev + binutils-arm-none-eabi, matching the GitHub CI
    host-checks job) with the repository mounted at /work/framework, and runs
    `python3 tools/bk test --build-dir /tmp/host_build`
    (Python tools/tests suite + Host CMake/CTest with ASan/UBSan).

    A temporary Docker named volume `bk-framework-test-<hash>` is mounted at
    /work/framework/.build so tests that prepare the SDK workspace clone onto
    fast ext4 instead of the slow Windows bind mount; the volume is removed
    before and after each run.

    Host test binaries are built with ASan/UBSan; gcc's libasan can fail under
    the Docker Desktop WSL2 kernel default vm.mmap_rnd_bits=32 (loops on
    "AddressSanitizer:DEADLYSIGNAL"), so -asanWorkaround explicitly opts into lowering
    it to 28 for this Docker VM session.

.EXAMPLE
    powershell -ExecutionPolicy Bypass -File tools\test.ps1

.EXAMPLE
    powershell -ExecutionPolicy Bypass -File tools\test.ps1 -filter test_fetch

.EXAMPLE
    powershell -ExecutionPolicy Bypass -File tools\test.ps1 -hostOnly
#>
param(
    [string]$filter,
    [switch]$hostOnly,
    [switch]$toolsOnly,
    [switch]$asanWorkaround,
    [string]$baseImage = "ubuntu:24.04"
)

$ErrorActionPreference = "Stop"

$repoRoot = (Resolve-Path (Join-Path $PSScriptRoot "..")).Path
$sha256 = [System.Security.Cryptography.SHA256]::Create()
$hashBytes = $sha256.ComputeHash([System.Text.Encoding]::UTF8.GetBytes($repoRoot.ToLowerInvariant()))
$volSuffix = -join ($hashBytes[0..3] | ForEach-Object { $_.ToString("x2") })
$testVolume = "bk-framework-test-$volSuffix"
$testImage = "bk-open-framework/armino-host:24.04"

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

$needTestImage = -not (Test-DockerImage $testImage)
if (-not $needTestImage) {
    $prev = $ErrorActionPreference
    $ErrorActionPreference = "Continue"
    & docker run --rm $testImage bash -c "test -f /opt/bk-host-image" *> $null
    if ($LASTEXITCODE -ne 0) { $needTestImage = $true }
    $ErrorActionPreference = $prev
}
if ($needTestImage) {
    Write-Host "Building local host tools image '$testImage' (Ubuntu 24.04 + Python 3.12 + CMake + gcc, needs network once)..."
    $dockerfile = Join-Path $repoRoot "tools\docker\Dockerfile.host"
    $buildArgs = @("build", "-t", $testImage, "--build-arg", "BASE_IMAGE=$baseImage")
    if ($env:BK_APT_MIRROR) {
        $buildArgs += @("--build-arg", "APT_MIRROR=$($env:BK_APT_MIRROR)")
    }
    $buildArgs += @("-f", $dockerfile, (Join-Path $repoRoot "tools\docker"))
    & docker @buildArgs
    if ($LASTEXITCODE -ne 0) {
        Write-Error "Failed to build test image '$testImage' from $dockerfile. Check network access."
        exit 1
    }
}
$runImage = $testImage

$containerUser = "1000:1000"
$gitconfigPath = Join-Path $repoRoot "tools\docker\gitconfig"

# Start from a clean temporary volume so leftover SDK checkouts never leak
# between runs; Docker creates the volume on first use.
$prevPref = $ErrorActionPreference
$ErrorActionPreference = "Continue"
& docker volume rm -f $testVolume *> $null
$ErrorActionPreference = $prevPref

function Initialize-TestVolume {
    $prev = $ErrorActionPreference
    $ErrorActionPreference = "Continue"
    try {
        & docker run --rm --user $containerUser -v "${testVolume}:/bkbuild" $runImage bash -c "test -w /bkbuild" *> $null
        if ($LASTEXITCODE -eq 0) { return }
        Write-Host "Initializing test volume ownership (one-time)..."
        & docker run --rm -v "${testVolume}:/bkbuild" $runImage bash -c "chown -R $containerUser /bkbuild" *> $null
        if ($LASTEXITCODE -ne 0) {
            Write-Warning "Failed to initialize test volume ownership; tests may fail."
        }
    } finally {
        $ErrorActionPreference = $prev
    }
}

if ($asanWorkaround -and -not $toolsOnly) {
    Write-Warning "Changing vm.mmap_rnd_bits to 28 for the entire Docker VM session."
    & docker run --rm --privileged $runImage sysctl -w vm.mmap_rnd_bits=28
    if ($LASTEXITCODE -ne 0) { throw "ASan workaround failed." }
}

$testArgs = @("tools/bk", "test", "--build-dir", "/tmp/host_build")
if ($hostOnly) {
    $testArgs += "--host-only"
}
if ($toolsOnly) {
    $testArgs += "--tools-only"
}
if ($filter) {
    $testArgs += @("--filter", $filter)
}

$dockerArgs = @(
    "run", "--rm",
    "--user", $containerUser,
    "-e", "HOME=/tmp",
    "-e", "PYTHONDONTWRITEBYTECODE=1",
    "-v", "${repoRoot}:/work/framework",
    "-v", "${testVolume}:/work/framework/.build",
    "-v", "${gitconfigPath}:/tmp/.gitconfig:ro",
    "-w", "/work/framework",
    $runImage,
    "python3"
) + $testArgs

$testExit = 1
try {
    Initialize-TestVolume
    Write-Host "BK Windows Docker test: python3 $($testArgs -join ' ')"
    & docker @dockerArgs
    $testExit = $LASTEXITCODE
} finally {
    $prev = $ErrorActionPreference
    $ErrorActionPreference = "Continue"
    & docker volume rm -f $testVolume *> $null
    $ErrorActionPreference = $prev
}
exit $testExit
