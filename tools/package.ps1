# Playing Right Now — Windows release archive.
#
#   powershell -ExecutionPolicy Bypass -File tools\package.ps1 -BuildDir build
#
# Produces dist/playing-right-now-<version>-windows-x64.zip containing the
# plugin folder exactly as it must be dropped into
# C:\ProgramData\obs-studio\plugins\.

param(
    [string]$BuildDir = "build",
    [string]$OutDir = "dist",
    [string]$Configuration = "RelWithDebInfo"
)

$ErrorActionPreference = "Stop"

$root = Split-Path -Parent $PSScriptRoot
$spec = Get-Content (Join-Path $root "buildspec.json") -Raw | ConvertFrom-Json
$version = $spec.version
$name = "playing-right-now"

$stage = Join-Path $env:TEMP ("prn-package-" + [guid]::NewGuid().ToString("N"))
$pluginDir = Join-Path $stage $name
New-Item -ItemType Directory -Path $pluginDir -Force | Out-Null

try {
    cmake --install (Join-Path $root $BuildDir) --prefix $pluginDir --config $Configuration
    if ($LASTEXITCODE -ne 0) { throw "cmake --install failed" }

    $dll = Join-Path $pluginDir "playing-right-now.dll"
    if (-not (Test-Path $dll)) { throw "install produced no plugin DLL" }

    $dist = Join-Path $root $OutDir
    New-Item -ItemType Directory -Path $dist -Force | Out-Null
    $zip = Join-Path $dist "$name-$version-windows-x64.zip"
    if (Test-Path $zip) { Remove-Item $zip -Force }

    Compress-Archive -Path $pluginDir -DestinationPath $zip -CompressionLevel Optimal
    Write-Host "Created $zip"
}
finally {
    if (Test-Path $stage) { Remove-Item $stage -Recurse -Force }
}
