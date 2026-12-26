// Border art drawn behind the game picture.
// SPDX-License-Identifier: GPL-2.0-or-later
#pragma once
#include "gx_core.h"
#include <cstdint>
#include <memory>
#include <string>
#include <vector>

namespace gx::border_art {

// A published Media Foundation frame. RGB32 is BGRA in memory, matching the DXGI format used by
// both renderer backends. The shared_ptr keeps a worker-owned frame immutable during GPU upload.
struct Frame {
  uint32_t width = 0, height = 0;
  uint64_t serial = 0;
  std::vector<uint8_t> bgra;
};

void report_backend_failure(const std::string& message);

// Border art: a picture (PNG, JPG, BMP) or looping MP4 from the Borders folder next to the program,
// drawn across the window behind the game picture so it shows in the bars beside a 4:3 picture.
// `file` is a name in the Borders folder; empty turns it off.
void set_border(const std::string& file);
// *rows_reversed: the frame's rows run bottom to top (the video decoder's frames do, pictures do not).
std::shared_ptr<const Frame> border_frame(bool* rows_reversed);
void open_border_folder();
void open_video_folder();

// Character select draws the 3D backdrop first. Its first big texture is a player-card atlas.
// Require the old minimum backdrop length so setup draws alone cannot cover a menu with video.
inline const DrawCall* css_foreground(const gx::Frame& frame) {
  unsigned backdrop = 0;
  for (const auto& cmd : frame.commands) {
    if (cmd.kind != FrameCommand::Draw) continue;
    const auto& draw = frame.draws.at(cmd.index);
    for (const auto& texture : draw.textures)
      if (texture.used) return backdrop >= 8 ? &draw : nullptr;
    ++backdrop;
  }
  return nullptr;
}
inline bool css_scene(const gx::Frame& frame) {
  const auto m = frame.scene_major;
  if (m >= 3 && m <= 5) return frame.scene_minor == 0x70;  // Classic, Adventure and All-Star
  return !frame.scene_minor && (m == 2 || m == 8 || m == 0x0f || (m >= 0x10 && m <= 0x13) ||
                                (m >= 0x1b && m <= 0x26) || m == 0x2b);
}
struct CssLayer {
  const DrawCall* before = nullptr;
  const EfbCopy* screen = nullptr;
  std::shared_ptr<const Frame> image;
};
CssLayer css_layer(const gx::Frame& frame, bool enabled);

}  // namespace gx::border_art
