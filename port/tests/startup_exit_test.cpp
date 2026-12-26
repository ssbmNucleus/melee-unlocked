// SPDX-License-Identifier: GPL-2.0-or-later
#include "startup_cleanup.h"
#include <cstdio>
#include <cstdlib>
#include <initializer_list>
#include <vector>

using S = app::ExitStep;
using Cleanup = app::StartupCleanup;

static void check(const char* name, Cleanup state, std::initializer_list<S> expected) {
  std::vector<S> calls;
  const auto record = [&](S step) { calls.push_back(step); };
  state.run(record);
  if (calls != std::vector<S>(expected)) {
    std::fprintf(stderr, "%s: wrong cleanup order or missing step\n", name);
    std::exit(1);
  }
  calls.clear();
  state.run(record);
  if (!calls.empty()) {
    std::fprintf(stderr, "%s: cleanup ran twice\n", name);
    std::exit(1);
  }
}

int main() {
  Cleanup state;
  check("one-shot", state, {});
  state.timer_raised = state.log_opened = true;
  check("parse failure", state, {S::Timer, S::Log});
  state.discord_started = true;
  check("parse or disc refusal after Discord start", state, {S::Discord, S::Timer, S::Log});
  state.discord_started = false;
  check("disc refusal before game startup", state, {S::Timer, S::Log});
  state.stage = Cleanup::Panel;
  check("settings panel", state, {S::Discord, S::Adapter, S::SwitchPro, S::Slippi,
                                  S::Timer, S::Log});
  state.stage = Cleanup::Game;
  state.game_ready = true;
  check("exit before live services", state, {S::Ending, S::Cache, S::Sim, S::Profiler, S::Renderer,
        S::Audio, S::Discord, S::Adapter, S::SwitchPro, S::Peer, S::Slippi, S::Timer, S::Log});
  state.live_audio = state.settings_worker = true;
  check("normal shutdown", state, {S::Ending, S::LiveAudio, S::Cache, S::Sim, S::Profiler, S::Renderer,
        S::Settings, S::Audio, S::Discord, S::Adapter, S::SwitchPro, S::Peer, S::Slippi,
        S::Timer, S::Log});
}
