// SPDX-License-Identifier: GPL-2.0-or-later
#pragma once
#include <cstdint>
#include <vector>

struct MuStatePod;

namespace host {

void init_state_digest();        // source path skips boot_setup but shares the digest writer
// Based on Squad Strike by Chris (x9x9x9x9x9), https://github.com/x9x9x9x9x9/squad-strike v1.0.0, used with the author's permission (11-03-2026)
void squad_digest_observe(int32_t body, int32_t frontier, bool ending);

extern void (*native_state_snapshot)(MuStatePod*);
extern float (*native_draw_aspect)();  // selected by the game for the scene it is drawing
// The game's current mode/scene (GameRouting::curr_mode, curr_state_id), read the same way for
// both builds (native_state_snapshot when the source port is running, direct guest reads
// otherwise). Used by an @scene script directive to align input to a game point instead of an
// absolute retrace, so the same script drives both builds into the same match despite differing
// boot and menu timing. Safe to call every retrace; cheap either way.
void current_scene(uint32_t* major, uint32_t* minor, uint32_t* match_frame);

// Frame id read by the optional sampling profiler. It is atomic because the
// profiler reads it from its sampling thread while the simulation advances it.
uint32_t profiler_frame_id();
const std::vector<uint32_t>& slow_sim_frames();

}  // namespace host
