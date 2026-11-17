param(
    [switch]$Trial,          # write into build\package-trial instead of build\release-2.0
    [string]$Exe,            # default: build\DeltaDownloader-2.0.0.exe
    [string]$Out,            # default: the project root
    [switch]$Force           # replace an existing Delta_Downloader_2.0.0.zip
)
# Builds Delta_Downloader_2.0.0.zip from a finished build (tests\package_release_2.py).
$ErrorActionPreference = 'Stop'
$projectRoot = Split-Path -Parent $MyInvocation.MyCommand.Path
Push-Location -LiteralPath $projectRoot
try {
    $pythonCommand = Get-Command python -ErrorAction Stop
    $arguments = @('tests/package_release_2.py')
    if($Trial) { $arguments += '--trial' }
    if($Exe) { $arguments += @('--exe', $Exe) }
    if($Force) { $arguments += '--force' }
    if($Out) { $arguments += @('--out', $Out) }
    $env:PYTHONIOENCODING = 'utf-8'
    & $pythonCommand.Source @arguments
    if($LASTEXITCODE -ne 0) { throw 'Release packaging failed' }
} finally { Pop-Location }
