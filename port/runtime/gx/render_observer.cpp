// Native render metadata controls.
// SPDX-License-Identifier: GPL-2.0-or-later
#include "render_observer.h"
#include "gx_core.h"
#include "rtx_semantics.h"

#include <atomic>

namespace gx {
namespace {
bool authored_enabled = false;
std::atomic<bool> owner_tracking{false};
}  // namespace

void set_authored_capture(bool enabled) { authored_enabled = enabled; }
bool authored_capture_enabled() { return authored_enabled; }
void set_owner_tracking(bool enabled) { owner_tracking.store(enabled, std::memory_order_relaxed); }

bool owner_tracking_enabled() {
  // The removed path tracer told fighters from the stage by these too (rtx_semantics.h, dormant).
  return owner_tracking.load(std::memory_order_relaxed) || predict_owners() || rtx_semantics_enabled() ||
         // The Arcade look's 2D camera and background find the fighters by their skinned draws
         // and scenery tags (token 0xF7 rides with owner tracking).
         arcade_camera_2d_active() || arcade_backdrop_enabled().load(std::memory_order_relaxed);
}

}  // namespace gx
