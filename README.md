# Nucleus Unlocked

Nucleus Unlocked is a fork of [Melee Unlocked](https://github.com/Hero88go/melee-unlocked), a native PC port of Super Smash Bros. Melee (NTSC 1.02), built on [Melee Unlocked: Slippi Ranked](https://github.com/0xburn/melee-unlocked-slippi-ranked).

It has one engine, the Source Port: `melee_source.exe` runs `melee_game.dll`, compiled from the Melee decompilation. You need your own Melee NTSC 1.02 ISO.

## Play

- **Windows x64:** Extract the zip and double-click `melee_source.exe`; it asks for your ISO once and remembers it (or reads `melee.iso` in its folder). You can also launch it from SSBM Nucleus (`melee_source.exe --help` lists all options). Escape closes the game; F1 opens the separate settings window.
- **Mac:** Extract the zip, open Nucleus, and select your ISO (macOS 15+, native Apple Silicon).
- **Ranked:** Sign in to Slippi Launcher with a Ranked-enabled account, then choose **Online > Ranked**.
- Install menu art through **Mods > Browse > Menus**. Use **Mods > Manage > Menus** to restore a part to **Default**. The settings line `modsmenus 0` disables Menus.

## Build

- **Windows:** Run `build.bat`, or follow [docs/build-source-port.md](docs/build-source-port.md) (MSVC 2022 host + MinGW-w64 GCC 14+ game DLL).
- **Linux:** `bash tools/build_linux_release.sh` ([port/linux/README.txt](port/linux/README.txt)).
- **Mac:** [port/mac/README.md](port/mac/README.md).

For the base project's controls and background, see [Melee Unlocked](https://github.com/Hero88go/melee-unlocked).

For a Windows Ninja build, use an x64 VS 2022 Developer Prompt with Ninja on PATH.
Initialize the submodule and apply the patch as in the build guide, then run

~~~bat
cmake -S sourceport/game -B build-gcc -G Ninja -DCMAKE_TOOLCHAIN_FILE=../cmake/mingw-w64-x86_64.cmake -DMELEE_MINGW_ROOT=C:/toolchains/mingw64 -DMELEE_DEV_FAST=ON
cmake -S . -B build-host -G "Ninja Multi-Config" -DCMAKE_CONFIGURATION_TYPES=Release -DMELEE_DEV_FAST=ON
cmake --build build-gcc --target melee_game
cmake --build build-host --config Release --target melee_source
python tools/run_tests.py quick --build
~~~

For the player configuration, replace -DMELEE_DEV_FAST=ON with -DNUCLEUS_PUBLIC_BUILD=ON
on both configure lines. For play, copy the DLL and its .syms and .snapexcl files
beside the executable. This source snapshot omits runtime DAT files, including the
custom stage page artwork. Use the matching release's Sys and SysPlayback folders
for full runtime assets. The build and quick tests need neither those files nor a disc.
