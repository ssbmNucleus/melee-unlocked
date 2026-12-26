"""Incremental x86-64 macOS host build."""
from pathlib import Path
import argparse, concurrent.futures, hashlib, json, os, shlex, shutil, subprocess, sys, time
ROOT = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(ROOT / 'tools'))
from check_mod_boundary import check_sources, membership_errors, read_manifest

def build_dir():
    return ROOT / 'build-mac-full-squad'

BUILD = build_dir()
DEFAULT_GAME_LIBRARY = ROOT / 'build-mac-input' / 'melee_game.so'
GAME_LIBRARY = Path(os.environ.get('MELEE_GAME_LIBRARY', str(DEFAULT_GAME_LIBRARY))).resolve()
SDL = ROOT.parent / 'deps/sdl2'
# An x86-64 libusb 1.0 distribution (include/libusb-1.0/libusb.h, lib/libusb-1.0.0.dylib), as for SDL2:
# port/third_party/libusb keeps only the Windows backend since 45a7484c, so the Mac no longer builds it.
LIBUSB = ROOT.parent / 'deps/libusb'

def memory_gate():
    while True:
        output = subprocess.check_output(['memory_pressure'], text=True)
        line = next(s for s in output.splitlines() if 'free percentage' in s)
        print(line, flush=True)
        if int(line.split()[-1].rstrip('%')) >= 15:
            return
        print('Below 15%; waiting 60 seconds', flush=True)
        time.sleep(60)

def generate(command, path):
    pending = path.with_suffix('.pending' + path.suffix)
    pending.parent.mkdir(parents=True, exist_ok=True)
    subprocess.run([*command, str(pending)], check=True)
    if not path.exists() or pending.read_bytes() != path.read_bytes():
        pending.replace(path)
    else:
        pending.unlink()

def main():
    global BUILD
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--host-only', action='store_true', help='Compile and link the host without game assets or packaging')
    parser.add_argument('--menu-archives', action=argparse.BooleanOptionalAction,
                        default=os.environ.get('MU_MENU_ARCHIVES', 'ON').upper() in ('ON', '1', 'TRUE'),
                        help='Build installed menu archives; match the guest library setting')
    parser.add_argument('--new-stages', action=argparse.BooleanOptionalAction,
                        default=os.environ.get('MU_NEW_STAGES', 'ON').upper() in ('ON', '1', 'TRUE'),
                        help='Build installed stages; match the guest library setting')
    parser.add_argument('--texture-packs', action=argparse.BooleanOptionalAction,
                        default=os.environ.get('MU_TEXTURE_PACKS', 'ON').upper() in ('ON', '1', 'TRUE'),
                        help='Build the optional local texture source')
    args = parser.parse_args()
    BUILD = build_dir()
    os.chdir(ROOT)
    BUILD.mkdir(exist_ok=True)
    needed_inputs = [SDL/'include/SDL2/SDL.h', SDL/'lib/libSDL2-2.0.0.dylib',
                     LIBUSB/'include/libusb-1.0/libusb.h', LIBUSB/'lib/libusb-1.0.0.dylib']
    if not args.host_only:
        needed_inputs += [GAME_LIBRARY, GAME_LIBRARY.with_suffix('.snapexcl'), GAME_LIBRARY.parent/'Sys/GC/dsp_coef.bin']
    for needed in needed_inputs:
        if not needed.exists():
            sys.exit(f'Missing on-disk input: {needed}')
    generate(['python3', 'tools/generate_fobj_host.py'], BUILD/'gen/FObjHost.cpp')
    generate(['python3', 'tools/native_recording_codes.py'], BUILD/'gen/native_recording_codes.h')
    sources = []
    for directory in ['ppc', 'hle', 'host', 'gx']:
        sources += sorted(Path('port/runtime', directory).glob('*.cpp'))
    removed = {'gx_d3d11', 'gx_d3d12',
               'gx_backend', 'pc_settings_dx11', 'audio'}
    sources = [p for p in sources if p.stem not in removed]
    sources += sorted(Path('port/runtime/mu_net').glob('*.cpp'))
    sources += [Path('port/mods', name) for name in ('dat_archive_normalize.cpp', 'release_scope.cpp')]
    if args.texture_packs:
        sources.append(Path('port/mods/texture_packs.cpp'))
    if args.new_stages:
        sources += [Path('port/mods', name) for name in
                    ('new_stages.cpp', 'new_stage_provider.cpp', 'new_stage_browser.cpp')]
    if args.menu_archives:
        sources += [Path('port/mods', name) for name in
                    ('menu_archives.cpp', 'menu_archive_provider.cpp', 'menu_archive_browser.cpp')]
    sources += [Path(p) for p in ['port/third_party/slippilib/SlippiGame.cpp', 'port/linux/compat/compat.cpp',
        'port/linux/xinput_sdl.cpp', 'port/linux/hid_linux.cpp', 'port/linux/renderer_gl.cpp',
        'port/linux/renderer_presenter.cpp', 'port/mac/mac_gl.mm', 'port/mac/file_picker.mm', 'port/mac/elf_loader.cpp', str(BUILD.relative_to(ROOT)/'gen/FObjHost.cpp'),
        'port/app/main.cpp', 'port/app/source_guest_boundary.cpp', 'port/app/source_p2p.cpp',
        'port/app/crash_report.cpp', 'port/app/sim_profiler.cpp', 'port/app/early_start.cpp', 'port/app/replay_args.cpp',
        'port/app/cosmetics_cli.cpp', 'port/app/startup_parse.cpp', 'port/app/startup_early.cpp', 'port/app/startup_launch.cpp', 'port/app/mod_content_wiring.cpp']]
    sources += sorted(Path('port/app').glob('source_host*.cpp'))   # the host, one file per family (source_host_internal.h)
    sources += sorted(Path('port/linux/full').glob('*.cpp'))
    sources += sorted(Path('port/third_party/enet').glob('*.c'))
    sources += sorted(Path('port/third_party/monocypher').glob('*.c'))
    # .slpz replays (main.cpp playable_replay and the compress path): replay_slpz.cpp and zstd both ways, as
    # port/app/replay_slpz.cmake builds them for Windows and Linux.
    sources += [Path('port/app/replay_slpz.cpp'), Path('port/app/file_writers.cpp')]
    for part in ['common', 'decompress', 'compress']:
        sources += sorted(Path('port/third_party/zstd', part).glob('*.c'))
    sources += [Path('port/third_party/imgui', p) for p in ['imgui.cpp','imgui_draw.cpp','imgui_tables.cpp',
        'imgui_widgets.cpp','backends/imgui_impl_sdl2.cpp','backends/imgui_impl_opengl3.cpp','backends/imgui_impl_vulkan.cpp']]
    boundary = read_manifest(ROOT)
    errors = check_sources(ROOT, 'host', boundary) + membership_errors(
        'host', args.menu_archives, (p.as_posix() for p in sources), boundary['owners'], args.new_stages,
        music=False, textures=args.texture_packs)
    if errors:
        sys.exit('\n'.join(errors))
    version = (ROOT/'VERSION').read_text().strip()
    flags = ['-arch','x86_64','-mmacosx-version-min=15.0','-O2','-g','-fno-strict-aliasing',
             '-ffp-contract=off','-pthread','-Wno-unknown-pragmas','-Wno-multichar','-Wno-deprecated-declarations']
    cpp = ['-std=c++17','-include','port/linux/compat/windows.h','-DMELEE_LINUX','-DGX_PC_SETTINGS',
           '-DMELEE_SOURCE_PORT', f'-DMELEE_PORT_VERSION="{version}"','-DMELEE_CPU_BASELINE_NAME="AVX2"',
           '-DMELEE_PLAYBACK_GCT_BASE=0u','-DMELEE_PLAYBACK_GCT_SIZE=0u','-DGX_SHADER_CACHE_VERSION="mac-gl-1"',
           # The Vulkan renderer (gx_vulkan.cpp, MoltenVK on the Mac) opens the loader at run time: headers only.
           '-DIMGUI_IMPL_VULKAN_NO_PROTOTYPES',            f'-DMU_EXTRA_MOD_CATEGORY={int(args.menu_archives)}',
           f'-DMU_NEW_STAGES={int(args.new_stages)}', f'-DMU_TEXTURE_PACKS={int(args.texture_packs)}',
           '-DMU_SQUAD=1']
    for p in ['port/linux/compat','port/linux','port/app','port/runtime/ppc','port/runtime/hle','port/runtime/host',
              'port/runtime/gx','port/runtime/mu_net','port/runtime/abi','port/third_party','native',str(BUILD/'gen'),
              'port/third_party/enet/include','port/third_party/monocypher','port/third_party/imgui',
              'port/third_party/imgui/backends','port/third_party/vulkan-headers/include',str(SDL/'include'),str(SDL/'include/SDL2')]:
        cpp += ['-I'+p]
    cflags = ['-DHAS_SOCKLEN_T=1','-DHAS_POLL=1','-DHAS_FCNTL=1','-DHAS_MSGHDR_FLAGS=1',
              '-DHAS_GETADDRINFO=1','-DHAS_GETNAMEINFO=1','-DHAS_INET_PTON=1','-DHAS_INET_NTOP=1',
              '-Iport/third_party/enet/include']
    objects = BUILD/'objects'
    objects.mkdir(exist_ok=True)
    def compile_one(source):
        obj = objects/(str(source).replace('/','_')+'.o')
        dep, stamp = obj.with_suffix('.d'), obj.with_suffix('.flags')
        opts = [*flags, *(['-std=c++17'] if source.suffix == '.mm' else cflags if source.suffix == '.c' else cpp)]
        if source.name == 'gc_adapter.cpp':
            opts.append('-I'+str(LIBUSB/'include/libusb-1.0'))
        if source.suffix == '.mm':
            opts.append('-DMU_SQUAD=1')
        if source.as_posix() not in ('port/app/main.cpp', 'port/app/early_start.cpp', 'port/app/crash_report.cpp'):
            opts += ['-mavx2', '-mfma']
        if source.as_posix().startswith('port/third_party/zstd/') or source.as_posix() == 'port/app/replay_slpz.cpp':
            # replay_slpz.cmake's flags: no assembly (the Huffman fast path is a .S file), zstd's xxhash kept private.
            opts += ['-DZSTD_DISABLE_ASM=1', '-DXXH_NAMESPACE=ZSTD_'] + (['-w'] if source.suffix == '.c' else [])
        fingerprint = hashlib.sha256(repr(opts).encode()).hexdigest()
        dependencies = [source]
        if dep.exists():
            dependencies += [Path(p) for p in shlex.split(dep.read_text().replace('\\\n',' ').split(':',1)[1])]
        fresh = (obj.exists() and stamp.exists() and stamp.read_text() == fingerprint and
                 all(p.exists() and p.stat().st_mtime <= obj.stat().st_mtime for p in dependencies))
        if not fresh:
            memory_gate()
            print('Compile',source,flush=True)
            subprocess.run(['/usr/bin/clang' if source.suffix == '.c' else '/usr/bin/clang++',*opts,
                            '-MMD','-MF',str(dep),'-c',str(source),'-o',str(obj)],check=True)
            stamp.write_text(fingerprint)
        return str(obj)
    # Keep failures bounded: submit two jobs at a time; do not continue a large batch after errors.
    paths = []
    with concurrent.futures.ThreadPoolExecutor(max_workers=2) as pool:
        for i in range(0,len(sources),2):
            paths += list(pool.map(compile_one,sources[i:i+2]))
    memory_gate()
    # The supplied libusb, under the name the host links and package_full.py bundles, found through @rpath.
    usb_library = BUILD/'libusb-1.0.dylib'
    usb_supplied = LIBUSB/'lib/libusb-1.0.0.dylib'
    if not usb_library.exists() or usb_supplied.stat().st_mtime > usb_library.stat().st_mtime:
        shutil.copyfile(usb_supplied, usb_library)
        usb_library.chmod(0o755)
        subprocess.run(['/usr/bin/install_name_tool', '-id', '@rpath/libusb-1.0.dylib', str(usb_library)], check=True)
    app_objects = [p for p in paths if Path(p).name.startswith('port_app_')]
    library = BUILD/'libfull_host.a'
    if library.exists():
        library.unlink()  # ar must not retain objects removed from the source list
    subprocess.run(['/usr/bin/ar', 'rcs', str(library), *[p for p in paths if p not in app_objects]], check=True)
    subprocess.run(['/usr/bin/clang++',*flags,*app_objects,str(library),str(usb_library),'-L'+str(SDL/'lib'),'-lSDL2-2.0.0','-lcurl','-liconv',
                    '-framework','OpenGL','-framework','AppKit','-framework','CoreGraphics','-framework','Security',
                    '-framework','CoreServices','-framework','CoreFoundation','-Wl,-pagezero_size,0x10000',
                    '-Wl,-rpath,@executable_path/../Frameworks','-Wl,-rpath,@executable_path','-Wl,-rpath,'+str(SDL/'lib'),
                    '-o',str(BUILD/'MeleeUnlocked')],check=True)
    (BUILD/'build-manifest.json').write_text(json.dumps({'version':version,
        'build_script':'port/mac/build_full.py',
        'host_entry':'port/app/main.cpp', 'squad_strike':True,
        'host_sha256':hashlib.sha256((BUILD/'MeleeUnlocked').read_bytes()).hexdigest()},indent=2)+'\n')
    print('Full host:',BUILD/'MeleeUnlocked',flush=True)
    if args.host_only:
        return
    subprocess.run([sys.executable, '-B', str(ROOT/'port/mac/package_full.py')], check=True)

if __name__ == '__main__':
    main()
