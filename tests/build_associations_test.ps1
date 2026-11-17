# Builds build\associations-test.exe: unit test for src\associations.c. The test redirects
# HKEY_CURRENT_USER and HKEY_LOCAL_MACHINE to a sandbox key, so it never touches real settings.
$ErrorActionPreference = 'Stop'
$root = Split-Path -Parent $PSScriptRoot
Set-Location $root
New-Item -ItemType Directory -Force -Path 'build' | Out-Null

$flags = @('-std=c11', '-O2', '-g', '-Wall', '-Wextra', '-Wno-unused-parameter',
           '-DUNICODE', '-D_UNICODE', '-D_WIN32_WINNT=0x0A00', '-municode', '-Isrc')
$arguments = $flags + @('-o', 'build\associations-test.exe', 'tests\associations_test.c', 'src\associations.c',
                        '-lshlwapi', '-lshell32', '-ladvapi32', '-static-libgcc')
& gcc @arguments
if ($LASTEXITCODE -ne 0) { throw 'build of build\associations-test.exe failed' }
Write-Host 'built build\associations-test.exe'
