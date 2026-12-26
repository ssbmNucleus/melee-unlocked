// SPDX-License-Identifier: GPL-2.0-or-later
#include "replay_record.h"
#include <cmath>
#include <cstdio>
#include <fstream>
#include <iomanip>
#include <limits>
#include <locale>
#include <sstream>
#include <stdexcept>
#include "../host/replay_control.h"

#define STB_IMAGE_WRITE_STATIC
#define STB_IMAGE_WRITE_IMPLEMENTATION
#define STBI_WRITE_NO_STDIO
#include "stb/stb_image_write.h"

namespace gx {
namespace fs = std::filesystem;

bool load_replay_schedule(const fs::path& path, ReplayRecording& recording, std::string& error) {
  std::ifstream in(path);
  if (!in) {
    error = "cannot open --record-schedule";
    return false;
  }
  std::string line;
  size_t line_number = 0;
  while (std::getline(in, line)) {
    ++line_number;
    if (line_number == 1 && line.compare(0, 3, "\xef\xbb\xbf") == 0) line.erase(0, 3);
    const auto first = line.find_first_not_of(" \t\r");
    if (first == std::string::npos) continue;
    const auto last = line.find_last_not_of(" \t\r");
    std::istringstream token(line.substr(first, last - first + 1));
    token.imbue(std::locale::classic());
    double time = 0.0;
    if (!(token >> time) || !token.eof() ||
        !std::isfinite(time) || time < replay_control::kFirstFrame || time > INT32_MAX) {
      error = "--record-schedule line " + std::to_string(line_number) + ": expected a finite replay time at or above -123";
      return false;
    }
    const double frame = std::ceil(time);
    recording.samples.push_back({static_cast<int32_t>(frame), 1.0 + (time - frame)});
  }
  if (!in.eof() || in.bad() || recording.samples.empty()) {
    error = "--record-schedule must contain at least one replay time";
    return false;
  }
  return true;
}

ReplayImageWriter::ReplayImageWriter(const ReplayRecording& recording)
    : recording_(recording), shown_(recording.samples.size()) {
  fs::create_directories(recording_.folder);
  if (!fs::is_empty(recording_.folder)) throw std::runtime_error("--record-video folder must be empty");
  // Claim the folder before writing any images. A second writer cannot also create the marker.
  if (!fs::create_directory(recording_.folder / ".recording"))
    throw std::runtime_error("--record-video folder is already in use");
}

fs::path ReplayImageWriter::image_path(size_t index) const {
  char name[48];
  std::snprintf(name, sizeof name, "frame_%06zu.png", index);
  return recording_.folder / name;
}

void ReplayImageWriter::write(size_t index, ReplaySample shown, const std::vector<uint8_t>& rgb) {
  std::ofstream out(image_path(index), std::ios::binary);
  const auto write_bytes = [](void* context, void* data, int size) {
    static_cast<std::ofstream*>(context)->write(static_cast<const char*>(data), size);
  };
  if (!out || !stbi_write_png_to_func(write_bytes, &out, recording_.width, recording_.height,
                                      3, rgb.data(), recording_.width * 3))
    throw std::runtime_error("cannot write a --record-video PNG");
  out.close();
  if (!out) throw std::runtime_error("cannot finish a --record-video PNG");
  shown_[index] = shown;
}

void ReplayImageWriter::hold(size_t index, size_t source) {
  fs::copy_file(image_path(source), image_path(index));
  shown_[index] = shown_[source];
}

void ReplayImageWriter::finish() {
  const auto pending = recording_.folder / ".recording" / "frames.json";
  std::ofstream out(pending, std::ios::binary);
  out.imbue(std::locale::classic());
  out << "{\"width\":" << recording_.width << ",\"height\":" << recording_.height
      << ",\"fps\":" << recording_.fps << ",\"frames\":[\n"
      << std::setprecision(std::numeric_limits<double>::max_digits10);
  for (size_t i = 0; i < shown_.size(); ++i) {
    if (i) out << ",\n";
    out << "{\"replay_frame\":" << shown_[i].frame << ",\"phase\":" << shown_[i].phase << '}';
  }
  out << "\n]}\n";
  out.close();
  if (!out) throw std::runtime_error("cannot write --record-video frames.json");
  fs::rename(pending, recording_.folder / "frames.json");
  fs::remove(recording_.folder / ".recording");
}
}  // namespace gx
