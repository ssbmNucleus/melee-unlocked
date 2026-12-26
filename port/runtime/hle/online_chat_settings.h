// Chat and Rank Display. The game thread changes them from the online Options while the renderer
// thread saves the settings file, so every read and write goes through one lock and a save
// serializes a copy.
// SPDX-License-Identifier: GPL-2.0-or-later
#pragma once
#include <cstdint>
#include <mutex>
#include <utility>
#include "../abi/mu_chat_settings.h"

namespace slippi::online {

class ChatSettings {
 public:
  struct Snapshot {
    int chat = 0;  // 0 enabled, 1 Direct only, 2 disabled
    uint8_t rank_display = MU_RANK_SHOW_BOTH;
  };

  Snapshot snapshot() const {
    const std::lock_guard<std::mutex> lock(mutex_);
    return values_;
  }
  // Each setter returns the value it replaced.
  int set_chat(int value) {
    const std::lock_guard<std::mutex> lock(mutex_);
    return std::exchange(values_.chat, value);
  }
  uint8_t set_rank_display(uint8_t value) {
    const std::lock_guard<std::mutex> lock(mutex_);
    return std::exchange(values_.rank_display, value);
  }

 private:
  mutable std::mutex mutex_;
  Snapshot values_;
};

}  // namespace slippi::online
