// The running game's settings data, shared with the standalone dialog.
// SPDX-License-Identifier: GPL-2.0-or-later
#pragma once
#include "host_input.h"
#include "phob.h"
#include <string>
#include <vector>
#include "render_options.h"
#include <cstdint>
#include <optional>

namespace gx::settings_runtime {

// Adapter readings older than this show as "No readings"; a Reset request older than
// kResetExpiryMs never runs.
#ifdef MU_SETTINGS_RUNTIME_FIXTURE
constexpr uint64_t kFreshMs = 500;
constexpr int kRuntimePollMs = 60, kAdapterPollMs = 8;
uint64_t fixture_timestamp();   // the test's clock in ms, which it can hold still
#else
constexpr uint64_t kFreshMs = 2000;
constexpr int kRuntimePollMs = 500, kAdapterPollMs = 40;
#endif
constexpr uint64_t kResetExpiryMs = 5000;

struct Graphics {
  RenderApi renderer = RenderApi::D3D12;
  int vulkan_failed_starts = 0;
  std::string shader_cache;
};

// game_pid (panel only): the game F1 opened this window from, 0 to follow the newest live game.
void configure(const std::string& user_dir, bool panel, unsigned long game_pid = 0);
void start();
// Give pending edits one bounded flush. If the worker stalls, end with the original exit code.
void shutdown(int exit_code);
const std::string& user_dir_argument();
// F1 in another game brought the open window forward: show that game from now on.
void follow_game(unsigned long game_pid);
unsigned long followed_game();
// Panel only: the Month folders default of the running game it follows, as that game was started
// (host::Options::replay_month_folders_launch); empty while it follows none.
std::optional<bool> followed_replay_month_folders();
void publish_graphics(RenderApi renderer);
const std::optional<Graphics>& graphics();
void retry_vulkan(const RenderOptions& options);

void poll_panel();
// Pass nullptr to observe adapter connection and origin updates without decoding pads.
uint32_t poll_adapter(host::PadState out[4]);
void note_adapter(uint32_t mask, const host::PadState pads[4]);
double adapter_rate();
// The game holds the adapter but has sent no readings for kFreshMs.
bool adapter_readings_stale();
std::string adapter_problem();
bool adapter_reset_pending();
bool reset_adapter();
int adapter_scope(int port, host::GCScopeSample* out, int max);
bool adapter_raw(int port, host::phob::HardwareInput& in);

}  // namespace gx::settings_runtime
