// SPDX-License-Identifier: GPL-2.0-or-later
#include "startup_phases.h"
#include "cli_flags.h"
#include "crash_report.h"
#include "discord_presence.h"
#include "early_start.h"
#include "gameplay_policy.h"
#include "gx_backend.h"
#include "gx_core.h"
#include "gx_vulkan.h"
#include "host.h"
#include "pc_settings.h"
#include "pipeline_cache_store.h"
#include "prewarm_only.h"
#include "product_identity.h"
#include "settings_store.h"
#include "source_host.h"
#include "test_env.h"
#include "user_data.h"
#include "window.h"
#include "slippi_online.h"
#include <windows.h>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <memory>

#ifndef MELEE_PORT_VERSION
#define MELEE_PORT_VERSION "dev"
#endif

namespace app::startup {
namespace {

void log_agent_user_dir() {
  using namespace host::user_data;
  host::log("agent: using %suser folder %s", has_agent_temp_dir() ? "temporary " : "", agent_dir().u8string().c_str());
}

int run_prewarm_only(int argc, char** argv) {
  crash_set_dialog(false);
#ifdef _WIN32
  SetErrorMode(SEM_NOGPFAULTERRORBOX | SEM_FAILCRITICALERRORS);
#else
  app::prewarm_only::install_crash_handlers();
#endif
  host::options.log_file = app::prewarm_only::log_path({});
  try {
    return app::prewarm_only::with_arguments(argc, argv, [&](const app::prewarm_only::Arguments& args) {
      host::options.log_file = app::prewarm_only::log_path(args.log_file);
      host::options.no_gc_adapter = true;
      if (!args.sys_dir.empty()) host::options.sys_dir = args.sys_dir;
      host::set_die_hook(app::prewarm_only::die_hook<host::end_process>);
      gx::RenderOptions gfx;
      gfx.prewarm_only = true;
      gfx.native_source = true;
      if (host::test_env::agent_copy()) {
        const auto& user = host::user_data::agent_dir();
        gfx.settings_path = (user / "port-settings.ini").u8string();
        gfx.shader_cache = (user / "shadercache").u8string();
        log_agent_user_dir();
      }
      if (!args.settings_path.empty()) gfx.settings_path = args.settings_path;
      if (host::test_env::agent_copy())
        host::user_data::require_agent_path(std::filesystem::u8path(gfx.settings_path), "the settings file");
      int volume = 0;
      gx::load_pc_settings(gfx, volume);
      if (!args.shader_cache.empty()) { gfx.shader_cache = args.shader_cache; gfx.shader_cache_shared = true; }
      if (!args.backend.empty()) {
        if (args.backend == "vulkan" || args.backend == "vk") gfx.api = gx::RenderApi::Vulkan;
        else if (args.backend == "d3d11" || args.backend == "dx11" || args.backend == "11") gfx.api = gx::RenderApi::D3D11;
        else if (args.backend == "d3d12" || args.backend == "dx12" || args.backend == "12") gfx.api = gx::RenderApi::D3D12;
        else { host::log("prewarm-only: unknown backend"); print_usage(); return app::prewarm_only::usage_error; }
      }
      if (gfx.api == gx::RenderApi::D3D11) {
        host::log("prewarm-only: unsupported backend: d3d11 has no recipe prewarm");
        return app::prewarm_only::unsupported_backend;
      }
      gfx.pc_settings = false;
      gfx.fullscreen = gfx.exclusive_fullscreen = false;
      gfx.slippi_spectator = false;
      host::window_prefer_background(true);
      prepare_render_backend(gfx);
      // Lock the same cache directory used by the normal launch.
      const auto root = std::filesystem::u8path(gfx.shader_cache.empty() ? "shadercache" : gfx.shader_cache);
      const auto cache = gfx.api == gx::RenderApi::Vulkan ? root / "vulkan-v1" : root;
      host::user_data::require_agent_path(cache, "the shader cache");
      const int result = app::prewarm_only::with_cache_lock(cache, [&] {
        const int status = app::prewarm_only::run([&] {
          void* window = host::window_create(gfx.window_w, gfx.window_h, L"" PRODUCT_NAME " prewarm", false
#ifdef _WIN32
              , true
#endif
          );
          if (!window) return std::unique_ptr<gx::Backend>{};
          return std::unique_ptr<gx::Backend>(gx::create_render_backend(window, gfx.window_w, gfx.window_h, gfx));
        }, [] {
          return ::gx::cache_store::flush_all_result("prewarm-only", std::chrono::seconds(30));
        }, [](const gx::PrewarmStats& stats, long long ms, app::prewarm_only::SaveResult saved) {
          host::log("prewarm-only: backend=%s recipes=%llu cache_hits=%llu compiled=%llu ms=%lld saved=%s",
                    stats.backend, (unsigned long long)stats.recipes, (unsigned long long)stats.cache_hits,
                    (unsigned long long)stats.compiled, ms, gx::cache_store::flush_result_name(saved));
        }, [](const char* error) { host::log("prewarm-only: renderer failed: %s", error); });
        // A timed-out saver can still own the driver; end_process releases the window/device.
        if (status != app::prewarm_only::save_timeout) host::window_destroy();
        return status;
      });
      if (result == app::prewarm_only::already_running) host::log("prewarm-only: already running");
      return result;
    }, [&](const char* error) { host::log("prewarm-only: %s", error); print_usage(); });
  } catch (const std::exception& e) {
    host::log("prewarm-only: %s", e.what());
    return app::prewarm_only::no_renderer;
  }
}

}  // namespace

// Resolve the window API; graphics-only runs never read or change crashed-start recovery.
void prepare_render_backend(gx::RenderOptions& gfx, bool save_probe) {
  if (gfx.backend_migrated) {
    host::log("settings: Vulkan is now the default renderer; this settings file held the old default, so it "
              "moves to Vulkan (choose another renderer in Settings, Video to keep it)");
    if (save_probe && !gx::settings_store::record_backend_migration(gfx))
      host::log("settings: could not save the renderer change in %s", gfx.settings_path.c_str());
  }
  if (gfx.api == gx::RenderApi::Vulkan) {
    const bool available = gx::vulkan_available();
    if (save_probe && !gx::settings_store::record_vulkan_probe(gfx, available))
      host::log("settings: could not save Vulkan availability in %s", gfx.settings_path.c_str());
    if (!available) {
#ifdef __APPLE__
      host::log("vulkan: bundled MoltenVK is unavailable or unusable; falling back to OpenGL");
#else
      host::log("vulkan: not usable on this system; starting on the fallback renderer");
#endif
      gfx.api = gx::RenderApi::D3D12;
    }
  }
  // Windows first retries a failed Vulkan start with a cleared cache.
#ifndef _WIN32
  constexpr int vulkan_failure_limit = 1;
#else
  constexpr int vulkan_failure_limit = 2;
#endif
  gx::vulkan_set_shader_cache(gfx.shader_cache);   // the start marker lives in the cache folder
  if (!gfx.prewarm_only && gfx.api == gx::RenderApi::Vulkan && gx::vulkan_failed_starts() >= vulkan_failure_limit) {
    host::log("vulkan: the last %d starts did not finish; starting on the fallback renderer (pick Vulkan in the settings to try it again)",
              gx::vulkan_failed_starts());
    gfx.api = gx::RenderApi::D3D12;
  }
  host::window_prefer_vulkan(gfx.api == gx::RenderApi::Vulkan);
}

ExitCode run_early_oneshots(int argc, char** argv) {
  // Repeat the Windows pre-CRT checks for platforms without the initializer.
  for (int i = 1; i < argc; ++i) {
    if (std::strcmp(argv[i], "--print-info") == 0) print_info::answer();
    if (means_no_dialogs(argv[i])) turn_dialogs_off();
    // Effect checks reserve stdout for JSON.
    if (std::strcmp(argv[i], "--check-effect") == 0 || std::strcmp(argv[i], "--check-effects") == 0)
      host::options.quiet = true;
    if (host::cli::takes_value(argv[i])) ++i;
  }
  if (argc == 2 && (std::strcmp(argv[1], "--help") == 0 || std::strcmp(argv[1], "-h") == 0)) {
    print_usage();
    return 0;
  }
  if (app::prewarm_only::requested(argc, argv)) {
    const int result = run_prewarm_only(argc, argv);
    host::log_flush();
    return result;
  }
  if (std::strcmp(MELEE_CPU_BASELINE_NAME, "AVX2") == 0 && !cpu_has_avx2()) {
    const char* msg = PRODUCT_NAME " needs a CPU with AVX2 (Intel Haswell 2013 or newer, AMD Ryzen or newer). This CPU does not support it.";
    std::fprintf(stderr, "%s\n", msg);
    if (!host::g_no_dialogs) MessageBoxA(nullptr, msg, product::kName, MB_ICONERROR | MB_OK);
    return 3;
  }
  for (int i = 1; i < argc; ++i) {
    if (std::string(argv[i]) == "--version") { std::printf("%s\n", MELEE_PORT_VERSION); return 0; }
    if (host::cli::takes_value(argv[i])) ++i;
  }
#ifdef _WIN32
  return run_plugin_cli(argc, argv);
#else
  return std::nullopt;
#endif
}

void setup_agent_defaults(StartupOptions& opt) {
  if (!host::test_env::agent_copy()) return;
  const auto& user = host::user_data::agent_dir();
  std::filesystem::create_directories(user);
  slippi::online::config().user_dir = opt.sysgen_user_dir = user.u8string();
  opt.gfx.settings_path = (user / "port-settings.ini").u8string();
  opt.gfx.shader_cache = (user / "shadercache").u8string();
  host::options.card_dir = (user / "GC/CardA").u8string();
  host::options.replay_dir = (user / "Replays").u8string();
}

bool reserve_memory_and_timing(StartupContext& ctx) {
  if (!source_port::reserve_memory()) return false;
  ctx.cleanup.timer_raised = timeBeginPeriod(1) == TIMERR_NOERROR;
  SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_HIGHEST);
  PROCESS_POWER_THROTTLING_STATE throttling{};
  throttling.Version = PROCESS_POWER_THROTTLING_CURRENT_VERSION;
  // Windows 11 can drop the timer request when the window is hidden.
  throttling.ControlMask = PROCESS_POWER_THROTTLING_EXECUTION_SPEED | 0x4 /* PROCESS_POWER_THROTTLING_IGNORE_TIMER_RESOLUTION */;
  throttling.StateMask = 0;   // execution speed never throttled, timer resolution never ignored
  if (!SetProcessInformation(GetCurrentProcess(), ProcessPowerThrottling, &throttling, sizeof throttling)) {
    ctx.timer_resolution_error = GetLastError();
    // Older Windows versions reject the timer bit.
    throttling.ControlMask = PROCESS_POWER_THROTTLING_EXECUTION_SPEED;
    if (!SetProcessInformation(GetCurrentProcess(), ProcessPowerThrottling, &throttling, sizeof throttling))
      ctx.timer_fallback_error = GetLastError();
  }
  return true;
}

void open_log_and_settings(StartupOptions& opt, StartupContext& ctx) {
  gx::RenderOptions& gfx = opt.gfx;
  if (host::test_env::agent_copy()) {
    using namespace host::user_data;
    if (host::options.log_file.empty()) {
      const char* name = opt.settings_window_only ? "melee_settings.log" : "melee_port.log";
      host::options.log_file = (agent_dir() / name).u8string();
    }
    require_agent_path(std::filesystem::u8path(gfx.settings_path), "the settings file");
    require_agent_path(std::filesystem::u8path(host::options.log_file), "the log file");
  }
  // A standby panel must never rotate a running game's log.
  if (opt.settings_window_only && host::options.log_file.empty()) host::options.log_file = "melee_settings.log";
  if (host::gameplay::vanilla_only()) {
    _putenv_s("MELEE_LAG_TEST", "");
    host::log("gameplay: vanilla-only session; saved gameplay mods are suspended");
  }
  ctx.cleanup.log_opened = true;
  if (host::test_env::agent_copy()) log_agent_user_dir();
#ifdef _WIN32
  // Log only after the early --log-file parse, so the report uses the game's chosen run log.
  host::log("timing: timeBeginPeriod(1) %s", ctx.cleanup.timer_raised ? "ok" : "failed");
  const bool timer_unsupported = ctx.timer_resolution_error == ERROR_INVALID_PARAMETER ||
      ctx.timer_resolution_error == ERROR_NOT_SUPPORTED || ctx.timer_resolution_error == ERROR_CALL_NOT_IMPLEMENTED ||
      ctx.timer_resolution_error == ERROR_INVALID_FUNCTION;
  if (ctx.timer_resolution_error)
    host::log("timing: timer resolution never ignored %s (%lu); execution-speed fallback %s (%lu)",
              timer_unsupported ? "unsupported" : "denied", ctx.timer_resolution_error,
              ctx.timer_fallback_error ? "failed" : "ok", ctx.timer_fallback_error);
  else host::log("timing: timer resolution never ignored ok (0)");
  HANDLE diagnostic_token = nullptr;
  DWORD is_appcontainer = 0, token_bytes = 0;
  if (OpenProcessToken(GetCurrentProcess(), TOKEN_QUERY, &diagnostic_token)) {
    const BOOL readable = GetTokenInformation(diagnostic_token, TokenIsAppContainer,
        &is_appcontainer, sizeof is_appcontainer, &token_bytes);
    const DWORD token_error = readable ? ERROR_SUCCESS : GetLastError();
    CloseHandle(diagnostic_token);
    if (readable) host::log("timing: sandbox appcontainer %s", is_appcontainer ? "yes" : "no");
    else host::log("timing: sandbox appcontainer unknown (%lu)", (unsigned long)token_error);
  } else host::log("timing: sandbox appcontainer unknown (%lu)", (unsigned long)GetLastError());
#endif

  gfx.pc_settings = !opt.automated;
  crash_set_dialog(!opt.automated && !opt.no_crash_dialog && !host::g_no_dialogs);
  if (opt.no_crash_dialog) host::log("dialogs: none in this run; a refusal, fatal error or crash is logged and reported in a file (--no-dialogs)");
  if (const std::string notice = host::take_device_loss_notice(); !notice.empty()) {
    host::log("notice: %s", notice.c_str());
#ifdef _WIN32
    if (!opt.automated && !opt.no_crash_dialog && !host::g_no_dialogs)
      MessageBoxA(nullptr, notice.c_str(), product::kName, MB_ICONINFORMATION | MB_OK);
#endif
  }
  host::options.no_gc_adapter = opt.automated;   // a hidden test run must not take the adapter from a game the player is running
  if (std::getenv("MELEE_NO_GC_ADAPTER")) host::options.no_gc_adapter = true;   // same, for a visible test window
#ifdef _WIN32
  crash_install();   // this thread runs the game (source_port::run below)
#else
  linux_install_crash_handlers();
#endif
  host::set_die_hook(die_report);
  if (opt.automated) {
    gfx.fps_cap = 60;
    if (!opt.explicit_frame_mode) gfx.subframe = gx::SubFrameMode::Off;
  } else {
    host::options.volume = 70;
  }
  if (!opt.automated || opt.load_settings) gx::load_pc_settings(gfx, host::options.volume);
  if (opt.automated) return;
  // Discord is an interactive, saved-settings opt-in.
  if (gfx.discord_presence && host::discord::available()) {
    host::discord::enable(true);
    ctx.cleanup.discord_started = true;
  }
  opt.threaded = true;
}

}  // namespace app::startup
