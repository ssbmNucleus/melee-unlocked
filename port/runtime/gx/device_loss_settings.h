// Direct3D 11 after a lost graphics device (gx_d3d11.cpp check): which faults lower the saved video
// settings, what they become, and the notice the next start shows. The game starts again by itself
// after any loss; only running out of graphics memory makes the settings lighter, and lighter is never
// heavier than what was in use (owner, client ticket 41). From Hero88go/melee-unlocked 0b4e1cac, whose
// version lowered them after any texture failure or a second loss and wrote internal resolution Auto.
// SPDX-License-Identifier: GPL-2.0-or-later
#pragma once
#include <algorithm>
#include <cstdint>
#include <string>

namespace gx::device_loss {

constexpr uint32_t kOutOfMemory = 0x8007000Eu;   // E_OUTOFMEMORY
// A failed texture creation, or the reason a removed device gives, that means graphics memory ran out.
// Anything else (a format or size the card refuses, a hung or reset driver) does not count.
inline bool out_of_memory(uint32_t result) { return result == kOutOfMemory; }
// Whether a lost device lowers the settings for the next start: a texture that did not fit in graphics
// memory earlier in the session, or a device removed for memory. A plain loss, the first or a later one,
// only starts the game again.
inline bool lowers_settings(int textures_out_of_memory, uint32_t removed_reason) {
  return textures_out_of_memory > 0 || out_of_memory(removed_reason);
}
// Whether a failed creation of the internal resolution's targets (the EFB and the MSAA color and depth)
// lowers the settings and starts the game again: only when graphics memory ran out, as a device removed
// for memory does. A size or format the card refuses stays the error it was.
inline bool target_lowers_settings(uint32_t result) { return out_of_memory(result); }
// The internal resolution the next start uses: half the one in use (an Auto setting counts as the scale
// it picked for the window), at least Native (1), at most the settings' largest (8). Never Auto (0):
// Auto picks from the window height, 3x at 1080p and 5x at 2160p, which can be heavier than the
// player's own choice.
constexpr int kMaxSavedScale = 8;
inline int lowered_scale(int scale_in_use) { return std::clamp(scale_in_use / 2, 1, kMaxSavedScale); }
// The lines added to the settings file: a later key wins when it is read. MSAA and SSAA off are always
// lighter.
inline std::string settings_lines(int scale) {
  return "\nscale " + std::to_string(scale) + "\nmsaa 1\nssaa 1\n";
}
// The internal resolution by its name in Settings > Video.
inline std::string resolution_name(int scale) { return scale <= 1 ? std::string("Native") : std::to_string(scale) + "x"; }
// What the player is told on the next start.
inline std::string notice(int scale) {
  return "The graphics card ran out of memory, so the game started again with lighter video settings: "
         "internal resolution " + resolution_name(scale) + ", MSAA and SSAA off. You can change them in Settings > Video.";
}

}  // namespace gx::device_loss
