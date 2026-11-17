<#
.SYNOPSIS
Connects the Delta Downloader browser extension (Chrome and Edge) to the Delta app, for the current user.

.DESCRIPTION
Writes exactly two things:
  1. browser-extension\com.delta.downloader.json, the native messaging host manifest (name, path to the Delta
     executable, and the extension origin that may talk to it).
  2. Two per-user registry keys whose default value is the path of that manifest file:
       HKCU\Software\Google\Chrome\NativeMessagingHosts\com.delta.downloader
       HKCU\Software\Microsoft\Edge\NativeMessagingHosts\com.delta.downloader
No administrator access, nothing in HKLM, no browser setting is changed. -Uninstall removes those keys and the file.
-DryRun prints what would be written or removed and changes nothing.

.EXAMPLE
./install-browser.ps1 -ExtensionId abcdefghijklmnopabcdefghijklmnop
./install-browser.ps1 -ExtensionId abcdefghijklmnopabcdefghijklmnop -DryRun
./install-browser.ps1 -Uninstall
#>
[CmdletBinding(DefaultParameterSetName = 'Install')]
param(
    [Parameter(Mandatory = $true, ParameterSetName = 'Install')][ValidatePattern('^[a-p]{32}$')][string[]]$ExtensionId,
    [Parameter(Mandatory = $true, ParameterSetName = 'Remove')][switch]$Uninstall,
    # The Delta executable the browser should start. Default: submission\DeltaDownloader.exe next to this script.
    [Parameter(ParameterSetName = 'Install')][string]$ExePath,
    [switch]$DryRun
)
$ErrorActionPreference = 'Stop'
$projectRoot = Split-Path -Parent $MyInvocation.MyCommand.Path
$hostName = 'com.delta.downloader'
$manifestPath = Join-Path $projectRoot 'browser-extension\com.delta.downloader.json'
$keys = @(
    "HKCU:\Software\Google\Chrome\NativeMessagingHosts\$hostName",
    "HKCU:\Software\Microsoft\Edge\NativeMessagingHosts\$hostName"
)

if ($Uninstall) {
    foreach ($key in $keys) {
        if ($DryRun) { Write-Host "[dry run] would remove registry key $key" }
        elseif (Test-Path -LiteralPath $key) { Remove-Item -LiteralPath $key; Write-Host "Removed $key" }
    }
    if ($DryRun) { Write-Host "[dry run] would delete $manifestPath" }
    elseif (Test-Path -LiteralPath $manifestPath) { Remove-Item -LiteralPath $manifestPath; Write-Host "Deleted $manifestPath" }
    if (-not $DryRun) { Write-Host 'Delta browser host registration removed. Remove the extension itself on the browser''s extensions page.' }
    return
}

if (-not $ExePath) { $ExePath = Join-Path $projectRoot 'submission\DeltaDownloader.exe' }
if (-not (Test-Path -LiteralPath $ExePath)) { throw "Delta was not found at $ExePath. Build it or pass -ExePath <path to DeltaDownloader.exe>." }
$exe = (Resolve-Path -LiteralPath $ExePath).Path
$origins = @($ExtensionId | ForEach-Object { "chrome-extension://$_/" })
$manifest = [ordered]@{
    name            = $hostName
    description     = 'Delta Downloader native link handoff'
    path            = $exe
    type            = 'stdio'
    allowed_origins = $origins
}
$json = $manifest | ConvertTo-Json

if ($DryRun) {
    Write-Host '[dry run] nothing is written.'
    Write-Host "[dry run] would write $manifestPath :"
    Write-Host $json
    foreach ($key in $keys) { Write-Host "[dry run] would set the default value of $key to $manifestPath" }
    return
}
[System.IO.File]::WriteAllText($manifestPath, $json, (New-Object System.Text.UTF8Encoding($false)))
foreach ($key in $keys) { New-Item -Path $key -Force | Out-Null; Set-Item -LiteralPath $key -Value $manifestPath }
Write-Host 'Delta is connected to this extension for Chrome and Edge (current user). No administrator access was needed.'
Write-Host "Manifest: $manifestPath"
Write-Host "Delta:    $exe"
