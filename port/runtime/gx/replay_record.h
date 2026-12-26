// SPDX-License-Identifier: GPL-2.0-or-later
#pragma once
#include <cstdint>
#include <filesystem>
#include <string>
#include <vector>

namespace gx {
struct ReplaySample {
  int32_t frame;
  double phase;
};

struct ReplayRecording {
  std::filesystem::path folder;
  std::vector<ReplaySample> samples;
  int width = 960, height = 720, fps = 0;
};

// The sample at an integer is the exact game image. Between integers we
// interpolate from the previous image to the one named by ReplaySample::frame.
bool load_replay_schedule(const std::filesystem::path& path, ReplayRecording& recording, std::string& error);

class ReplayImageWriter {
public:
  explicit ReplayImageWriter(const ReplayRecording& recording);
  void write(size_t index, ReplaySample shown, const std::vector<uint8_t>& rgb);
  void hold(size_t index, size_t source);
  void finish();

private:
  std::filesystem::path image_path(size_t index) const;
  const ReplayRecording& recording_;
  std::vector<ReplaySample> shown_;
};
}  // namespace gx
