#!/bin/bash
# Builds the native Linux game and Source Port from this tree and packages
# release/NucleusClient-<version>-linux-x86_64.{tar.gz,zip,manifest.json}. Run on Linux or WSL (Ubuntu 24.04):
#   bash tools/build_linux_release.sh [--tag unlocked-v<version>] [--skip-compat]
set -euo pipefail
cd "$(dirname "$0")/.."
# DXC's libdxcompiler.so (not in the repository), which the build's DXC test and the package use.
python3 tools/fetch_graphics_dlls.py --dxc-linux
# Squad Strike is built into the host and the game library.
# --public: the player release (NUCLEUS_PUBLIC_BUILD on both halves); the packager refuses anything else.
python3 tools/build_linux.py --public
# The compatibility build for processors without AVX2.
python3 tools/build_linux.py --public --cpu SSE2 --build-dir build-linux-compat --game-build-dir build-linux-game-compat
# Every function a Gecko code may make "return at once" must still be one GCC here never copied into a
# caller (sourceport/game/shim/mu_gecko_functions_linux.inc). If this fails, regenerate it:
#   python3 tools/gecko_functions.py --linux --objdump objdump build-linux-game/melee_game.dbg build-linux-game-compat/melee_game.dbg
gecko=(python3 tools/gecko_functions.py --linux --objdump objdump build-linux-game/melee_game.dbg build-linux-game-compat/melee_game.dbg)
if [[ ${1:-} == --gecko-only ]]; then
  exec "${gecko[@]}" --output "$2"
fi
"${gecko[@]}" --check
python3 tools/package_linux_release.py "$@"
