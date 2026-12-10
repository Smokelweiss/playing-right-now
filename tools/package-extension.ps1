# Playing Right Now — build loadable browser extension folders.
#
# Chrome and Firefox require a single directory with manifest.json and all
# sources inside it, so this script copies the shared src/ next to each
# manifest.
#
#   powershell -ExecutionPolicy Bypass -File tools\package-extension.ps1

param(
    [string]$OutDir = "dist"
)

$ErrorActionPreference = "Stop"
$root = Split-Path -Parent $PSScriptRoot
$out = Join-Path $root $OutDir
New-Item -ItemType Directory -Path $out -Force | Out-Null

foreach ($target in @("chrome", "firefox")) {
    $dir = Join-Path $out "extension-$target"
    if (Test-Path $dir) { Remove-Item $dir -Recurse -Force }
    New-Item -ItemType Directory -Path (Join-Path $dir "src") -Force | Out-Null
    Copy-Item (Join-Path $root "extension\$target\manifest.json") (Join-Path $dir "manifest.json")
    Copy-Item (Join-Path $root "extension\src\*") (Join-Path $dir "src")
    Write-Host "Built $dir"
}
