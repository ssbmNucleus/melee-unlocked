// SPDX-License-Identifier: GPL-2.0-or-later
#pragma once
#include "render_options.h"
#include "replay_control.h"
#include "startup_cleanup.h"
#include <memory>
#include <optional>
#include <string>

namespace gx { struct Backend; }

namespace app {
struct StartupOptions {
  gx::RenderOptions gfx;
  bool headless = false, hidden = false, threaded = false, fps_requested = false;
  bool automated = false, explicit_frame_mode = false, settings_window_only = false, load_settings = false;
  bool no_crash_dialog = false;
  unsigned long settings_standby = 0, settings_game_parent = 0;

  std::string sysgen_user_dir, sysgen_data_dir, card_self_test_dir, replay_arg;
  bool remember_iso = true, replay_requested = false;
  int32_t replay_start = replay_control::kNoFrame, replay_end = replay_control::kNoFrame;
  std::optional<std::string> record_video, record_schedule, record_fps, record_size;
  std::string cosmetic_import, cosmetic_select, cosmetic_deselect, effect_check, effects_check, effects_csv;
  bool cosmetic_deselect_requested = false, cosmetic_enable_effects = false, cosmetic_restore = false;
  bool cosmetic_status = false;

  bool scripted = false, allow_matchmaking = false, boot_match = false, resume_online = false;
  bool online_test_arg = false, squad_test_invalid_lineup = false;

  StartupOptions() { gfx.native_source = true; }
};

struct StartupContext {
  std::unique_ptr<gx::Backend> backend;
  StartupCleanup cleanup;
  bool window_made = false;
  unsigned long timer_resolution_error = 0, timer_fallback_error = 0;
};
}  // namespace app

namespace app::startup {
using ExitCode = std::optional<int>;
void print_usage();
ExitCode run_early_oneshots(int argc, char** argv);
void setup_agent_defaults(StartupOptions& opt);
bool reserve_memory_and_timing(StartupContext& ctx);
void parse_prepare(int argc, char** argv, StartupOptions& opt);
void open_log_and_settings(StartupOptions& opt, StartupContext& ctx);
ExitCode parse_apply(int argc, char** argv, StartupOptions& opt);
ExitCode validate_options(StartupOptions& opt);
ExitCode configure_storage_and_oneshots(StartupOptions& opt, StartupContext& ctx);
ExitCode open_disc_and_assets(StartupOptions& opt, StartupContext& ctx);
void prepare_render_backend(gx::RenderOptions& gfx, bool save_probe = false);
void start_renderer_and_audio(StartupOptions& opt, StartupContext& ctx);
int run_game(StartupOptions& opt, StartupContext& ctx);
void cleanup(StartupContext& ctx, int code);

// Composition at the application boundary.
#ifdef _WIN32
ExitCode run_plugin_cli(int argc, char** argv);
#endif
void configure_startup_content(gx::RenderOptions& gfx);
void reload_settings_panel(gx::RenderOptions& gfx, int& volume);
void configure_gecko_video(const gx::RenderOptions& gfx);
void enable_pal_stock_icons();
void disable_screen_shake();
void load_startup_gecko_codes(const char* path);
}  // namespace app::startup
