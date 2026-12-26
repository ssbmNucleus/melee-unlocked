// Input delay changes the sampled controls, never the simulation clock.
// SPDX-License-Identifier: GPL-3.0-or-later
#include "host_state_observers.h"
#include "offline_input_delay.h"
#include "slippi_online.h"

namespace host::offline_delay {
void apply(PadState pads[4], bool gameplay) {
  static Queue queue;
  const int delay = slippi::online::config().delay;
  uint32_t major = 0, minor = 0, frame = 0;
  if (gameplay && delay > 0) current_scene(&major, &minor, &frame);
  queue.apply(pads, gameplay, delay, retrace_count(), (major << 16) | minor);
}
}  // namespace host::offline_delay
