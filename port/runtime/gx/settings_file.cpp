// The settings file (port-settings.ini): read, written, and what reading it applies. No UI: the F1
// panel (pc_settings*.cpp and the settings_page_*.cpp files) is a view over these values and saves
// through settings_store::write. Controller lines are read and written by settings_controls.cpp.
// Interface: settings_store.h.
// SPDX-License-Identifier: GPL-2.0-or-later
#include "host_diagnostics.h"
#include "settings_store.h"
#include "settings_write_lock.h"
#include "settings_controls.h"
#include "render_options.h"
#include "gx_core.h"
#include "texture_replacements.h"
#include "test_env.h"
#include "audio.h"
#include "jukebox.h"
#include "slippi_online.h"
#include "practice_cpu.h"
#include "../abi/mu_host.h"
#include "host_game_options.h"
#include "host_input.h"
#include "host_log.h"
#include <atomic>
#include <functional>
#include "early_input.h"
#include "input_bindings.h"
#include "lcancel.h"
#include "../abi/mu_commands.h"
#include "../abi/mu_color_overlays.h"
#include "../abi/mu_lcancel_flash.h"
#include "user_gecko.h"
#include "user_data.h"
#include "gecko_data.h"
#include "phob_menu.h"
#include "opponent_skins.h"   // the "opponentskins" setting
#include "lobby_directory.h"  // the "doubleslobbies" setting
#include "release_scope.h"    // the Mods categories' release switches ("modsparticles" ...)
#include "net_overlay.h"
#include "practice_menu.h"
#include <windows.h>
#ifndef _WIN32
#include <cerrno>
#include <fcntl.h>
#include <unistd.h>
#endif
#include <algorithm>
#include <chrono>
#include <cmath>
#include <condition_variable>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <map>
#include <mutex>
#include <sstream>
#include <string>
#include <string_view>
#include <system_error>
#include <thread>
#include <vector>
#if defined(_WIN32)
#include <objbase.h>
#elif defined(__linux__)
#include <mntent.h>
#elif defined(__APPLE__)
#include <sys/mount.h>
#endif


namespace host {
std::atomic<int> g_game_language{0};
std::atomic<bool> g_hide_ko_explosions{false};
std::atomic<bool> g_hide_hud_emblems{false};
std::atomic<uint32_t> g_community_codes{0};
}  // namespace host

namespace gecko {
int option_screen_shake_percent = 100;
std::atomic<bool> option_no_screen_shake{false};
}

namespace gx {

namespace {
settings_store::PanelValues g_panel;
std::atomic<unsigned> g_display_menu_changes{0};
std::atomic<bool> g_color_overlays_changed{false};
std::atomic<unsigned> g_shield_color_changes{0};
// Why the last settings write failed, shown in the panel: a folder Windows will not let the game write
// to (Program Files, Controlled folder access, a read-only or synced folder) used to lose every change
// silently, and the player only saw the old values come back at the next start.
std::string g_settings_save_error;
using SettingsLines = settings_store::Lines;
// The file as loaded, or as last written while it was still ours to normalize.
std::string settings_disk_path, settings_disk_baseline;
// The settings as they were before this process first read the file: what a window opened on a
// file with none of its lines shows. Every later read starts from these (load_defaults), so a key
// another writer removed or cleared goes back to its default instead of keeping the old value.
std::optional<std::string> settings_defaults;
// Keep live audio edits separate so they cannot advance the full-file baseline.
SettingsLines live_audio_disk_baseline;

struct AudioSettings {
  int volume = -1, music = -1, music_muted = -1;
  bool external_tracks = false, early_keyon = false, mute_voices = false;
};
AudioSettings loaded_audio;
constexpr struct AudioKey {
  const char* name;
  int AudioSettings::*value;
} audio_keys[] = {
  {"volume", &AudioSettings::volume},
  {"music", &AudioSettings::music},
  {"music_muted", &AudioSettings::music_muted},
};
int saved_music_muted = 0;
std::mutex settings_save_mutex;  // Serialize saves with publishing audio and its baselines.
std::mutex live_audio_mutex;
std::condition_variable live_audio_wake;
bool live_audio_stopping = false;
std::thread live_audio_thread;
}  // namespace

static AudioSettings current_audio_settings() {
  return {g_panel.volume, slippi::jukebox::user_volume(), saved_music_muted,
          slippi::jukebox::track_overrides_enabled(), RenderOptions::live_audio_early_keyon(),
          RenderOptions::live_mute_voices()};
}

settings_store::PanelValues& settings_store::panel_values() { return g_panel; }
const std::string& settings_store::save_error() { return g_settings_save_error; }

// The Training tools in the practice settings drive the lab's option bits in offline Training.
void apply_practice_tools(RenderOptions& options) {
  const MuPcConfig cfg = practice_cpu::config();
  uint32_t bits = 0;
  if (cfg.tools & MU_PC_TOOL_DPAD) bits |= MU_GAME_OPTION_LAB;
  if (cfg.tools & (MU_PC_TOOL_HITBOXES | MU_PC_TOOL_HITBOXES_ONLY)) bits |= MU_GAME_OPTION_LAB | MU_GAME_OPTION_LAB_BUBBLES;
  if (cfg.tools & MU_PC_TOOL_HITBOXES_ONLY) bits |= MU_GAME_OPTION_LAB_BUBBLES_ONLY;
  if (cfg.tools & MU_PC_TOOL_OVERLAY) bits |= MU_GAME_OPTION_LAB | MU_GAME_OPTION_LAB_OVERLAY;
  if (cfg.tools & MU_PC_TOOL_LOOP) bits |= MU_GAME_OPTION_LAB_LOOP;
  RenderOptions::live_practice_options() = bits;
  // The Arcade look's projectile hitboxes and combo counter, for as long as these rows are on.
  set_arcade_display(ArcadeSource::Practice, ((cfg.tools & MU_PC_TOOL_PROJECTILE_HITBOXES) ? kArcadeProjectileHitboxes : 0u) |
                                            ((cfg.tools & MU_PC_TOOL_COMBO_COUNTER) ? kArcadeComboCounter : 0u));
}

static std::string disabled_source_lines() {
  std::string out;
  for (const auto& name : texture_replacements::disabled_sources()) out += std::string("\n") + "texpackoff " + name;
  return out;
}

#ifndef _WIN32
static bool is_network_mount(const std::filesystem::path& path) {
  // Use the OS mount table so a disconnected share is never probed for its type.
  const auto normalized = path.lexically_normal().native();
  size_t best = 0;
  bool network = false;
  auto consider = [&](std::string_view mount, bool remote) {
    if (mount.size() >= best && normalized.compare(0, mount.size(), mount) == 0 &&
        (mount == "/" || normalized.size() == mount.size() || normalized[mount.size()] == '/')) {
      best = mount.size();
      network = remote;
    }
  };
#if defined(__linux__)
  if (FILE* mounts = setmntent("/proc/self/mounts", "r")) {
    mntent entry;
    char buffer[8192];
    while (getmntent_r(mounts, &entry, buffer, sizeof buffer)) {
      const std::string_view source(entry.mnt_fsname), type(entry.mnt_type);
      consider(entry.mnt_dir, source.substr(0, 2) == "//" || source.find(":/") != source.npos ||
               type == "nfs" || type == "nfs4" || type == "cifs" || type == "smb3" || type == "9p" ||
               type == "afs" || type == "ceph" || type == "autofs" || type == "fuse.sshfs" ||
               type == "fuse.gvfsd-fuse" || type == "fuse.davfs");
    }
    endmntent(mounts);
  }
#elif defined(__APPLE__)
  struct statfs* mounts;
  const int count = getmntinfo(&mounts, MNT_NOWAIT);
  for (int i = 0; i < count; ++i)
    consider(mounts[i].f_mntonname, (mounts[i].f_flags & MNT_LOCAL) == 0);
#endif
  return network;
}
#endif

namespace {
struct ReplayFolderCheck {
  const char* error = nullptr;
  bool available = false;
};

#ifdef _WIN32
// The path after the extended prefix can start with a volume GUID instead of a drive letter.
size_t volume_root_length(std::wstring_view path) {
  constexpr size_t guid_start = 6;   // the opening brace in Volume{GUID}
  constexpr size_t guid_length = 38; // includes the braces
  constexpr size_t root_length = guid_start + guid_length + 1;
  if (path.size() < root_length || _wcsnicmp(path.data(), L"Volume{", guid_start + 1) != 0 ||
      path.substr(root_length - 2, 2) != L"}\\") return 0;
  GUID guid{};
  const std::wstring name(path.substr(guid_start, guid_length));
  return SUCCEEDED(IIDFromString(name.c_str(), &guid)) ? root_length : 0;
}
#endif

ReplayFolderCheck check_replay_folder(const std::string& value) {
  if (value.empty()) return {};
  if (value.find_first_of("\r\n") != std::string::npos)
    return {"Replay folder names cannot contain line breaks."};
  constexpr const char* local_folder = "Choose a replay folder on this computer.";
  constexpr const char* network_folder = "Network folders are unavailable for replays.";
  if (value.find('\0') != std::string::npos) return {local_folder};
  try {
    const auto path = std::filesystem::u8path(value);
#ifdef _WIN32
    auto native = path.native();
    std::replace(native.begin(), native.end(), L'/', L'\\');
    constexpr std::wstring_view extended_prefix = LR"(\\?\)";
    const bool extended = native.compare(0, extended_prefix.size(), extended_prefix) == 0;
    std::wstring_view local(native);
    if (extended) {
      local.remove_prefix(extended_prefix.size());
      if (local.size() >= 4 && _wcsnicmp(local.data(), L"UNC\\", 4) == 0) return {network_folder};
    } else if (local.substr(0, 2) == LR"(\\)") {
      return {network_folder};
    }
    const bool drive_letter = local.size() >= 3 && local.substr(1, 2) == L":\\" &&
        ((local.front() >= L'A' && local.front() <= L'Z') || (local.front() >= L'a' && local.front() <= L'z'));
    const size_t root_length = drive_letter ? 3 : (extended ? volume_root_length(local) : 0);
    if (!root_length || local.find_first_of(L"<>:\"|?*", root_length) != local.npos) return {local_folder};
    const std::wstring root = drive_letter ? std::wstring(local.substr(0, root_length))
                                           : native.substr(0, extended_prefix.size() + root_length);
    const UINT drive = GetDriveTypeW(root.c_str());
    if (drive == DRIVE_REMOTE) return {network_folder};
    // An unplugged drive can report no root. Its path is still a valid preference.
    return {nullptr, drive != DRIVE_UNKNOWN && drive != DRIVE_NO_ROOT_DIR};
#else
    // Also refuse hand-edited paths in Windows UNC form.
    if (value.compare(0, 2, "\\\\") == 0 || value.compare(0, 2, "//") == 0) return {network_folder};
    if (!path.is_absolute()) return {local_folder};
    if (is_network_mount(path)) return {network_folder};
    return {nullptr, true};
#endif
  } catch (const std::system_error&) {
    return {local_folder};
  }
}
}  // namespace

void set_replay_folder(RenderOptions& options, const std::string& value) {
  const auto check = check_replay_folder(value);
  options.replay_folder = check.error ? std::string{} : value;
  options.replay_folder_warning = check.error;
  if (!options.replay_folder.empty() && !check.available)
    options.replay_folder_warning = "This replay folder is unavailable right now. Using the default folder.";
}

bool replay_folder_available(const std::string& value) {
  return check_replay_folder(value).available;
}

const char* replay_folder_problem(const std::string& value) {
  return check_replay_folder(value).error;
}

static std::string read_settings_text(std::istream& input) {
  std::string text, line;
  while (std::getline(input, line)) {
    text += line;
    text += '\n';
  }
  return text;
}

static bool read_setting(std::istream& file, std::string& key, std::string& value) {
  if (!(file >> key)) return false;
  std::getline(file, value);
  const size_t first = value.find_first_not_of(" \t");
  value = first == std::string::npos ? std::string() : value.substr(first);
  // A folder can end in spaces or tabs: only the CR of a CRLF line end comes off its path.
  if (key == "replay_folder") {
    if (!value.empty() && value.back() == '\r') value.pop_back();
    return true;
  }
  while (!value.empty() && (value.back() == '\r' || value.back() == ' ' || value.back() == '\t')) value.pop_back();
  return true;
}

static std::optional<AspectMode> aspect_choice(const std::string& value) {
  if (value.size() == 1 && value[0] >= '0' && value[0] <= '0' + static_cast<int>(AspectMode::Custom))
    return static_cast<AspectMode>(value[0] - '0');
  return std::nullopt;
}

static std::string migrate_aspect(std::string contents) {
  // Run on the disk snapshot as well as on load, so even a save of an unrelated setting
  // carries forward the migrated choice when it strips the retired keys.
  constexpr AspectMode old_output[] = {
      AspectMode::Native, AspectMode::Native, AspectMode::Standard4_3, AspectMode::Wide16_9, AspectMode::Fill};
  constexpr AspectMode old_camera[] = {
      AspectMode::Wide16_9, AspectMode::Wide16_10, AspectMode::Custom, AspectMode::Fill};
  std::optional<AspectMode> output;
  AspectMode camera = AspectMode::Wide16_9;
  bool legacy_widescreen = false, widescreen = false;
  std::istringstream file(contents);
  std::string key, value;
  while (read_setting(file, key, value)) {
    if (key == "aspect_ratio" && aspect_choice(value)) return contents;
    if (value.empty()) continue;
    if (key == "widescreen") legacy_widescreen = value == "1";
    else if (key == "truewidescreen") widescreen = value == "1";
    else if (key == "truewsaspect" && value.size() == 1 && value[0] >= '0' && value[0] <= '3')
      camera = old_camera[value[0] - '0'];
    else if (key == "aspect" && value.size() == 1 && value[0] >= '0' && value[0] <= '4')
      output = old_output[value[0] - '0'];
  }
  // The oldest Slippi switch previously overrode the Widescreen row and always chose 16:9.
  if (legacy_widescreen) output = AspectMode::Wide16_9;
  else if (widescreen) output = camera;
  if (output) {
    if (contents.back() != '\n') contents += '\n';
    contents += "aspect_ratio " + std::to_string(static_cast<int>(*output)) + '\n';
  }
  return contents;
}

static int saved_input_delay(const std::string& value) {
  char* end = nullptr;
  const long frames = std::strtol(value.c_str(), &end, 10);
  return *end == '\0' && frames >= 1 && frames <= 9 ? static_cast<int>(frames) : 0;
}

static std::string migrate_settings(std::string contents);

// An unknown look is off.
static int crt_look(const std::string& value) { return value == "1" ? 1 : value == "2" ? 2 : 0; }

static bool load_audio_key(AudioSettings& audio, const std::string& key, const std::string& value,
                           bool live = false) {
  for (const auto& setting : audio_keys) {
    if (key != setting.name) continue;
    if (setting.value == &AudioSettings::music_muted) {
      // As at load, the last nonempty mute value wins. Live edits also require 0 or 1.
      audio.music_muted = live && value != "0" && value != "1" ? -1 : value == "1";
      return true;
    }
    try {
      size_t end = 0;
      int number = std::stoi(value, &end);
      if (!live) number = std::clamp(number, 0, 100);
      else if (end != value.size() || number < 0 || number > 100) number = -1;
      audio.*setting.value = number;
    } catch (...) { /* At load, an unparseable number never replaces an earlier line. */ }
    return true;
  }
  return false;
}

// window_edit: a complete snapshot from the settings window, applied over the loaded settings.
// It leaves the controller lines alone unless `controls` (the file changed under the window).
static uint32_t parse_shield_color(const std::string& value) {
  return value == "-" || value.empty() ? 0u :
      0x1000000u | (static_cast<uint32_t>(std::strtoul(value.c_str(), nullptr, 16)) & 0xFFFFFFu);
}

static void load_settings(RenderOptions& options, AudioSettings& audio, std::istream& file,
                          bool interface_only = false, bool window_edit = false, bool controls = false,
                          bool apply_delay = true) {
  if (!window_edit) controls_begin_load();   // capture the built-in buttons before loading saved ones
  else if (controls) controls_reset_unwritten();
  else host::g_stick_modifier_percent = 50;   // the one controller key read here too, written only when set
  options.vulkan_cached_available.reset();
  options.live_ping = false;  // legacy showping uses the once-a-second readout
  options.cpu_20xx = false;   // a file without the key: off
  options.cpu_ai = 0;         // likewise: every port Default
  options.freeze_fd = false;
  options.hide_ko_explosions = false;
  options.hide_hud_emblems = false;
  options.hide_match_hud = false;
  gecko::option_no_screen_shake = false;
  lcancel::set_indicator(false);
  options.hide_percents = false;
  options.community_codes = 0;
  options.unlock_all = true;   // a file without the key: on
  options.results_screen = true;
  options.training_hud = true;
  int input_delay = slippi::online::kDefaultInputDelay;
  options.replay_folder.clear();
  options.replay_folder_warning = nullptr;
  options.replay_month_folders.reset();
  options.replay_offline = true;
  // The other keys written only when set: a file without them has them unset.
  options.vrr_found = false;
  for (auto& rect : options.input_overlay_rect) std::fill(std::begin(rect), std::end(rect), 0.0f);
  practice_cpu::clear_slots();
  // The Lossless adapter lag test arms one launch only ("lagtestnext", cleared by that launch:
  // consume_lag_test_launch). 0.9.47 to 0.9.62 kept it on ("losslesslagtest") until it was switched
  // off, so every later launch booted to an FFA character select that rumbled and turned the picture
  // black and white on X and A. That old key is read as off.
  options.lossless_lag_test = false;
  options.early_inputs = true;   // a file without the key: on
  host::g_rumble_enabled.store(false, std::memory_order_relaxed);   // a file without rumble2: off
  options.slippi_spectator = true;   // a file without the key: on, as in Slippi Dolphin
  options.slippi_spectator_port = 51441;
  options.cpu_tech = options.cpu_getup = options.cpu_di = options.cpu_sdi = 0;   // files without the keys: off
  options.cpu_no_taunt = options.cpu_lcancel = options.cpu_no_rapid_jab = options.cpu_no_transform = false;
  host::release_scope::reset_settings();   // a file without the lines: the release's own table
  g_panel.advanced_open[0] = g_panel.advanced_open[1] = false;   // a file without the keys (0.8.1 and older): closed
  // One setting per line: the key, then everything after it on that line.
  std::string key, value;
  std::vector<std::string> gecko_on;   // the user's Gecko codes saved as on
  std::vector<std::string> disabled_texture_sources;
  bool gecko_chosen = false;           // the panel has saved a choice (even "none")
  int saved_lcancel_flash = -1;
  uint64_t saved_color_overlays = 0;
  bool vsync_seen = false, vsync_choice_seen = false;
  bool fallback_backend_seen = false, vulkan_default_seen = false;
  const auto finite_float = [](const std::string& value) {
    const float number = std::stof(value);
    if (!std::isfinite(number)) throw std::out_of_range("non-finite preference");
    return number;
  };
  while (read_setting(file, key, value)) {
    if (key == "replay_folder") {
      set_replay_folder(options, value);
      continue;
    }
    // The Mods categories' release switches, "modsparticles 1" (also "modsparticles=1", a key with no value).
    if (host::release_scope::load_setting(key, value)) continue;
    if (value.empty()) continue;
    // Retired renderer and Lab options remain ignored, including their prefixed keys.
    if (key == "pathtracing" || key == "rayreconstruction" || key.rfind("rtx", 0) == 0 ||
        key == "labview" || key == "labskipscene" || key.rfind("look_lab_", 0) == 0 || key.rfind("lab_colour_", 0) == 0) continue;
    if (load_audio_key(audio, key, value)) continue;
    try {
      bool matched = true;
      if (key == "fps") { double rate = std::stod(value); if (std::isfinite(rate) && (rate == -1 || rate == 0 || rate >= 30)) options.fps_cap = std::min(rate, 2000.0); }
      else if (key == "scale") { int scale = std::stoi(value); if (scale >= 0 && scale <= 8) options.efb_scale = scale; }
      else if (key == "fullscreen") options.fullscreen = value == "1";
      else if (key == "exclusivefullscreen") options.exclusive_fullscreen = value == "1";
      else if (key == "vsync") { options.vsync = value == "1"; vsync_seen = true; }
      else if (key == "vsyncchoice") vsync_choice_seen = value == "1";
      else if (key == "vrrfound") options.vrr_found = value == "1";
      else if (key == "fodreflections") options.fod_reflections = value != "0";
      else if (key == "cssbackgroundfree") options.css_background_free = value == "1";
      else if (key == "truewscustomw") { int n = std::stoi(value); if (n >= 1 && n <= 100) options.custom_aspect_w = n; }
      else if (key == "truewscustomh") { int n = std::stoi(value); if (n >= 1 && n <= 100) options.custom_aspect_h = n; }
      else if (key == "customtextures") options.custom_textures = value == "1";
      else if (key == "prefetchtextures") options.prefetch_textures = value != "0";
      // One line per pack the player switched off; anything not listed is on, so a pack installed
      // later starts enabled rather than silently doing nothing.
      else if (key == "texpackoff") {
        // A pack is a folder, and a folder name can contain spaces ("HD Textures"); the value is the
        // whole rest of the line.
        disabled_texture_sources.push_back(value);
      }
      else if (key == "aspect_ratio") { if (auto aspect = aspect_choice(value)) options.aspect = *aspect; }
      // "window <w>x<h>", or "window follow" for the old behaviour of using whatever size the
      // window has been dragged to.
      else if (key == "window") {
        int w = 0, h = 0;
        if (std::sscanf(value.c_str(), "%dx%d", &w, &h) == 2 && w >= 320 && h >= 240) {
          options.window_w = w; options.window_h = h; options.window_pinned = true;
        } else options.window_pinned = false;
      }
      else if (key == "borderart") options.border_art = value;
      else if (key == "borderedge") options.border_edge = value == "0" ? 0 : 1;
      else if (key == "anisotropy") { int a = std::stoi(value); if (a == 1 || a == 2 || a == 4 || a == 8 || a == 16) options.anisotropy = a; }
      else if (key == "ssaa") { int a = std::stoi(value); if (a >= 1 && a <= 4) options.ssaa = a; }
      else if (key == "msaa") { int a = std::stoi(value); if (a == 1 || a == 2 || a == 4 || a == 8) options.msaa = a; }
      else if (key == "subframe") options.subframe = value == "0" ? SubFrameMode::Off : value == "2" ? SubFrameMode::AuthoredInterpolate : SubFrameMode::Authored;
      else if (key == "onlineframeprotection") {}   // removed setting (online drop to 60): older files still carry it
      else if (key == "musicpacks") audio.external_tracks = value == "1";
      else if (key == "audio_mode") options.audio_mode = std::clamp(std::stoi(value), 0, 3);
      else if (key == "audio_asio_driver") options.audio_asio_driver = value;
      else if (key == "audio_asio_buffer") { const int b = std::stoi(value); options.audio_asio_buffer = b == 0 ? 0 : std::clamp(b, 32, 2048); }
      else if (key == "audio_device") options.audio_device = value;
      else if (key == "audio_buffer_ms") options.audio_buffer_ms = std::clamp(std::stoi(value), 5, 120);
      else if (key == "audio_early_keyon") audio.early_keyon = kShowFasterSoundEffects && value == "1";
      else if (key == "mute_voices") audio.mute_voices = value == "1";
      else if (key == "quickchat") slippi::online::config().chat_settings.set_chat(std::clamp(std::atoi(value.c_str()), 0, 2));
      // "chatmessages" (the D-pad chat bindings of the cut Chat Messages page) is unknown now and
      // skipped like any other unknown key; a save takes its line out (kRetiredKeys).
      else if (key == "directpause" || key == "onlineitems" || key == "onlinesquad" || key == "onlineautolcancel" ||
               key == "rankdisplay" ||
               key == "portcolour1" || key == "portcolour2") {
        if (key == "rankdisplay") {
          if (value.size() == 1 && value[0] >= '0' && value[0] <= '3')
            slippi::online::config().chat_settings.set_rank_display(static_cast<uint8_t>(value[0] - '0'));
        } else
        if (key == "directpause") slippi::online::config().direct_pause = value != "0";
        else if (key == "onlineitems") slippi::online::config().items = value == "1";   // Items in Direct and Teams, off by default
        else if (key == "onlinesquad") slippi::online::config().squad = value == "1";   // Squad Strike in Direct, off by default
        else if (key == "onlineautolcancel") slippi::online::config().auto_lcancel = value == "1";
        else slippi::online::config().port_colour[key.back() - '1'] = std::clamp(std::atoi(value.c_str()), -1, 3);
      }
      else if (key == "blockcode1" || key == "blockcode2" || key == "blockcode3")
        slippi::online::config().blocked_codes[key.back() - '1'] = value.substr(0, 16);
      else if (key == "practicecpu") {
        MuPcConfig pc;
        if (practice_cpu::from_text(value, pc)) practice_cpu::set_config(pc);
      }
      else if (key.size() == 16 && key.rfind("practicecpuslot", 0) == 0 && key[15] >= '1' && key[15] <= '3') {
        MuPcConfig pc;
        if (practice_cpu::from_text(value, pc)) practice_cpu::set_slot(key[15] - '1', pc);
      }
      else if (key == "onlinedelay") {
        if (const int delay = saved_input_delay(value)) input_delay = delay;
      }
      // early_inputs and early_inputs2, older keys (the second saved off for everyone), are not read.
      else if (key == "early_inputs3" || key == "early_inputs2" || key == "early_inputs") { if (key == "early_inputs3") options.early_inputs = value != "0"; }
      else if (key == "performance") options.performance_overlay = value == "1";
      else if (key == "showfps") options.show_fps = value == "1";
      else if (key == "showvram") options.show_vram = value == "1";
      else if (key == "showping" || key == "liveping")
        (key == "showping" ? options.show_ping : options.live_ping) = value == "1";
      else if (key == "netoverlay") net_overlay::set_enabled(value == "1");
      // Diagnostic, off unless someone is hunting a one-frame glitch: see RenderOptions::flicker_scan.
      // Settings-file only rather than a control in the panel, because it costs a readback on every
      // presented frame and nobody should switch it on by browsing.
      else if (key == "flickerscan") options.flicker_scan = value == "1";
      else if (key == "advancedvideo") g_panel.advanced_open[0] = value == "1";
      else if (key == "advancedoverlays") g_panel.advanced_open[1] = value == "1";
      // The in-game overlay and its looks were removed (2026-11-24): autoopenoverlay, settingsreminder,
      // skin_online_notice, legacymenu, legacymenustyle, menusounds, menucustom, menucolor,
      // overlaystyle, settingstransparency and overlaypalette0-6 are unknown now and skipped like any
      // other unknown key, so an older file still loads.
      else if (key == "stockhudscale") options.stock_hud_scale = std::clamp(std::atoi(value.c_str()), 75, 175);
      else if (key == "damagehudscale") options.damage_hud_scale = std::clamp(std::atoi(value.c_str()), 75, 175);
      else if (key == "playernicknames") options.show_player_nicknames = value == "1";
      else if (key == "matchmakinghint") options.matchmaking_hint = value != "0";
      else if (key == "practiceopens") options.practice_opens = std::clamp(std::atoi(value.c_str()), 0, 99);
      else if (key == "practicestyle") { const int n = std::atoi(value.c_str()); if (n >= 0 && n < practice_menu::kStyleCount) options.practice_style = n; }
      else if (key == "playertags") options.player_tags_always = value == "1";
      else if (key == "arcade_look") options.arcade_look = value == "1";
      else if (key == "crt_filter") options.crt_filter = crt_look(value);
      else if (key.size() == 14 && key.compare(0, 13, "shield_colorp") == 0 && key[13] >= '1' && key[13] <= '4')
        options.shield_color[key[13] - '1'] = parse_shield_color(value);
      else if (key == "shield_color_online")
        options.shield_color_online = value == "PORT" ? kShieldPortColor : parse_shield_color(value);
      else if (key == "stadium_frozen") options.stadium_frozen = value == "1";
      else if (key == "inputoverlay") options.input_overlay = value == "1";
      else if (key == "clean_replays") options.clean_replays = value == "1";
      // Settings saved before the overlay could show several ports name a single port number.
      else if (key == "inputoverlayport") { int n = std::atoi(value.c_str()); if (n >= 0 && n < 4) options.input_overlay_ports = 1 << n; }
      else if (key == "inputoverlayports") { int n = std::atoi(value.c_str()); if (n >= 0 && n < 16) options.input_overlay_ports = n; }
      else if (key == "inputoverlayhideborder") options.input_overlay_hide_border = value == "1";
      else if (key == "inputoverlayvalues") options.input_overlay_values = value == "1";
      else matched = false;
      // The chain goes on in a second one: MSVC stops at about 128 nested else-ifs (C1061).
      if (!matched) {
      if (key == "inputoverlaystick") options.input_overlay_stick = std::clamp(std::atoi(value.c_str()), 1, 10);
      else if (key.rfind("inputoverlayrect", 0) == 0 && key.size() == 17 && key[16] >= '0' && key[16] <= '3') {
        // x y width height, then the screen it was placed on (0.9.994); older lines have no screen.
        float r[6] = {};
        const int n = std::sscanf(value.c_str(), "%f %f %f %f %f %f", &r[0], &r[1], &r[2], &r[3], &r[4], &r[5]);
        if (n == 6 && !(r[4] >= 100 && r[5] >= 100 && r[4] <= 10000 && r[5] <= 10000)) r[4] = r[5] = 0;
        if (n >= 4 && r[2] >= 40 && r[3] >= 20 &&
            r[2] <= 4000 && r[3] <= 4000 && std::isfinite(r[0]) && std::isfinite(r[1]))
          std::copy(r, r + 6, options.input_overlay_rect[key[16] - '0']);
      }
      else if (key == "lcancelindicator") lcancel::set_indicator(value == "1");
      else if (key == "lcancel_flash_mode") saved_lcancel_flash = std::clamp(std::stoi(value), 0, 6);
      else if (key == "color_overlays") saved_color_overlays = std::stoull(value);
      else if (key == "autolcancel") lcancel::set_automatic(value == "1");
      else if (key == "palstockicons") gecko::option_pal_stock_icons = value == "1";
      else if (key == "noscreenshake") gecko::option_no_screen_shake = value == "1";
      else if (key == "screenshake") gecko::option_screen_shake_percent = std::clamp(std::stoi(value), 0, 200);
      else if (key == "geckocode") gecko_on.push_back(value);
      else if (key == "geckochosen") gecko_chosen = value == "1";
      else if (key == "swpro_gc_picture") g_panel.swpro_gc_picture = value == "1";
      // rumble2: on only when the file says 1 (off by default from 11-23). The old key "rumble" was
      // saved as 1 for everyone who never touched it, so it cannot tell a choice from the default and
      // is not read: a player who wants rumble turns it on once more (Controls > Rumble).
      else if (key == "rumble2" || key == "rumble") { if (key == "rumble2") host::g_rumble_enabled.store(value == "1", std::memory_order_relaxed); }
      else if (key == "videobackgrounds") options.video_backgrounds = value != "0";
      else if (key == "backgroundinput") host::g_background_input = value != "0";
      else if (key == "gamelanguage") host::g_game_language.store(value == "1" ? 1 : value == "2" ? 2 : 0);
      else if (key == "cpu_20xx") options.cpu_20xx = value == "1";
      else if (key == "cpu_ai") options.cpu_ai = (uint32_t)std::strtoul(value.c_str(), nullptr, 16) & 0xFFFFu;
      else if (key == "freeze_fd") options.freeze_fd = value == "1";
      else if (key == "hide_match_hud") options.hide_match_hud = value == "1";
      else if (key == "show_hitboxes") {
        options.community_codes &= ~MU_DISPLAY_OPTION_HITBOXES;
        if (value == "1") options.community_codes |= MU_DISPLAY_OPTION_HITBOXES;
      }
      else if (key == "hide_ko_explosions") options.hide_ko_explosions = value == "1";
      else if (key == "hide_hud_emblems" || key == "hide_percents")
        (key == "hide_percents" ? options.hide_percents : options.hide_hud_emblems) = value == "1";
      else if (key == "community_codes") {
        // Share the live option word with Show Hitboxes, which has its own settings key.
        options.community_codes = (options.community_codes & MU_DISPLAY_OPTION_HITBOXES) |
            ((uint32_t)std::strtoul(value.c_str(), nullptr, 16) & (MU_DISPLAY_OPTION_CODES_ALL | MU_DISPLAY_OPTION_OFFLINE_CODES));
      }
      else if (key == "unlock_all") options.unlock_all = value != "0";
      else if (key == "zelda_as_sheik") options.zelda_as_sheik = value == "1";
      else if (key == "results_screen") options.results_screen = value != "0";
      else if (key == "training_hud") options.training_hud = value != "0";
      else if (key == "opponentskins") host::skins::set_scope(host::skins::scope_of_setting(value));   // opponents' skins online: 0 off, 1 everywhere, 2 Direct and Teams only
      else if (key == "rotationhosted") slippi::online::config().rotation_hosted = value == "1";
      else if (key == "rotationurl") slippi::online::config().rotation_url = value == "-" ? "" : value;
      else if (key == "rotationport") {
        int port = std::stoi(value);
        slippi::online::config().rotation_port = port > 0 && port <= 65535 ? port : 0;
      }
      else if (key == "doubleslobbies") host::lobby_directory::set_enabled(value != "0");   // Teams lobbies, on by default
      else if (key == "slippi_spectator") options.slippi_spectator = value != "0";
      else if (key == "online_return_training") options.online_return_training = value == "1";
      // Keys of removed features (online_training_after, online_back_to_training, warmup_*, keep_search,
      // search_banner, room_watch, spectate_view: the warm-up room, the kept search, arena rooms) are
      // unknown now and skipped like any other unknown key, so an older file still loads.
      else if (key == "slippi_spectator_port") options.slippi_spectator_port = std::clamp(std::atoi(value.c_str()), 1, 65535);
      else if (key == "cpu_tech") options.cpu_tech = std::clamp(std::atoi(value.c_str()), 0, 5);
      else if (key == "cpu_getup") options.cpu_getup = std::clamp(std::atoi(value.c_str()), 0, 5);
      else if (key == "cpu_di") options.cpu_di = std::clamp(std::atoi(value.c_str()), 0, 3);
      else if (key == "cpu_sdi") options.cpu_sdi = std::clamp(std::atoi(value.c_str()), 0, 6);
      else if (key == "cpu_notaunt") options.cpu_no_taunt = value == "1";
      else if (key == "cpu_lcancel") options.cpu_lcancel = value == "1";
      else if (key == "cpu_nojab") options.cpu_no_rapid_jab = value == "1";
      else if (key == "cpu_notransform") options.cpu_no_transform = value == "1";
      // Older files: the controller last edited and the "Follow player 1 controller" toggle. The
      // Controls page now always opens on player 1's controller, so both are read and left unused.
      else if (key == "editdevice" || key == "editdevice_follow") {}
      // Bindings, port devices, stick options, levels, profiles (settings_controls.cpp). None of the
      // keys read below this line starts like one of these.
      else if ((!window_edit || controls || key == "stick_modifier_percent") && load_controls_key(key, value)) {}
      else if (key == "latencytest") options.latency_test = value == "1";
      else if (key == "lagtestnext") options.lossless_lag_test = value == "1";
      // "discord" kept the old off-by-default choice: everyone starts on with 0.9.210, then their own
      // choice is kept as "discordon".
      else if (key == "discordon") options.discord_presence = value == "1";
      else if (key == "replay_offline") options.replay_offline = value != "0";
      else if (key == "replay_month_folders" && (value == "0" || value == "1")) options.replay_month_folders = value == "1";
      // An older build's own Discord application id (Melee Unlocked's): ignored, never written again
      // (the id is the build's, product_identity.h kDiscordAppId).
      else if (key == "discord_app_id") {}
      else if (key == "backend") {
        options.api = value == "d3d11" ? RenderApi::D3D11 : value == "vulkan" ? RenderApi::Vulkan : RenderApi::D3D12;
        fallback_backend_seen = options.api == RenderApi::D3D12;
      }
      else if (key == "vulkandefault") vulkan_default_seen = value == "1";
      else if (key == "vulkanfound" && (value == "0" || value == "1")) options.vulkan_cached_available = value == "1";
      }
    } catch (...) { /* Ignore a malformed preference, retaining the safe default. */ }
  }
  if (apply_delay) slippi::online::config().delay = input_delay;
  audio.music_muted = audio.music_muted == 1;
  if (!interface_only) {
    if (audio.volume >= 0) g_panel.volume = audio.volume;
    if (audio.music >= 0) slippi::jukebox::set_user_volume(audio.music);
    slippi::jukebox::set_track_overrides_enabled(audio.external_tracks);
    RenderOptions::live_audio_early_keyon() = audio.early_keyon;
    RenderOptions::live_mute_voices() = audio.mute_voices;
    saved_music_muted = audio.music_muted;
    loaded_audio = audio;
  }
  // A controller saved before L and R were split into the click and the travel keeps playing as it
  // did. After the whole file, since a binding and its level can come in either order.
  if (!window_edit) controls_end_load();
  // Every save before this wrote "vsync 1" for players who never touched it, so only "vsync 0" (the
  // default was on) or the new "vsyncchoice 1" is a choice.
  options.vsync_auto = !vsync_choice_seen && (!vsync_seen || options.vsync);
  if (options.vsync_auto) {
    options.vsync = false;
    if (!window_edit) host::log("present: vsync off from the start (automatic)");
  }
  // Every save before Vulkan became the default wrote "backend d3d12" for players who never chose a
  // renderer, so that line alone is no choice: it moves to Vulkan once. A file saved since carries
  // "vulkandefault 1", and its "backend d3d12" is the player's own pick. Direct3D 11 was never a
  // default and is always kept.
  options.backend_migrated = fallback_backend_seen && !vulkan_default_seen;
  if (options.backend_migrated) options.api = RenderApi::Vulkan;
  if (options.exclusive_fullscreen) options.fullscreen = false;
  std::sort(disabled_texture_sources.begin(), disabled_texture_sources.end());
  disabled_texture_sources.erase(std::unique(disabled_texture_sources.begin(), disabled_texture_sources.end()), disabled_texture_sources.end());
  texture_replacements::set_disabled_sources(std::move(disabled_texture_sources));
  if (options.prewarm_only) return;   // no gameplay files or services in a graphics-only run
  // The player's Gecko codes live beside the settings file.
  const auto codes = std::filesystem::path(options.settings_path).parent_path() / "GeckoCodes.ini";
  const bool lag_test = !interface_only && !host::gameplay::vanilla_only() &&
                        (options.lossless_lag_test || std::getenv("MELEE_LAG_TEST"));
  if (!lag_test) {
    host::user_data::require_agent_path(codes, "the Gecko codes file");
    user_gecko::load(codes.string(), gecko_on, gecko_chosen);
  }
  g_panel.gecko_chosen = gecko_chosen;
  g_panel.gecko_saved_on = gecko_on;
  RenderOptions::live_cpu_20xx() = options.cpu_20xx;
  RenderOptions::live_cpu_ai().store(options.cpu_ai);
  RenderOptions::live_clean_replays().store(options.clean_replays, std::memory_order_relaxed);
  RenderOptions::live_crt_filter().store(options.crt_filter, std::memory_order_relaxed);
  RenderOptions::live_stadium_frozen() = options.stadium_frozen;
  RenderOptions::live_freeze_fd() = options.freeze_fd;
  host::g_hide_ko_explosions.store(options.hide_ko_explosions, std::memory_order_relaxed);
  if (options.hide_percents) options.hide_hud_emblems = false;
  host::g_hide_hud_emblems.store(options.hide_hud_emblems, std::memory_order_relaxed);
  RenderOptions::live_hide_match_hud() = options.hide_match_hud;
  gx::set_hide_percents(options.hide_percents);
  host::g_community_codes.store(options.community_codes, std::memory_order_relaxed);
  RenderOptions::live_unlock_all() = options.unlock_all;
  RenderOptions::live_zelda_as_sheik() = options.zelda_as_sheik;
  RenderOptions::live_results_screen() = options.results_screen;
  RenderOptions::live_training_hud() = options.training_hud;
  host::early_input::set_enabled(options.early_inputs);
  RenderOptions::live_slippi_spectator() = options.slippi_spectator;
  RenderOptions::live_slippi_spectator_port() = options.slippi_spectator_port;
  RenderOptions::live_online_return_training() = options.online_return_training;
  RenderOptions::live_cpu_training() = options.cpu_training_word();
  // Explicit native modes take precedence over the retired option word.
  if (saved_lcancel_flash >= 0) lcancel::set_flash_mode(saved_lcancel_flash);
  RenderOptions::live_color_overlays().store(saved_color_overlays & ((1ull << (3 * MU_OVERLAY_COUNT)) - 1));
  apply_practice_tools(options);   // the Practice page's Training tools (lab bits) on top
  if (!interface_only && !window_edit) {
    host::phob_store_load(options.settings_path);
    settings_store::begin_session(options);
  }
}

static std::string serialize_settings(const RenderOptions& options);

void load_pc_settings(RenderOptions& options, int& volume) {
  if (!settings_defaults) {
    host::ds4_bindings_defaults();   // once, as the read below does first: the defaults have them
    settings_defaults = serialize_settings(options);
  }
  std::ifstream input(std::filesystem::u8path(options.settings_path));
  settings_disk_baseline = migrate_settings(read_settings_text(input));
  live_audio_disk_baseline.clear();
  settings_disk_path = options.settings_path;
  input.close();
  std::istringstream file(settings_disk_baseline);
  auto audio = current_audio_settings();
  audio.volume = audio.music = audio.music_muted = -1;
  load_settings(options, audio, file);
  if (audio.volume >= 0) volume = audio.volume;
}

// The settings file. Written by the panel after a change, and at once when the game changes a
// saved value itself.
// A colour as saved: "-" for the look's own, otherwise RRGGBB (first used by the removed Lab view).
static std::string lab_colour_text(uint32_t c) {
  if (!c) return "-";
  if (c == kShieldPortColor) return "PORT";
  char buf[8];
  std::snprintf(buf, sizeof buf, "%06X", (unsigned)(c & 0xFFFFFFu));
  return buf;
}

// Puts a freshly written settings file in place of the old one. Windows Defender, the search indexer or
// a sync client can hold the old file open for a moment after each save, and the swap then failed with
// access denied or a sharing violation: the change was lost and the panel said settings could not be
// saved. A few short retries ride that out; a folder the game cannot write to never gets this far.
static bool replace_settings_file(const std::filesystem::path& temporary, const std::filesystem::path& path,
                                  bool wait) {
  for (int attempt = 0;; ++attempt) {
    if (MoveFileExW(temporary.c_str(), path.c_str(), MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH)) return true;
    const unsigned long code = GetLastError();
    if (!wait || attempt >= 12 ||
        (code != ERROR_ACCESS_DENIED && code != ERROR_SHARING_VIOLATION && code != ERROR_LOCK_VIOLATION)) {
      SetLastError(code);
      return false;
    }
    std::this_thread::sleep_for(std::chrono::milliseconds(5 + attempt * 3));
  }
}

// Compare two serializations of the process's settings, never the process's
// settings against the file. A difference on disk alone belongs to another writer.
static SettingsLines settings_baseline;
static std::string settings_baseline_path;
static std::string serialize_settings(const RenderOptions& options, const AudioSettings* audio);

static std::string serialize_settings(const RenderOptions& options) {
  const auto audio = current_audio_settings();
  return serialize_settings(options, &audio);
}

static std::string settings_key(const std::string& line) {
  std::istringstream entry(line);
  std::string key;
  entry >> key;
  if (key == "mod_enabled") {
    std::string id;
    if (entry >> id) key += " " + id;
  } else if (key == "texpackoff" || key == "geckocode") {
    std::string name;
    std::getline(entry >> std::ws, name);
    const auto end = name.find_last_not_of(" \t\r");
    if (end != std::string::npos) key += " " + name.substr(0, end + 1);
  } else if (const auto equal = key.find('='); equal != std::string::npos) {
    for (const auto& category : host::release_scope::kTable)
      if (category.setting && key.substr(0, equal) == category.setting) return category.setting;
  }
  return key;
}

static SettingsLines settings_lines(const std::string& text, [[maybe_unused]] bool binary = false) {
  std::istringstream input(text);
  SettingsLines lines;
  std::string line;
  while (std::getline(input, line)) {
#ifdef _WIN32
    // The live reader uses ReadFile, so normalize CRLF as the text streams do.
    if (binary && !input.eof() && !line.empty() && line.back() == '\r') line.pop_back();
#endif
    lines[settings_key(line)].push_back(line);
  }
  return lines;
}

static SettingsLines settings_values(const RenderOptions& options) {
  return settings_lines(serialize_settings(options));
}

enum class LiveSettingsRead { Skipped, Ready, TooLarge };

static LiveSettingsRead read_live_settings(const std::filesystem::path& path, std::string& text) {
  // The game and the Nucleus bar use this lock for writes. Writers without it are outside
  // the contract. Release it as soon as the file is closed, before any parsing or logging.
  const SettingsWriteLock lock(path, false);
  if (!lock) return LiveSettingsRead::Skipped;
  constexpr size_t max_size = 1024 * 1024;
  std::error_code ec;
  const auto size = std::filesystem::file_size(path, ec);
  if (ec) return LiveSettingsRead::Skipped;
  if (size > max_size) return LiveSettingsRead::TooLarge;

  // Bound the read even if the file grows after the size check.
  text.resize(static_cast<size_t>(size) + 1);
#ifdef _WIN32
  const HANDLE file = CreateFileW(path.c_str(), GENERIC_READ,
      FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr, OPEN_EXISTING,
      FILE_ATTRIBUTE_NORMAL, nullptr);
  if (file == INVALID_HANDLE_VALUE) return LiveSettingsRead::Skipped;
  DWORD count = 0;
  const BOOL ok = ReadFile(file, text.data(), static_cast<DWORD>(text.size()), &count, nullptr);
  CloseHandle(file);
  if (!ok) return LiveSettingsRead::Skipped;
#else
  std::ifstream file(path, std::ios::binary);
  if (!file) return LiveSettingsRead::Skipped;
  file.read(text.data(), static_cast<std::streamsize>(text.size()));
  if (file.bad()) return LiveSettingsRead::Skipped;
  const auto count = static_cast<size_t>(file.gcount());
#endif
  if (count > max_size) return LiveSettingsRead::TooLarge;
  if (count != size) return LiveSettingsRead::Skipped;
  text.resize(count);
  return LiveSettingsRead::Ready;
}

static bool poll_live_audio(const std::filesystem::path& settings_path, AudioSettings& last,
                           bool& logged_oversize) {
  std::error_code ec;
  const auto path = std::filesystem::weakly_canonical(settings_path, ec);
  if (ec) return false;
  std::string text;
  const auto result = read_live_settings(path, text);
  if (result == LiveSettingsRead::TooLarge && !logged_oversize) {
    host::log("settings: live audio skipped because the settings file exceeds 1 MiB");
    logged_oversize = true;
  }
  if (result != LiveSettingsRead::Ready) return false;

  AudioSettings next;
  std::istringstream file(text);
  std::string key, value;
  while (read_setting(file, key, value)) {
    if (value.empty()) continue;
    // Shown at once. The game never edits this key, so its saves keep the line on disk.
    if (key == "crt_filter") RenderOptions::live_crt_filter().store(crt_look(value), std::memory_order_relaxed);
    else load_audio_key(next, key, value, true);
  }

  // Apply file edits and advance their save baselines together.
  const std::unique_lock<std::mutex> save_lock(settings_save_mutex, std::try_to_lock);
  if (!save_lock) return false;
  bool changed = false;
  for (const auto& setting : audio_keys) {
    int& number = next.*setting.value;
    if (number == last.*setting.value) number = -1;
    if (number >= 0) changed = true;
  }
  if (!changed) return false;

  auto disk = settings_lines(text, true);
  for (const auto& setting : audio_keys) {
    const int number = next.*setting.value;
    if (number < 0) continue;
    settings_baseline[setting.name] = {std::string(setting.name) + ' ' + std::to_string(number)};
    live_audio_disk_baseline[setting.name] = std::move(disk.at(setting.name));
    last.*setting.value = number;
  }
  if (next.volume >= 0) {
    // Direct panel access is in the standalone settings window, which never starts the watcher.
    g_panel.volume = next.volume;
    host::audio_set_volume(next.volume);
  }
  if (next.music >= 0) slippi::jukebox::set_user_volume(next.music);
  if (next.music_muted >= 0) {
    saved_music_muted = next.music_muted;
    host::audio_set_music_volume_override(next.music_muted ? 0 : -1);
  }
  return true;
}

static bool atomic_write_settings(const std::filesystem::path& path, const std::string& contents,
                                  bool wait) {
  auto temporary = path;
  temporary += ".tmp";
  std::ofstream file(temporary);
  if (!file) return false;
  file << contents;
  file.close();
  return file.good() && replace_settings_file(temporary, path, wait);
}

static uint32_t settings_word(const std::vector<std::string>& lines) {
  if (lines.empty()) return 0;
  std::istringstream entry(lines.back());
  uint32_t word = 0;
  std::string key;
  entry >> key >> std::hex >> word;
  return word;
}

static std::string automatic_merge_base(const std::string& disk, const std::string& snapshot) {
  auto loaded = settings_lines(settings_disk_baseline);
  for (const auto& [key, lines] : live_audio_disk_baseline) loaded[key] = lines;
  const auto latest = settings_lines(disk);
  const auto changed_on_disk = [&](const std::string& line) {
    const auto key = settings_key(line);
    const auto old = loaded.find(key);
    const auto now = latest.find(key);
    if (old == loaded.end()) return now != latest.end();
    return now == latest.end() || old->second != now->second;
  };

  // Use the same defaults and migrations as a full rewrite for untouched keys. Keep edits
  // and removals made by another writer since load, in the order that writer saved them.
  std::ostringstream merged;
  std::istringstream normalized(snapshot);
  std::string line;
  while (std::getline(normalized, line))
    if (!changed_on_disk(line)) merged << line << '\n';
  std::istringstream disk_text(disk);
  while (std::getline(disk_text, line))
    if (changed_on_disk(line)) merged << line << '\n';
  return merged.str();
}

static bool read_disk_settings(const std::filesystem::path& path, std::string& disk) {
  std::error_code ec;
  std::ifstream file(path);
  if (!file && (std::filesystem::exists(path, ec) || ec)) {
    SetLastError(ERROR_ACCESS_DENIED);
    return false;
  }
  disk = migrate_settings(read_settings_text(file));
  if (file.bad()) { SetLastError(ERROR_ACCESS_DENIED); return false; }
  return true;
}

static std::string merge_settings_lines(const std::string& base, SettingsLines changes,
                                        const SettingsLines& before = {}, const SettingsLines& after = {}) {
  if (changes.empty()) return base;
  std::istringstream input(base);
  std::vector<std::string> retained;
  SettingsLines replaced;
  std::string line;
  while (std::getline(input, line)) {
    const auto key = settings_key(line);
    if (changes.count(key)) replaced[key].push_back(line);
    else retained.push_back(line);
  }

  // These keys pack unrelated switches (or four separate CPU choices) into
  // one word. Merge only the bits this process changed.
  for (const char* key : {"community_codes", "cpu_ai"}) {
    const auto change = changes.find(key);
    if (change == changes.end() || before.empty()) continue;
    const auto word = [&](const SettingsLines& values) {
      const auto entry = values.find(key);
      return entry == values.end() ? 0u : settings_word(entry->second);
    };
    const uint32_t desired = word(after);
    uint32_t mask = word(before) ^ desired;
    if (change->first == "cpu_ai") {
      for (unsigned shift = 0; shift < 16; shift += 4)
        if (mask & (0xFu << shift)) mask |= 0xFu << shift;
    }
    std::ostringstream merged;
    merged << key << ' ' << std::hex << ((word(replaced) & ~mask) | (desired & mask));
    change->second = {merged.str()};
  }
  std::ostringstream output;
  for (const auto& kept : retained) output << kept << '\n';
  for (const auto& [key, lines] : changes)
    for (const auto& updated : lines) output << updated << '\n';
  return output.str();
}

static std::string migrate_settings(std::string contents) {
  contents = migrate_aspect(std::move(contents));
  std::istringstream file(contents);
  std::string key, value;
  SettingsLines changes;
  bool auto_delay = false;
  int delay = slippi::online::kDefaultInputDelay;
  while (read_setting(file, key, value)) {
    if (key == "onlinedelay") {
      if (const int frames = saved_input_delay(value)) delay = frames;
    } else if (key == "onlinedelayauto" || key == "offline_delay" || key == "offline_delay_frames") {
      changes.try_emplace(key);
      if (key == "onlinedelayauto" && !value.empty()) auto_delay = value == "1";
    }
  }
  // Normalize before edits are staged so an old Auto choice can't override a new manual edit.
  if (changes.empty()) return contents;
  if (auto_delay) delay = slippi::online::kDefaultInputDelay;
  changes["onlinedelay"] = {"onlinedelay " + std::to_string(delay)};
  return merge_settings_lines(contents, std::move(changes));
}

// A write strips these keys from the file, after applying settings migrations.
static constexpr const char* kRetiredKeys[] = {
  "crt_curve", "shaderpreset",
  "sharpness", "ssao", "brightness", "contrast", "vibrance",
  "dumptextures",
  "arcade_hitboxes", "arcade_projectile_hitboxes", "arcade_hitboxes_behind", "arcade_camera_2d",
  "arcade_combo_counter", "arcade_backdrop", "arcade_background_rgb", "arcade_grid_rgb",
  "chatmessages", "truewsfit", "widescreen", "truewidescreen", "truewsaspect", "aspect",
  "framegen", "fgmax", "fgdynamic", "dlss", "lowspec_prev_dlss",
  "hdroutput", "hdrpaperwhite", "hdrpeak",
  "reflex", "reflexstats", "reflexflash",
  "custompreset", "effects", "lightweight", "lowpoly",
  "lowspec", "lowspec_look", "lowspec_prev_backend", "lowspec_prev_fps",
  "lowspec_prev_scale", "lowspec_prev_ssaa", "lowspec_prev_anisotropy",
  "lowspec_prev_effects", "lowspec_prev_subframe",
  "retro", "look_fighter", "look_stage", "look_menus", "look_unfiltered",
  "look_full_models", "look_cap_lifted", "look_saved_fps", "look_saved_subframe",
  "look_colours", "look_background", "look_background_rgb",
  "onlinedelayauto", "offline_delay", "offline_delay_frames",
};

static bool merge_settings_file(const std::string& path_text, SettingsLines changes, bool wait,
                                const SettingsLines& before = {}, const SettingsLines& after = {},
                                const std::string* full_snapshot = nullptr) {
  if (changes.empty() && !full_snapshot) return true;
  for (const char* key : kRetiredKeys) changes.try_emplace(key);
  std::error_code ec;
  const auto path = std::filesystem::weakly_canonical(std::filesystem::u8path(path_text), ec);
  if (ec) { SetLastError(static_cast<DWORD>(ec.value())); return false; }
  const SettingsWriteLock lock(path, wait);
  if (!lock) return false;
  std::string disk;
  if (!read_disk_settings(path, disk)) return false;

  const bool tracked_path = settings_disk_path == path_text;
  const bool disk_unchanged = tracked_path && disk == settings_disk_baseline;
  std::string startup_baseline;
  if (tracked_path && !disk_unchanged && !full_snapshot && before.empty()) {
    // The one-key startup writes own their new line. Keep any unrelated edits pending.
    startup_baseline = merge_settings_lines(settings_disk_baseline, changes);
  }
  std::string contents;
  if (full_snapshot && disk_unchanged) {
    contents = live_audio_disk_baseline.empty() ? *full_snapshot : automatic_merge_base(disk, *full_snapshot);
  } else {
    const std::string base = full_snapshot ? automatic_merge_base(disk, *full_snapshot) : disk;
    contents = merge_settings_lines(base, std::move(changes), before, after);
  }
  if (!atomic_write_settings(path, contents, wait)) return false;
  if (disk_unchanged) settings_disk_baseline = std::move(contents);
  else if (!startup_baseline.empty()) settings_disk_baseline = std::move(startup_baseline);
  return true;
}

static bool write_settings_file_impl(const RenderOptions& options, bool automatic,
                                     const std::function<void()>& serialized) {
  if (settings_baseline_path != options.settings_path) {
    SetLastError(static_cast<DWORD>(std::errc::invalid_argument));
    return false;
  }
  const std::string snapshot = serialize_settings(options);
  if (serialized) serialized();
  SettingsLines current = settings_lines(snapshot);
  SettingsLines changes;
  for (const auto& [key, lines] : current) {
    const auto old = settings_baseline.find(key);
    if (old == settings_baseline.end() || old->second != lines) changes.emplace(key, lines);
  }
  for (const auto& [key, lines] : settings_baseline)
    if (!current.count(key)) changes.try_emplace(key);
  if (!merge_settings_file(options.settings_path, std::move(changes), false, settings_baseline, current,
                           automatic ? &snapshot : nullptr)) return false;
  settings_baseline = std::move(current);
  return true;
}
static bool write_settings_file(const RenderOptions& options, bool automatic,
                                const std::function<void()>& serialized) {
  if (write_settings_file_impl(options, automatic, serialized)) { g_settings_save_error.clear(); return true; }
  const unsigned long code = GetLastError();
  const std::string reason = code == ERROR_SHARING_VIOLATION || code == ERROR_LOCK_VIOLATION
      ? "another process is using the file"
      : code == ERROR_ACCESS_DENIED ? "write access denied" : "error " + std::to_string(code);
  if (g_settings_save_error.empty())
    host::log("settings: could not save %s (%s)", options.settings_path.c_str(), reason.c_str());
  g_settings_save_error = "Settings changes are unsaved (" + reason + "). Retrying...";
  return false;
}
static std::string serialize_settings(const RenderOptions& options, const AudioSettings* audio) {
  // One copy under the lock: the game thread may change these while the renderer saves.
  const auto chat = slippi::online::config().chat_settings.snapshot();
  const int delay = slippi::online::config().delay;
  std::ostringstream file;
  file << "fps " << options.fps_cap << "\nscale " << options.efb_scale << "\nfullscreen " << options.fullscreen
       << "\nexclusivefullscreen " << options.exclusive_fullscreen
       << "\nvsync " << (options.vsync || options.vsync_auto)
       << (options.vsync_auto ? "" : "\nvsyncchoice 1")
       << (options.vrr_found ? "\nvrrfound 1" : "")
       << "\nfodreflections " << options.fod_reflections << "\ncssbackgroundfree " << options.css_background_free
       << "\naspect_ratio " << (int)options.aspect
       << "\ntruewscustomw " << options.custom_aspect_w << "\ntruewscustomh " << options.custom_aspect_h
       << "\nwindow " << (options.window_pinned ? std::to_string(options.window_w) + "x" + std::to_string(options.window_h) : std::string("follow"))
       << "\nperformance " << options.performance_overlay;
  if (audio) {
    for (const auto& setting : audio_keys)
      file << '\n' << setting.name << ' ' << audio->*setting.value;
    file << "\naudio_early_keyon " << audio->early_keyon
         << "\nmute_voices " << audio->mute_voices << "\nmusicpacks " << audio->external_tracks;
  }
  file << "\naudio_mode " << options.audio_mode << "\naudio_buffer_ms " << options.audio_buffer_ms << "\naudio_device " << options.audio_device
       << "\naudio_asio_driver " << options.audio_asio_driver << "\naudio_asio_buffer " << options.audio_asio_buffer
       << "\nshowfps " << options.show_fps
       << "\nshowvram " << (options.show_vram ? 1 : 0) << "\nshowping " << options.show_ping
       << "\nliveping " << (options.live_ping ? 1 : 0)
       << "\nnetoverlay " << (net_overlay::enabled() ? 1 : 0)
       << "\nlatencytest " << (options.latency_test ? 1 : 0)
       << "\nlagtestnext " << (options.lossless_lag_test ? 1 : 0)
       << "\nbackend " << (options.api == RenderApi::D3D11 ? "d3d11" : options.api == RenderApi::Vulkan ? "vulkan" : "d3d12")
       << "\nvulkandefault 1"
       << "\nvideobackgrounds " << options.video_backgrounds
       << "\nborderart " << options.border_art << "\nborderedge " << options.border_edge
       << "\nanisotropy " << options.anisotropy << "\nssaa " << options.ssaa << "\nmsaa " << options.msaa
       << "\nsubframe " << (options.subframe == SubFrameMode::Off ? 0 : options.subframe == SubFrameMode::AuthoredInterpolate ? 2 : 1)
       << "\nonlinedelay " << (delay > 0 ? delay : slippi::online::kDefaultInputDelay)
       << "\nearly_inputs3 " << (options.early_inputs ? 1 : 0)
       << "\nquickchat " << chat.chat
       << "\nrankdisplay " << static_cast<int>(chat.rank_display)
       << "\ndirectpause " << (slippi::online::config().direct_pause ? 1 : 0)
       << "\nonlineitems " << (slippi::online::config().items ? 1 : 0)
       << "\nonlinesquad " << (slippi::online::config().squad ? 1 : 0)
       << "\nonlineautolcancel " << (slippi::online::config().auto_lcancel ? 1 : 0)
       << "\nportcolour1 " << slippi::online::config().port_colour[0]
       << "\nportcolour2 " << slippi::online::config().port_colour[1]
       << "\nblockcode1 " << slippi::online::config().blocked_codes[0]
       << "\nblockcode2 " << slippi::online::config().blocked_codes[1]
       << "\nblockcode3 " << slippi::online::config().blocked_codes[2]
       << "\nopponentskins " << (int)host::skins::scope()
       << "\nrotationhosted " << slippi::online::config().rotation_hosted
       << "\nrotationurl " << (slippi::online::config().rotation_url.empty() ? "-" : slippi::online::config().rotation_url)
       << "\nrotationport " << slippi::online::config().rotation_port.load()
       << "\ndoubleslobbies " << (host::lobby_directory::enabled() ? 1 : 0)
       << host::release_scope::settings_lines()   // only overrides of the release defaults
       << "\npracticecpu " << practice_cpu::to_text(practice_cpu::config());
  if (options.vulkan_cached_available.has_value())
    file << "\nvulkanfound " << *options.vulkan_cached_available;
  for (int i = 0; i < practice_cpu::kSlots; ++i) {
    MuPcConfig saved;
    if (practice_cpu::slot(i, saved)) file << "\npracticecpuslot" << (i + 1) << " " << practice_cpu::to_text(saved);
  }
  file
       << "\nadvancedvideo " << (g_panel.advanced_open[0] ? 1 : 0)
       << "\nadvancedoverlays " << (g_panel.advanced_open[1] ? 1 : 0)
       << "\nstockhudscale " << options.stock_hud_scale
       << "\ndamagehudscale " << options.damage_hud_scale
       << "\nplayernicknames " << (options.show_player_nicknames ? 1 : 0)
       << "\nmatchmakinghint " << (options.matchmaking_hint ? 1 : 0) << "\npracticestyle " << options.practice_style << "\npracticeopens " << options.practice_opens
       << "\ninputoverlay " << options.input_overlay << "\ninputoverlayports " << options.input_overlay_ports
       << "\nclean_replays " << (options.clean_replays ? 1 : 0)
       << "\ninputoverlayhideborder " << options.input_overlay_hide_border
       << "\ninputoverlayvalues " << options.input_overlay_values
       << "\ninputoverlaystick " << options.input_overlay_stick;
  for (int i = 0; i < 4; ++i)
    if (options.input_overlay_rect[i][2] > 0.0f)
      file << "\ninputoverlayrect" << i << " " << options.input_overlay_rect[i][0] << " " << options.input_overlay_rect[i][1]
           << " " << options.input_overlay_rect[i][2] << " " << options.input_overlay_rect[i][3]
           << " " << options.input_overlay_rect[i][4] << " " << options.input_overlay_rect[i][5];
  file << "\nstadium_frozen " << (options.stadium_frozen ? 1 : 0)
       << "\nplayertags " << options.player_tags_always
       << "\narcade_look " << (options.arcade_look ? 1 : 0)
       << "\ncrt_filter " << options.crt_filter
       << "\nshield_colorp1 " << lab_colour_text(options.shield_color[0]) << "\nshield_colorp2 " << lab_colour_text(options.shield_color[1])
       << "\nshield_colorp3 " << lab_colour_text(options.shield_color[2]) << "\nshield_colorp4 " << lab_colour_text(options.shield_color[3])
       << "\nshield_color_online " << lab_colour_text(options.shield_color_online)
       << "\nlcancel_flash_mode " << lcancel::flash_mode()
       << "\ncolor_overlays " << RenderOptions::live_color_overlays().load()
       << "\nlcancelindicator " << (lcancel::indicator_enabled() ? 1 : 0)
       << "\nautolcancel " << (lcancel::automatic_enabled() ? 1 : 0)
       << "\npalstockicons " << (gecko::option_pal_stock_icons ? 1 : 0)
       << "\nnoscreenshake " << (gecko::option_no_screen_shake ? 1 : 0)
       << "\nscreenshake " << gecko::option_screen_shake_percent
       << "\nswpro_gc_picture " << (g_panel.swpro_gc_picture ? 1 : 0)
       << family_options_text()
       << "\nrumble2 " << (host::g_rumble_enabled.load(std::memory_order_relaxed) ? 1 : 0)
       << "\nbackgroundinput " << (host::g_background_input ? 1 : 0)
       << "\ngamelanguage " << host::g_game_language.load()
       << "\ncpu_20xx " << (options.cpu_20xx ? 1 : 0)
       << "\ncpu_ai " << std::hex << options.cpu_ai << std::dec
       << "\nfreeze_fd " << (options.freeze_fd ? 1 : 0)
       << "\nhide_ko_explosions " << (options.hide_ko_explosions ? 1 : 0)
       << "\nhide_hud_emblems " << (options.hide_hud_emblems ? 1 : 0)
       << (options.hide_match_hud ? "\nhide_match_hud 1" : "")
       << (options.community_codes & MU_DISPLAY_OPTION_HITBOXES ? "\nshow_hitboxes 1" : "")
       << "\nhide_percents " << (options.hide_percents ? 1 : 0)
       << "\ncommunity_codes " << std::hex << (options.community_codes & ~MU_DISPLAY_OPTION_HITBOXES) << std::dec
       << "\nunlock_all " << (options.unlock_all ? 1 : 0)
       << "\nzelda_as_sheik " << (options.zelda_as_sheik ? 1 : 0)
       << "\nresults_screen " << (options.results_screen ? 1 : 0)
       << "\ntraining_hud " << (options.training_hud ? 1 : 0)
       << "\nslippi_spectator " << (options.slippi_spectator ? 1 : 0)
       << "\nslippi_spectator_port " << options.slippi_spectator_port
       << "\nonline_return_training " << (options.online_return_training ? 1 : 0)
       << "\ncpu_tech " << options.cpu_tech
       << "\ncpu_getup " << options.cpu_getup
       << "\ncpu_di " << options.cpu_di
       << "\ncpu_sdi " << options.cpu_sdi
       << "\ncpu_notaunt " << (options.cpu_no_taunt ? 1 : 0)
       << "\ncpu_lcancel " << (options.cpu_lcancel ? 1 : 0)
       << "\ncpu_nojab " << (options.cpu_no_rapid_jab ? 1 : 0)
       << "\ncpu_notransform " << (options.cpu_no_transform ? 1 : 0)
       << "\ndiscordon " << (options.discord_presence ? 1 : 0);   // the key the load reads ("discord" was never read back)
  // Only when set: "key value" parsing would swallow the next line on an empty value.
  if (!options.replay_folder.empty() && !check_replay_folder(options.replay_folder).error)
    file << "\nreplay_folder " << options.replay_folder;
  file << "\nreplay_offline " << options.replay_offline;
  if (options.replay_month_folders.has_value()) file << "\nreplay_month_folders " << *options.replay_month_folders;
  // One line per pack that is switched off. Without this the loader parsed "texpackoff" but
  // nothing ever wrote it, so switching a pack off lasted only until the next launch. The
  // loader reads the name to end of line, so a name with spaces in it round-trips.
  // The texture settings themselves. The loader has always parsed these two, but nothing ever
  // wrote them, so "Use texture packs" came back unchecked at every launch and a player who had
  // set it up correctly was told their packs were off. Same omission that hid texpackoff.
  file << "\ncustomtextures " << (options.custom_textures ? 1 : 0)
       << "\nprefetchtextures " << (options.prefetch_textures ? 1 : 0);
  file << disabled_source_lines();
  // The player's Gecko codes switched on, by name (names can hold spaces; read to end of line).
  if (g_panel.gecko_chosen) {
    file << "\ngeckochosen 1";
    if (std::getenv("MELEE_LAG_TEST")) {   // the lag test's codes are not the player's: keep theirs
      for (const std::string& name : g_panel.gecko_saved_on) file << "\ngeckocode " << name;
    } else {
      // Preserve the saved switches of unsupported codes in a shared Gecko file.
      for (const user_gecko::Code& c : user_gecko::codes())
        if (c.enabled || (!c.supported && c.wanted)) file << "\ngeckocode " << c.name;
    }
  }
  write_controls_lines(file);   // bindings, devices, levels, profiles (settings_controls.cpp)
  file << '\n';
  return file.str();
}

// Explicit snapshot export used by settings round-trip tests.
bool save_pc_settings(const RenderOptions& options, int volume) {
  const std::lock_guard<std::mutex> save_lock(settings_save_mutex);
  g_panel.volume = volume;
  const auto path = std::filesystem::u8path(options.settings_path);
  const SettingsWriteLock lock(path, true);
  return lock && atomic_write_settings(path, serialize_settings(options), true);
}

bool consume_lag_test_launch(const std::string& settings_path) {
  const std::lock_guard<std::mutex> save_lock(settings_save_mutex);
  return merge_settings_file(settings_path, {{"lagtestnext", {"lagtestnext 0"}}}, true);
}

namespace settings_store {

Lines lines_by_key(const std::string& contents) {
  return settings_lines(contents);
}

bool read_file(const std::string& path, std::string& contents) {
  return read_disk_settings(std::filesystem::u8path(path), contents);
}

std::string replace_lines(const std::string& contents, const Lines& changes) {
  return merge_settings_lines(contents, changes);
}

bool edit_file(const std::string& path_text, const std::function<bool(const std::string&, Lines&)>& edit) {
  std::error_code ec;
  const auto path = std::filesystem::weakly_canonical(std::filesystem::u8path(path_text), ec);
  if (ec) { SetLastError(static_cast<DWORD>(ec.value())); return false; }
  const SettingsWriteLock lock(path, true);
  if (!lock) return false;
  std::string disk;
  Lines changes;
  if (!read_disk_settings(path, disk) || !edit(disk, changes)) return false;
  if (changes.empty()) return true;
  for (const char* key : kRetiredKeys) changes.try_emplace(key);
  return atomic_write_settings(path, merge_settings_lines(disk, std::move(changes)), true);
}

std::string decode_for_interface(RenderOptions& options, const std::string& contents) {
  // The command can parse several candidate files in one process. Restore the ordinary settings
  // whose defaults live outside RenderOptions before parsing each candidate.
  static const auto defaults = [] {
    const auto& online = slippi::online::config();
    struct Defaults {
      AudioSettings audio;
      int chat, port1, port2, language, shake;
      bool direct_pause, background, pal, automatic, net;
    };
    return Defaults{current_audio_settings(), online.chat_settings.snapshot().chat, online.port_colour[0],
                    online.port_colour[1], host::g_game_language.load(), gecko::option_screen_shake_percent,
                    online.direct_pause, host::g_background_input,
                    gecko::option_pal_stock_icons, lcancel::automatic_enabled(), net_overlay::enabled()};
  }();
  auto& online = slippi::online::config();
  online.chat_settings.set_chat(defaults.chat);
  online.direct_pause = defaults.direct_pause;
  online.port_colour[0] = defaults.port1;
  online.port_colour[1] = defaults.port2;
  for (auto& code : online.blocked_codes) code.clear();
  g_panel = {};
  host::g_stick_modifier_percent = 50;
  host::g_background_input = defaults.background;
  host::g_game_language.store(defaults.language);
  gecko::option_pal_stock_icons = defaults.pal;
  gecko::option_screen_shake_percent = defaults.shake;
  lcancel::set_automatic(defaults.automatic);
  net_overlay::set_enabled(defaults.net);
  auto audio = defaults.audio;
  std::istringstream file(migrate_settings(contents));
  load_settings(options, audio, file, true);
  return serialize_settings(options, &audio);
}

std::string snapshot_for_interface(const RenderOptions& options) {
  // Presets change RenderOptions. The candidate file's audio values stay in its decoded snapshot.
  return serialize_settings(options, nullptr);
}

std::string snapshot_for_window(const RenderOptions& options) {
  return serialize_settings(options);
}

static void load_settings_defaults(RenderOptions& options, bool controls, bool apply_delay) {
  if (!settings_defaults) return;
  auto audio = current_audio_settings();
  std::istringstream file(*settings_defaults);
  load_settings(options, audio, file, false, true, controls, apply_delay);
}

void load_defaults(RenderOptions& options) { load_settings_defaults(options, true, true); }

void load_window_edit(RenderOptions& options, const std::string& contents, bool controls) {
  // From the defaults, as a newly opened window reads the file: a key this snapshot lacks or leaves
  // empty (another writer removed or cleared it) shows its default, not the value from before.
  // Publish the delay only after parsing the edited snapshot, so the input queue doesn't reset
  // during the intermediate load of the defaults.
  load_settings_defaults(options, controls, false);
  auto audio = current_audio_settings();
  // Empty entries in this complete snapshot are intentional clears. The startup
  // loader ignores empty lines because new options already start empty.
  options.border_art.clear();
  options.audio_device.clear();
  options.audio_asio_driver.clear();
  for (auto& code : slippi::online::config().blocked_codes) code.clear();
  std::istringstream file(migrate_settings(contents));
  load_settings(options, audio, file, false, true, controls);
}

size_t reload_window(RenderOptions& options, const std::set<std::string>& keep) {
  if (settings_disk_path != options.settings_path || settings_baseline_path != options.settings_path) return 0;
  const std::unique_lock<std::mutex> save_lock(settings_save_mutex, std::try_to_lock);
  if (!save_lock) return 0;
  std::error_code ec;
  const auto path = std::filesystem::weakly_canonical(std::filesystem::u8path(options.settings_path), ec);
  if (ec) return 0;
  std::string disk;
  {
    // A writer holding the lock is mid-save: look again on the next poll.
    const SettingsWriteLock lock(path, false);
    if (!lock || !read_disk_settings(path, disk)) return 0;
  }
  if (disk == settings_disk_baseline) return 0;

  // What changed on disk since this window last read or wrote the file, per key: a line changed,
  // added, or removed (no lines: the key's line is gone, as another writer's reset leaves it).
  const auto loaded = settings_lines(settings_disk_baseline);
  const auto latest = settings_lines(disk);
  const auto before = settings_values(options);
  SettingsLines take, deferred;
  const auto look = [&](const std::string& key, const std::vector<std::string>& lines) {
    const auto old = loaded.find(key);
    if (old != loaded.end() && old->second == lines) return;
    const auto mine = before.find(key);
    const auto saved = settings_baseline.find(key);
    const bool unsaved = (mine == before.end()) != (saved == settings_baseline.end()) ||
        (mine != before.end() && mine->second != saved->second);
    if (keep.count(key) || unsaved) deferred[key] = old == loaded.end() ? std::vector<std::string>{} : old->second;
    else take[key] = lines;
  };
  for (const auto& [key, lines] : latest) look(key, lines);
  for (const auto& [key, lines] : loaded)
    if (!latest.count(key)) look(key, {});
  if (!take.empty()) {
    // As an edit in the window does it: the window's complete snapshot with those keys replaced.
    load_window_edit(options, merge_settings_lines(serialize_settings(options), take), true);
    // What was taken is saved already: a later save from this window must not write it back, and a
    // value the window shows that is not saved must be. So the baseline becomes the window's values
    // for every key taken and every key the reload changed, a key that now writes no line included
    // (a folder another writer cleared: picking that folder again is then a change, and is saved).
    const auto after = settings_values(options);
    const auto settle = [&](const std::string& key) {
      if (deferred.count(key)) return;
      const auto now = after.find(key);
      if (now != after.end()) settings_baseline[key] = now->second;
      else settings_baseline.erase(key);
    };
    for (const auto& [key, lines] : take) settle(key);
    for (const auto& [key, lines] : after) {
      const auto was = before.find(key);
      if (was == before.end() || was->second != lines) settle(key);
    }
    for (const auto& [key, lines] : before)
      if (!after.count(key)) settle(key);
  }
  // The file as it is now, except the keys left alone, which still count as changed next time.
  settings_disk_baseline = deferred.empty() ? disk : merge_settings_lines(disk, deferred);
  return take.size();
}

void begin_session(const RenderOptions& options) {
  if (settings_disk_path != options.settings_path) {
    settings_disk_path = options.settings_path;
    settings_disk_baseline.clear();
    live_audio_disk_baseline.clear();
  }
  settings_baseline = settings_values(options);
  settings_baseline_path = options.settings_path;
  // The file still holds the old default line: the first save of anything writes the move to Vulkan.
  if (options.backend_migrated) {
    settings_baseline["backend"] = {"backend d3d12"};
    settings_baseline.erase("vulkandefault");
  }
}

bool write(const RenderOptions& options, bool automatic, const std::function<void()>& serialized) {
  const std::unique_lock<std::mutex> lock(settings_save_mutex, std::try_to_lock);
  return lock && write_settings_file(options, automatic, serialized);
}

std::function<void()> live_audio_poll(const std::string& path) {
  host::audio_set_music_volume_override(saved_music_muted ? 0 : -1);
  // Use the values read by the loader, before any launch options changed playback.
  return [path = std::filesystem::u8path(path), last = loaded_audio, logged_oversize = false]() mutable {
    if (poll_live_audio(path, last, logged_oversize)) {
      const int music = slippi::jukebox::user_volume();
      host::log("settings: live audio applied volume=%d music=%d music_muted=%d (music output=%d)%s",
                host::audio_volume(), music, saved_music_muted, host::audio_music_volume(music),
                host::startup_mark().c_str());
    }
  };
}

void start_live_audio(const std::string& path) {
  auto poll = live_audio_poll(path);
  live_audio_stopping = false;
  live_audio_thread = std::thread([poll = std::move(poll)] {
    for (;;) {
      {
        std::unique_lock<std::mutex> lock(live_audio_mutex);
        if (live_audio_wake.wait_for(lock, std::chrono::milliseconds(500), [] { return live_audio_stopping; })) return;
      }
      poll();
    }
  });
}

void stop_live_audio() {
  if (!live_audio_thread.joinable()) return;
  {
    std::lock_guard<std::mutex> lock(live_audio_mutex);
    live_audio_stopping = true;
  }
  live_audio_wake.notify_one();
  live_audio_thread.join();
}

bool record_backend_migration(RenderOptions& options) {
  const std::lock_guard<std::mutex> save_lock(settings_save_mutex);
  if (!options.backend_migrated) return true;
  SettingsLines lines{{"backend", {"backend vulkan"}}, {"vulkandefault", {"vulkandefault 1"}}};
  if (!merge_settings_file(options.settings_path, lines, true)) return false;
  options.backend_migrated = false;
  for (auto& [key, value] : lines) settings_baseline[key] = std::move(value);
  return true;
}

bool record_vulkan_probe(RenderOptions& options, bool available) {
  const std::lock_guard<std::mutex> save_lock(settings_save_mutex);
  if (options.vulkan_cached_available == available) return true;
  std::vector<std::string> lines{available ? "vulkanfound 1" : "vulkanfound 0"};
  if (!merge_settings_file(options.settings_path, {{"vulkanfound", lines}}, true)) return false;
  options.vulkan_cached_available = available;
  settings_baseline["vulkanfound"] = std::move(lines);
  return true;
}

int display_menu_option(int id, int value, bool online, bool ranked) {
  static constexpr int flash_modes[] = {MU_LCFLASH_OFF, MU_LCFLASH_MU_MISSED,
                                       MU_LCFLASH_MU_SUCCESS, MU_LCFLASH_MU_BOTH};
  static constexpr uint32_t code_bits[] = {
    MU_DISPLAY_OPTION_HUD_FADE, MU_DISPLAY_OPTION_NANA_PERCENT, MU_DISPLAY_OPTION_ALLY_INDICATORS,
    MU_DISPLAY_OPTION_ANGEL_STOCK_COLORS, MU_DISPLAY_OPTION_NO_GO_TEXT, MU_DISPLAY_OPTION_NO_FIGHTER_SHADOWS,
    MU_DISPLAY_OPTION_CENTER_2P_HUD, MU_DISPLAY_OPTION_HITBOX_ID_COLORS, MU_DISPLAY_OPTION_HITBOX_ID_ORDER,
    MU_DISPLAY_OPTION_HITBOX_ANGLES, MU_DISPLAY_OPTION_HQ_FOD_REFLECTIONS, MU_DISPLAY_OPTION_VCANCEL_SOUND,
    MU_DISPLAY_OPTION_INSTANT_MELEE, MU_DISPLAY_OPTION_FREE_PAUSE_CAMERA, MU_DISPLAY_OPTION_BOOT_TO_CSS,
    MU_DISPLAY_OPTION_HITBOXES,
  };
  static_assert(sizeof code_bits / sizeof code_bits[0] == MU_DISPLAY_SETTING_COUNT - MU_DISPLAY_SETTING_HUD_FADE);
  static_assert(MU_DISPLAY_SETTING_COUNT <= 32);
  if (id >= MU_OVERLAY_SETTING_BASE && id < MU_OVERLAY_SETTING_BASE + MU_OVERLAY_COUNT) {
    if (online) return 0;
    const int shift = 3 * (id - MU_OVERLAY_SETTING_BASE);
    auto& preferences = RenderOptions::live_color_overlays();
    uint64_t previous = preferences.load();
    do {
      const int current = (previous >> shift) & 7;
      if (value < 0 || value >= MU_OVERLAY_COLOR_COUNT || value == current)
        return current < MU_OVERLAY_COLOR_COUNT ? current : 0;
    } while (!preferences.compare_exchange_weak(previous, (previous & ~(7ull << shift)) | (uint64_t(value) << shift)));
    g_color_overlays_changed.store(true);
    return value;
  }
  if (id < 0 || id >= MU_DISPLAY_SETTING_COUNT) return -1;
  if (id >= MU_DISPLAY_SETTING_HUD_FADE) {
    const uint32_t bit = code_bits[id - MU_DISPLAY_SETTING_HUD_FADE];
    if (online && (bit & MU_DISPLAY_OPTION_BLOCKED_CODES(ranked))) return 0;
    const int current = (host::g_community_codes.load() & bit) != 0;
    if (value < 0 || value > 1 || value == current) return current;
    if (value) host::g_community_codes.fetch_or(bit);
    else host::g_community_codes.fetch_and(~bit);
    g_display_menu_changes.fetch_or(1u << id);
    return value;
  }
  int current;
  switch (id) {
    case MU_DISPLAY_SETTING_NO_SHAKE:
      current = gecko::option_no_screen_shake;
      if (value < 0 || value > 1 || value == current) return current;
      gecko::option_no_screen_shake = value != 0;
      break;
    case MU_DISPLAY_SETTING_LCANCEL_FLASH: {
      const int mode = lcancel::flash_mode();
      current = mode == MU_LCFLASH_MU_MISSED ? 1 : mode == MU_LCFLASH_MU_SUCCESS ? 2 : mode == MU_LCFLASH_MU_BOTH ? 3 : 0;
      if (value < 0 || value > 3 || value == current) return current;
      lcancel::set_flash_mode(flash_modes[value]);
      break;
    }
    case MU_DISPLAY_SETTING_HIDE_HUD:
      current = RenderOptions::live_hide_match_hud();
      if (value < 0 || value > 1 || value == current) return current;
      RenderOptions::live_hide_match_hud() = value != 0;
      break;
    case MU_DISPLAY_SETTING_AUTO_LCANCEL:
      if (online) return 0;
      current = lcancel::automatic_enabled();
      if (value < 0 || value > 1 || value == current) return current;
      lcancel::set_automatic(value != 0);
      break;
    default:
      return -1;
  }
  g_display_menu_changes.fetch_or(1u << id);
  return value;
}

uint32_t css_shield_color(int profile, uint32_t color) {
  if (profile < 0 || profile > 4) return UINT32_MAX;
  if (color == 0 || (color >= 0x1000000u && color <= 0x1FFFFFFu)) {
    const uint32_t preference = profile == 4 && color == 0 ? kShieldPortColor : color;
    if (set_shield_color_preference(profile, preference)) g_shield_color_changes.fetch_or(1u << profile);
  }
  return profile == 4 ? shield_color_online() : shield_color_preference(profile);
}

bool collect_game_changes(RenderOptions& options) {
  bool changed = g_color_overlays_changed.exchange(false);
  static uint32_t ai_seen = 0;
  if (const uint32_t seen = RenderOptions::live_cpu_ai_changes().load(); seen != ai_seen) {
    ai_seen = seen;
    options.cpu_ai = RenderOptions::live_cpu_ai().load();
    changed = true;
  }
  static uint32_t online_option_seen = 0;
  if (const uint32_t seen = RenderOptions::live_online_option_changes().load(); seen != online_option_seen) {
    online_option_seen = seen;
    changed = true;
  }

  if (const unsigned changes = g_display_menu_changes.exchange(0)) {
    if (changes & (1u << MU_DISPLAY_SETTING_HIDE_HUD))
      options.hide_match_hud = RenderOptions::live_hide_match_hud();
    if (changes >> MU_DISPLAY_SETTING_HUD_FADE)
      options.community_codes = host::g_community_codes.load();
    changed = true;
  }
  if (const unsigned changes = g_shield_color_changes.exchange(0)) {
    for (int port = 0; port < 4; ++port)
      if (changes & (1u << port)) options.shield_color[port] = shield_color_preference(port);
    if (changes & (1u << 4)) options.shield_color_online = shield_color_preference(4);
    changed = true;
  }
  return changed;
}

bool follow_display_refresh(RenderOptions& options) {
  if (!options.vsync_auto) return false;
  static const bool assume_vrr = [] { const char* v = std::getenv("MELEE_ASSUME_VRR"); return v && *v == '1'; }();   // tests only
  const int vrr = assume_vrr ? 1 : RenderOptions::live_variable_refresh().load(std::memory_order_relaxed);
  // Off on every display since 1.0 (owner, 11-21): V-Sync's wait was the largest single part of the
  // delay a fresh install had (a menu press: 23.8 ms with it, 14.4 without, on a 200 Hz screen). A
  // fixed-refresh screen can tear; the V-Sync toggle is the player's choice and ends this rule.
  if (options.vsync) {
    options.vsync = false;
    host::log("present: vsync off (automatic; %s)", vrr == 1 ? "G-Sync or FreeSync found" : vrr == 0 ? "fixed refresh, frames can tear" : "display not judged yet");
  }
  // While the display is still unknown, keep the result from the last session.
  if (vrr < 0 || options.vrr_found == (vrr == 1)) return false;
  options.vrr_found = vrr == 1;
  return true;
}

}  // namespace settings_store

}  // namespace gx
