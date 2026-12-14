# Playing Right Now - Windows setup executable for the OBS Studio plugin.
#
#   powershell -ExecutionPolicy Bypass -File tools\package-installer.ps1 -BuildDir build
#
# Stages the plugin with `cmake --install` (same layout as the release archive)
# and compiles tools\installer.iss with Inno Setup 6, producing
#
#   dist/playing-right-now-<version>-windows-x64-setup.exe

param(
    [string]$BuildDir = "build",
    [string]$OutDir = "dist",
    [string]$Configuration = "RelWithDebInfo",
    [string]$Iscc = ""
)

$ErrorActionPreference = "Stop"

$root = Split-Path -Parent $PSScriptRoot
$spec = Get-Content (Join-Path $root "buildspec.json") -Raw | ConvertFrom-Json
$version = $spec.version
$name = "playing-right-now"

if (-not $Iscc) {
    $candidates = @(
        (Join-Path $env:LOCALAPPDATA "Programs\Inno Setup 6\ISCC.exe"),
        "C:\Program Files (x86)\Inno Setup 6\ISCC.exe",
        "C:\Program Files\Inno Setup 6\ISCC.exe"
    )
    $Iscc = $candidates | Where-Object { Test-Path $_ } | Select-Object -First 1
}
if (-not $Iscc -or -not (Test-Path $Iscc)) {
    throw "Inno Setup 6 (ISCC.exe) not found; install it or pass -Iscc <path>"
}

# Inno wants a 4-part numeric file version; buildspec carries a plain semver.
$infoVersion = ($version -split '-')[0]
while (($infoVersion -split '\.').Count -lt 4) { $infoVersion += ".0" }

$dist = Join-Path $root $OutDir
New-Item -ItemType Directory -Path $dist -Force | Out-Null

$stage = Join-Path $env:TEMP ("prn-installer-" + [guid]::NewGuid().ToString("N"))
$pluginDir = Join-Path $stage $name
New-Item -ItemType Directory -Path $pluginDir -Force | Out-Null

try {
    cmake --install (Join-Path $root $BuildDir) --prefix $pluginDir --config $Configuration
    if ($LASTEXITCODE -ne 0) { throw "cmake --install failed" }

    $required = @(
        "playing-right-now.dll",
        "playing-right-now-host.exe",
        "playing-right-now-lookup.exe",
        "data\locale\en-US.ini",
        "data\themes\default\index.html"
    )
    foreach ($file in $required) {
        if (-not (Test-Path (Join-Path $pluginDir $file))) { throw "staging is missing $file" }
    }

    $setup = Join-Path $dist "$name-$version-windows-x64-setup.exe"
    if (Test-Path $setup) { Remove-Item $setup -Force }

    $defines = @(
        "/DStageDir=$stage",
        "/DOutDir=$dist",
        "/DAppVersion=$version",
        "/DVersionInfo=$infoVersion",
        "/DSourceRoot=$root"
    )
    & $Iscc @defines (Join-Path $PSScriptRoot "installer.iss")
    if ($LASTEXITCODE -ne 0) { throw "ISCC failed" }

    if (-not (Test-Path $setup)) { throw "ISCC produced no setup executable" }
    Write-Host "Created $setup"
}
finally {
    if (Test-Path $stage) { Remove-Item $stage -Recurse -Force }
}
