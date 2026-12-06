param(
    [string]$OutDir = 'build'   # where the harnesses go; parallel workers give their own folder so shared binaries stay untouched
)
$ErrorActionPreference = 'Stop'
$projectRoot = Split-Path -Parent (Split-Path -Parent $MyInvocation.MyCommand.Path)
Push-Location -LiteralPath $projectRoot
try {
    $out = $OutDir.TrimEnd('/','\').Replace('\','/')
    New-Item -ItemType Directory -Force -Path $out, "$out/review-hardening" | Out-Null
    $compiler = (Get-Command gcc -ErrorAction Stop).Source
    # Engine-only harnesses leave the torrent module out (DD_NO_TORRENT). The engine reads saved browser options
    # with json.c and checks them with request.c, so both go with every engine build; stream jobs need hls.c and ytdlp.c.
    $baseFlags = @('-std=c11','-O2','-Wall','-Wextra','-Wno-unused-parameter','-DUNICODE','-D_UNICODE','-D_WIN32_WINNT=0x0A00','-DDD_NO_TORRENT','-static-libgcc')
    $engineSources = @('src/engine.c','src/hls.c','src/ytdlp.c','src/request.c','src/json.c')
    $engineLibraries = @('-lwinhttp','-lshell32','-lole32','-lshlwapi','-luuid','-lws2_32','-lbcrypt')
    foreach($entry in @(@('tests/engine_state_harness.c',"$out/engine-state-1.3.exe"),@('tests/ui_tick_worker_test.c',"$out/ui-tick-worker-1.3.exe"))) {
        & $compiler @baseFlags '-municode' $entry[0] @engineSources '-Isrc' '-o' $entry[1] @engineLibraries
        if($LASTEXITCODE -ne 0) { throw "Compilation failed: $($entry[0])" }
    }
    # review_engine_test.c includes engine.c itself.
    & $compiler @baseFlags '-municode' 'tests/review_engine_test.c' 'src/hls.c' 'src/ytdlp.c' 'src/request.c' 'src/json.c' '-Isrc' '-o' "$out/review-hardening/review-engine-test.exe" @engineLibraries
    if($LASTEXITCODE -ne 0) { throw 'Engine review harness compilation failed' }
    & $compiler @baseFlags '-municode' 'tests/features_test.c' 'src/features.c' '-o' "$out/features-test.exe" '-lwinhttp'
    if($LASTEXITCODE -ne 0) { throw 'List exchange harness compilation failed' }
    # Browser-request validator (src/request.c), the former native JSON test.
    & $compiler @baseFlags 'tests/native_json_test.c' 'src/request.c' 'src/json.c' '-Isrc' '-o' "$out/native-json-test.exe" '-lwinhttp'
    if($LASTEXITCODE -ne 0) { throw 'Request validator test compilation failed' }
    & $compiler @baseFlags 'tests/open_argument_test.c' '-o' "$out/open-argument-test.exe"
    if($LASTEXITCODE -ne 0) { throw 'Open-argument harness compilation failed' }
    # tests/transfer_rate_test.c belongs to the retired native interface (src/legacy-native-ui) and is no longer built.
    foreach($entry in @(@('tests/engine_harness.c',"$out/delta-cli.exe"),@('tests/configure_state.c',"$out/configure-state.exe"),@('tests/recovery_harness.c',"$out/delta-shell.exe"))) {
        & $compiler @baseFlags '-municode' $entry[0] @engineSources '-Isrc' '-o' $entry[1] @engineLibraries
        if($LASTEXITCODE -ne 0) { throw "Compilation failed: $($entry[0])" }
    }
    # Browser-request shell for tests/run_browser_requests.py; it includes engine.c itself.
    & $compiler @baseFlags '-municode' 'tests/browser_requests_harness.c' 'src/hls.c' 'src/ytdlp.c' 'src/request.c' 'src/json.c' '-Isrc' '-o' "$out/browser-requests-harness.exe" @engineLibraries
    if($LASTEXITCODE -ne 0) { throw 'Browser request harness compilation failed' }
    # Stream-job shell for tests/run_streams.py (HLS and yt-dlp page videos); it includes engine.c itself and runs the
    # real bridge (bridge.c with associations.c and features.c), the host's page messages stubbed.
    & $compiler @baseFlags '-municode' 'tests/streams_harness.c' 'src/bridge.c' 'src/associations.c' 'src/features.c' 'src/hls.c' 'src/ytdlp.c' 'src/request.c' 'src/json.c' '-Isrc' '-o' "$out/streams-harness.exe" @engineLibraries '-lcomdlg32' '-ladvapi32'
    if($LASTEXITCODE -ne 0) { throw 'Stream harness compilation failed' }
    Write-Host "Built current review validation harnesses in $out."
} finally { Pop-Location }
