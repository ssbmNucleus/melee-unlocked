// SPDX-License-Identifier: GPL-2.0-or-later
#pragma once

namespace app {
enum class ExitStep {
  Ending, LiveAudio, Cache, Sim, Profiler, Renderer, Settings, Audio,
  Discord, Adapter, SwitchPro, Peer, Slippi, Timer, Log
};

struct StartupCleanup {
  enum Stage { Early, Panel, Game } stage = Early;
  bool timer_raised = false, log_opened = false, discord_started = false;
  bool live_audio = false, settings_worker = false, game_ready = false, done = false;

  template<class Run> void run(Run step) {
    if (done) return;
    done = true;
    using S = ExitStep;
    if (stage == Game) {
      step(S::Ending);
      if (live_audio) step(S::LiveAudio);
      step(S::Cache);
      if (game_ready) {
        step(S::Sim);
        step(S::Profiler);
      }
      step(S::Renderer);
      if (settings_worker) step(S::Settings);
      step(S::Audio);
    }
    if (discord_started || stage != Early) step(S::Discord);
    if (stage != Early) {
      step(S::Adapter);
      step(S::SwitchPro);
      if (game_ready) step(S::Peer);
      step(S::Slippi);
    }
    if (timer_raised) step(S::Timer);
    if (log_opened) step(S::Log);
  }
};
}  // namespace app
