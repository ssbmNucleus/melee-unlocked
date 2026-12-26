// Native Melee port entry point.
// SPDX-License-Identifier: GPL-2.0-or-later
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include "cli_flags.h"
#include "cosmetic_mods.h"
#include "costume_slots.h"
#include "crash_report.h"
#include "gecko_data.h"
#include "gx_backend.h"
#include "opponent_skins.h"
#include "settings_store.h"
#include "skin_fetch.h"
#include "user_gecko.h"
#ifdef _WIN32
#include "plugin_gate.h"
#endif
#include "early_start.h"
#include "frame_record.h"
#include "host.h"
#include "window.h"
#include "mod_content_wiring.h"
#include "mods_menu.h"
#include "settings_interface.h"
#include "startup_phases.h"
#include "test_env.h"
#include "user_data.h"
#include <windows.h>
#include <csignal>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <exception>
#include <filesystem>
#include <string>
#include <string_view>
#include <vector>

[[noreturn]] static int guarded_main(int argc, char** argv);

// Check the launch directory and explicit paths before settings, the log or a platform launcher
// can open them. No-argument agent launches have no disc of their own to start with.
static bool prepare_agent_launch(int argc, char** argv, bool needs_disc = false) {
  if (!host::test_env::agent_copy()) return true;
  if (needs_disc) {
    std::fprintf(stderr, "agent: start with --iso to choose a disc for this run\n");
    return false;
  }
  namespace fs = std::filesystem;
  try {
    using host::user_data::require_agent_path;
    require_agent_path(fs::current_path(), "the launch directory");
    for (int i = 1; i + 1 < argc; ++i) {
      const std::string_view flag = argv[i];
      if (host::cli::is_path(flag)) {
        std::string_view value = argv[++i];
        if (flag == "--border" && value.substr(0, 6) == "sharp:") value.remove_prefix(6);
        if (flag == "--fighters-dir" && value == "none") continue;
        if (flag == "--user-dir" && !value.empty()) host::user_data::set_agent_dir(fs::u8path(value));
        else require_agent_path(fs::u8path(value), flag);
      } else if (flag == "--record-frame") {
        std::string_view value = argv[++i];
        std::string path, error;
        if (gx::frame_record::parse_spec(std::string(value).c_str(), &path, &error))
          require_agent_path(fs::u8path(path), flag);
      } else if (host::cli::takes_value(flag)) {
        ++i;
      }
    }
    host::user_data::check_agent_environment_paths();
    // A settings JSON request uses stderr for protocol errors and does not start a run.
    if (!gx::settings_interface::requested(argc, argv)) host::user_data::clean_stale_agent_dirs();
    return true;
  } catch (const host::user_data::AgentPathError& error) {
    std::fprintf(stderr, "%s\n", error.what());
    return false;
  } catch (const std::exception& error) {
    std::fprintf(stderr, "agent: %s\n", error.what());
    return false;
  }
}

static int run_settings_interface(int argc, char** argv) {
  configure_optional_texture_source();
  host::options.quiet = true;   // stdout belongs to the JSON protocol
  std::string output, error;
  const int result = gx::settings_interface::run(argc, argv, output, error);
#ifdef _WIN32
  if (!output.empty()) print_info::write_out(output.data(), output.size());
#else
  if (!output.empty()) std::fwrite(output.data(), 1, output.size(), stdout);
#endif
  if (!error.empty()) std::fprintf(stderr, "%s\n", error.c_str());
  return result;
}

#ifdef _WIN32
#include "standalone_launch_win.h"
// A DLL loaded by name is looked for beside the executable, in System32 and in folders added on
// purpose (AddDllDirectory, SetDllDirectory), never in the current folder or on PATH, where a file
// of the same name from somewhere else would be taken. The optional Pro AI DLL is loaded by full path.
static const bool g_dll_search_restricted = SetDefaultDllDirectories(LOAD_LIBRARY_SEARCH_APPLICATION_DIR |
    LOAD_LIBRARY_SEARCH_SYSTEM32 | LOAD_LIBRARY_SEARCH_USER_DIRS) != FALSE;
int WINAPI WinMain(HINSTANCE, HINSTANCE, LPSTR, int) {
  attach_parent_console();
  if (!prepare_agent_launch(__argc, __argv, __argc == 1)) return 2;
  if (gx::settings_interface::requested(__argc, __argv)) return run_settings_interface(__argc, __argv);
  // A plain double-click (no arguments at all): find the player's disc (asking once) and start the game with it.
  if (__argc == 1) return standalone_launch::run();
  return guarded_main(__argc, __argv);
}
#endif
#ifdef __APPLE__
#include "../mac/full_launch.h"
int main(int argc, char** argv) {
  const bool finder = argc == 1 || (argc == 2 && std::strncmp(argv[1], "-psn_", 5) == 0);
  if (!prepare_agent_launch(argc, argv, finder)) return 2;
  if (gx::settings_interface::requested(argc, argv)) return run_settings_interface(argc, argv);
  try {
    const bool agent = host::test_env::agent_copy();
    for (int i = 1; i < argc; ++i) {
      if (std::strcmp(argv[i], "--print-info") == 0) return guarded_main(argc, argv);
      if (host::cli::takes_value(argv[i])) ++i;
    }
    const auto agent_user = agent ? host::user_data::agent_dir() : std::filesystem::path();
    auto args = mac_host::full_launch_arguments(argc, argv, mac_host::choose_disc,
                                                agent_user, host::user_data::has_agent_temp_dir(),
                                                agent ? host::user_data::require_agent_path : nullptr);
    if (args.empty()) return 0; // Cancelled the disc picker.
    host::user_data::check_agent_environment_paths();
    std::vector<char*> pointers;
    for (auto& arg : args) pointers.push_back(arg.data());
    pointers.push_back(nullptr);
    return guarded_main((int)args.size(), pointers.data());
  } catch (const std::exception& error) {
    host::user_data::remove_agent_temp_dir();
    std::fprintf(stderr, "%s\n", error.what());
    if (argc == 1) mac_host::show_launch_error(error.what());
    return 2;
  }
}
#else
#ifdef __linux__
#include <cerrno>
#include <fcntl.h>
#include <sys/file.h>
#include <sys/stat.h>
#include <unistd.h>
#include <utility>
namespace standalone_migration { int run(const char* old_dir, const char* data_dir, const char* marker,
                                         const std::vector<const char*>& extra_entries); }

// A folder's descriptor held shared for as long as this game runs (flock(2)): Nucleus.sh's data move
// (linux/full/standalone_migration.cpp) needs it alone, so it never runs beside the game. A move under
// way is waited for. On a drive without locks the game goes on unlocked.
static void hold_folder_shared(int fd) {
  if (flock(fd, LOCK_SH | LOCK_NB) == 0 || errno != EWOULDBLOCK) return;
  std::fprintf(stderr, "Waiting for Nucleus Unlocked to finish moving its old data...\n");
  while (flock(fd, LOCK_SH) != 0 && errno == EINTR) {}
}

// The game's data folder, the one its settings file is in (the last --settings-path, else the working
// folder), held the same way when Nucleus.sh did not hand it over: the desktop app's launches, a managed
// start, the program started on its own. An agent run without --settings-path keeps its settings in its
// own user folder, which no data move uses. `handed`: the folders of the descriptors Nucleus.sh passed.
static void hold_settings_folder(int argc, char** argv, const std::vector<std::pair<dev_t, ino_t>>& handed) {
  const char* settings = nullptr;
  for (int i = 1; i + 1 < argc; ++i) {
    if (std::strcmp(argv[i], "--settings-path") == 0) settings = argv[++i];
    else if (host::cli::takes_value(argv[i])) ++i;
  }
  if (!settings && host::test_env::agent_copy()) return;
  std::string folder = settings ? std::filesystem::path(settings).parent_path().string() : std::string();
  if (folder.empty()) folder = ".";
  const int fd = open(folder.c_str(), O_RDONLY | O_DIRECTORY | O_CLOEXEC);
  if (fd < 0) return;   // not there (yet), or not readable: nothing of the game's is in it to move over
  struct stat st{};
  if (fstat(fd, &st) == 0)
    for (const auto& [device, inode] : handed)
      if (device == st.st_dev && inode == st.st_ino) { close(fd); return; }
  hold_folder_shared(fd);   // kept open, so held, until the game ends
}
#endif
int main(int argc, char** argv) {
#ifdef __linux__
  // Nucleus.sh, before it starts the game: an earlier release's data beside it moved to the data folder
  // (linux/full/standalone_migration.cpp). Nothing else of the game runs. Ahead of prepare_agent_launch:
  // Nucleus.sh reads this helper's own exit codes, and that check's 2 would read as "files in use".
  if (argc == 5 && std::strcmp(argv[1], "--move-standalone-data") == 0)
    return standalone_migration::run(argv[2], argv[3], argv[4], mod_data_directories());
  // Nucleus.sh's descriptors on its folder and its data folder ("8,9"): this game holds each shared for as
  // long as it runs, so the launcher's data move, which needs them alone, never runs beside it (a move
  // under way is waited for). The programs it starts (a browser, a file picker) do not get them, or they
  // would hold them after the game ends.
  std::vector<std::pair<dev_t, ino_t>> handed;
  if (const char* locks = std::getenv("MELEE_FOLDER_LOCK_FD")) {
    for (const char* at = locks; *at;) {
      char* end = nullptr;
      const long fd = std::strtol(at, &end, 10);
      if (end == at || (*end && *end != ',')) break;
      struct stat st{};
      if (fd > 2 && fd < 1024 && fcntl((int)fd, F_SETFD, FD_CLOEXEC) == 0) {
        hold_folder_shared((int)fd);
        if (fstat((int)fd, &st) == 0) handed.emplace_back(st.st_dev, st.st_ino);
      }
      at = *end ? end + 1 : end;
    }
    unsetenv("MELEE_FOLDER_LOCK_FD");
  }
#endif
  if (!prepare_agent_launch(argc, argv)) return 2;
#ifdef __linux__
  hold_settings_folder(argc, argv, handed);
#endif
  if (gx::settings_interface::requested(argc, argv)) return run_settings_interface(argc, argv);
  return guarded_main(argc, argv);
}
#endif

namespace app::startup {
#ifdef _WIN32
ExitCode run_plugin_cli(int argc, char** argv) {
  if (!plugin_gate::cli_requested(argc, argv)) return std::nullopt;
  wchar_t exe[MAX_PATH] = {};
  GetModuleFileNameW(nullptr, exe, MAX_PATH);
  std::string answer;
  const int code = plugin_gate::cli_run(argc, argv, std::filesystem::path(exe).parent_path(), &answer);
  print_info::write_out(answer.data(), answer.size());
  return code;
}
#endif

void configure_startup_content(gx::RenderOptions& gfx) {
  host::cosmetics::configure(gfx.settings_path);
  host::costume_slots::configure_project(gfx.settings_path);
  configure_mod_content(gfx.settings_path);
  host::skins::configure_cache(gfx.settings_path);
  gx::settings_store::begin_session(gfx);
  host::log("opponent skins: %s at start", host::skins::scope_name(host::skins::scope()));
#ifdef _WIN32
  plugin_gate::configure_run(gfx.settings_path, [](const char* line) { host::log("%s", line); });
#endif
}

void reload_settings_panel(gx::RenderOptions& gfx, int& volume) {
  // A standby panel must see values and skins reset in the game since it last opened.
  gx::settings_store::load_defaults(gfx);
  gx::load_pc_settings(gfx, volume);
  gfx.pc_settings = true;
  host::cosmetics::configure(gfx.settings_path);
  host::log("settings: reloaded for show, cosmetic profile %s",
            host::cosmetics::profile_enabled() ? "enabled" : "disabled");
}

void configure_gecko_video(const gx::RenderOptions& gfx) {
  gecko::option_widescreen_aspect = gx::native_widescreen_aspect(gfx, gfx.window_w, gfx.window_h);
  host::window_note_picture_aspect(gx::selected_aspect(gfx, gfx.window_w, gfx.window_h));
  gecko::option_lagless_fod = !gfx.fod_reflections;
}
void enable_pal_stock_icons() { gecko::option_pal_stock_icons = true; }
void disable_screen_shake() { gecko::option_no_screen_shake = true; }
void load_startup_gecko_codes(const char* path) { user_gecko::load(path, {}, false); }
}  // namespace app::startup

#ifdef MU_STARTUP_TEST
namespace app::startup {
void inspect_options(const StartupOptions& opt);
void inspect_exit(const StartupContext& ctx, int code);
}
#endif

static int start(int argc, char** argv, app::StartupContext& ctx) {
  using namespace app::startup;
  configure_mod_audio();
  configure_optional_texture_source();
  host::mods_menu::init_portrait_link();

  app::StartupOptions opt;
  if (const auto code = run_early_oneshots(argc, argv)) return *code;
  setup_agent_defaults(opt);
  if (!reserve_memory_and_timing(ctx)) return 1;
  parse_prepare(argc, argv, opt);
  open_log_and_settings(opt, ctx);
  if (const auto code = parse_apply(argc, argv, opt)) return *code;
  if (const auto code = validate_options(opt)) return *code;
#ifdef MU_STARTUP_TEST
  if (host::test_env::agent_copy() && std::getenv("MU_STARTUP_INSPECT")) {
    inspect_options(opt);
    return 0;
  }
#endif
  if (const auto code = configure_storage_and_oneshots(opt, ctx)) return *code;
  if (const auto code = open_disc_and_assets(opt, ctx)) return *code;
  start_renderer_and_audio(opt, ctx);
  return run_game(opt, ctx);
}

[[noreturn]] static int guarded_main(int argc, char** argv) {
  // The same for an exception that escapes any other thread: the C++ runtime ends the program
  // there (terminate, then abort) without passing through the crash report. The terminate handler
  // is per thread, the abort signal is not, so the report is written from both.
  std::set_terminate([] { report_unhandled(); });
#ifdef _WIN32
  std::signal(SIGABRT, [](int) { report_unhandled(); });
#else
  std::signal(SIGABRT, [](int) { linux_abort_note(); report_unhandled(); });
#endif
  // Keep resource ownership through end_process; even an exception must not unwind a live
  // renderer or settings thread before the crash reporter gets control.
  app::StartupContext ctx;
  try {
    int code;
    try {
      code = start(argc, argv, ctx);
    } catch (const host::user_data::AgentPathError& error) {
      std::fprintf(stderr, "%s\n", error.what());
      code = 2;
    }
    app::startup::cleanup(ctx, code);
#ifdef MU_STARTUP_TEST
    if (host::test_env::agent_copy()) app::startup::inspect_exit(ctx, code);
#endif
    host::end_process(code);
  } catch (const std::exception& error) {
    host::die("the game stopped on an internal error: %s", error.what());
  }
}
