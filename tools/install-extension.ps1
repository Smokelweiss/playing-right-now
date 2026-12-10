# Playing Right Now — register the browser extension native messaging host.
#
# Chrome and Edge identify an unpacked extension by an ID shown on the
# extensions page (chrome://extensions or edge://extensions). Firefox uses a
# fixed id, so no ID is needed there.
#
#   powershell -ExecutionPolicy Bypass -File tools\install-extension.ps1 `
#       -Browser chrome -ExtensionId <id from chrome://extensions>
#
# Run without -Uninstall to register, with -Uninstall to remove.

param(
    [ValidateSet("chrome", "edge", "firefox", "all")]
    [string]$Browser = "chrome",
    [string]$ExtensionId = "",
    [string]$FirefoxExtensionId = "playing-right-now@smokelweiss.com",
    [string]$HostPath = "",
    [string]$PluginRoot = "C:\ProgramData\obs-studio\plugins\playing-right-now",
    [switch]$Uninstall
)

$ErrorActionPreference = "Stop"

$name = "com.smokelweiss.playing_right_now"
$root = Split-Path -Parent $PSScriptRoot
$templateDir = Join-Path $root "extension\native-messaging"
$manifestDir = Join-Path $env:LOCALAPPDATA "playing-right-now\native-messaging"

if (-not $HostPath) {
    $HostPath = Join-Path $PluginRoot "playing-right-now-host.exe"
}
if (-not (Test-Path $HostPath)) {
    throw "native host not found: $HostPath (install the plugin first or pass -HostPath)"
}

function Write-Manifest([string]$templateName, [string]$target, [string]$originId) {
    $text = Get-Content (Join-Path $templateDir $templateName) -Raw
    $escapedHost = $HostPath.Replace("\", "\\")
    $text = $text.Replace("__HOST_PATH__", $escapedHost)
    if ($originId) {
        $text = $text.Replace("__EXTENSION_ID__", $originId)
    }
    # Round-trip through the JSON parser so an invalid id cannot produce a
    # corrupt manifest.
    $null = $text | ConvertFrom-Json
    New-Item -ItemType Directory -Path $manifestDir -Force | Out-Null
    $path = Join-Path $manifestDir $target
    Set-Content -Path $path -Value $text -Encoding UTF8
    return $path
}

function Register-Chromium([string]$registryRoot) {
    if (-not $ExtensionId) {
        throw "ExtensionId is required for Chrome/Edge: open chrome://extensions, enable Developer mode, and copy the extension ID."
    }
    $manifest = Write-Manifest "chrome-host.json.in" "$name.json" $ExtensionId
    $key = "$registryRoot\NativeMessagingHosts\$name"
    if ($Uninstall) {
        Remove-Item -Path $key -Recurse -Force -ErrorAction SilentlyContinue
        Write-Host "removed $key"
    } else {
        New-Item -Path $key -Force | Out-Null
        Set-ItemProperty -Path $key -Name "(default)" -Value $manifest
        Write-Host "registered $manifest at $key"
    }
}

function Register-Firefox() {
    $manifest = Write-Manifest "firefox-host.json.in" "$name.json" ""
    $targetDir = Join-Path $env:APPDATA "Mozilla\NativeMessagingHosts"
    $target = Join-Path $targetDir "$name.json"
    if ($Uninstall) {
        Remove-Item $target -Force -ErrorAction SilentlyContinue
        Write-Host "removed $target"
        return
    }
    New-Item -ItemType Directory -Path $targetDir -Force | Out-Null
    Copy-Item $manifest $target -Force
    Write-Host "registered $target"
}

switch ($Browser) {
    "chrome" { Register-Chromium "HKCU:\Software\Google\Chrome" }
    "edge" { Register-Chromium "HKCU:\Software\Microsoft\Edge" }
    "firefox" { Register-Firefox }
    "all" {
        Register-Chromium "HKCU:\Software\Google\Chrome"
        Register-Chromium "HKCU:\Software\Microsoft\Edge"
        Register-Firefox
    }
}

Write-Host ""
Write-Host "Restart the browser, then open the extension popup or a media page."
Write-Host "State file:"
Write-Host "  $env:LOCALAPPDATA\playing-right-now\extension-state.json"
