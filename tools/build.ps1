#Requires -Version 5.1
<#
.SYNOPSIS
    Windows entry point: build BK Open Framework firmware inside the official Beken Docker image.

.DESCRIPTION
    Mounts the repository into the container at /work/framework and runs
    `./tools/bk build ...` inside bekencorp/armino-idk, which is the Windows
    equivalent of the Linux/macOS `./tools/bk build --board <name> --example <name>` workflow.
    The heavy `.build` workspace is stored in a per-repository Docker named
    volume `bk-framework-build-<hash>` (ext4 inside the Docker VM) so
    compilation avoids the slow NTFS bind-mount I/O; the resulting all-app.bin
    is copied back to the original
    `.build\sdk\bk_avdk_smp\build\<chip>\app\package\all-app.bin` location under
    the repository after a successful build.

    BK7259 / BK7258 firmware builds run directly inside the official base image
    `bekencorp/armino-idk:<image-tag>` (offline-friendly). For `-board bk7239n_wf29`,
    the build automatically resolves the local compile image
    `bk-open-framework/armino-idk-deps:<image-tag>` (official image + xxd +
    pandas, defined in `tools\docker\Dockerfile.armino-idk-deps`) and runs
    `./dbuild.sh` inside that image.

.EXAMPLE
    powershell -File tools\build.ps1 -board bk7259_qfn128b_evb_v1 -example wifi_scan

.EXAMPLE
    powershell -File tools\build.ps1 -board bk7259_qfn128b_evb_v1 -example wifi_scan -clean

.EXAMPLE
    powershell -File tools\build.ps1 -board bk7239n_wf29 -example hello_world

.EXAMPLE
    powershell -File tools\build.ps1 -explore
#>
param(
    [string]$board,
    [string]$example,
    [string]$profile,
    [switch]$clean,
    [switch]$incremental,
    [switch]$explore,
    [string]$image = "bekencorp/armino-idk:1.5"
)

$ErrorActionPreference = "Stop"

if ($clean -and $incremental) {
    Write-Error "Cannot specify both -clean and -incremental."
    exit 2
}

$isWf29 = ($board -eq "bk7239n_wf29")
if ($isWf29 -and -not $example) {
    Write-Error "-board bk7239n_wf29 requires -example <name> (hello_world, gpio_led_blink, uart_echo, wifi_scan)."
    exit 2
}

# -profile and -board/-example select two mutually exclusive SDK layouts:
#   * -profile <name>           -> product builds using external/bk_avdk_smp
#   * -board/-example <name>    -> example builds using the .build volume SDK
# Mixing them silently drops the profile inside the container.
if ($profile -and ($board -or $example)) {
    $msg = @(
        "-profile and -board/-example are mutually exclusive."
        "  Use '-profile <name>' for product builds (e.g. robot) against external/ SDK,"
        "  or '-board <name> -example <name>' for example builds against the .build volume SDK."
    ) -join "`n"
    Write-Error $msg
    exit 2
}

$repoRoot = (Resolve-Path (Join-Path $PSScriptRoot "..")).Path
$sha256 = [System.Security.Cryptography.SHA256]::Create()
$hashBytes = $sha256.ComputeHash([System.Text.Encoding]::UTF8.GetBytes($repoRoot.ToLowerInvariant()))
$volSuffix = -join ($hashBytes[0..3] | ForEach-Object { $_.ToString("x2") })
$buildVolume = "bk-framework-build-$volSuffix"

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

if (-not (Test-DockerImage $image)) {
    Write-Error "Docker image '$image' not found. Run: docker pull $image"
    exit 1
}

# Run containers as uid 1000 so files written to the Windows repo (artifacts,
# .bk-runs logs) stay writable from WSL; files created by root on /mnt/* are
# owned by root and cannot be removed by the WSL user.
$containerUser = "1000:1000"
$gitconfigPath = Join-Path $repoRoot "tools\docker\gitconfig"

# Create the host .build mountpoint as the Windows user first; if Docker creates
# it while setting up the sub-mount it becomes root-owned and neither WSL nor
# the uid-1000 copy-back container can write into it.
$hostBuildDir = Join-Path $repoRoot ".build"
if (-not (Test-Path -LiteralPath $hostBuildDir)) {
    New-Item -ItemType Directory -Path $hostBuildDir | Out-Null
}

function Initialize-BuildVolume {
    $prev = $ErrorActionPreference
    $ErrorActionPreference = "Continue"
    try {
        & docker run --rm --user $containerUser -v "${buildVolume}:/bkbuild" $image bash -c "test -w /bkbuild" *> $null
        if ($LASTEXITCODE -eq 0) { return }
        Write-Host "Initializing build volume ownership (one-time)..."
        & docker run --rm -v "${buildVolume}:/bkbuild" $image bash -c "chown -R $containerUser /bkbuild" *> $null
        if ($LASTEXITCODE -ne 0) {
            Write-Warning "Failed to initialize build volume ownership; build may fail."
        }
    } finally {
        $ErrorActionPreference = $prev
    }
}

Initialize-BuildVolume

if ($explore) {
    if ([Console]::IsInputRedirected -or [Console]::IsOutputRedirected) {
        Write-Error "-explore requires an interactive terminal. Run it directly in PowerShell."
        exit 2
    }
    $exploreArgs = @(
        "run", "--rm", "-it",
        "--user", $containerUser,
        "-e", "HOME=/tmp",
        "-e", 'PS1=bk-container:\w\$ ',
        "-v", "${repoRoot}:/work/framework",
        "-v", "${buildVolume}:/work/framework/.build",
        "-v", "${gitconfigPath}:/tmp/.gitconfig:ro",
        "-w", "/work/framework",
        $image,
        "bash", "--norc", "-i"
    )
    Write-Host "BK Windows Docker explore: volume '$buildVolume' mounted at /work/framework/.build (type 'exit' to leave)"
    & docker @exploreArgs
    exit $LASTEXITCODE
}

if ($isWf29) {
    $buildArgs = @("./dbuild.sh", "--board", $board, "--example", $example)
    if ($clean) { $buildArgs += "--clean" }
    if ($incremental) { $buildArgs += "--no-clean-build" }
} else {
    $buildArgs = @("./tools/bk", "build")
    if ($board) { $buildArgs += @("--board", $board) }
    if ($example) { $buildArgs += @("--example", $example) }
    if ($profile) { $buildArgs += @("--profile", $profile) }
    if ($clean) { $buildArgs += "--clean" }
    if ($incremental) { $buildArgs += "--no-clean-build" }
}

if ($isWf29) {
    . (Join-Path $PSScriptRoot "docker\compile-image.ps1")
    $runImage = Get-BkCompileImage $image
} else {
    $runImage = $image
}

$dockerArgs = @(
    "run", "--rm",
    "--user", $containerUser,
    "-e", "HOME=/tmp",
    "-e", "BK_IN_CONTAINER=1",
    "-e", "BK_BUILD_IMAGE_ID=$runImage",
    "-v", "${repoRoot}:/work/framework",
    "-v", "${buildVolume}:/work/framework/.build",
    "-v", "${gitconfigPath}:/tmp/.gitconfig:ro",
    "-w", "/work/framework"
)
if (-not [Console]::IsOutputRedirected) {
    $dockerArgs += "-t"
}
$dockerArgs += $runImage
if ($isWf29) {
    $dockerArgs += "bash"
} else {
    $dockerArgs += "python3"
}
$dockerArgs += $buildArgs

Write-Host "BK Windows Docker build: $($buildArgs -join ' ')"
# Hold the per-repository lock through verification and publication of the binary.
$lockPath = Join-Path $hostBuildDir "windows-build.lock"
$buildLock = [IO.File]::Open($lockPath, 'OpenOrCreate', 'ReadWrite', 'None')
try {
    & docker @dockerArgs
    if ($LASTEXITCODE -ne 0) { exit $LASTEXITCODE }
    $relArtifact = $null
    $volSource = $null
    if ($isWf29) {
        $relArtifact = ".build/bk7239n_wf29/work/project/$example/build/bk7239n/$example/package/all-app.bin"
        $volSource = "/bkbuild/bk7239n_wf29/work/project/$example/build/bk7239n/$example/package/all-app.bin"
    } elseif ($profile -eq "usb_4g_ecm" -or $board -or $example) {
        $targetChip = "bk7259"
        if ($board -like "bk7258*") { $targetChip = "bk7258" }
        $relArtifact = ".build/sdk/bk_avdk_smp/build/$targetChip/app/package/all-app.bin"
        $volSource = "/bkbuild/sdk/bk_avdk_smp/build/$targetChip/app/package/all-app.bin"
    } else {
        $effProfile = if ($profile) { $profile } else { "robot" }
        $projectName = if ($effProfile -eq "robot") { "beken_robot" } else { "app" }
        Write-Host ("Windows artifact: " + (Join-Path $repoRoot "external\bk_avdk_smp\build\bk7259\$projectName\package\all-app.bin"))
    }
    if ($relArtifact) {
        $destination = Join-Path $repoRoot $relArtifact
        $tempPath = "$destination.$([guid]::NewGuid().ToString('N')).tmp"
        $relativeTemp = $tempPath.Substring($repoRoot.TrimEnd('\').Length + 1).Replace('\', '/')
        [IO.Directory]::CreateDirectory([IO.Path]::GetDirectoryName($destination)) | Out-Null
        try {
            $copyArgs = @(
                "run", "--rm", "--user", $containerUser,
                "-v", "${repoRoot}:/work/framework",
                "-v", "${buildVolume}:/bkbuild:ro",
                "-w", "/work/framework", $runImage,
                "bash", "-ec", 'test -s "$1" && sha256sum "$1" && cp "$1" "$2"',
                "copy-firmware", $volSource, $relativeTemp
            )
            $sourceHash = (& docker @copyArgs | Out-String).Trim()
            if ($LASTEXITCODE -ne 0 -or $sourceHash -notmatch '(?m)^([0-9a-f]{64})\s') {
                throw "Firmware copy failed for $relArtifact."
            }
            $expected = $Matches[1]
            if ((Get-FileHash -LiteralPath $tempPath -Algorithm SHA256).Hash -ne $expected) {
                throw "Firmware checksum mismatch for $relArtifact."
            }
            if ([IO.File]::Exists($destination)) {
                [IO.File]::Replace($tempPath, $destination, [NullString]::Value)
            } else {
                [IO.File]::Move($tempPath, $destination)
            }
            Write-Host "Windows artifact: $destination (SHA-256 $expected)"
        } finally {
            if ([IO.File]::Exists($tempPath)) { [IO.File]::Delete($tempPath) }
        }
    }
} finally {
    $buildLock.Dispose()
}
exit 0
