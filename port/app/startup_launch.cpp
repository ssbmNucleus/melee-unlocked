// SPDX-License-Identifier: GPL-2.0-or-later
#include "startup_phases.h"
#include "audio.h"
#include "cosmetics_cli.h"
#include "crash_report.h"
#include "discord_presence.h"
#include "gameplay_policy.h"
#include "gx_backend.h"
#include "gx_vulkan.h"
#include "gx_core.h"
#include "host.h"
#include "pc_settings.h"
#include "pipeline_cache_store.h"
#include "product_identity.h"
#include "render_observer.h"
#include "replay_args.h"
#include "replay_slpz.h"
#include "retail_disc_identity.h"
#include "settings_log.h"
#include "settings_runtime.h"
#include "settings_store.h"
#include "sim_profiler.h"
#include "slippi_host.h"
#include "slippi_net.h"
#include "source_host.h"
#include "source_p2p.h"
#include "sysgen_boot.h"
#include "test_env.h"
#include "texture_replacements.h"
#include "threaded_backend.h"
#include "user_data.h"
#include "window.h"
#ifdef __linux__
#include "disc_memory.h"
#endif
#ifdef __APPLE__
#include "../mac/full_launch.h"
#endif
#include <windows.h>
#include <algorithm>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <string>
#include <thread>

#ifndef MELEE_PORT_VERSION
#define MELEE_PORT_VERSION "dev"
#endif

namespace app {
int run_settings_window(gx::RenderOptions& options, unsigned long standby_parent, unsigned long game_parent,
                        std::function<void()> reload, bool hidden);
}

namespace app::startup {
namespace {

void create_window(StartupOptions& opt, StartupContext& ctx) {
  gx::RenderOptions& gfx = opt.gfx;
  ctx.window_made = true;
  if (opt.headless) return;
  // The Vulkan fallback must be selected before either path creates its window.
  prepare_render_backend(gfx, !opt.automated || (opt.load_settings && gfx.pc_settings));
  if (opt.threaded) {
    ctx.backend = gx::create_threaded_backend(gfx, !opt.hidden);
  } else {
    int client_w = gfx.window_w, client_h = gfx.window_h;
#ifdef __APPLE__
    const bool defer_fullscreen = gfx.fullscreen && !opt.hidden;
    const auto start = [&] {
      if (defer_fullscreen) host::window_prefer_simple_fullscreen();
      if (void* hwnd = host::window_create(client_w, client_h, host::window_title_base().c_str(),
                                            !opt.hidden && !defer_fullscreen))
        ctx.backend.reset(gx::create_render_backend(hwnd, client_w, client_h, gfx));
    };
    start();
    if (!ctx.backend && gfx.api == gx::RenderApi::Vulkan && !gfx.prewarm_only) {
      host::log("vulkan: could not start; falling back to OpenGL");
      host::window_destroy();
      host::window_prefer_vulkan(false);
      gfx.api = gx::RenderApi::D3D12;
      start();
    }
    if (ctx.backend && defer_fullscreen) host::window_defer_fullscreen_show();
#else
    void* hwnd = host::window_create(gfx.window_w, gfx.window_h, host::window_title_base().c_str(), !opt.hidden
#ifdef _WIN32
        , true
#endif
    );
    if (gfx.fullscreen && !gfx.exclusive_fullscreen) host::window_set_fullscreen(true);
    host::window_responsive([&] { ctx.backend.reset(gx::create_render_backend(hwnd, client_w, client_h, gfx)); });
    // As on macOS above: Vulkan passed the probe and still did not start, so the window is made again
    // for the fallback renderer.
    if (!ctx.backend && gfx.api == gx::RenderApi::Vulkan && !gfx.prewarm_only) {
      host::log("vulkan: could not start; starting on the fallback renderer");
      ctx.backend.reset(gx::create_fallback_backend(gfx, !opt.hidden));
    }
#endif
    host::window_set_resize_callback([renderer = ctx.backend.get()](int w, int h) { gx::render_resize(renderer, w, h); });
    host::g_has_window = true;
  }
  if (ctx.backend) host::log("startup: window and renderer ready%s", host::startup_mark().c_str());
}

}  // namespace

ExitCode configure_storage_and_oneshots(StartupOptions& opt, StartupContext& ctx) {
  gx::RenderOptions& gfx = opt.gfx;
  host::Options& o = host::options;
#ifdef __linux__
  // Nucleus.sh opts standalone launches into Slippi's replay folder.
  if (const char* data = std::getenv("MELEE_STANDALONE_DATA"); data && *data && !host::test_env::agent_copy()) {
    namespace fs = std::filesystem;
    const auto env_path = [](const char* name) -> fs::path {
      const char* value = std::getenv(name);
      return value ? fs::u8path(value) : fs::path{};
    };
    const fs::path home = env_path("HOME");
    fs::path config = env_path("XDG_CONFIG_HOME");
    if (!config.is_absolute()) config = home.empty() ? fs::path{} : home / ".config";
    const auto replays = disc_memory::replay_folder(
        config.empty() ? fs::path{} : config / "Slippi Launcher" / "Settings", home, fs::u8path(data));
    o.replay_dir = replays.dir.u8string();
    o.replay_month_folders = o.replay_month_folders || replays.month_folders;
  }
#endif
  o.replay_month_folders_launch = o.replay_month_folders;
  configure_startup_content(gfx);
  if (!opt.effect_check.empty()) return cosmetics_cli::check_effect(opt.effect_check, o);
  if (!opt.effects_check.empty()) return cosmetics_cli::check_effects(opt.effects_check, opt.effects_csv, o);
  if (!opt.cosmetic_import.empty() || !opt.cosmetic_select.empty() || opt.cosmetic_deselect_requested ||
      opt.cosmetic_enable_effects || opt.cosmetic_restore || opt.cosmetic_status)
    return cosmetics_cli::run(opt.cosmetic_import, opt.cosmetic_select, opt.cosmetic_deselect,
                              opt.cosmetic_deselect_requested, opt.cosmetic_enable_effects,
                              opt.cosmetic_restore, opt.cosmetic_status, o);

  // The standalone panel needs no disc and can start controller and download threads.
  if (opt.settings_window_only) {
    gx::settings_runtime::configure(opt.sysgen_user_dir, true, opt.settings_game_parent);
    gfx.pc_settings = true;
    gx::load_pc_settings(gfx, o.volume);
    ctx.cleanup.stage = StartupCleanup::Panel;
    return app::run_settings_window(gfx, opt.settings_standby, opt.settings_game_parent,
                                    [&] { reload_settings_panel(gfx, o.volume); }, opt.hidden);
  }
  if (!opt.card_self_test_dir.empty())
    return source_port::card_self_test(opt.card_self_test_dir.c_str()) ? 0 : 1;
  return std::nullopt;
}

ExitCode open_disc_and_assets(StartupOptions& opt, StartupContext& ctx) {
  gx::RenderOptions& gfx = opt.gfx;
  host::Options& o = host::options;
  if (o.iso.empty()) { print_usage(); return 2; }
  source_port::configure_replay_output(gfx, !opt.replay_arg.empty());
  if (!host::disc_open(o.iso)) { std::fprintf(stderr, "cannot open ISO %s\n", o.iso.c_str()); return 1; }
  if (!opt.headless) {
    gx::settings_runtime::configure(opt.sysgen_user_dir, false);
  }
  {
    const char* version = MELEE_PORT_VERSION;
    host::window_title_base() = product::kWindowTitleW;   // product_identity.h
    std::wstring base = std::wstring(product::kWindowTitleW) + L" ";
    for (const char* c = version; *c; ++c) base += (wchar_t)(unsigned char)*c;
    base += L"  |  Source Port";
    host::window_title_debug() = base;
  }
#ifdef _WIN32
  if (opt.threaded && !opt.headless && !replay_control::has_launch_range()) create_window(opt, ctx);
#endif
  // Packaged builds carry Sys beside the exe, outside the source tree.
  if (o.sys_dir == "port/slippi_sys" && !std::filesystem::exists(std::filesystem::u8path(o.sys_dir))) {
    wchar_t self[MAX_PATH] = {};
    if (GetModuleFileNameW(nullptr, self, MAX_PATH)) {
      const auto beside = std::filesystem::path(self).parent_path() / L"Sys";
      if (std::filesystem::is_directory(beside)) {
        o.sys_dir = beside.u8string();
        host::log("sys: no --sys-dir given; using %s beside the exe", o.sys_dir.c_str());
      }
    }
  }
  if (const std::string disc_problem = host::prepare_sys_assets(opt.sysgen_user_dir, opt.sysgen_data_dir);
      !disc_problem.empty()) {
    std::fprintf(stderr, "%s\n", disc_problem.c_str());
    host::log_flush();
#ifdef __APPLE__
    if (!opt.automated) {
      std::error_code ec;
      std::filesystem::remove(std::filesystem::path(opt.sysgen_user_dir) / "disc-path", ec);
      if (!host::g_no_dialogs) mac_host::show_launch_error(disc_problem);
    }
#endif
#ifdef _WIN32
    if (!opt.automated && !host::g_no_dialogs)
      MessageBoxA(nullptr, disc_problem.c_str(), product::kName, MB_ICONINFORMATION | MB_OK);
#endif
    return 2;
  }
  if (!opt.replay_arg.empty() && !source_port::set_replay(opt.replay_arg.c_str())) {
    std::fprintf(stderr, "cannot play replay %s\n", opt.replay_arg.c_str());
    return host::exit_requested() ? host::exit_code() : 1;
  }
  if (host::gameplay::vanilla_only()) {
    if (!host::is_retail_disc(std::filesystem::u8path(o.iso))) {
      constexpr char reason[] = "--vanilla-only requires an unmodified Melee NTSC 1.02 ISO.";
      host::log("%s", reason);
      std::fprintf(stderr, "%s\n", reason);
      host::log_flush();
      if (!opt.automated && !host::g_no_dialogs)
        MessageBoxA(nullptr, reason, product::kName, MB_ICONINFORMATION | MB_OK);
      return 2;
    }
    o.card_dir = (std::filesystem::u8path(o.card_dir) / "VanillaOnly").u8string();
    host::log("gameplay: verified retail disc; vanilla-only memory card %s%s", o.card_dir.c_str(), host::startup_mark().c_str());
  }
#ifdef __APPLE__
  if (opt.remember_iso && !opt.automated && !opt.scripted && mac_host::melee_disc_header(o.iso))
    mac_host::remember_disc(std::filesystem::path(opt.sysgen_user_dir), std::filesystem::u8path(o.iso));
#endif
  // Windows does not treat controller input as activity.
  if (!opt.hidden) SetThreadExecutionState(ES_CONTINUOUS | ES_DISPLAY_REQUIRED | ES_SYSTEM_REQUIRED);

#ifdef __APPLE__
  // Accept --threaded-renderer from the desktop launch spec. AppKit requires the main thread.
  opt.threaded = false;
  if (opt.automated || opt.scripted) {
    gfx.slippi_spectator = false;
    gx::RenderOptions::live_slippi_spectator() = false;
  }
#endif
  return std::nullopt;
}

void start_renderer_and_audio(StartupOptions& opt, StartupContext& ctx) {
  gx::RenderOptions& gfx = opt.gfx;
  host::Options& o = host::options;
  if (!ctx.window_made) create_window(opt, ctx);
  gx::texture_replacements::configure(gfx.custom_textures);
  gx::texture_replacements::refresh_source();
  if (gx::texture_replacements::enabled() && gfx.prefetch_textures) {
    gx::texture_replacements::prefetch_begin();
    while (gx::texture_replacements::prefetching()) {
      uint64_t done = 0, total = 0;
      gx::texture_replacements::prefetch_progress(&done, &total);
      wchar_t title[192];
      swprintf_s(title, L"%ls  |  loading textures %llu / %llu", host::window_title_base().c_str(),
                 (unsigned long long)done, (unsigned long long)total);
      host::window_set_title(title);
      std::this_thread::sleep_for(std::chrono::milliseconds(50));
    }
    host::window_set_title(host::window_title_base().c_str());
  }
  gx::set_authored_capture(gfx.subframe == gx::SubFrameMode::Authored || gfx.subframe == gx::SubFrameMode::AuthoredInterpolate);
  host::disc_prefetch_wait();
  gx::init(ctx.backend.get());
  host::audio_set_buffering(gfx.audio_mode, gfx.audio_buffer_ms);
  host::audio_set_device(gfx.audio_device.c_str());
  host::audio_set_asio(gfx.audio_asio_driver.c_str(), gfx.audio_asio_buffer);
  host::audio_set_remember(!opt.hidden);
  host::audio_open(o.volume, o.audio_dump.c_str(), !opt.headless && !gfx.replay_recording);
  ctx.cleanup.stage = StartupCleanup::Game;
  arm_test_crash(opt.automated);   // no-op unless MELEE_TEST_CRASH is set on a hidden run
  {
    const char* saved_backend = gfx.api == gx::RenderApi::D3D11 ? "D3D11" : gfx.api == gx::RenderApi::Vulkan ? "Vulkan" : "D3D12";
    const auto backend_label = app::settings_backend_label(saved_backend,
        ctx.backend ? gx::started_render_backend() : "none (headless)");
    static const char* const subframes[] = {"off", "extrapolate", "interpolate", "authored", "authored + interpolate"};
    host::log("settings: %s, frame cap %s, sub-frame %s, internal resolution %s, vsync %s, %s%s",
              backend_label.c_str(),
              gfx.fps_cap < 0 ? "monitor" : gfx.fps_cap == 0 ? "off" : std::to_string((int)gfx.fps_cap).c_str(),
              subframes[std::min<size_t>((size_t)gfx.subframe, 4)],
              gfx.efb_scale ? ("x" + std::to_string(gfx.efb_scale)).c_str() : "auto",
              gfx.vsync ? "on" : "off", gfx.exclusive_fullscreen ? "exclusive fullscreen" : "windowed or borderless",
              host::startup_mark().c_str());
    host::log("settings: MSAA %d, SSAA %d, anisotropy %d", gfx.msaa, gfx.ssaa, gfx.anisotropy);
  }

  // Match the adapter's Dolphin setup by isolating the lag test from regular memory cards.
  if (!host::gameplay::vanilla_only() && (gfx.lossless_lag_test || std::getenv("MELEE_LAG_TEST"))) {
    // The saved switch arms this launch only: the next one is an ordinary game again.
    if (gfx.lossless_lag_test && !gx::consume_lag_test_launch(gfx.settings_path))
      host::log("lag test: could not clear the saved switch in %s", gfx.settings_path.c_str());
    gfx.lossless_lag_test = false;
    _putenv_s("MELEE_LAG_TEST", "1");
    if (!std::getenv("MELEE_LAG_TEST_KEEP_CARD")) {   // test runs: keep the card given
      std::error_code ec;
      const std::filesystem::path card = std::filesystem::u8path(o.card_dir).parent_path() / "LagTestCard";
      std::filesystem::remove_all(card, ec);
      std::filesystem::create_directories(card, ec);
      o.card_dir = card.u8string();
    }
    host::log("lag test: Lossless adapter lag test launch; memory card %s", o.card_dir.c_str());
  }
  if (!opt.replay_requested)
    compress_earlier_replays(o.replay_dir);
  remove_unfinished_replay_parts(source_port::replay_output_folders());   // an earlier session's hung, cut-off or doubled saves
}

void cleanup(StartupContext& ctx, int code) {
  // A disc/replay refusal can leave a renderer in its driver. Keep ownership until
  // end_process, which bounds cache flushing and skips library unload.
  ctx.cleanup.run([&](ExitStep step) {
    switch (step) {
      case ExitStep::Ending: host::set_process_ending(); break;
      case ExitStep::LiveAudio: gx::settings_store::stop_live_audio(); break;
      case ExitStep::Cache: gx::cache_store::flush_all("exit", std::chrono::milliseconds(3000)); break;
      case ExitStep::Sim: host::report_sim_work(); break;
      case ExitStep::Profiler: sim_profiler::report(); break;
      case ExitStep::Renderer: ctx.backend.reset(); break;
      case ExitStep::Settings: gx::settings_runtime::shutdown(code); break;
      case ExitStep::Audio: {
        uint64_t silent_ms = 0, underruns = host::audio_underruns(&silent_ms);
        double rate_low = 1.0, rate_high = 1.0;
        host::audio_rate_range(&rate_low, &rate_high);
        host::log("audio: %llu frames played, %llu blocks dropped, %llu gaps (%llu ms held), clock tracking %+.3f%% to %+.3f%%",
                  (unsigned long long)host::audio_pushed_frames(), (unsigned long long)host::audio_dropped_blocks(),
                  (unsigned long long)underruns, (unsigned long long)silent_ms, (rate_low - 1.0) * 100.0, (rate_high - 1.0) * 100.0);
        host::audio_close();
        break;
      }
      case ExitStep::Discord: host::discord::shutdown(); break;
      case ExitStep::Adapter: host::gcadapter_shutdown(); break;
      case ExitStep::SwitchPro: host::switchpro_shutdown(); break;
      case ExitStep::Peer: source_p2p::shutdown(); break;
      case ExitStep::Slippi: slippi::shutdown(); break;
      case ExitStep::Timer: timeEndPeriod(1); break;
      case ExitStep::Log: host::log_flush(); break;
    }
  });
}

int run_game(StartupOptions& opt, StartupContext& ctx) {
  gx::RenderOptions& gfx = opt.gfx;
  gx::set_shield_colors(gfx.shield_color, gfx.shield_color_online);
  source_p2p::start(opt.hidden || opt.headless || opt.scripted);
  sim_profiler::start();   // with --profile: the native game runs on this thread; cleanup() reports
  ctx.cleanup.game_ready = true;
  if (host::exit_requested()) return 0;
  ctx.cleanup.live_audio = (!opt.automated || opt.load_settings) && !gfx.replay_recording;
  ctx.cleanup.settings_worker = !opt.headless && !gfx.replay_recording;
  if (ctx.cleanup.live_audio) gx::settings_store::start_live_audio(gfx.settings_path);
  if (ctx.cleanup.settings_worker) gx::settings_runtime::start();
  host::log("startup: starting the game%s", host::startup_mark().c_str());
  static StartupContext* active_ctx = &ctx;
  return source_port::run([](int code) { cleanup(*active_ctx, code); });
}

}  // namespace app::startup
