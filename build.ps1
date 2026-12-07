param(
    [switch]$Debug,
    [switch]$Dev,        # do not embed the interface: the executable loads ui\ from the folder above it
    [switch]$Publish,    # also copy the result to submission\DeltaDownloader.exe (the previous one is kept in build\previous-release)
    [string]$OutputPath = 'build/DeltaDownloader-2.3.0.exe',
    [string]$WorkDir = 'build'   # intermediates and test harnesses go here; give parallel builds their own folder
)
# Builds Delta Downloader 2.1: the C engine (HTTP, mirrors, BitTorrent, HLS streams, yt-dlp page videos), the WebView2 host and,
# unless -Dev is given, the whole interface and WebView2Loader.dll embedded as resources, so the
# result is one portable executable.
$ErrorActionPreference = 'Stop'
$projectRoot = Split-Path -Parent $MyInvocation.MyCommand.Path
Push-Location -LiteralPath $projectRoot
try {
    New-Item -ItemType Directory -Force -Path 'build', $WorkDir | Out-Null
    $work = $WorkDir.TrimEnd('/','\').Replace('\','/')
    $sourceRc = (Join-Path $projectRoot 'src/app.rc').Replace('\','/')
    $compiler = (Get-Command gcc -ErrorAction Stop).Source
    $optimization = if($Debug) { '-O0' } else { '-O2' }
    $flags = @('-std=c11',$optimization,'-g','-Wall','-Wextra','-Wno-unused-parameter','-DUNICODE','-D_UNICODE','-D_WIN32_WINNT=0x0A00','-municode','-static-libgcc')
    $include = @('-Isrc','-Ithird_party/webview2/sdk/build/native/include')
    $engineLibs = @('-lwinhttp','-lshell32','-lole32','-lshlwapi','-luuid','-lws2_32','-lbcrypt')
    $loader = 'third_party/webview2/sdk/build/native/x64/WebView2Loader.dll'
    if(-not (Test-Path -LiteralPath $loader)) { throw "Missing $loader (Microsoft.Web.WebView2 SDK package)" }

    # Resource script: version/icon/manifest from src/app.rc, plus the embedded interface.
    $ascii = New-Object System.Text.ASCIIEncoding
    $resourceLines = New-Object System.Collections.Generic.List[string]
    $resourceLines.Add("#include `"$sourceRc`"")
    if(-not $Dev) {
        $uiRoot = (Resolve-Path -LiteralPath 'ui').Path
        $manifest = New-Object System.Text.StringBuilder
        $id = 300
        # js/mock.js is the simulated engine for browser previews; the app never loads it.
        Get-ChildItem -LiteralPath $uiRoot -Recurse -File | Where-Object { $_.Name -ne 'mock.js' } | Sort-Object FullName | ForEach-Object {
            $relative = $_.FullName.Substring($uiRoot.Length + 1).Replace('\','/')
            $resourceLines.Add("$id RCDATA `"ui/$relative`"")
            [void]$manifest.Append("$id`t$relative`n")
            $id++
        }
        [System.IO.File]::WriteAllText((Join-Path $projectRoot "$work/ui-manifest.txt"), $manifest.ToString(), $ascii)
        $resourceLines.Add("299 RCDATA `"$work/ui-manifest.txt`"")
        $resourceLines.Add("250 RCDATA `"$loader`"")
    }
    [System.IO.File]::WriteAllLines((Join-Path $projectRoot "$work/app-full.rc"), $resourceLines, $ascii)
    & windres '-Isrc' "$work/app-full.rc" '-O' 'coff' '-o' "$work/app.res"
    if($LASTEXITCODE -ne 0) { throw 'Resource compilation failed' }

    $torrent = Get-ChildItem 'src/torrent/*.c' | ForEach-Object { $_.FullName }
    & $compiler @flags @include '-mwindows' 'src/main.c' 'src/host.c' 'src/bridge.c' 'src/associations.c' 'src/json.c' 'src/request.c' 'src/engine.c' 'src/hls.c' 'src/ytdlp.c' 'src/features.c' @torrent "$work/app.res" '-o' $OutputPath @engineLibs '-lcomctl32' '-lcomdlg32' '-luxtheme' '-lgdi32' '-ldwmapi' '-ladvapi32' '-liphlpapi' '-lm'
    if($LASTEXITCODE -ne 0) { throw 'Application compilation failed' }
    if($Dev) { Copy-Item $loader (Join-Path (Split-Path -Parent $OutputPath) 'WebView2Loader.dll') -Force }

    # Engine-only harnesses leave the torrent module out. The engine reads saved browser options with
    # json.c and checks them with request.c; stream jobs need hls.c and ytdlp.c.
    foreach($entry in @(@('tests/engine_harness.c',"$work/delta-cli.exe"),@('tests/configure_state.c',"$work/configure-state.exe"),@('tests/recovery_harness.c',"$work/delta-shell.exe"))) {
        & $compiler @flags '-DDD_NO_TORRENT' $entry[0] 'src/engine.c' 'src/hls.c' 'src/ytdlp.c' 'src/request.c' 'src/json.c' '-Isrc' '-o' $entry[1] @engineLibs
        if($LASTEXITCODE -ne 0) { throw "Harness compilation failed: $($entry[0])" }
    }

    if($Publish) {
        New-Item -ItemType Directory -Force -Path 'submission','build/previous-release' | Out-Null
        $published = 'submission/DeltaDownloader.exe'
        if(Test-Path -LiteralPath $published) {
            $version = (Get-Item -LiteralPath $published).VersionInfo.FileVersion
            if(-not $version) { $version = 'unknown' }
            $backup = "build/previous-release/DeltaDownloader-$version.exe"
            if(-not (Test-Path -LiteralPath $backup)) { Copy-Item -LiteralPath $published -Destination $backup }
        }
        Copy-Item -LiteralPath $OutputPath -Destination $published -Force
        Write-Host "Published $published"
    }
    Write-Host "Built $OutputPath, plus delta-cli.exe, configure-state.exe and delta-shell.exe in $work"
} finally { Pop-Location }
