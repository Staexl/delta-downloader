# Builds build\torrent-cli.exe (harness) and build\torrent-fuzz.exe (parser fuzzer) from src\torrent\*.c.
# -OutDir puts them elsewhere, so parallel workers leave the shared binaries in build\ untouched.
param([string]$OutDir = 'build')
$ErrorActionPreference = 'Stop'
$root = Split-Path -Parent $PSScriptRoot
Set-Location $root
New-Item -ItemType Directory -Force -Path $OutDir | Out-Null

$flags = @('-std=c11', '-O2', '-g', '-Wall', '-Wextra', '-Wno-unused-parameter',
           '-DUNICODE', '-D_UNICODE', '-D_WIN32_WINNT=0x0A00', '-municode')
$libs = @('-lws2_32', '-lwinhttp', '-lbcrypt', '-lshlwapi', '-liphlpapi', '-static-libgcc')
$sources = Get-ChildItem -Path 'src\torrent' -Filter '*.c' | ForEach-Object { $_.FullName }

function Build-Target($output, $mainSource) {
    $arguments = $flags + @('-o', $output, $mainSource) + $sources + $libs
    & gcc @arguments
    if ($LASTEXITCODE -ne 0) { throw "build of $output failed" }
    Write-Host "built $output"
}

Build-Target (Join-Path $OutDir 'torrent-cli.exe') 'tests\torrent_harness.c'
if (Test-Path 'tests\torrent_fuzz.c') {
    Build-Target (Join-Path $OutDir 'torrent-fuzz.exe') 'tests\torrent_fuzz.c'
}
