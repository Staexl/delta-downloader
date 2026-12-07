"""Build Delta_Downloader_<version>.zip from a finished 2.x build (the version comes from src/delta.h).

    python tests/package_release_2.py [--exe PATH] [--out DIR] [--force] [--trial]

Contents (as for 1.3.0: the exe next to the source and the test harnesses): DeltaDownloader.exe, the
documents, src, ui, assets, browser-extension, the build scripts, the tests for the "How to verify" list,
the minimum of the WebView2 SDK needed to build, evidence/release-2.0 and release-2.1 and SHA256-MANIFEST.json, which lists
the SHA-256 of everything else in the zip.

The default output folder is the project root. An existing zip there is only replaced with --force.
--trial writes into build/package-trial instead. The script never writes into submission or evidence.
"""
import argparse
import ctypes
import json
import re
import sys
from ctypes import wintypes
from hashlib import sha256
from pathlib import Path
from zipfile import ZIP_DEFLATED, ZipFile, ZipInfo

root = Path(__file__).resolve().parents[1]
VERSION = re.search(r'#define DD_VERSION_TEXT "([^"]+)"', (root / 'src' / 'delta.h').read_text(encoding='utf-8')).group(1)
FIXED_FILES = [
    'README.md', 'PRODUCT.md', 'DESIGN.md', 'build.ps1', 'package.ps1', 'install-browser.ps1',
    'docs/RELEASE_NOTES.md', 'docs/BROWSER_SETUP.md', 'docs/TORRENT.md', 'docs/MOTION.md',
    'third_party/webview2/sdk/build/native/x64/WebView2Loader.dll',
    'third_party/webview2/sdk/LICENSE.txt', 'third_party/webview2/sdk/NOTICE.txt',
]
TEST_FILES = [
    'engine_harness.c', 'engine_state_harness.c', 'configure_state.c', 'recovery_harness.c', 'review_engine_test.c',
    'features_test.c', 'transfer_rate_test.c', 'ui_tick_worker_test.c', 'native_json_test.c', 'open_argument_test.c',
    'associations_test.c', 'torrent_harness.c', 'torrent_fuzz.c',
    'http_fixture.py', 'recovery_fixture.py', 'torrent_fixture.py',
    'run_integration.py', 'run_state_regression.py', 'run_review_engine.py', 'run_recovery.py', 'run_torrent.py',
    'run_native_host.py', 'run_open_mode.py', 'run_https.py', 'run_review_concurrency.py', 'capture_ui.mjs',
    'build_review_tests.ps1', 'build_torrent_tests.ps1', 'build_associations_test.ps1', 'package_release_2.py',
    # 2.1: browser requests, streams and video pages
    'browser_requests_harness.c', 'run_browser_requests.py', 'streams_harness.c', 'run_streams.py', 'hls_test.c', 'ytdlp_test.c',
    'ytdlp_stub.c', 'hls_fixture.py', 'build_media_tests.ps1',
    # 2.3: choosing a torrent's files first
    'torrent_choose_test.c', 'run_torrent_choose.py',
]
TREES = ['src', 'ui', 'assets', 'browser-extension', 'tests/app', 'tests/browser', 'third_party/webview2/sdk/build/native/include']   # tests/app may not exist
EVIDENCE_SUFFIXES = {'.json', '.md', '.log', '.png', '.jpg', '.txt'}
SKIP_NAMES = {'com.delta.downloader.json'}   # generated per machine by install-browser.ps1
SKIP_SUFFIXES = {'.o', '.pyc', '.exe', '.obj', '.res'}
SKIP_DIRS = {'__pycache__', 'runs', 'build'}


def fail(message):
    print('package_release_2: ' + message, file=sys.stderr)
    sys.exit(1)


def file_version(path):
    """Return the four-part FILEVERSION of a PE file as a tuple, or None."""
    version = ctypes.WinDLL('version', use_last_error=True)
    version.GetFileVersionInfoSizeW.argtypes = [wintypes.LPCWSTR, ctypes.POINTER(wintypes.DWORD)]
    version.GetFileVersionInfoSizeW.restype = wintypes.DWORD
    version.GetFileVersionInfoW.argtypes = [wintypes.LPCWSTR, wintypes.DWORD, wintypes.DWORD, ctypes.c_void_p]
    version.GetFileVersionInfoW.restype = wintypes.BOOL
    version.VerQueryValueW.argtypes = [ctypes.c_void_p, wintypes.LPCWSTR, ctypes.POINTER(ctypes.c_void_p),
                                       ctypes.POINTER(wintypes.UINT)]
    version.VerQueryValueW.restype = wintypes.BOOL
    handle = wintypes.DWORD(0)
    size = version.GetFileVersionInfoSizeW(str(path), ctypes.byref(handle))
    if not size:
        return None
    buffer = ctypes.create_string_buffer(size)
    if not version.GetFileVersionInfoW(str(path), 0, size, buffer):
        return None
    pointer = ctypes.c_void_p()
    length = wintypes.UINT(0)
    if not version.VerQueryValueW(buffer, '\\', ctypes.byref(pointer), ctypes.byref(length)) or length.value < 52:
        return None
    fixed = (wintypes.DWORD * 13).from_address(pointer.value)   # VS_FIXEDFILEINFO
    if fixed[0] != 0xFEEF04BD:
        return None
    return (fixed[4] >> 16, fixed[4] & 0xFFFF, fixed[5] >> 16, fixed[5] & 0xFFFF)


def inside(path, folder):
    try:
        path.resolve().relative_to(folder.resolve())
        return True
    except ValueError:
        return False


def main():
    parser = argparse.ArgumentParser(description='Package Delta Downloader ' + VERSION)
    parser.add_argument('--exe', default=str(root / 'build' / ('DeltaDownloader-%s.exe' % VERSION)))
    parser.add_argument('--out', default=None, help='output folder (default: the project root)')
    parser.add_argument('--force', action='store_true', help='replace an existing zip in the project root')
    parser.add_argument('--trial', action='store_true', help='write into build\\package-trial instead')
    args = parser.parse_args()

    if args.trial:
        out = root / 'build' / 'package-trial'
        if args.out:
            fail('--trial and --out cannot be combined')
    else:
        out = Path(args.out) if args.out else root
        if not out.is_absolute():
            out = Path.cwd() / out
    for protected in (root / 'submission', root / 'evidence'):
        if inside(out, protected):
            fail('refusing to write into ' + str(protected))

    exe = Path(args.exe)
    if not exe.is_absolute():
        exe = Path.cwd() / exe
    if not exe.is_file():
        fail('executable not found: ' + str(exe))
    found = file_version(exe)
    if found is None or found[:3] != tuple(int(n) for n in VERSION.split('.')):
        fail('file version of %s is %s, expected %s.x' % (exe.name, '.'.join(map(str, found)) if found else 'missing', VERSION))

    # Stored as DeltaDownloader.exe, the name 1.3.0 shipped under, so replacing the old file in place keeps
    # the browser and magnet/.torrent registrations pointing at it.
    entries = [(exe, 'DeltaDownloader.exe')]
    seen = {'DeltaDownloader.exe'}

    def add(path, zip_name):
        if zip_name not in seen:
            seen.add(zip_name)
            entries.append((path, zip_name))

    for name in FIXED_FILES + ['tests/' + n for n in TEST_FILES]:
        path = root / name
        if not path.is_file():
            fail('missing ' + name)
        add(path, name)
    for tree in TREES:
        base = root / tree
        if not base.is_dir():
            if tree == 'tests/app':
                continue
            fail('missing folder ' + tree)
        for path in sorted(base.rglob('*')):
            rel = path.relative_to(root)
            if (path.is_file() and path.name not in SKIP_NAMES and path.suffix.lower() not in SKIP_SUFFIXES
                    and not SKIP_DIRS & set(rel.parts[len(Path(tree).parts):-1])):
                add(path, rel.as_posix())
    if (root / 'tests' / 'run_app.py').is_file():
        add(root / 'tests' / 'run_app.py', 'tests/run_app.py')
    for needed in ['browser-extension/manifest.json', 'browser-extension/background.js',
                   'browser-extension/popup.html', 'browser-extension/popup.js', 'ui/index.html']:
        if needed not in seen:
            fail(needed + ' is missing')
    evidence_files = []
    for release in ('release-2.0', 'release-2.1'):
        found_files = sorted(p for p in (root / 'evidence' / release).rglob('*') if p.is_file() and p.suffix.lower() in EVIDENCE_SUFFIXES)
        if not found_files:
            fail('evidence/%s has no files' % release)
        evidence_files += found_files
    for p in evidence_files:
        add(p, p.relative_to(root).as_posix())

    # The release notes must carry this version's section, the README must describe this major.minor.
    if not re.search(r'^# Delta Downloader ' + re.escape(VERSION), (root / 'docs/RELEASE_NOTES.md').read_text(encoding='utf-8'), re.M):
        fail('docs\\RELEASE_NOTES.md has no %s section' % VERSION)
    if VERSION.rsplit('.', 1)[0] not in (root / 'README.md').read_text(encoding='utf-8').split('\n', 1)[0]:
        fail('README.md does not describe ' + VERSION)

    names = [zip_name for _, zip_name in entries]
    if len(set(names)) != len(names):
        fail('duplicate zip entries')
    manifest_files = [{'path': zip_name, 'bytes': path.stat().st_size, 'sha256': sha256(path.read_bytes()).hexdigest()}
                      for path, zip_name in entries]
    manifest = {'application': 'Delta Downloader', 'version': VERSION,
                'exe_file_version': '.'.join(map(str, found)),
                'executable_sha256': manifest_files[0]['sha256'],
                'platform': 'Windows 10/11 x64 with the Microsoft Edge WebView2 Runtime',
                'files': manifest_files,
                'excluded': ['submission\\ (the published exe, shipped here as DeltaDownloader.exe)', 'state folders and partial downloads', 'test payloads',
                             'intermediate builds', 'the per-machine native host file']}
    manifest_bytes = json.dumps(manifest, indent=2).encode('utf-8')

    out.mkdir(parents=True, exist_ok=True)
    package = out / ('Delta_Downloader_%s.zip' % VERSION)
    if package.exists() and not args.trial and not args.force:
        fail('%s exists; use --force to replace it' % package)
    with ZipFile(package, 'w', ZIP_DEFLATED, compresslevel=9) as archive:
        for path, zip_name in entries:
            archive.write(path, zip_name)
        archive.writestr(ZipInfo('SHA256-MANIFEST.json', (2026, 1, 1, 0, 0, 0)), manifest_bytes, ZIP_DEFLATED)

    with ZipFile(package) as archive:
        if archive.testzip() is not None:
            fail('zip failed its integrity test')
        listed = set(archive.namelist())
        if listed != set(names) | {'SHA256-MANIFEST.json'}:
            fail('zip contents differ from the plan')
        check = json.loads(archive.read('SHA256-MANIFEST.json'))
        for item in check['files']:
            if sha256(archive.read(item['path'])).hexdigest() != item['sha256']:
                fail('hash mismatch in zip: ' + item['path'])
    identity = {'zip': str(package), 'bytes': package.stat().st_size, 'sha256': sha256(package.read_bytes()).hexdigest(),
                'entries': len(names) + 1, 'exe_file_version': manifest['exe_file_version']}
    if args.trial:
        print('TRIAL RUN: written to build\\package-trial, not a release package.')
    print(json.dumps(identity, indent=2))


if __name__ == '__main__':
    main()
