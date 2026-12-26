# macOS builds

## Native Apple Silicon client (arm64)

Requirements: macOS 15+, Xcode, CMake 3.25+, Ninja, Python 3.12+, SDL2, libusb, and an AArch64 Linux
cross-toolchain (GCC 14+ and GNU binutils on `PATH`). GCC is required for `scalar_storage_order`; the
Mac host loads the AArch64 ELF game library directly with no Rosetta or Linux runtime.

### Set up a Mac from nothing

With Xcode and Apple Silicon Homebrew, install missing tools with `brew install cmake ninja python@3.12`.
In Bash over SSH, keep dependencies outside every checkout.

```sh
set -e
export PATH="/opt/homebrew/opt/python@3.12/libexec/bin:/opt/homebrew/bin:$HOME/.local/bin:$PATH"
d="$HOME/Projects/meleeunlocked/deps"
mkdir -p "$d/0.2.0" ~/.local/{bin,lib/cmake,include/libusb-1.0}
cd "$d"
brew tap messense/macos-cross-toolchains
t=aarch64-unknown-linux-gnu
f=messense/macos-cross-toolchains/$t
brew fetch --build-from-source "$f"
pkg=$(brew --cache --build-from-source "$f")
echo "0f224db36d8572489f09ed5bce39f189eee998f9ab4f8ea07f510d6c7078caa3  $pkg" | shasum -a 256 -c -
tar xzf "$pkg"
ln -s "$d/$t/bin/$t"-* ~/.local/bin/
export MELEE_MOLTENVK_ARCHIVE="$d/MoltenVK-v1.4.2-macos.tar"
curl -fsSL https://github.com/KhronosGroup/MoltenVK/releases/download/v1.4.2/MoltenVK-macos.tar -o "$MELEE_MOLTENVK_ARCHIVE"
```

The tap ships GCC 15.2.0 prebuilt. CMake checks the MoltenVK hash and downloads it if the variable is unset.

From the signed 0.2.0 Mac ZIP, extract `Nucleus.app/Contents/Resources/bin/{glslangValidator,spirv-cross}`
and `Contents/Frameworks/{libSDL2-2.0.0.dylib,libusb-1.0.0.dylib}` into one folder. From there run
`scp glslangValidator spirv-cross libSDL2-2.0.0.dylib libusb-1.0.0.dylib <mac>:<deps folder>/`.
These versions reproduce the shader seed and target macOS 15. Homebrew's macOS 27 bottles target 27 and
`sdl2-compat` needs an unbundled SDL3. If installed for this build, run `brew unlink sdl2-compat libusb`.

Back in the Mac shell, install matching headers and SDL's CMake files. CMake searches
`PATH` directly for libusb, hence the two links in `~/.local/bin`.

```sh
chmod 755 0.2.0/{glslangValidator,spirv-cross}
ln -s "$d"/0.2.0/{glslangValidator,spirv-cross} ~/.local/bin/
curl -fsSL https://github.com/libsdl-org/SDL/releases/download/release-2.32.10/SDL2-2.32.10.tar.gz -o SDL2-2.32.10.tar.gz
tar xzf SDL2-2.32.10.tar.gz
nice -n 19 cmake -S SDL2-2.32.10 -B sdl-build -G Ninja -DCMAKE_BUILD_TYPE=Release \
  -DCMAKE_OSX_DEPLOYMENT_TARGET=15.0 -DCMAKE_INSTALL_PREFIX="$d/sdl2" -DSDL_STATIC=OFF -DSDL_TEST=OFF
nice -n 19 cmake --build sdl-build --target install -j3
ln -s "$d/sdl2/lib/cmake/SDL2" ~/.local/lib/cmake/
ln -s "$d/sdl2/include/SDL2" ~/.local/include/
ln -s "$d/sdl2/lib/libSDL2main.a" "$d"/0.2.0/{libSDL2-2.0.0.dylib,libusb-1.0.0.dylib} ~/.local/lib/
curl -fsSL https://github.com/libusb/libusb/releases/download/v1.0.29/libusb-1.0.29.tar.bz2 -o libusb-1.0.29.tar.bz2
tar xjf libusb-1.0.29.tar.bz2 libusb-1.0.29/libusb/libusb.h
ln -s "$d/libusb-1.0.29/libusb/libusb.h" ~/.local/include/libusb-1.0/
ln -s libusb-1.0.0.dylib ~/.local/lib/libusb-1.0.dylib
ln -s ../include/libusb-1.0/libusb.h ../lib/libusb-1.0.dylib ~/.local/bin/
```

### Build from a clean checkout

```sh
nice -n 19 cmake -S . -B build-mac -G Ninja -DMELEE_BUILD_NATIVE_MAC=ON \
  -DMELEE_MOLTENVK_ARCHIVE="$MELEE_MOLTENVK_ARCHIVE" \
  -DCMAKE_BUILD_TYPE=Release -DCMAKE_OSX_ARCHITECTURES=arm64 -DCMAKE_OSX_DEPLOYMENT_TARGET=15.0
nice -n 19 cmake --build build-mac --target melee_source --parallel 3
```

Output: `build-mac/port/mac/full/`. Pass `--iso <melee.iso>` to launch; put `glslangValidator` and
`spirv-cross` on `PATH` for shader translation in unbundled runs. For automated runs set
`MELEE_AGENT_COPY=1`, isolated `--user-dir` and `--settings-path`, `--hidden --no-dialogs --volume 0 --no-music`
and a timeout. `tools/agent_launch.py` supplies these guardrails.

For native Mac quick checks, build the host tests and run their CTest label. The cross-compiled
game test executables require Linux.

```sh
PYTHONPATH=tools nice -n 19 python3 -c 'from pathlib import Path; import run_tests as r; raise SystemExit(r.build_programs("host", Path("build-mac").resolve(), "quick", "Release"))'
MELEE_AGENT_COPY=1 nice -n 5 ctest --test-dir build-mac -C Release -L '^quick$' -j3 --output-on-failure
```

For a local unsigned smoke test, run this optional block once before packaging. It sets the
final library search path so packaging leaves the linked executable intact.

```sh
b=build-mac-release
mkdir -p "$b/port/mac/Frameworks"
ln -s "$d"/0.2.0/{libSDL2-2.0.0.dylib,libusb-1.0.0.dylib} "$b/port/mac/Frameworks/"
nice -n 19 cmake -S . -B "$b" -G Ninja -DMELEE_BUILD_NATIVE_MAC=ON -DNUCLEUS_PUBLIC_BUILD=ON \
  -DMELEE_MOLTENVK_ARCHIVE="$MELEE_MOLTENVK_ARCHIVE" -DCMAKE_BUILD_WITH_INSTALL_RPATH=ON \
  -DCMAKE_INSTALL_RPATH=@executable_path/../Frameworks -DCMAKE_BUILD_TYPE=Release \
  -DCMAKE_OSX_ARCHITECTURES=arm64 -DCMAKE_OSX_DEPLOYMENT_TARGET=15.0
```

From a clean checkout with the pinned private submodule, build the public app, feed ZIP
and format 1 manifest in `release/`. Pass `--adhoc` only for a local test signature.

```sh
MELEE_AGENT_COPY=1 nice -n 19 bash tools/build_mac_release.sh
```

Regenerate the arm64 Gecko function table after a game or compiler change:

```sh
python3 tools/gecko_functions.py --mac --objdump aarch64-unknown-linux-gnu-objdump \
  build-mac/game/melee_game.dbg
```

**Darwin 4 GiB note:** Darwin reserves the low 4 GiB of an arm64 process. 32-bit disc slots hold the
console address and add the high word on pointer read; keep address arithmetic pointer-width until
writing a disc or GX word.

## Legacy x86-64 scripts

`port/mac/build_full.py`, `port/mac/package_full.py`, `port/mac/check_full.py`, and
`port/mac/build-app.sh` target x86-64 macOS (Rosetta 2 on Apple Silicon) with an x86-64 Linux ELF game
library (`MELEE_GAME_LIBRARY`, compiled with `-fno-stack-protector` and `melee_game.snapexcl`, `TM/`,
and `Sys/GC/dsp_coef.bin` beside it). See `build_full.py --help`, `package_full.py --help`, and `check_full.py`.

The ELF loader rejects unsupported strong imports, relocation types, and Linux stack-canary
accesses. It will not patch an incompatible library to make it load.
For an SSH-run digest on a sleeping display use `--headless`: a hidden window can still block
in `SDL_GL_SwapWindow`.
