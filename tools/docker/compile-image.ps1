# SPDX-License-Identifier: Apache-2.0
# Docker resolves the local base image and caches unchanged Dockerfile layers.
function Get-BkCompileImage([string]$BaseImage) {
    $tag = if ($BaseImage -match ':([^:/]+)$') { $Matches[1] } else { "latest" }
    $name = "bk-open-framework/armino-idk-deps:$tag"
    $dockerfile = Join-Path $PSScriptRoot "Dockerfile.armino-idk-deps"
    # A timestamped BuildKit attestation changes the ID of an otherwise identical local image.
    $previous = $env:BUILDX_NO_DEFAULT_ATTESTATIONS
    try {
        $env:BUILDX_NO_DEFAULT_ATTESTATIONS = "1"
        $rawId = & docker build -q -t $name --build-arg "BASE_IMAGE=$BaseImage" -f $dockerfile $PSScriptRoot
    } finally {
        $env:BUILDX_NO_DEFAULT_ATTESTATIONS = $previous
    }
    $id = (($rawId | Select-Object -Last 1) -as [string]).Trim()
    if ($LASTEXITCODE -ne 0 -or $id -notmatch '^sha256:[a-f0-9]{64}$') {
        throw "Failed to resolve compile image for $BaseImage."
    }
    return $id
}
