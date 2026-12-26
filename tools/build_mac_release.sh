#!/bin/bash
# Build the arm64 macOS app and its install-feed ZIP and manifest.
set -euo pipefail
cd "$(dirname "$0")/.."
build="${MELEE_MAC_BUILD_DIR:-build-mac-release}"
host_only=OFF
if [[ "${1:-}" == --host-only ]]; then host_only=ON; fi
nice -n 19 cmake -S . -B "$build" -G Ninja \
  -DMELEE_BUILD_NATIVE_MAC=ON -DNUCLEUS_PUBLIC_BUILD=ON -DMELEE_MAC_HOST_ONLY="$host_only" \
  -DMELEE_MOLTENVK_ARCHIVE="${MELEE_MOLTENVK_ARCHIVE:-}" \
  -DCMAKE_BUILD_TYPE=Release -DCMAKE_OSX_ARCHITECTURES=arm64 -DCMAKE_OSX_DEPLOYMENT_TARGET=15.0
gecko() {
  local objdump
  objdump="$(command -v aarch64-unknown-linux-gnu-objdump || command -v aarch64-linux-gnu-objdump)"
  nice -n 19 python3 tools/gecko_functions.py --mac --objdump "$objdump" "$build/game/melee_game.dbg" "$@"
}
if [[ ${1:-} == --gecko-only ]]; then
  nice -n 19 cmake --build "$build" --target melee_game --parallel 3
  gecko --output "$2"
  exit 0
fi
nice -n 19 cmake --build "$build" --target melee_source mac_shader_seed --parallel 3
if [[ "${1:-}" == --build-only || "$host_only" == ON ]]; then exit 0; fi
gecko --check
nice -n 19 python3 tools/package_mac_release.py --build "$build" "$@"
