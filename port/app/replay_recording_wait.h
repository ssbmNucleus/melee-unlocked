// When playback stops waiting for the next frame of a replay that has no Game End yet.
// A recording that was never finished (the game or Dolphin closed in the middle of the match, so the
// file has no Game End and no metadata) gets no more frames, and the game does not stop on a frame it
// cannot fetch: the match would go on with nobody pressing anything until its timer ran out, or for
// good in a match without one. A live broadcast keeps growing, and its writer keeps it open even while
// the match is paused, so that one is still waited for. The recording counts as over when:
//   - the file is gone (removed or renamed away);
//   - it has not grown for 3 s (its write time on the first look: a file from an earlier session ends
//     at its last frame at once) and nothing has it open for writing (file_writers::probe);
//   - it has not grown for 60 s and whether anything writes it cannot be told (no leases on that
//     filesystem, a file of another user, a lease refused with no writer in sight).
// A Game End read ends playback before any of this (source_host_replays.cpp).
// SPDX-License-Identifier: GPL-2.0-or-later
#pragma once
#include <chrono>
#include <cstdint>
#include <filesystem>
#include <string>
#include <system_error>

#include "file_writers.h"

namespace replay_file {

class RecordingWait {
 public:
  using Probe = file_writers::Writer (*)(const std::filesystem::path&);
  static constexpr double kLookEvery = 0.5;      // asked every retrace while waiting
  static constexpr double kWriterLookEvery = 2.0;  // a writer was seen: the /proc scan is not free
  static constexpr double kQuiet = 3.0;
  static constexpr double kUnknownQuiet = 60.0;

  // `now`: a steady clock in seconds. A new path forgets what was seen of the last one.
  bool over(const std::string& utf8_path, double now, Probe probe = file_writers::probe) {
    namespace fs = std::filesystem;
    if (path_ != utf8_path) {
      path_ = utf8_path; over_ = false; reason_ = ""; size_ = kNoSize; last_growth_ = now; last_look_ = -1.0;
    }
    if (over_) return true;
    if (last_look_ >= 0.0 && now - last_look_ < next_look_) return false;
    last_look_ = now;
    next_look_ = kLookEvery;
    const fs::path path = fs::u8path(utf8_path);
    std::error_code ec;
    if (fs::status(path, ec).type() == fs::file_type::not_found) return end("the file was removed");
    const std::uintmax_t size = fs::file_size(path, ec);
    if (!ec && size != size_) {   // a size that cannot be read counts as no growth
      const bool first = size_ == kNoSize;
      size_ = size;
      last_growth_ = now;
      if (!first) return false;   // it grew while we watched: still being written
      const auto written = fs::last_write_time(path, ec);
      if (!ec) {
        const double age = std::chrono::duration<double>(fs::file_time_type::clock::now() - written).count();
        if (age > 0.0) last_growth_ = now - age;
      }
    }
    const double quiet = now - last_growth_;
    if (quiet < kQuiet) return false;
    switch (probe(path)) {
      case file_writers::Writer::Absent:
        return end("nothing writes it any more");
      case file_writers::Writer::Present:
        next_look_ = kWriterLookEvery;
        return false;
      case file_writers::Writer::Unknown:
        break;
    }
    return quiet >= kUnknownQuiet && end("it has not grown for 60 s and whether anything writes it cannot be told");
  }

  // Why it counts as over (for the log); empty before.
  const char* reason() const { return reason_; }

 private:
  static constexpr std::uintmax_t kNoSize = ~std::uintmax_t{0};
  bool end(const char* why) { over_ = true; reason_ = why; return true; }

  std::string path_;
  bool over_ = false;
  const char* reason_ = "";
  std::uintmax_t size_ = kNoSize;
  double last_growth_ = 0.0, last_look_ = -1.0, next_look_ = kLookEvery;
};

}  // namespace replay_file
