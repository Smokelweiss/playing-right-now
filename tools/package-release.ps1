# Playing Right Now - complete Windows release set.
#
#   powershell -ExecutionPolicy Bypass -File tools\package-release.ps1 -BuildDir build
#
# Builds the plugin archive and the setup executable, then writes
#
#   dist\playing-right-now-<version>-windows-x64.zip
#   dist\playing-right-now-<version>-windows-x64-setup.exe
#   dist\SHA256SUMS.txt
#   dist\update-manifest.json
#
# Upload all four files to the GitHub release for tag v<version>.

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
$dist = Join-Path $root $OutDir
New-Item -ItemType Directory -Path $dist -Force | Out-Null

& powershell -ExecutionPolicy Bypass -File (Join-Path $PSScriptRoot "package.ps1") `
    -BuildDir $BuildDir -OutDir $OutDir -Configuration $Configuration
if ($LASTEXITCODE -ne 0) { throw "package.ps1 failed" }

& powershell -ExecutionPolicy Bypass -File (Join-Path $PSScriptRoot "package-installer.ps1") `
    -BuildDir $BuildDir -OutDir $OutDir -Configuration $Configuration
if ($LASTEXITCODE -ne 0) { throw "package-installer.ps1 failed" }

$assets = @(
    @{ file = "$name-$version-windows-x64.zip"; platform = "windows-x64" },
    @{ file = "$name-$version-windows-x64-setup.exe"; platform = "windows-x64-setup" }
)

$sha = New-Object System.Text.StringBuilder
$manifestAssets = @()
foreach ($asset in $assets) {
    $path = Join-Path $dist $asset.file
    if (-not (Test-Path $path)) { throw "missing release asset $($asset.file)" }
    $hash = (Get-FileHash $path -Algorithm SHA256).Hash.ToLowerInvariant()
    [void]$sha.AppendLine("$hash  $($asset.file)")
    $manifestAssets += [ordered]@{
        platform = $asset.platform
        url      = "https://github.com/Smokelweiss/playing-right-now/releases/download/v$version/$($asset.file)"
        sha256   = $hash
    }
}

$sums = Join-Path $dist "SHA256SUMS.txt"
[System.IO.File]::WriteAllText($sums, $sha.ToString().TrimEnd() + "`n", (New-Object System.Text.UTF8Encoding $false))
Write-Host "Created $sums"

$manifest = [ordered]@{
    name     = $name
    version  = $version
    released = (Get-Date).ToString("yyyy-MM-dd")
    assets   = $manifestAssets
}
$assetBlocks = foreach ($asset in $manifestAssets) {
    @"
    {
      "platform": "$($asset.platform)",
      "url": "$($asset.url)",
      "sha256": "$($asset.sha256)"
    }
"@.TrimEnd()
}
$manifestText = @"
{
  "name": "$($manifest.name)",
  "version": "$($manifest.version)",
  "released": "$($manifest.released)",
  "assets": [
$($assetBlocks -join ",`n")
  ]
}
"@
$json = (Join-Path $dist "update-manifest.json")
[System.IO.File]::WriteAllText($json, $manifestText + "`n", (New-Object System.Text.UTF8Encoding $false))
Write-Host "Created $json"
