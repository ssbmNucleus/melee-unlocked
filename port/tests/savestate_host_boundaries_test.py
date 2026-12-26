"""Exercise native snapshot exclusions and command side effects without loading a game DLL."""
import subprocess
from pathlib import Path
from tempfile import TemporaryDirectory

import fixture_compiler
from online_menu_test import ROOT, compiler_command, fixture
from source_test_helpers import body


def main():
    host = (ROOT / "port/app/source_host_savestates.cpp").read_text(encoding="utf-8")
    ring = (ROOT / "port/runtime/hle/native_savestate.cpp").read_text(encoding="utf-8")
    code = "".join(fixture.extract(host, name) for name in ("append_sound_driver_exclusions",
                   "begin_native_savestates", "native_capture", "native_load"))
    code += "uint32_t EngineStamp::next_stamp() {" + body(ring, "Engine::next_stamp") + "}"
    program = STUBS + code + CHECKS
    with fixture_compiler.executable("native-host-snapshot-exclusions", program, compiler_command(),
                                     ["-std=c++17", "-I", str(ROOT / "port/runtime/abi")]) as exe:
        if exe is not None:
            with TemporaryDirectory(prefix="snapshot-fixture-") as folder:
                subprocess.run([str(exe), str(Path(folder))], check=True, timeout=10)


STUBS = r'''
#include "mu_host.h"
#include <algorithm>
#include <array>
#include <cassert>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <string>
#include <vector>
namespace fs = std::filesystem;
std::array<uint8_t, 64> live{};
fs::path g_loaded_game_path;
int watch_checks, periodic_stats, preserve_logs, logged_exclusions, render_breaks, loaded_frame;
const char* extra_ranges;
namespace host {
void* game_image = live.data();
void log(const char* fmt, ...) {
  preserve_logs += std::strstr(fmt, "ignoring a savestate preserve list") != nullptr;
  logged_exclusions += std::strstr(fmt, "snapshot test exclusion") != nullptr;
}
namespace test_env { const char* getenv(const char*) { return extra_ranges; } }
}

namespace native_savestate {
std::vector<MuStateRegion> recorded_exclusions;
std::vector<MuStateRegion> subtract(const std::vector<MuStateRegion>& regions,
                                    const std::vector<MuStateRegion>& exclusions) {
  recorded_exclusions = exclusions;
  return regions;
}
}

struct Game {
  uint32_t snapshot_ranges(MuStateRegion* out, uint32_t size, MuSnapshotSidecar*) {
    if (size) *out = {live.data(), static_cast<uint32_t>(live.size())};
    return 1;
  }
  uint32_t state_exclusions(MuStateRegion*, uint32_t) { return 0; }
} g_game;
struct State {
  struct Counts { unsigned captures, loads; } counts{};
  std::vector<MuStateRegion> memory;
  int slots = 0, tag = -1;
  void begin(std::vector<MuStateRegion> ranges, int capacity, MuSnapshotSidecar) { memory = ranges; slots = capacity; }
  bool active() const { return !memory.empty(); }
  const auto& spans() const { return memory; }
  size_t bytes() const { return live.size(); }
  auto stats() const { return counts; }
  void capture(int frame) { ++counts.captures; tag = frame; }
  bool load(int frame) { return frame == tag && ++counts.loads; }
} g_savestates;

namespace gx { void mark_discontinuity(bool rollback) { assert(rollback); ++render_breaks; } }
namespace slippi::online { void note_rollback(int frame) { loaded_frame = frame; } }
void mem1_watch_begin(const std::vector<MuStateRegion>& ranges) { assert(ranges[0].address == live.data()); }
void mem1_watch_check() { ++watch_checks; }
void log_savestate_stats(const char*) { ++periodic_stats; }
void begin_native_savestates(int slots = 7);
uint32_t read_be32(const uint8_t* p) {
  return (uint32_t(p[0]) << 24) | (uint32_t(p[1]) << 16) | (uint32_t(p[2]) << 8) | p[3];
}
struct EngineStamp { uint32_t stamp_gen_ = 0; std::vector<uint32_t> stamp_{8, 9}; uint32_t next_stamp(); };
'''

CHECKS = r'''
int main(int argc, char** argv) {
  assert(argc == 2);
  g_loaded_game_path = fs::path(argv[1]) / "fixture.dll";
  std::ofstream(g_loaded_game_path, std::ios::binary) << "fixture";
  const auto exclusion_path = fs::path(argv[1]) / "fixture.snapexcl";
  const auto write = [&](const char* text) { std::ofstream(exclusion_path) << text; };
  write("# dll_size 7\n# comment without a range\n10 3\n14 0\n20 2\n");
  char ranges[120];
  const auto base = reinterpret_cast<uintptr_t>(live.data());
  std::snprintf(ranges, sizeof ranges, "%llx-%llx,%llx-%llx,%llx:%llx",
                (unsigned long long)base, (unsigned long long)base + 4,
                (unsigned long long)base + 8, (unsigned long long)base + 8,
                (unsigned long long)base + 12, (unsigned long long)base + 15);
  extra_ranges = ranges;
  begin_native_savestates(7);
  auto& exclusions = native_savestate::recorded_exclusions;
  assert(exclusions.size() == 3 && g_savestates.slots == 7);
  assert(exclusions[0].address == live.data() + 16 && exclusions[0].size == 3);
  assert(exclusions[1].address == live.data() + 32 && exclusions[1].size == 2);
  assert(exclusions[2].address == live.data() && exclusions[2].size == 4);
  assert(logged_exclusions == 1);
  extra_ranges = nullptr;
  for (const char* refused : {"# dll_size 9\n10 3\n", "10 3\n", "# dll_size 7\n14 0\n"}) {
    write(refused);
    begin_native_savestates(7);
    assert(exclusions.empty());
  }

  for (int frame = 1; frame <= 1000; ++frame) native_capture(frame);
  assert(watch_checks == 16 && periodic_stats == 1 && g_savestates.tag == 1000);
  uint8_t payload[32]{};
  assert(!native_load(999, payload) && render_breaks == 0 && loaded_frame == 0);
  assert(native_load(1000, payload) && render_breaks == 1 && loaded_frame == 1000);
  assert(preserve_logs == 0);
  payload[7] = 1;
  assert(native_load(1000, payload) && preserve_logs == 1);

  EngineStamp engine;
  assert(engine.next_stamp() == 1 && engine.next_stamp() == 2);
  assert((engine.stamp_ == std::vector<uint32_t>{8, 9}));
  engine.stamp_gen_ = UINT32_MAX;
  assert(engine.next_stamp() == 1 && (engine.stamp_ == std::vector<uint32_t>{0, 0}));
}
'''


if __name__ == "__main__":
    main()
