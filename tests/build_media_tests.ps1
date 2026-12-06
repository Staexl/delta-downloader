param(
    [switch]$Run,            # also run every media suite (all loopback; nothing opens a window)
    [switch]$NoEngineCheck   # skip compiling the application sources together with the media modules
)
# Builds the media worker's tests into build\grab-media\: hls-test.exe (src\hls.c), ytdlp-test.exe (src\ytdlp.c)
# and ytdlp-stub.exe (a stand-in for yt-dlp). Then compiles src\hls.c and src\ytdlp.c with the project's flags
# and -Werror, compiles every current application source with the same flags and links them all into a
# throwaway build\grab-media\obj\link-check.exe, which proves the modules fit the engine without warnings or
# symbol clashes. Test files go to tests\runs\grab-media-*; each suite removes its folder when it passes.
$ErrorActionPreference = 'Stop'
$projectRoot = Split-Path -Parent (Split-Path -Parent $MyInvocation.MyCommand.Path)
Push-Location -LiteralPath $projectRoot
try {
    $out = 'build/grab-media'
    New-Item -ItemType Directory -Force -Path $out, "$out/obj", "$out/obj/app" | Out-Null
    $compiler = (Get-Command gcc -ErrorAction Stop).Source
    $flags = @('-std=c11','-O2','-g','-Wall','-Wextra','-Wno-unused-parameter','-DUNICODE','-D_UNICODE','-D_WIN32_WINNT=0x0A00','-municode','-static-libgcc')
    $engineLibs = @('-lwinhttp','-lshell32','-lole32','-lshlwapi','-luuid','-lws2_32','-lbcrypt')

    & $compiler @flags 'tests/hls_test.c' 'src/hls.c' '-o' "$out/hls-test.exe" '-lbcrypt' '-lwinhttp'
    if($LASTEXITCODE -ne 0) { throw 'hls-test compilation failed' }
    & $compiler @flags 'tests/ytdlp_test.c' 'src/ytdlp.c' '-o' "$out/ytdlp-test.exe" '-lshell32'
    if($LASTEXITCODE -ne 0) { throw 'ytdlp-test compilation failed' }
    & $compiler @flags 'tests/ytdlp_stub.c' '-o' "$out/ytdlp-stub.exe"
    if($LASTEXITCODE -ne 0) { throw 'ytdlp-stub compilation failed' }
    Write-Host "Built hls-test.exe, ytdlp-test.exe and ytdlp-stub.exe in $out"

    if(-not $NoEngineCheck) {
        foreach($module in 'hls','ytdlp') {
            & $compiler @flags '-Werror' '-c' "src/$module.c" '-o' "$out/obj/$module.o"
            if($LASTEXITCODE -ne 0) { throw "src/$module.c is not warning-free with the project's flags" }
        }
        $include = @('-Isrc','-Ithird_party/webview2/sdk/build/native/include')
        $sources = @(Get-ChildItem 'src/*.c' | Where-Object { $_.Name -ne 'hls.c' -and $_.Name -ne 'ytdlp.c' }) + @(Get-ChildItem 'src/torrent/*.c')
        $objects = New-Object System.Collections.Generic.List[string]
        foreach($source in $sources) {
            $prefix = if($source.Directory.Name -eq 'torrent') { 'torrent-' } else { '' }
            $object = "$out/obj/app/$prefix$($source.BaseName).o"
            & $compiler @flags @include '-c' $source.FullName '-o' $object
            if($LASTEXITCODE -ne 0) { throw "Application source failed to compile: $($source.Name)" }
            $objects.Add($object)
        }
        & $compiler @flags '-mwindows' @objects "$out/obj/hls.o" "$out/obj/ytdlp.o" '-o' "$out/obj/link-check.exe" @engineLibs '-lcomctl32' '-lcomdlg32' '-luxtheme' '-lgdi32' '-ldwmapi' '-ladvapi32' '-liphlpapi' '-lm'
        if($LASTEXITCODE -ne 0) { throw 'Link check failed' }
        Write-Host "Compile check: hls.c and ytdlp.c warning-free (-Werror); linked with $($objects.Count) application sources into $out/obj/link-check.exe (never run)."
    }

    if($Run) {
        $env:PYTHONIOENCODING = 'utf-8'
        & "$out/hls-test.exe"
        if($LASTEXITCODE -ne 0) { throw 'hls-test failed' }
        & "$out/ytdlp-test.exe"
        if($LASTEXITCODE -ne 0) { throw 'ytdlp-test failed' }
        & python 'tests/hls_fixture.py' '--self-check'
        if($LASTEXITCODE -ne 0) { throw 'hls_fixture self-check failed' }
        & python 'tests/hls_fixture.py' '--run' "$out/hls-test.exe"
        if($LASTEXITCODE -ne 0) { throw 'hls-test against the fixture failed' }
        $cookies = "tests/runs/grab-media-cookies-$PID.txt"
        New-Item -ItemType Directory -Force -Path 'tests/runs' | Out-Null
        & "$out/ytdlp-test.exe" '--write-cookies' $cookies
        if($LASTEXITCODE -ne 0) { throw 'Could not write the sample cookies file' }
        & python 'tests/hls_fixture.py' '--check-cookies' $cookies
        $cookieExit = $LASTEXITCODE
        Remove-Item -LiteralPath $cookies -ErrorAction SilentlyContinue
        if($cookieExit -ne 0) { throw 'cookies.txt check failed' }
        Write-Host 'All media suites passed.'
    }
} finally { Pop-Location }
