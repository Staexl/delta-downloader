$ErrorActionPreference = 'Stop'
$projectRoot = Split-Path -Parent (Split-Path -Parent $MyInvocation.MyCommand.Path)
Push-Location -LiteralPath $projectRoot
try {
    New-Item -ItemType Directory -Force -Path 'build/review-hardening' | Out-Null
    $compiler = (Get-Command gcc -ErrorAction Stop).Source
    # Engine-only harnesses leave the torrent module out (DD_NO_TORRENT).
    $baseFlags = @('-std=c11','-O2','-Wall','-Wextra','-Wno-unused-parameter','-DUNICODE','-D_UNICODE','-D_WIN32_WINNT=0x0A00','-DDD_NO_TORRENT','-static-libgcc')
    $engineLibraries = @('-lwinhttp','-lshell32','-lole32','-lshlwapi','-luuid','-lws2_32','-lbcrypt')
    foreach($entry in @(@('tests/engine_state_harness.c','build/engine-state-1.3.exe'),@('tests/ui_tick_worker_test.c','build/ui-tick-worker-1.3.exe'))) {
        & $compiler @baseFlags '-municode' $entry[0] 'src/engine.c' '-Isrc' '-o' $entry[1] @engineLibraries
        if($LASTEXITCODE -ne 0) { throw "Compilation failed: $($entry[0])" }
    }
    & $compiler @baseFlags '-municode' 'tests/review_engine_test.c' '-o' 'build/review-hardening/review-engine-test.exe' @engineLibraries
    if($LASTEXITCODE -ne 0) { throw 'Engine review harness compilation failed' }
    & $compiler @baseFlags '-municode' 'tests/features_test.c' 'src/features.c' '-o' 'build/features-test.exe' '-lwinhttp'
    if($LASTEXITCODE -ne 0) { throw 'List exchange harness compilation failed' }
    & $compiler @baseFlags 'tests/native_json_test.c' '-o' 'build/native-json-test.exe'
    if($LASTEXITCODE -ne 0) { throw 'Native JSON harness compilation failed' }
    & $compiler @baseFlags 'tests/open_argument_test.c' '-o' 'build/open-argument-test.exe'
    if($LASTEXITCODE -ne 0) { throw 'Open-argument harness compilation failed' }
    # tests/transfer_rate_test.c belongs to the retired native interface (src/legacy-native-ui) and is no longer built.
    foreach($entry in @(@('tests/engine_harness.c','build/delta-cli.exe'),@('tests/configure_state.c','build/configure-state.exe'),@('tests/recovery_harness.c','build/delta-shell.exe'))) {
        & $compiler @baseFlags '-municode' $entry[0] 'src/engine.c' '-Isrc' '-o' $entry[1] @engineLibraries
        if($LASTEXITCODE -ne 0) { throw "Compilation failed: $($entry[0])" }
    }
    Write-Host 'Built current review validation harnesses.'
} finally { Pop-Location }
