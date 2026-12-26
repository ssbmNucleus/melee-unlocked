// Only linked into the startup fixture. The client has no option inspection mode.
// SPDX-License-Identifier: GPL-2.0-or-later
#include "startup_phases.h"
#include "early_start.h"
#include "gameplay_policy.h"
#include "gecko_data.h"
#include "host.h"
#include "jukebox.h"
#include "lcancel.h"
#include "replay_args.h"
#include "slippi_net.h"
#include "slippi_online.h"
#include "source_p2p.h"
#include <cstdio>
#include <cstdlib>
#include <nlohmann/json.hpp>

namespace app::startup {
void inspect_options(const StartupOptions& opt) {
  const auto& o = host::options;
  const auto& gfx = opt.gfx;
#define FIELD(group, name) {#name, group.name}
  const nlohmann::json fields{
    FIELD(o, iso), FIELD(o, frames), FIELD(o, fast), FIELD(opt, headless), FIELD(opt, hidden),
    FIELD(opt, threaded), FIELD(opt, fps_requested), FIELD(gfx, fps_cap), {"subframe", (int)gfx.subframe},
    FIELD(opt, explicit_frame_mode), FIELD(gfx, efb_scale), FIELD(gfx, window_w), FIELD(gfx, window_h),
    FIELD(gfx, window_pinned), {"aspect", (int)gfx.aspect}, FIELD(gfx, fullscreen), {"api", (int)gfx.api},
    FIELD(gfx, vsync), FIELD(gfx, vsync_auto),
    FIELD(gfx, flicker_scan), FIELD(gfx, pin_phase), FIELD(gfx, frame_times), FIELD(gfx, capture_path),
    FIELD(gfx, capture_frame), FIELD(gfx, capture_every), FIELD(gfx, capture_burst),
    FIELD(gfx, capture_sim_frame), FIELD(gfx, dump_path), FIELD(gfx, dump_frame), FIELD(gfx, shader_cache),
    FIELD(gfx, shader_cache_shared), FIELD(gfx, custom_aspect_w), FIELD(gfx, custom_aspect_h),
    FIELD(gfx, custom_textures),
    FIELD(gfx, border_art), FIELD(gfx, border_edge), FIELD(gfx, ssaa),
    FIELD(gfx, msaa), FIELD(gfx, anisotropy),
    FIELD(opt, settings_window_only), FIELD(opt, settings_standby),
    FIELD(opt, settings_game_parent), FIELD(opt, load_settings), FIELD(gfx, pc_settings), FIELD(opt, automated),
    FIELD(opt, no_crash_dialog), {"no_dialogs", host::g_no_dialogs}, FIELD(o, no_gc_adapter), FIELD(o, volume),
    {"music_volume", slippi::jukebox::user_volume()}, FIELD(o, audio_dump), FIELD(o, sys_dir),
    FIELD(opt, sysgen_data_dir), FIELD(o, replay_dir), FIELD(o, replay_month_folders),
    {"compress_replays", g_compress_replays}, FIELD(opt, replay_arg), FIELD(opt, replay_requested),
    FIELD(o, card_dir), FIELD(opt, card_self_test_dir), FIELD(o, fighters_dir),
    FIELD(o, fighters_dir_set), {"vanilla_only", host::gameplay::vanilla_only()}, FIELD(o, vanilla_game),
    FIELD(opt, cosmetic_import), FIELD(opt, cosmetic_select), FIELD(opt, cosmetic_deselect),
    FIELD(opt, cosmetic_deselect_requested), FIELD(opt, cosmetic_enable_effects), FIELD(opt, cosmetic_restore),
    FIELD(opt, cosmetic_status), FIELD(opt, effect_check), FIELD(opt, effects_check), FIELD(opt, effects_csv),
    {"gecko_pal_stock_icons", (bool)gecko::option_pal_stock_icons},
    {"gecko_no_screen_shake", (bool)gecko::option_no_screen_shake},
    {"gecko_widescreen", gecko::option_widescreen_aspect != 0.0f},
    {"widescreen_aspect", gecko::option_widescreen_aspect}, {"gecko_lagless_fod", (bool)gecko::option_lagless_fod},
    FIELD(gfx, fod_reflections), {"game_language", host::g_game_language.load()},
    {"cpu_training", gx::RenderOptions::live_cpu_training()},
    {"lcancel_automatic", lcancel::automatic_enabled()}, {"lcancel_indicator", lcancel::indicator_enabled()},
    FIELD(opt, allow_matchmaking), {"matchmaking_server_allowed", (bool)slippi::Matchmaking::server_allowed},
    {"online_delay", slippi::online::config().delay.load()}, FIELD(opt, resume_online),
    {"lobby_code", slippi::online::config().lobby_code},
    {"lobby_character", slippi::online::config().lobby_character},
    {"chat_mode", slippi::online::config().chat_settings.snapshot().chat},
    {"netplay_forced_port", slippi::Matchmaking::forced_port},
    {"local_peer_enabled", slippi::Matchmaking::local_peer.enabled},
    {"local_peer_index", slippi::Matchmaking::local_peer.local_index},
    {"local_peer_port", slippi::Matchmaking::local_peer.local_port},
    {"local_peer_remotes", slippi::Matchmaking::local_peer.remotes},
    {"local_peer_test_stage", slippi::Matchmaking::local_peer.test_stage}, FIELD(opt, online_test_arg),
    FIELD(opt, squad_test_invalid_lineup), {"p2p_requested", source_p2p::requested()}, FIELD(opt, scripted),
    FIELD(opt, boot_match), FIELD(o, time_base), FIELD(o, rng_seed), FIELD(o, rng_seed_set),
    FIELD(o, state_digest), FIELD(o, input_log), FIELD(o, trace_calls), FIELD(o, quiet),
    {"lag_test_env", std::getenv("MELEE_LAG_TEST") != nullptr},
  };
#undef FIELD
  const std::string line = "startup fixture: " + fields.dump() + "\n";
#ifdef _WIN32
  print_info::write_out(line.data(), line.size());
#else
  std::fwrite(line.data(), 1, line.size(), stdout);
#endif
}
void inspect_exit(const StartupContext& ctx, int code) {
  if (ctx.cleanup.done)
    std::fprintf(stderr, "startup cleanup complete (%d, stage %d)\n", code, ctx.cleanup.stage);
}
}  // namespace app::startup
