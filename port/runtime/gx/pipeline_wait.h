// SPDX-License-Identifier: GPL-2.0-or-later
#pragma once

#include <algorithm>
#include <chrono>
#include <optional>

namespace gx {

inline constexpr std::chrono::microseconds kShaderWaitBudget{12000};
inline constexpr std::chrono::seconds kExactPipelineWaitLimit{2};

class PipelineWait {
public:
  using Clock = std::chrono::steady_clock;

  struct Poll {
    std::optional<Clock::time_point> until;
    std::optional<std::chrono::milliseconds> exact_timeout;
  };

  void begin_frame() {
    exact_start_.reset();
    exact_timed_out_ = false;
  }

  Poll next_poll(bool exact, int budget_us, bool exiting, Clock::time_point now = Clock::now()) {
    constexpr std::chrono::microseconds poll_interval{2000};
    if (exact) {
      if (exiting || exact_timed_out_) return {};
      // A frame's exact misses share one last-resort deadline, including time spent
      // processing other workers' completions.
      if (!exact_start_) exact_start_ = now;
      const auto deadline = *exact_start_ + kExactPipelineWaitLimit;
      if (now >= deadline) {
        exact_timed_out_ = true;
        return {std::nullopt, std::chrono::duration_cast<std::chrono::milliseconds>(now - *exact_start_)};
      }
      return {std::min(now + poll_interval, deadline), std::nullopt};
    }
    if (budget_us <= 0) return {};
    return {now + std::min(poll_interval, std::chrono::microseconds(budget_us)), std::nullopt};
  }

private:
  std::optional<Clock::time_point> exact_start_;
  bool exact_timed_out_ = false;
};

} // namespace gx
