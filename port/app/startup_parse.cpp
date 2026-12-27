// SPDX-License-Identifier: GPL-2.0-or-later
#include "startup_phases.h"
#include "audio.h"
#include "cli_flags.h"
#include "frame_record.h"
#include "gameplay_policy.h"
#include "host.h"
#include "jukebox.h"
#include "lcancel.h"
#include "pc_settings.h"
#include "product_identity.h"
#include "public_build.h"
#include "replay_args.h"
#include "replay_control.h"
#include "replay_record.h"
#include "sim_profiler.h"
#include "slippi_net.h"
#include "slippi_online.h"
#include "source_host.h"
#include "source_p2p.h"
#include "test_env.h"
#include "user_data.h"
#include "window.h"
#include <algorithm>
#include <charconv>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <string>
#include <string_view>
#include <windows.h>

#ifndef MELEE_PORT_VERSION
#define MELEE_PORT_VERSION "dev"
#endif

namespace app::startup {
namespace {
using namespace host::cli;

constexpr int kParseNext = -1;
constexpr int kParseUsage = -2;
constexpr char kOnlineTestUsage[] = "--online-test direct|unranked|ranked|teams[:<character>[:<color>]]"
    "|squad:<ck>/<color>[,...]"
    " (with --local-peer)\n";

int accept(StartupOptions&, const std::string&, const char*) { return kParseNext; }
int apply_p2p(StartupOptions&, const std::string& name, const char* value) {
  return source_p2p::option(name, value) ? kParseNext : kParseUsage;
}
int apply_replay_speed(StartupOptions&, const std::string&, const char* value) {
  const double speed = replay_control::parse_speed(value);
  if (speed == 0.0) {
    std::fprintf(stderr, "Invalid --replay-speed: expected a number from 0.1 to 1\n");
    return 2;
  }
  replay_control::set_initial_speed(speed);
  return kParseNext;
}
bool parse_integer(std::string_view text, int& number) {
  if (text.empty()) return false;
  const auto result = std::from_chars(text.data(), text.data() + text.size(), number);
  return result.ec == std::errc{} && result.ptr == text.data() + text.size();
}
int apply_replay_bound(StartupOptions& opt, const std::string& flag, const char* value) {
  int frame = 0;
  if (!parse_integer(value, frame) || frame < replay_control::kFirstFrame) {
    std::fprintf(stderr, "Invalid %s: expected an integer Slippi frame at or above -123\n", flag.c_str());
    return 2;
  }
  (flag == "--replay-start" ? opt.replay_start : opt.replay_end) = frame;
  return kParseNext;
}

ExitCode configure_replay_frames(StartupOptions& opt) {
  const bool bounded = opt.replay_start != replay_control::kNoFrame || opt.replay_end != replay_control::kNoFrame;
  const bool record = opt.record_video || opt.record_schedule || opt.record_fps || opt.record_size;
  if (!bounded && !record) return std::nullopt;
  if (opt.replay_arg.empty() || opt.headless || opt.settings_window_only || !opt.card_self_test_dir.empty()) {
    std::fprintf(stderr, "Replay frame ranges and recording require a rendered replay (--replay or -i)\n");
    return 2;
  }
  if (opt.replay_end != replay_control::kNoFrame && opt.replay_end < opt.replay_start) {
    std::fprintf(stderr, "--replay-end must be at or after --replay-start\n");
    return 2;
  }
  if (!record) {
#ifdef _WIN32
    opt.threaded = true;
#else
    opt.threaded = false;
#endif
    replay_control::set_launch_range(opt.replay_start, opt.replay_end, opt.threaded, false);
    return std::nullopt;
  }
  if (bounded || !opt.record_video || opt.record_video->empty() ||
      !opt.record_schedule || opt.record_schedule->empty() || !opt.record_fps) {
    std::fprintf(stderr, "--record-video, --record-schedule and --record-fps are required together; use the schedule to set the range\n");
    return 2;
  }
#ifdef _WIN32
  const bool supported = opt.gfx.api != gx::RenderApi::D3D11;
#else
  const bool supported = false;
#endif
  if (!supported) {
    std::fprintf(stderr, "--record-video requires the Windows Vulkan or D3D12 backend (--backend vulkan or d3d12)\n");
    return 2;
  }
  auto recording = std::make_shared<gx::ReplayRecording>();
  if (!parse_integer(*opt.record_fps, recording->fps) || recording->fps <= 0) {
    std::fprintf(stderr, "--record-fps must be a positive integer\n");
    return 2;
  }
  if (opt.record_size) {
    const std::string_view size(*opt.record_size);
    const auto x = size.find('x');
    if (x == size.npos || !parse_integer(size.substr(0, x), recording->width) ||
        !parse_integer(size.substr(x + 1), recording->height) ||
        recording->width < 1 || recording->width > 4096 || recording->height < 1 || recording->height > 4096) {
      std::fprintf(stderr, "--record-size must be WxH with each dimension in 1..4096\n");
      return 2;
    }
  }
  recording->folder = std::filesystem::u8path(*opt.record_video);
  const auto schedule_path = std::filesystem::u8path(*opt.record_schedule);
  if (host::test_env::agent_copy()) {
    host::user_data::require_agent_path(recording->folder, "the video recording folder");
    host::user_data::require_agent_path(schedule_path, "the video recording schedule");
  }
  std::string error;
  if (!gx::load_replay_schedule(schedule_path, *recording, error)) {
    std::fprintf(stderr, "%s\n", error.c_str());
    return 2;
  }
  int32_t first = INT32_MAX, last = replay_control::kFirstFrame;
  for (const auto& sample : recording->samples) {
    first = std::min(first, sample.frame - (sample.phase < 1.0));
    last = std::max(last, sample.frame);
  }
  replay_control::set_launch_range(first, last, true, true);
  opt.hidden = opt.threaded = true;
  opt.remember_iso = false;
  host::window_set_keep_hidden();
  auto& gfx = opt.gfx;
  gfx.window_w = recording->width;
  gfx.window_h = recording->height;
  gfx.replay_recording = std::move(recording);
  gfx.fullscreen = gfx.exclusive_fullscreen = gfx.pc_settings = gfx.vsync = gfx.flicker_scan = false;
  gfx.custom_textures = gfx.lossless_lag_test = false;
  gfx.border_art.clear();
  gfx.aspect = gx::AspectMode::Standard4_3;
  gfx.subframe = gx::SubFrameMode::AuthoredInterpolate;
  gx::RenderOptions::live_slippi_spectator() = false;
  gx::RenderOptions::live_clean_replays() = true;
  gx::RenderOptions::live_crt_filter() = 0;   // a recording keeps the plain picture
  host::options.fast = true;
  host::options.frames = 0;
  host::options.volume = 0;
  slippi::jukebox::set_user_volume(0);
  return std::nullopt;
}
int apply_input_delay(StartupOptions& opt, const std::string&, const char* value) {
  const int minimum = opt.automated && !host::public_build::kOn ? 0 : 1;
  char* end = nullptr;
  const long frames = std::strtol(value, &end, 10);
  if (end == value || *end != '\0' || frames < minimum || frames > 9) {
    std::fprintf(stderr, "Invalid input delay, expected %d to 9 frames\n", minimum);
    return kParseUsage;
  }
  slippi::online::config().delay = static_cast<int>(frames);
  return kParseNext;
}
void prepare_hidden(StartupOptions& opt, const char*) {
  opt.automated = true;
  host::test_env::automated = true;
}
void prepare_no_dialogs(StartupOptions& opt, const char*) { opt.no_crash_dialog = true; }

struct CliOption {
  FlagSpec spec;
  const char* help;
  int (*apply)(StartupOptions&, const std::string&, const char*) = nullptr;
  void (*prepare)(StartupOptions&, const char*) = nullptr;
};

constexpr bool active_in_build(Availability availability) {
  switch (availability) {
    case Availability::All:
#ifdef _WIN32
    case Availability::Win32:
#endif
#if MU_TEXTURE_PACKS
    case Availability::TexturePacks:
#endif
    case Availability::Squad:
      return true;
    default: return false;
  }
}

// The common handler shape is a single assignment or setter.
#define APPLY(action) [](StartupOptions& opt, const std::string&, const char* value) { \
  (void)opt; (void)value; action; return kParseNext; \
}
constexpr CliOption options[] = {
#define MU_CLI(AllOrFeature, name, kind, traits, ...) {{name, ArgKind::kind, traits, Availability::AllOrFeature}, __VA_ARGS__},
#include "cli_options.inc"
#undef MU_CLI
#undef APPLY
};

const CliOption* find_option(std::string_view name) {
  for (const auto& option : options)
    if (name == option.spec.name && active_in_build(option.spec.availability)) return &option;
  return nullptr;
}
}  // namespace

void print_usage() {
  std::printf("%s %s, a fork of %s\n\n", product::kName, MELEE_PORT_VERSION, product::kUpstreamName);
  std::printf("Usage: melee_source [options]\n\n");
  for (const auto& option : options) {
    if (active_in_build(option.spec.availability) && !(has_trait(option.spec, kTestOnly) && host::public_build::kOn))
      std::printf("  %s%s\n", option.spec.name, option.help);
  }
  std::printf("\n");
  std::printf("Exit codes: 0 ended normally (Quit, --frames reached, --help, --version, --print-info)\n"
              "            1 could not start (the disc, a replay or an input script could not be opened, memory could not be reserved)\n"
              "            2 bad command line; a disc this launch cannot use (a modded disc where the online menus need the\n"
              "              original, a disc that is not retail 1.02 with --vanilla-only); a lobby/online test match that never started\n"
              "            3 this processor lacks AVX2, which this build needs\n"
              "            4 the user closed the replay viewer (clean cancellation, stop the replay queue)\n"
              "            5 a replay this game cannot play was refused before its match (a fighter, stage or costume it\n"
              "              names is not in this game, or it was recorded with other installed fighters; the log says which)\n"
              "            70 the game stopped on an error it reported (melee_port_crash.txt and the log say which)\n"
              "            an exception code (0xC0000005 ...) after a crash the crash handler wrote up\n");
}

void parse_prepare(int argc, char** argv, StartupOptions& opt) {
  for (int i = 1; i < argc; ++i) {
    const CliOption* option = find_option(argv[i]);
    if (!option) continue;
    const bool value = takes_value(option->spec.argument);
    if (value && i + 1 == argc) break;
    const char* argument = value ? argv[++i] : nullptr;
    if (option->prepare) option->prepare(opt, argument);
  }
}

ExitCode parse_apply(int argc, char** argv, StartupOptions& opt) {
  for (int i = 1; i < argc; ++i) {
    const std::string a = argv[i];
    if (host::gameplay::vanilla_only() && has_trait(a, kConflictsVanilla)) {
      std::fprintf(stderr, "--vanilla-only cannot be combined with %s; launch the mod listing without --vanilla-only\n", a.c_str());
      return 2;
    }
    const CliOption* option = find_option(a);
    if (!option || !option->apply) {
      const std::string message = "unknown option " + a.substr(0, a.find_first_of("\r\n"));
      std::fprintf(stderr, "%s\n", message.c_str());
      const bool quiet = host::options.quiet;
      host::options.quiet = false;
      host::log("%s", message.c_str());
      host::options.quiet = quiet;
      host::log_flush();
      print_usage();
      return 2;
    }
    if (has_trait(option->spec, kTestOnly) && host::public_build::kOn) {
      std::fprintf(stderr, "%s is a test option; this build of %s does not take it\n", option->spec.name, product::kName);
      return 2;
    }
    const char* value = nullptr;
    switch (option->spec.argument) {
      case ArgKind::Flag:
        break;
      case ArgKind::ValueBeforeSettings:
      case ArgKind::Value:
        if (i + 1 >= argc) { print_usage(); return 2; }
        value = argv[++i];
        break;
      case ArgKind::OptionalValue:
        value = i + 1 < argc && argv[i + 1][0] != '-' ? argv[++i] : "";
        break;
    }
    const int result = option->apply(opt, a, value);
    if (result == kParseUsage) { print_usage(); return 2; }
    if (result != kParseNext) return result;
  }
  return std::nullopt;
}

ExitCode validate_options(StartupOptions& opt) {
  const host::Options& o = host::options;
  const gx::RenderOptions& gfx = opt.gfx;
  if (host::test_env::agent_copy()) {
    using host::user_data::require_agent_path;
    require_agent_path(std::filesystem::u8path(o.card_dir), "the memory card folder");
    require_agent_path(std::filesystem::u8path(o.replay_dir), "the replay folder");
    require_agent_path(std::filesystem::u8path(gfx.shader_cache), "the shader cache");
    require_agent_path(std::filesystem::u8path(gfx.border_art), "the border artwork");
  }
  if (const auto code = configure_replay_frames(opt)) return code;
  // Ordinary starts finish preparing graphics before the menus. A peer may already be
  // dialing on a direct launch, so never put the whole pipeline list ahead of the connection.
  opt.gfx.background_prewarm = source_p2p::requested() || opt.resume_online || opt.online_test_arg ||
                           slippi::Matchmaking::local_peer.enabled || !slippi::online::config().lobby_code.empty();
  if (opt.boot_match) {
    if (source_p2p::requested() || !opt.replay_arg.empty() || opt.resume_online || opt.allow_matchmaking
        || opt.online_test_arg || slippi::Matchmaking::local_peer.enabled || !slippi::online::config().lobby_code.empty()
        ) {
      std::fprintf(stderr, "--boot-match requires offline VS and cannot be combined with online, netplay, or replay modes\n");
      return 2;
    }
    if (!opt.scripted || opt.settings_window_only || !opt.card_self_test_dir.empty() || !source_port::enable_boot_match()) {
      std::fprintf(stderr, "--boot-match requires --match and a loaded --script in an offline VS game run\n");
      return 2;
    }
  }
  if (!source_p2p::check()) { print_usage(); return 2; }
  if (source_p2p::requested()) {
    const char* other = !slippi::online::config().lobby_code.empty() ? "--lobby-direct"
                        : opt.online_test_arg ? "--online-test" : !opt.replay_arg.empty() ? "--replay" : nullptr;
    if (other) {
      std::fprintf(stderr, "--p2p-* starts a peer-to-peer match and cannot be combined with %s\n", other);
      return 2;
    }
  }
  // Based on Squad Strike by Chris (x9x9x9x9x9), https://github.com/x9x9x9x9x9/squad-strike v1.0.0, used with the author's permission (11-03-2026)
  if (!source_port::check_squad_test(slippi::Matchmaking::local_peer.enabled, opt.squad_test_invalid_lineup, false)) {
    std::fprintf(stderr, "--online-test squad:<ck>/<color>[,...] requires --local-peer; --squad-test-invalid-lineup and --squad-test-net-delay require squad mode\n");
    return 2;
  }
  if ((opt.hidden || opt.headless || opt.scripted) && !opt.allow_matchmaking)
    slippi::Matchmaking::server_allowed = false;
  if (slippi::Matchmaking::local_peer.test_stage >= 0) {
    const int stage = slippi::Matchmaking::local_peer.test_stage;
    // Peach's Castle (4) and Kongo Jungle (5) too: Direct and Teams players can pick them, and Slippi
    // 3.7.0 resets a state of each at stage init.
    const bool legal = stage == 0x2 || stage == 0x3 || stage == 0x8 || stage == 0x1C || stage == 0x1F || stage == 0x20 ||
                       stage == 0x4 || stage == 0x5;
    if (!slippi::Matchmaking::local_peer.enabled || !legal) {
      std::fprintf(stderr, "--test-stage requires --local-peer and a legal tournament stage id (2, 3, 8, 28, 31, or 32; any on a mod disc)\n");
      return 2;
    }
  }
  configure_gecko_video(gfx);
  if (opt.fps_requested && gfx.subframe == gx::SubFrameMode::Off) {
    std::fprintf(stderr, "--fps requires explicit experimental --frame-mode interpolate, extrapolate or authored\n");
    return 2;
  }
  return std::nullopt;
}

}  // namespace app::startup
