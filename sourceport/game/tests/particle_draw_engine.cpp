// SPDX-License-Identifier: GPL-2.0-or-later
#include "native_savestate.h"

extern "C" uint32_t mu_snapshot_ranges(MuStateRegion*, uint32_t, MuSnapshotSidecar*);

namespace {
native_savestate::Engine engine;
}

extern "C" void begin_states() {
  MuSnapshotSidecar sidecar{};
  std::vector<MuStateRegion> ranges(mu_snapshot_ranges(nullptr, 0, nullptr));
  mu_snapshot_ranges(ranges.data(), static_cast<uint32_t>(ranges.size()), &sidecar);
  engine.begin(native_savestate::subtract(ranges, {}), 7, sidecar);
}

extern "C" void capture_state(int32_t frame) { engine.capture(frame); }
extern "C" int load_state(int32_t frame, int keep) {
  return keep ? engine.load_keep(frame) : engine.load(frame);
}
extern "C" unsigned state_chunks() { return static_cast<unsigned>(engine.last_chunks()); }
extern "C" void keep_reference() { engine.keep_reference(1); }
extern "C" int reference_matches() { return engine.compare_reference().empty(); }
