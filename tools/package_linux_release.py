#!/usr/bin/env python3
"""Package the Linux release: release/NucleusClient-<version>-linux-x86_64.tar.gz, and beside it the
same folder as NucleusClient-<version>-linux-x86_64.zip with its sidecar manifest
NucleusClient-<version>-linux-x86_64.manifest.json, which is what SSBM Nucleus installs (the tar.gz is
for people who download the game by hand).

The same game files as the Windows client zip (windows-build/client_release.py: Sys, SysPlayback,
deltas, the settings appearance assets, Training Mode CE's TM/ files, the
license texts), with the Linux Source Port, its game library (melee_game.snapexcl beside it; the
crash symbols melee_game.dbg stay out of the archive) and, in lib/, every library they need that
differs between distributions, so the archive runs on any x86-64 desktop without installing
anything. The archive's root folder has the archive's name. Nucleus.sh (port/linux/Nucleus.sh)
starts the game with the folder's own places and asks for the disc the first time.

The manifest is the Windows client's (windows-build/client_release.py: format 1, kind
"nucleus-client", name, version, git commit, the packaged program's --print-info answer, every
file's path, size and SHA-256) with two additions SSBM Nucleus requires of a Linux package:
"platform": "linux-x86_64", and "executable": true on each file that is a program (SSBM Nucleus
sets the executable bit on those files and on no others; nothing in the zip's own mode bits is
used). release-manifest.json in the folder is the manifest without "zip"; the sidecar adds the
zip's name, size and SHA-256. Only a public build is packaged (NUCLEUS_PUBLIC_BUILD on both
halves, tools/build_linux.py --public): the program must answer "public_build": true and
melee_game.so must export mu_public_build. The Linux program cannot read its own library, so its
--print-info says "game_public_build": null; the export is checked here, and by SSBM Nucleus.

Run inside Linux (WSL is fine) after tools/build_linux.py --public:
    python3 tools/package_linux_release.py --skip-compat     # AVX2 only, as the Windows client
    python3 tools/package_linux_release.py                   # also the SSE2 compatibility build
"""
import argparse
import datetime as dt
import hashlib
import json
import os
from pathlib import Path
import re
import shutil
import stat
import subprocess
import sys
import tarfile
import zipfile

from sys_data import stage_release_sys

ROOT = Path(__file__).resolve().parents[1]
EXE = 'melee_' + 'source'
# The manifest SSBM Nucleus reads (the same as windows-build/client_release.py, plus PLATFORM).
MANIFEST_NAME = 'release-manifest.json'
MANIFEST_FORMAT = 1
KIND = 'nucleus-client'
PLATFORM = 'linux-x86_64'
PUBLIC_BUILD_SYMBOL = 'mu_public_build'   # sourceport/game/shim/mu_entry.c, exported only by a public build
VERSION_RE = re.compile(r'^\d+\.\d+\.\d+$')
FORBIDDEN_SHIPPED_NAMES = frozenset({'pipelines.bin', 'recipes.bin', 'vk_recipes.bin'})

# Libraries the system must provide itself: the C runtime and the loader, the graphics driver stack,
# the display server's client libraries, the sound server's, and udev (from AppImage's exclude list).
SYSTEM_LIBRARIES = (
    'linux-vdso', 'ld-linux', 'libc.so', 'libm.so', 'libdl.so', 'libpthread.so', 'librt.so', 'libresolv.so',
    'libutil.so', 'libanl.so', 'libnsl.so', 'libBrokenLocale', 'libmvec.so',
    'libGL.so', 'libGLX', 'libGLdispatch', 'libEGL', 'libOpenGL', 'libGLESv', 'libdrm', 'libgbm', 'libglapi',
    'libX11', 'libxcb', 'libXau', 'libXdmcp', 'libXext', 'libXrender', 'libXrandr', 'libXcursor', 'libXi',
    'libXinerama', 'libXss', 'libXxf86vm', 'libXfixes', 'libxkbcommon', 'libwayland', 'libdecor',
    'libasound', 'libpulse', 'libpipewire', 'libjack', 'libudev', 'libsystemd', 'libdbus', 'libuuid',
    'libfontconfig', 'libfreetype', 'libexpat', 'libz.so', 'libgcc_s.so',
)

README = """Nucleus Unlocked {version} for Linux
{underline}

Super Smash Bros. Melee NTSC 1.02 as a native Linux program, compiled from the game's C source
(melee_source with melee_game.so): the same game as the Windows client, with Slippi online,
replays, the Mods menu, skins and music packs. You need your own Melee NTSC 1.02 disc image; nothing
from the game is included. Not affiliated with, endorsed by, or supported by Nintendo, HAL
Laboratory or the Slippi team. This is the first Linux release.

What you need

  - A 64-bit (x86-64) Linux desktop (X11, or Wayland with XWayland) with glibc {glibc} or newer:
    Ubuntu {ubuntu} or newer, or another distribution of the same age.{too_old}
{cpu}
  - A graphics driver with OpenGL 4.5: Mesa (Intel, AMD) or NVIDIA's own driver.
  - Your own Melee NTSC 1.02 disc image (an .iso, game ID GALE01, revision 1.02). Other versions,
    PAL discs and compressed images are refused.
  - zenity or kdialog to choose the disc in a window (most desktops have one). Without them, start
    the game with the disc's path.
  Every other library the game needs is in lib/ beside it; nothing has to be installed.

Start

  Unpack this folder anywhere you can write to, then from a terminal in it:

    ./Nucleus.sh                      the first time it asks for your disc (or takes melee.iso from
                                      this folder) and remembers it
    ./Nucleus.sh /path/to/melee.iso   that disc
    ./Nucleus.sh --settings           the settings window (video, audio, controllers ...)

  Escape closes the game. The settings are not in the game window: change them in the settings
  window. ./melee_source --help lists the command line for a launcher or a script.

Controllers

  Xbox-style, PlayStation and Switch Pro pads and other SDL game controllers work at once. For a
  GameCube controller adapter (Nintendo's, or one in Wii U mode), give your desktop user access
  once, then unplug and reconnect it:

    sudo install -m 644 51-melee-unlocked-gc-adapter.rules /etc/udev/rules.d/
    sudo udevadm control --reload-rules

Music packs

  Settings window > Audio > turn on Use custom music > Open music packs. Tracks.txt there lists the
  original track names. For /audio/name.hps, put your song at MusicPacks/audio/name.mp3 (or .wav,
  .m4a, .flac, .ogg, or stereo .hps). For random picks, put several songs in
  MusicPacks/audio/name/; one folder named name+othername serves both tracks, such as a stage's main
  and alternate songs. A direct replacement comes before a playlist. Extract ZIP packs first: audio
  goes directly inside MusicPacks. Packs replace music, not voices or sound effects.

Saves, settings and logs

  Standalone settings, memory cards, the remembered disc and replays stay in
  $XDG_DATA_HOME/Nucleus Client, or ~/.local/share/Nucleus Client. To migrate a previous
  standalone install, extract this release over it and run Nucleus.sh once. If a file exists in both places, the old
  copy stays in the old extraction. New recordings go to the Slippi Launcher's replay
  folder or ~/Slippi if either exists. The game log and crash report are beside the game.

Credits and licensing

  Nucleus Unlocked is built from Melee Unlocked by Hero88go and the Melee Unlocked contributors
  (https://github.com/Hero88go/melee-unlocked), by way of Melee Unlocked: Slippi Ranked by 0xburn.
  Melee Unlocked is free software under the GNU General Public License, version 3 or (at your
  option) any later version: licenses/COPYING.txt, with the notices in licenses/NOTICE.txt. The
  libraries in lib/ and the programs in bin/ keep their own licenses, in licenses/.
"""

CPU_AVX2 = """  - A processor with AVX2: Intel Core 4th generation (Haswell, 2013) or newer, or any AMD Ryzen.
    Nucleus.sh says so plainly on a processor without it."""
CPU_COMPAT = """  - Any x86-64 processor. On one without AVX2 (older than Intel Haswell, 2013, or AMD Ryzen),
    Nucleus.sh starts the compatibility build beside the game, melee_source_compat."""
# The oldest Ubuntu release with each glibc, for the README's plain-words requirement.
UBUNTU_GLIBC = ((2, 39, '24.04'), (2, 35, '22.04'), (2, 31, '20.04'), (2, 27, '18.04'))
LAUNCHER = ROOT / 'port/linux/Nucleus.sh'

UDEV = (ROOT / 'port/linux/51-melee-unlocked-gc-adapter.rules')


def run(*args, **kwargs):
    return subprocess.run([str(a) for a in args], check=True, **kwargs)


def ldd(path):
    out = subprocess.run(['ldd', str(path)], capture_output=True, text=True).stdout
    return {k: v for k, v in ldd_text(out).items() if v != 'not found'}


def ldd_text(out):
    libs = {}
    for line in out.splitlines():   # paths may hold spaces: "name => /a b/name (0x...)"
        line = line.strip()
        if ' => not found' in line:
            libs[line.split(' => ')[0]] = 'not found'
        elif ' => /' in line:
            name, rest = line.split(' => ', 1)
            libs[name] = rest.rsplit(' (0x', 1)[0]
        elif line.startswith('/'):
            path = line.rsplit(' (0x', 1)[0]
            libs[os.path.basename(path)] = path
    return libs


def bundled(name):
    return not any(name.startswith(prefix) for prefix in SYSTEM_LIBRARIES)


def min_glibc(binaries):
    """The newest GLIBC_x.y symbol version any of the binaries asks for: the oldest glibc they all run on."""
    newest = (2, 0)
    for binary in binaries:
        listing = subprocess.run(['objdump', '-T', str(binary)], capture_output=True, text=True).stdout
        for major, minor in re.findall(r'\bGLIBC_(\d+)\.(\d+)', listing):
            newest = max(newest, (int(major), int(minor)))
    return newest


def package_snapexcl(source: Path, library: Path, original: Path):
    """Only non-loaded debug sections change in packaging; offsets stay fixed.

    Bind the build's offsets to the final shipped file size, after objcopy/strip.
    Windows retains its existing build-time size contract.
    """
    lines = source.read_text().splitlines()
    sizes = [line for line in lines if line.startswith('# dll_size ')]
    if len(sizes) != 1 or sizes[0] != f'# dll_size {original.stat().st_size}':
        raise SystemExit(f'{source}: dll_size does not match the build library')
    library.with_suffix('.snapexcl').write_text('\n'.join(
        f'# dll_size {library.stat().st_size}' if line.startswith('# dll_size ') else line
        for line in lines) + '\n')


def git(*args):
    return subprocess.run(['git', *args], cwd=ROOT, capture_output=True, text=True, check=True).stdout.strip()


def sha256_file(path):
    digest = hashlib.sha256()
    with open(path, 'rb') as f:
        for block in iter(lambda: f.read(1 << 20), b''):
            digest.update(block)
    return digest.hexdigest()


def exports(library, symbol):
    """Whether the ELF library defines `symbol` in its dynamic symbol table."""
    listing = subprocess.run(['nm', '-D', '--defined-only', str(library)], capture_output=True, text=True).stdout
    return any(line.split()[-1:] == [symbol] for line in listing.splitlines())


def probe(folder, version, programs):
    """The packaged program's own --print-info answer, once it says it is the public build of this
    version and each game library exports PUBLIC_BUILD_SYMBOL (the Linux program cannot read its
    library, so it answers "game_public_build": null). Nothing else is packaged."""
    before = sorted(p.relative_to(folder).as_posix() for p in folder.rglob('*') if p.is_file())
    info = None
    for program, library in programs:
        done = subprocess.run([str(folder / program), '--print-info'], cwd=folder, stdin=subprocess.DEVNULL,
                              capture_output=True, text=True, timeout=60)
        try:
            said = json.loads(done.stdout)
        except json.JSONDecodeError:
            raise SystemExit(f'{program} --print-info did not answer JSON (exit {done.returncode}): {done.stdout[:200]!r}')
        if done.returncode != 0 or 'error' in said:
            raise SystemExit(f'{program} --print-info failed (exit {done.returncode}): {done.stdout[:300]}')
        if said.get('version') != version:
            raise SystemExit(f'{program} --print-info says version {said.get("version")!r}, the release is {version!r}')
        if said.get('engine') != 'source':
            raise SystemExit(f'{program} --print-info says engine {said.get("engine")!r}, not the Source Port')
        if said.get('public_build') is not True:
            raise SystemExit(f'{program} is not a public build (--print-info public_build is not true): '
                             'build with tools/build_linux.py --public')
        if said.get('game_public_build') is False or not exports(folder / library, PUBLIC_BUILD_SYMBOL):
            raise SystemExit(f'{library} is not a public build (it does not export {PUBLIC_BUILD_SYMBOL}): '
                             'build with tools/build_linux.py --public')
        info = info or said
    after = sorted(p.relative_to(folder).as_posix() for p in folder.rglob('*') if p.is_file())
    if after != before:
        raise SystemExit(f'{EXE} --print-info wrote files into the release folder')
    text = json.dumps(info)
    for form in {str(folder), str(folder.resolve())}:   # no build machine's path in the manifest
        text = text.replace(json.dumps(form)[1:-1], '<release>')
    return json.loads(text)


def shipped_files(folder):
    """Every file of the release, as the archives hold it: no crash symbols, no manifest."""
    return sorted(p.relative_to(folder).as_posix() for p in folder.rglob('*')
                  if p.is_file() and not p.name.endswith('.dbg') and p.relative_to(folder).as_posix() != MANIFEST_NAME)


def file_entries(folder, *, program_starts=(b'\x7fELF', b'#!')):
    """path, size and sha256 of each shipped file, and "executable": true on a program: a file whose
    owner may execute it and that starts as an ELF file or a #! script (SSBM Nucleus refuses a marked
    file that starts any other way)."""
    entries = []
    for rel in shipped_files(folder):
        path = folder / rel
        if path.is_symlink():
            raise SystemExit(f'{rel} is a link: SSBM Nucleus installs plain files only')
        entry = {'path': rel, 'size': path.stat().st_size, 'sha256': sha256_file(path)}
        if path.stat().st_mode & stat.S_IXUSR:
            with open(path, 'rb') as f:
                start = f.read(4)
            if not start.startswith(program_starts):
                raise SystemExit(f'{rel} is executable but does not begin with a supported program header')
            entry['executable'] = True
        entries.append(entry)
    return entries


def make_zip(folder, archive, when, entries):
    part = archive.with_name(archive.name + '.part')
    with zipfile.ZipFile(part, 'w', zipfile.ZIP_DEFLATED, compresslevel=6) as z:
        for entry in entries + [{'path': MANIFEST_NAME}]:
            info = zipfile.ZipInfo(f'{folder.name}/{entry["path"]}', date_time=when)
            info.compress_type = zipfile.ZIP_DEFLATED
            info.external_attr = (stat.S_IFREG | (0o755 if entry.get('executable') else 0o644)) << 16
            with open(folder / entry['path'], 'rb') as source, z.open(info, 'w') as target:
                shutil.copyfileobj(source, target, 1 << 20)
    os.replace(part, archive)


def ship_vulkan_cache(source, target):
    """The warmed Vulkan SPIR-V and its recipes:
    SPIR-V is the same on every GPU and driver, so a first Linux session on Vulkan builds its common
    pipelines before the first frame. The recipes ship as vk_recipes.shipped.bin, which an extracted
    update never writes over the player's own vk_recipes.bin. GPU-specific pipelines.bin never ships."""
    recipes = source / 'vk_recipes.bin'
    if not recipes.is_file():
        print(f'vulkan cache: none at {source} (first Vulkan sessions compile their shaders)')
        return 0
    if (source / 'pipelines.bin').is_file():
        print(f'vulkan cache: skipping dev-machine {source / "pipelines.bin"} (GPU-specific)')
    target.mkdir(parents=True, exist_ok=True)
    count = 0
    for spv in sorted(source.glob('*.spvc')):
        shutil.copy2(spv, target / spv.name)
        count += 1
    shutil.copy2(recipes, target / 'vk_recipes.shipped.bin')
    print(f'vulkan cache: {count} SPIR-V files and {recipes.stat().st_size} bytes of recipes from {source}')
    return count


def main():
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument('--build-dir', type=Path, default=ROOT / 'build-linux/port/linux/full')
    parser.add_argument('--game-build-dir', type=Path, default=ROOT / 'build-linux-game')
    # The compatibility build for processors without AVX2 (tools/build_linux.py --cpu SSE2): without it
    # those players' game stopped on its first instruction with code 132.
    parser.add_argument('--compat-build-dir', type=Path, default=ROOT / 'build-linux-compat/port/linux/full')
    parser.add_argument('--compat-game-build-dir', type=Path, default=ROOT / 'build-linux-game-compat')
    # The Windows client ships no compatibility build (windows-build/client_release.py); this matches it.
    # Its netplay against AVX2 builds has not been checked.
    parser.add_argument('--skip-compat', action='store_true',
                        help='ship only the AVX2 build (Nucleus.sh refuses a processor without AVX2 with a message)')
    parser.add_argument('--out', type=Path, default=ROOT / 'release')
    parser.add_argument('--tag', default=None, help='release tag being packaged (must equal unlocked-v<version>)')
    parser.add_argument('--allow-dirty', action='store_true',
                        help='package a tree with uncommitted changes (a test package: the manifest says git_dirty, '
                             'and SSBM Nucleus\'s publisher refuses it)')
    args = parser.parse_args()
    if sys.platform != 'linux':
        parser.error('run this inside Linux (WSL is fine)')
    dirty = bool(git('status', '--porcelain', '--untracked-files=no'))
    if dirty and not args.allow_dirty:
        raise SystemExit('the working tree has uncommitted changes: commit them first (or --allow-dirty for a test package)')
    commit = git('rev-parse', 'HEAD')
    commit_time = dt.datetime.fromisoformat(git('log', '-1', '--format=%cI')).astimezone(dt.timezone.utc)
    version = (ROOT / 'VERSION').read_text().strip()
    if not VERSION_RE.fullmatch(version):
        raise SystemExit(f'VERSION {version!r} must be three numbers X.Y.Z (docs/release-versioning.md)')
    want_tag = f'unlocked-v{version}'
    if args.tag and args.tag != want_tag:
        raise SystemExit(f'--tag {args.tag!r} does not match VERSION {version!r} (expected {want_tag!r})')
    if not args.allow_dirty:
        release_tags = [t for t in git('tag', '--points-at', 'HEAD').splitlines() if t.startswith('unlocked-v')]
        if release_tags and want_tag not in release_tags:
            raise SystemExit(f'HEAD tag(s) {release_tags} do not match VERSION {version!r} (expected {want_tag!r})')
    compat = not args.skip_compat
    exe = args.build_dir / EXE
    game = args.game_build_dir / 'melee_game.so'
    snapexcl = args.game_build_dir / 'melee_game.snapexcl'
    compat_exe = args.compat_build_dir / (EXE + '_compat')
    compat_game = args.compat_build_dir / 'melee_game_compat.so'
    compat_snapexcl = args.compat_game_build_dir / 'melee_game.snapexcl'
    for need in (exe, game, snapexcl, LAUNCHER) + ((compat_exe, compat_game, compat_snapexcl) if compat else ()):
        if not need.is_file():
            raise SystemExit(f'missing {need} (run tools/build_linux.py first, or pass --skip-compat)')
    reported = subprocess.run([str(exe), '--version'], capture_output=True, text=True, timeout=60).stdout.strip()
    if reported != version:
        raise SystemExit(f'the Source Port reports {reported!r}, not {version!r}')
    if compat:
        reported = subprocess.run([str(compat_exe), '--version'], capture_output=True, text=True, timeout=60).stdout.strip()
        if reported != version:
            raise SystemExit(f'the compatibility build reports {reported!r}, not {version!r}')
        for binary in (compat_exe, compat_game):
            listing = subprocess.run(['objdump', '-d', '--no-show-raw-insn', str(binary)], capture_output=True, text=True).stdout
            if any(' %ymm' in line or ',%ymm' in line or 'vfmadd' in line for line in listing.splitlines()):
                raise SystemExit(f'{binary} uses AVX instructions; the compatibility build must not')

    name = f'NucleusClient-{version}-linux-x86_64'
    stage = args.out / 'linux-stage'
    folder = stage / name
    if stage.exists():
        shutil.rmtree(stage)
    folder.mkdir(parents=True)

    # The programs, without their debug information; the game library's goes to melee_game.dbg, linked
    # back to it, as the Windows build's does (addr2line -e melee_game.dbg reads crash offsets).
    shutil.copy2(exe, folder / EXE)
    run('strip', '--strip-unneeded', folder / EXE)
    # The game build already split them (sourceport/game/CMakeLists.txt). The debug file's sections are
    # compressed (a third of the size; gdb and addr2line read them as is), then the library's debug link
    # is written again so it carries the compressed file's CRC. Only that non-loaded section changes.
    dbg = args.game_build_dir / 'melee_game.dbg'
    if not dbg.is_file():
        raise SystemExit(f'missing {dbg} (built with melee_game)')
    shutil.copy2(game, folder / 'melee_game.so')
    shutil.copy2(dbg, folder / 'melee_game.dbg')
    run('objcopy', '--compress-debug-sections=zlib', folder / 'melee_game.dbg')
    subprocess.run(['objcopy', '--remove-section=.gnu_debuglink', '--add-gnu-debuglink=melee_game.dbg',
                    'melee_game.so'], cwd=folder, check=True)
    # The compatibility pair, for processors without AVX2. Its debug file stays
    # out of the archive (the AVX2 one is most of its size); the link to the other one is removed.
    if compat:
        shutil.copy2(compat_exe, folder / (EXE + '_compat'))
        shutil.copy2(compat_game, folder / 'melee_game_compat.so')
        run('strip', '--strip-unneeded', folder / (EXE + '_compat'))
        run('objcopy', '--remove-section=.gnu_debuglink', folder / 'melee_game_compat.so')
    # Training Mode CE's data files, which the game build writes into TM/ beside the library (as the
    # Windows client ships them): Event Match opens TM-CE with them.
    training = sorted((args.game_build_dir / 'TM').glob('*.dat'))
    if not training:
        raise SystemExit(f'no TM/*.dat in {args.game_build_dir} (a game built without TM-CE)')
    (folder / 'TM').mkdir()
    for path in training:
        shutil.copy2(path, folder / 'TM' / path.name)

    # lib/: the bundled libraries and their license files.
    lib = folder / 'lib'
    lib.mkdir()
    # bin/: the shader tools the OpenGL renderer runs (renderer_gl.cpp looks in bin/ first). Without
    # them the game stopped on its first frame ("Cannot run spirv-cross") on systems lacking them.
    tools_dir = folder / 'bin'
    tools_dir.mkdir()
    shader_tools = []
    for tool in ('glslangValidator', 'spirv-cross'):
        found = shutil.which(tool)
        if not found:
            raise SystemExit(f'missing {tool} on the build machine (apt install glslang-tools spirv-cross)')
        shutil.copy2(os.path.realpath(found), tools_dir / tool)
        os.chmod(tools_dir / tool, 0o755)
        shader_tools.append(tools_dir / tool)
    # DXC (libdxcompiler.so, the same compiler Windows uses): the Vulkan renderer compiles its shaders
    # with it from bin/ (gx_dxc_linux.cpp), with glslangValidator as the fallback.
    dxc = ROOT / 'port/third_party/dxc/linux/libdxcompiler.so'
    if not dxc.is_file():
        raise SystemExit(f'missing {dxc}: run python3 tools/fetch_graphics_dlls.py --dxc-linux')
    shutil.copy2(dxc, tools_dir / 'libdxcompiler.so')
    os.chmod(tools_dir / 'libdxcompiler.so', 0o755)
    shader_tools.append(tools_dir / 'libdxcompiler.so')
    libraries = {}
    for binary in (exe, game, *((compat_exe, compat_game) if compat else ()), *shader_tools):
        libraries.update(ldd(binary))
    licenses = folder / 'licenses'
    licenses.mkdir()

    def owning_package(path):
        owner = subprocess.run(['dpkg', '-S', os.path.realpath(path)], capture_output=True, text=True).stdout
        if not owner:
            owner = subprocess.run(['dpkg', '-S', path], capture_output=True, text=True).stdout
        return owner.split(':')[0].strip() if owner else None

    packages = set()
    for soname, path in sorted(libraries.items()):
        if not bundled(soname):
            continue
        shutil.copy2(os.path.realpath(path), lib / soname)
        os.chmod(lib / soname, 0o755)
        if owning_package(path):
            packages.add(owning_package(path))
    # The programs in bin/ and tools/ that come from the build machine's packages: their copyright files too.
    for tool in ('glslangValidator', 'spirv-cross'):
        if owning_package(shutil.which(tool)):
            packages.add(owning_package(shutil.which(tool)))
    for dxc_licence in ('LICENSE-LLVM.txt', 'LICENSE-MS.txt'):
        shutil.copy2(ROOT / 'port/third_party/dxc' / dxc_licence, licenses / f'directx-shader-compiler-{dxc_licence[8:]}')
    for package in sorted(packages):
        copyright_file = Path('/usr/share/doc') / package / 'copyright'
        if copyright_file.is_file():
            shutil.copyfile(copyright_file, licenses / f'lib-{package}.txt')
            os.chmod(licenses / f'lib-{package}.txt', 0o644)   # a build host's doc files can be 0777 (GitHub Actions runner)

    print(f'lib: {len(list(lib.iterdir()))} libraries from {len(packages)} packages')
    # A program's RUNPATH only serves its own direct dependencies, so each bundled library gets its own
    # ($ORIGIN = lib/): otherwise libcurl looked for librtmp and libssl in the system's folders, which
    # failed on SteamOS (librtmp missing, a newer libssl than the bundled libcrypto).
    for path in lib.iterdir():
        run('patchelf', '--set-rpath', '$ORIGIN', path)
    run('patchelf', '--set-rpath', '$ORIGIN/lib', folder / 'melee_game.so')
    if compat:
        run('patchelf', '--set-rpath', '$ORIGIN/lib', folder / 'melee_game_compat.so')
    # Last step that changes either game library: bind the snapshot ranges to the shipped size now.
    package_snapexcl(snapexcl, folder / 'melee_game.so', game)
    if compat:
        package_snapexcl(compat_snapexcl, folder / 'melee_game_compat.so', compat_game)
    for tool in shader_tools:
        run('patchelf', '--set-rpath', '$ORIGIN/../lib', tool)
    # Prove it: with no help from the environment, every dependency the package bundles resolves to lib/.
    env = {k: v for k, v in os.environ.items() if k != 'LD_LIBRARY_PATH'}
    wrong = []
    programs = [folder / EXE, folder / 'melee_game.so'] + \
        ([folder / (EXE + '_compat'), folder / 'melee_game_compat.so'] if compat else [])
    for binary in [*programs, *shader_tools, *lib.iterdir()]:
        out = subprocess.run(['ldd', str(binary)], capture_output=True, text=True, env=env).stdout
        dynamic = subprocess.run(['readelf', '-d', str(binary)], capture_output=True, text=True).stdout
        needed = {line.split('[', 1)[1].split(']', 1)[0] for line in dynamic.splitlines() if '(NEEDED)' in line}
        # Each binary's own dependencies (what its RUNPATH serves); libraries only a system library
        # pulls in (the sound server's codecs) come with that system library.
        for soname, where in ldd_text(out).items():
            if soname not in needed:
                continue
            if (lib / soname).exists() and Path(where).resolve() != (lib / soname).resolve():
                wrong.append(f'{binary.name}: {soname} -> {where}')
            if where == 'not found':
                wrong.append(f'{binary.name}: {soname} not found')
    if wrong:
        raise SystemExit('bundled libraries do not resolve inside lib/:\n  ' + '\n  '.join(wrong[:20]))
    print('lib: every bundled dependency resolves inside lib/')

    # The game files, as in the Windows release.
    stage_release_sys(ROOT, folder)
    ui_src = ROOT / 'port/runtime/gx/ui_sources'
    for source in ('gd_melee', 'vendor'):
        shutil.copytree(ui_src / source / 'assets', folder / 'ui_sources' / source)
    for sub in ('User/Slippi', 'Replays', 'MusicPacks', 'Borders'):
        (folder / sub).mkdir(parents=True, exist_ok=True)
    shutil.copy2(ROOT / 'docs/training-mods.md', folder / 'TrainingMods.md')
    shutil.copy2(UDEV, folder / UDEV.name)
    # The launcher, with Unix line ends whatever the checkout made of them (a Windows working tree).
    (folder / 'Nucleus.sh').write_bytes(LAUNCHER.read_bytes().replace(b'\r\n', b'\n'))
    os.chmod(folder / 'Nucleus.sh', 0o755)
    # The oldest glibc every program and library here runs on, for the README.
    glibc = min_glibc([p for p in folder.rglob('*') if p.is_file() and p.read_bytes()[:4] == b'\x7fELF'])
    ubuntu = next((name for major, minor, name in reversed(UBUNTU_GLIBC) if (major, minor) >= glibc), None)
    print(f'glibc: {glibc[0]}.{glibc[1]} or newer (Ubuntu {ubuntu or "?"})')
    (folder / 'README.txt').write_text(README.format(
        version=version, underline='=' * len(f'Nucleus Unlocked {version} for Linux'),
        glibc=f'{glibc[0]}.{glibc[1]}', ubuntu=ubuntu or 'of the same age',
        # glibc 2.35 / 2.36: what the distributions players still often run have.
        too_old='' if glibc <= (2, 35) else
        '\n    Ubuntu 22.04, Linux Mint 21 and Debian 12 are too old.' if glibc > (2, 36) else
        '\n    Ubuntu 22.04 and Linux Mint 21 are too old.',
        cpu=CPU_COMPAT if compat else CPU_AVX2), encoding='utf-8')
    for src, dst in ((ROOT / 'LICENSE', 'COPYING.txt'), (ROOT / 'NOTICE', 'NOTICE.txt'),
                     (ROOT / 'port/third_party/monocypher/LICENCE.md', 'monocypher.md'),
                     (ROOT / 'port/third_party/enet/LICENSE', 'enet.txt'),
                     (ROOT / 'port/third_party/imgui/LICENSE.txt', 'imgui.txt'),
                     (ROOT / 'port/third_party/stb/LICENSE', 'stb.txt'),
                     (ROOT / 'port/third_party/zstd/LICENSE', 'zstd.txt'),
                     (ROOT / 'port/third_party/earcut/LICENSE', 'earcut.txt'),
                     (ROOT / 'docs/licenses/dsp-coefficients.txt', 'dsp-coefficients.txt'),
                     (ROOT / 'docs/licenses/hps_decode-MIT.txt', 'hps_decode.txt'),
                     (ROOT / 'port/runtime/gx/ui_sources/gd_melee/assets/kit/SourceSans3-OFL.md', 'source-sans-3-OFL.md'),
                     (ROOT / 'docs/third-party-ui-attribution.md', 'ui-attribution.md'),
                     (ROOT / 'docs/third-party-training-mode-ce.txt', 'training-mode-ce.txt'),
                     # The same notices as the Windows client (windows-build/client_release.py LICENSES).
                     (ROOT / 'port/third_party/libusb/COPYING', 'libusb-LGPL-2.1.txt'),
                     (ROOT / 'port/runtime/gx/ui_sources/gd_melee/ORIGIN.md', 'gd-melee-origin.md')):
        if not src.is_file():
            raise SystemExit(f'missing license text: {src}')
        shutil.copy2(src, licenses / dst)
    sys.path.insert(0, str(ROOT / 'tools'))
    import release_notices
    (licenses / 'nlohmann-json.txt').write_text(release_notices.json_notice(), encoding='utf-8')
    (licenses / 'imgui-fonts.txt').write_text(release_notices.imgui_font_notice(), encoding='utf-8')
    ship_vulkan_cache(ROOT / 'shadercache/vulkan-v1', folder / 'shadercache/vulkan-v1')
    for path in folder.rglob('*'):
        if path.name.endswith('.md') and path.parent == folder and path.name != 'TrainingMods.md':
            raise SystemExit(f'private notes in the package: {path}')

    # The manifest: the public-build check, then every file as it ships. Written last, so nothing
    # above changes a file after its hash is taken.
    info = probe(folder, version, [(EXE, 'melee_game.so')] + ([(EXE + '_compat', 'melee_game_compat.so')] if compat else []))

    def compiler(build_dir, language):
        cache = build_dir / 'CMakeCache.txt'
        text = cache.read_text(errors='replace') if cache.is_file() else ''
        found = re.search(rf'^CMAKE_{language}_COMPILER:\w+=(.+)$', text, re.M)
        if not found:
            return None
        said = subprocess.run([found.group(1), '--version'], capture_output=True, text=True).stdout.splitlines()
        return said[0] if said else found.group(1)

    entries = file_entries(folder)
    forbidden = [e['path'] for e in entries if Path(e['path']).name in FORBIDDEN_SHIPPED_NAMES]
    if forbidden:
        raise SystemExit(f'dev/GPU shader cache files must not ship: {", ".join(forbidden)}')
    for required in (EXE, 'melee_game.so'):
        if not any(e['path'] == required for e in entries):
            raise SystemExit(f'the release folder has no {required}')
    if not next(e for e in entries if e['path'] == EXE).get('executable'):
        raise SystemExit(f'{EXE} is not executable in the release folder')
    manifest = {
        'format': MANIFEST_FORMAT,
        'kind': KIND,
        'platform': PLATFORM,
        'name': name,
        'version': version,
        'git_commit': commit,
        'git_dirty': dirty,
        'created': dt.datetime.now(dt.timezone.utc).replace(microsecond=0).isoformat().replace('+00:00', 'Z'),
        'toolchains': {
            'host': compiler(args.build_dir.parents[2] if args.build_dir.name == 'full' else args.build_dir, 'CXX') or 'unknown',
            'game': compiler(args.game_build_dir, 'C') or 'unknown',
        },
        'plugin_format': info.get('plugin_format'),
        'plugin_abi': info.get('plugin_abi'),
        'notes': ['AVX2 only: no compatibility build'] if not compat else [],
        'print_info': info,
        'files': entries,
    }
    (folder / MANIFEST_NAME).write_text(json.dumps(manifest, indent=2) + '\n', encoding='utf-8', newline='\n')
    os.chmod(folder / MANIFEST_NAME, 0o644)
    zip_archive = args.out / f'{name}.zip'
    make_zip(folder, zip_archive, commit_time.timetuple()[:6], entries)
    outer = dict(manifest, zip={'name': zip_archive.name, 'size': zip_archive.stat().st_size,
                                'sha256': sha256_file(zip_archive)})
    sidecar = args.out / f'{name}.manifest.json'
    sidecar.write_text(json.dumps(outer, indent=2) + '\n', encoding='utf-8', newline='\n')

    archive = args.out / f'{name}.tar.gz'
    if archive.exists():
        archive.unlink()

    def entry(item):
        # The crash symbols stay in the unpacked folder (addr2line reads them there); the game never
        # opens them. No build machine's user or group names in the archive.
        if item.name.endswith('.dbg'):
            return None
        item.uid = item.gid = 0
        item.uname = item.gname = ''
        return item

    with tarfile.open(archive, 'w:gz', compresslevel=9) as tar:
        tar.add(folder, arcname=name, filter=entry)
    symbols = args.out / 'symbols' / name
    symbols.mkdir(parents=True, exist_ok=True)
    shutil.copy2(folder / 'melee_game.dbg', symbols / 'melee_game.dbg')   # kept for crash reports (bugwatch release_check reads it)
    total = sum(p.stat().st_size for p in folder.rglob('*') if p.is_file() and not p.name.endswith('.dbg'))
    digest = hashlib.sha256(archive.read_bytes()).hexdigest()
    print(f'{archive} ({archive.stat().st_size / 1e6:.1f} MB packed, {total / 1e6:.1f} MB unpacked), sha256 {digest}')
    programs = sum(1 for e in entries if e.get('executable'))
    print(f'{zip_archive} ({zip_archive.stat().st_size / 1e6:.1f} MB, {len(entries)} files, {programs} marked executable), '
          f'sha256 {outer["zip"]["sha256"]}')
    print(f'{sidecar}')
    print('SSBM Nucleus installs the zip with its manifest (its tools/build/client_feed.py --platform linux checks them); '
          'the tar.gz is for a download by hand.')


if __name__ == '__main__':
    main()
