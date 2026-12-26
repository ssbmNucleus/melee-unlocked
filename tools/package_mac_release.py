#!/usr/bin/env python3
"""Package a public arm64 macOS client for the Nucleus Play feed."""
import argparse
import datetime as dt
import json
import os
from pathlib import Path
import plistlib
import re
import shutil
import subprocess
import sys
import tempfile

from package_linux_release import MANIFEST_NAME, file_entries, make_zip, sha256_file
from sys_data import tracked_sys

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT / 'port/mac'))
from package_full import copy, copy_runtime_resources

APP_NAME = 'Nucleus.app'
HOST = Path('Contents/MacOS/melee_source')
GAME = Path('Contents/Resources/melee_game.so')
PLATFORM = 'mac-arm64'
MIN_MACOS = '15.0'
MACHO = (b'\xcf\xfa\xed\xfe', b'\xca\xfe\xba\xbe', b'\xca\xfe\xba\xbf')


def run(*args):
    return subprocess.check_output(args, text=True).strip()


def check_public(exe, version):
    info = json.loads(run(exe, '--print-info'))
    if (info.get('version') != version or info.get('cpu_baseline') != 'ARM64'
            or info.get('public_build') is not True or info.get('game_public_build') is not True):
        raise SystemExit('The host and game must be a matching public arm64 build.')
    return info


def stage_app(folder, build, shader_tools, adhoc):
    app = folder / APP_NAME
    exe = app / HOST
    contents = app / 'Contents'
    resources = contents / 'Resources'
    host = build / 'port/mac/full/melee_source'
    copy(host, exe)
    shutil.copymode(host, exe)
    game_build = build / 'game'
    for name in ('melee_game.so', 'melee_game.snapexcl', 'TM'):
        copy(game_build / name, resources / name)
    os.chmod(app / GAME, 0o644)
    disc_derived = copy_runtime_resources(resources)
    copy(ROOT / 'port/third_party/libusb/COPYING', resources / 'licenses/libusb.txt')
    if any(p.name in disc_derived for p in resources.rglob('*')):
        raise SystemExit('A generated disc file is present in the app.')

    frameworks = contents / 'Frameworks'
    moltenvk = frameworks / 'libMoltenVK.dylib'
    copy(build / 'port/mac/Frameworks' / moltenvk.name, moltenvk)
    license_text = (build / 'port/mac/MoltenVK/LICENSE').read_text(encoding='utf-8')
    (resources / 'licenses/MoltenVK.txt').write_text(
        'MoltenVK\nCopyright (c) 2015-2026 The Brenwill Workshop Ltd.\n' + license_text, encoding='utf-8')
    native = [exe, moltenvk]
    for source in (build / 'mac-runtime-libraries.txt').read_text().splitlines():
        library = Path(source)
        install_name = run('/usr/bin/otool', '-D', library).splitlines()[1]
        target = frameworks / Path(install_name).name
        copy(library, target)
        bundle_name = f'@rpath/{target.name}'
        if install_name != bundle_name:
            run('/usr/bin/install_name_tool', '-id', bundle_name, target)
            run('/usr/bin/install_name_tool', '-change', install_name, bundle_name, exe)
        native.append(target)
    # Drop build-machine paths. The only non-system libraries resolve in Frameworks.
    for path in re.findall(r'cmd LC_RPATH\s+cmdsize \d+\s+path (.+?) \(offset \d+\)',
                           run('/usr/bin/otool', '-l', exe)):
        if path != '@executable_path/../Frameworks':
            run('/usr/bin/install_name_tool', '-delete_rpath', path, exe)
    for name, source in shader_tools.items():
        target = resources / 'bin' / name
        copy(source, target)
        native.append(target)
    for path in native:
        run('/usr/bin/lipo', '-verify_arch', 'arm64', path)
        os.chmod(path, 0o755)
    for scale in range(1, 7):
        subprocess.run([build / 'port/mac/mac_shader_seed', ROOT / 'port/mac/shader-recipes',
                        resources / 'shader-seed', str(scale), resources / 'bin'], check=True)

    version = (ROOT / 'VERSION').read_text().strip()
    with (contents / 'Info.plist').open('wb') as f:
        plistlib.dump({
            'CFBundleIdentifier': 'net.ssbmnucleus.unlocked',
            'CFBundleName': 'Nucleus Unlocked',
            'CFBundleDisplayName': 'Nucleus Unlocked',
            'CFBundleExecutable': HOST.name,
            'CFBundlePackageType': 'APPL',
            'CFBundleShortVersionString': version,
            'CFBundleVersion': version,
            'LSMinimumSystemVersion': MIN_MACOS,
            'LSArchitecturePriority': ['arm64'],
            'NSHighResolutionCapable': True,
            'NSPrincipalClass': 'NSApplication',
        }, f)
    if adhoc:
        for path in native[1:] + [app]:
            run('/usr/bin/codesign', '--force', '--sign', '-', path)
        check_public(exe, version)
    return app


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--build', type=Path, required=True)
    parser.add_argument('--out', type=Path, default=ROOT / 'release')
    parser.add_argument('--tag', default=None, help='release tag being packaged (must equal unlocked-v<version>)')
    app_mode = parser.add_mutually_exclusive_group()
    app_mode.add_argument('--adhoc', action='store_true', help='ad-hoc sign for a local test')
    app_mode.add_argument('--app', type=Path, help='package an existing app after release signing')
    args = parser.parse_args()
    build = args.build.resolve()
    output = args.out.resolve()
    version = (ROOT / 'VERSION').read_text().strip()
    if not re.fullmatch(r'\d+\.\d+\.\d+', version):
        raise SystemExit('VERSION must be X.Y.Z.')
    git = ('/usr/bin/git', '-C', ROOT)
    commit = run(*git, 'rev-parse', 'HEAD')
    if run(*git, 'status', '--porcelain', '--untracked-files=normal'):
        raise SystemExit('Package from a clean checkout.')
    want_tag = f'unlocked-v{version}'
    if args.tag and args.tag != want_tag:
        raise SystemExit(f'--tag {args.tag!r} does not match VERSION {version!r} (expected {want_tag!r})')
    release_tags = [t for t in run(*git, 'tag', '--points-at', 'HEAD').splitlines() if t.startswith('unlocked-v')]
    if release_tags and want_tag not in release_tags:
        raise SystemExit(f'HEAD tag(s) {release_tags} do not match VERSION {version!r} (expected {want_tag!r})')
    info = check_public(build / 'port/mac/full/melee_source', version)
    game_cache = (build / 'game/CMakeCache.txt').read_text(encoding='utf-8')
    gcc = re.search(r'^MU_MAC_GCC:FILEPATH=(.+)$', game_cache, re.MULTILINE)
    if not gcc:
        raise SystemExit('The game build does not name its AArch64 GCC toolchain.')
    toolchains = {'host': run('/usr/bin/clang++', '--version').splitlines()[0],
                  'game': run(gcc[1], '--version').splitlines()[0]}
    shader_tools = {}
    if not args.app:
        for name in ('glslangValidator', 'spirv-cross'):
            source = shutil.which(name)
            if not source:
                raise SystemExit(f'{name} is required on PATH.')
            shader_tools[name] = Path(source)

    name = f'NucleusClient-{version}-{PLATFORM}'
    output.mkdir(parents=True, exist_ok=True)
    now = dt.datetime.now(dt.timezone.utc).replace(microsecond=0)
    with tempfile.TemporaryDirectory(prefix='.client-mac-', dir=output) as temp:
        root = Path(temp)
        folder = root / name
        if args.app:
            if any(p.is_symlink() for p in args.app.rglob('*')):
                raise SystemExit('The client package must contain only plain files.')
            if check_public(args.app / HOST, version) != info:
                raise SystemExit('The supplied app does not match the public build.')
            app = folder / APP_NAME
            shutil.copytree(args.app, app)
        else:
            app = stage_app(folder, build, shader_tools, args.adhoc)
        missing = [path.as_posix() for _, path in tracked_sys(ROOT, revision=commit)
                   if not (app / GAME.parent / path).is_file()]
        if missing:
            raise SystemExit('Missing tracked Sys data in the app: ' + ', '.join(missing))
        if any(p.is_symlink() for p in folder.rglob('*')):
            raise SystemExit('The client package must contain only plain files.')
        entries = file_entries(folder, program_starts=MACHO + (b'#!',))
        manifest = {
            'format': 1, 'kind': 'nucleus-client', 'platform': PLATFORM,
            'name': name, 'version': version, 'git_commit': commit, 'git_dirty': False,
            'created': now.isoformat().replace('+00:00', 'Z'),
            'toolchains': toolchains,
            'plugin_format': info.get('plugin_format'), 'plugin_abi': info.get('plugin_abi'),
            'notes': ['Ad-hoc signed for local testing'] if args.adhoc else [],
            'print_info': info, 'files': entries,
        }
        (folder / MANIFEST_NAME).write_text(json.dumps(manifest, indent=2) + '\n', encoding='utf-8')
        archive = root / f'{name}.zip'
        make_zip(folder, archive, now.timetuple()[:6], entries)
        manifest['zip'] = {'name': archive.name, 'size': archive.stat().st_size,
                           'sha256': sha256_file(archive)}
        sidecar = root / f'{name}.manifest.json'
        sidecar.write_text(json.dumps(manifest, indent=2) + '\n', encoding='utf-8')
        final_app = output / f'{name}.app'
        if final_app.exists():
            raise SystemExit(f'Choose an empty output directory. {final_app} already exists.')
        app.rename(final_app)
        archive.replace(output / archive.name)
        sidecar.replace(output / sidecar.name)
    print(output / archive.name)
    print(output / sidecar.name)
    print(final_app)


if __name__ == '__main__':
    main()
