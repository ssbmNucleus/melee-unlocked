// port-settings.ini is read back exactly: a setting whose value has several words (the Custom video
// preset, a texture pack folder with a space) must not shift the settings after it.
// SPDX-License-Identifier: GPL-2.0-or-later
#include "gx/pc_settings.h"
#include "gx/settings_store.h"
#include "gx/settings_view.h"
#include "gx/fullscreen_state.h"
#include "host/window.h"
#include "abi/mu_host.h"
#include "host/host_game_options.h"
#include "host/host_options.h"
#include <vector>
#include "host/input_bindings.h"
#include "host/audio.h"
#include "host/audio_buffer_policy.h"
#include "host/audio_sample_conversion.h"
#include "host/lcancel.h"
#include "abi/mu_lcancel_flash.h"
#include "abi/mu_color_overlays.h"
#include "abi/mu_commands.h"
#include "gx/gx_core.h"
#include "host/hid_pad.h"
#include "gx/texture_replacements.h"
#include "hle/gecko_data.h"
#include "hle/practice_cpu.h"
#include <algorithm>
#include <cstdio>
#include <cstring>
#include <cctype>
#include <filesystem>
#include <fstream>
#include <future>
#include <iterator>
#include <map>
#include <chrono>
#include <set>
#include <sstream>
#include <string>
#include <string_view>
#include <thread>
#ifdef _WIN32
#include <windows.h>
#else
#include <fcntl.h>
#include <sys/file.h>
#include <unistd.h>
#endif
#include "slippi_version.h"
#ifdef _WIN32
#include <windows.h>
#endif
#include "hle/jukebox.h"
#include "hle/slippi_online.h"

namespace {
int g_failures = 0;
#define CHECK(cond) do { if (!(cond)) { std::printf("FAIL %s:%d  %s\n", __FILE__, __LINE__, #cond); ++g_failures; } } while (0)

std::string read_text(const std::filesystem::path& path) {
  std::ifstream in(path);
  std::stringstream text;
  text << in.rdbuf();
  return text.str();
}

std::vector<std::string> sorted_settings(const std::filesystem::path& path) {
  std::ifstream file(path);
  std::vector<std::string> lines;
  std::string line;
  while (std::getline(file, line))
    if (!line.empty()) lines.push_back(line);
  std::sort(lines.begin(), lines.end());
  return lines;
}

bool retry_write(const gx::RenderOptions& options, bool automatic = false) {
  const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(2);
  do {
    if (gx::settings_store::write(options, automatic)) return true;
    std::this_thread::sleep_for(std::chrono::milliseconds(10));
  } while (std::chrono::steady_clock::now() < deadline);
  return false;
}
// A "key value" line for this key, anywhere in a settings file.
bool has_key_line(const std::string& text, const std::string& key) {
  return text.rfind(key + " ", 0) == 0 || text.find("\n" + key + " ") != std::string::npos;
}
// Every file this test writes lives in a folder of its own: other tests (and other checkouts' test
// runs) share the temp folder, and loading settings writes delay-migration.ini beside the file.
std::filesystem::path test_dir() {
  static const std::filesystem::path dir = [] {
#ifdef _WIN32
    const auto pid = GetCurrentProcessId();
#else
    const auto pid = getpid();
#endif
    const auto stamp = std::chrono::steady_clock::now().time_since_epoch().count();
    const auto prefix = std::filesystem::temp_directory_path() /
        ("melee_settings_load_" + std::to_string(pid) + "_" + std::to_string(stamp));
    for (unsigned attempt = 0; ; ++attempt) {
      const auto path = prefix.string() + "_" + std::to_string(attempt);
      if (std::filesystem::create_directory(path)) return std::filesystem::path(path);
    }
  }();
  return dir;
}

void check_settings_view() {
  using namespace gx::settings_view;
  gx::RenderOptions options;
  const auto path = test_dir() / "window.ini";
  options.settings_path = path.u8string();
  std::ofstream(path) << "volume 37\nlegacy keep\n";
  CHECK(!load_advanced(options.settings_path));
  CHECK(save_advanced(options.settings_path, true));
  CHECK(load_advanced(options.settings_path));
  CHECK(!load_advanced((test_dir() / "other.ini").u8string()));
  CHECK(save_advanced(options.settings_path, false));
  CHECK(!load_advanced(options.settings_path));
  CHECK(read_text(path) == "volume 37\nlegacy keep\n");

  const std::set<std::string> expected = {
      "fullscreen", "aspect_ratio", "truewscustomw", "truewscustomh", "window", "scale", "crt_filter",
      "borderart", "borderedge", "open_borders_folder", "videobackgrounds", "open_video_backgrounds",
      "music", "music_muted", "volume", "audio_device", "gamelanguage", "unlock_all",
      "zelda_as_sheik", "results_screen", "onlinedelay", "quickchat", "directpause",
      "rumble2", "controller_devices", "clean_replays", "playernicknames", "showfps", "showping"};
  std::map<std::string, std::string> moved = {
      {"autolcancel", "Page 1 > Auto L-cancel"}, {"lcancel_flash_mode", "Page 1 > L-cancel Flash"},
      {"hitbox_id_order", "Page 1 > Hitbox Priority Order"}, {"hitbox_angles", "Page 1 > Hitbox Angles"},
      {"hitbox_id_colors", "Page 1 > Hitbox ID Colors"}, {"hud_fade", "Page 2 > HUD Transparency"},
      {"center_2p_hud", "Page 2 > Center 2P HUD"}, {"noscreenshake", "Page 2 > No Screen Shake"}};
  std::set<std::string> basic, advanced;
  const auto registry = gx::settings_interface::window_description(options);
  for (const auto& row : placements(registry)) {
    const auto id = row.entry->at("id").get<std::string>();
    CHECK(row.matches(row.entry->at("label").get<std::string>()));
    if (row.shown(false)) CHECK(basic.insert(id).second && row.tab != "Gecko Codes");
    if (row.shown(true)) advanced.insert(id);
    if (row.codes_path) {
      CHECK(!row.shown(false) && !row.shown(true));
      CHECK(moved.count(id) && moved.at(id) == row.codes_path && row.matches(row.codes_path));
      moved.erase(id);
    }
    if (id == "backend") CHECK(row.matches("Vulkan"));
  }
  CHECK(basic == expected && moved.empty());
  CHECK(advanced.size() + 8 == registry["settings"].size() + registry["actions"].size());
  CHECK(advanced.count("add_gecko_code") && advanced.count("shield_color_online") && advanced.count("screenshake"));
}

constexpr unsigned kReloadShards = 8; // Separate CTest processes run disjoint keys without sharing globals.
void check_reload_defaults(int shard = -1) {
  // A key another writer removes or clears goes back to its documented default in the window,
  // one key at a time in a full serialized file; pinned keys assert exact parsed values and
  // defaults instead of comparing against a second run of the same loader.
  using Lines = gx::settings_store::Lines;
  const auto opened = [](const std::filesystem::path& file) {
    gx::RenderOptions o; o.settings_path = file.string();
    gx::settings_store::load_defaults(o);   // as a new process starts
    int volume = 70; gx::load_pc_settings(o, volume); return o;
  };
  const auto lines_of = [](const gx::RenderOptions& o) { return gx::settings_store::lines_by_key(gx::settings_store::snapshot_for_window(o)); };
  const auto lines_for = [](const Lines& l, const std::string& k) { auto i = l.find(k); return i == l.end() ? std::vector<std::string>{} : i->second; };
  const auto expect = [](const std::string& k, const char* v) { return v ? std::vector<std::string>{k + " " + v} : std::vector<std::string>{}; };
  const auto path = test_dir() / "reload-default.ini";
  std::ofstream(path) << "";
  const std::string base = gx::settings_store::snapshot_for_window(opened(path));
  const auto defaults = gx::settings_store::lines_by_key(base);
  CHECK(!defaults.count("chatmessages"));   // cut Chat Messages bindings are never written

  // A replay folder may end in spaces; CRLF drops only the CR and pins the exact parsed path.
  const auto replay_dir = (test_dir() / "Round-trip Replays ").u8string();
  if (shard <= 0) {
    gx::RenderOptions crlf; crlf.settings_path = path.string();
    gx::settings_store::load_window_edit(crlf, "replay_folder " + replay_dir + "\r\n", true);
    CHECK(crlf.replay_folder == replay_dir && !crlf.replay_folder_warning);
  }

  struct Pin { const char* key, *value, *standard, *companion = nullptr; };
  MuPcConfig slot = practice_cpu::config(), practice = slot;
  practice.enabled = !practice.enabled;
  const std::string slot_text = practice_cpu::to_text(slot), practice_text = practice_cpu::to_text(practice);

  // Pinned keys: interacting keys, loader defaults, accepted-value boundaries, and optional keys.
  const Pin pinned[] = {
    {"vsync", "0", "1"}, {"vsyncchoice", "1", nullptr}, {"vrrfound", "1", nullptr}, {"vulkandefault", "1", "1"},
    {"fullscreen", "1", "0"}, {"exclusivefullscreen", "1", "0"}, {"hide_percents", "1", "0"},
    {"hide_hud_emblems", "1", "0"}, {"onlinedelay", "9", "2"},
    {"show_hitboxes", "1", nullptr}, {"community_codes", "1000", "0"},
    {"volume", "100", "70"}, {"music", "0", "100"}, {"slippi_spectator_port", "12345", "51441"},
    {"fps", "30", "-1"}, {"scale", "8", "0"}, {"window", "320x240", "follow"}, {"audio_mode", "3", "0"},
    {"audio_buffer_ms", "5", "40"}, {"audio_asio_buffer", "2048", "0"}, {"anisotropy", "16", "4"},
    {"ssaa", "4", "1"}, {"msaa", "8", "1"}, {"subframe", "2", "1"}, {"backend", "d3d11", "vulkan"},
    {"truewscustomw", "100", "21"}, {"truewscustomh", "100", "9"},
    {"stockhudscale", "175", "100"}, {"damagehudscale", "75", "100"},
    {"screenshake", "200", "100"}, {"quickchat", "2", "0"}, {"rankdisplay", "1", "3"}, {"portcolour1", "3", "-1"},
    {"inputoverlayports", "15", "1"}, {"inputoverlaystick", "10", "5"}, {"audio_device", "dev1", ""},
    {"audio_asio_driver", "drv1", ""}, {"borderart", "b.png", ""},
    {"blockcode1", "ABC#123", ""}, {"hide_match_hud", "1", nullptr},
    {"inputoverlayrect0", "10 20 300 200 1920 1080", nullptr},
    {"practicecpuslot1", slot_text.c_str(), nullptr}, {"practicecpu", practice_text.c_str(), slot_text.c_str()},
    {"replay_folder", replay_dir.c_str(), nullptr}, {"replay_month_folders", "1", nullptr},
    {"stick_modifier_percent", "30", nullptr}, {"radius_xbox_main", "80", nullptr}, {"pad0_A_level", "3", nullptr},
    {"hid0_invert", "1", nullptr}, {"hid0_axes", "1 0 2 3 4 5", nullptr}, {"portname0", "Pad", nullptr},
    {"lcancel_flash_mode", "5", "1", "lcancelindicator 1"}, {"lcancelindicator", "1", "1", "lcancel_flash_mode 1"},
  };
  const char* const default_on[] = {
    "early_inputs3", "showping", "matchmakinghint", "directpause", "doubleslobbies", "unlock_all", "results_screen",
    "training_hud", "slippi_spectator", "discordon", "prefetchtextures", "backgroundinput", "borderedge", "videobackgrounds",
  };

  struct Row { std::string key, value; std::vector<std::string> standard; bool pinned; const char* companion = nullptr; };
  std::vector<Row> rows;
  std::set<std::string> seen;
  for (const Pin& row : pinned) { seen.insert(row.key); rows.push_back({row.key, row.value, expect(row.key, row.standard), true, row.companion}); }
  for (const char* key : default_on) { seen.insert(key); rows.push_back({key, "0", expect(key, "1"), true}); }
  const auto button = [](const std::string& key) {
    for (const char* t : {"key", "pad", "gc", "ds4", "swpro", "hid"})
      if (key.rfind(t, 0) == 0 && key.size() > std::strlen(t) && (key[std::strlen(t)] == '_' || std::isdigit((unsigned char)key[std::strlen(t)])))
        return key.find('_') != std::string::npos;
    return false;
  };
  for (const auto& [key, lines] : defaults) {
    if (seen.count(key) || lines.size() != 1 || (button(key) && key.substr(key.size() - 2) != "_A")) continue;
    seen.insert(key);
    rows.push_back({key, lines[0] == key + " 1" ? "0" : "1", lines, false});
  }

  std::string mismatch;
  auto note = [&](const std::string& label, const std::vector<std::string>& got, const std::vector<std::string>& want) {
    if (got != want)
      mismatch += " " + label + " (" + (got.empty() ? "-" : got[0]) + " vs " + (want.empty() ? "-" : want[0]) + ")";
  };
  size_t tried = 0;
  for (size_t i = 0; i < rows.size(); ++i) {
    if (shard >= 0 && i % kReloadShards != static_cast<size_t>(shard)) continue;
    ++tried;
    const Row& row = rows[i];
    Lines init = row.companion ? gx::settings_store::lines_by_key(row.companion) : Lines{};
    init[row.key] = {row.key + " " + row.value};
    const std::string complete = gx::settings_store::replace_lines(base, init);
    for (const bool cleared : {false, true}) {
      std::ofstream(path) << complete;
      auto window = opened(path);
      if (!cleared) {
        const auto got = lines_for(lines_of(window), row.key);
        if (row.pinned) note(row.key + "[load]", got, {row.key + " " + row.value});
        else if (got == row.standard) mismatch += " " + row.key + "[unchanged]";
      }
      const Lines change{{row.key, cleared ? std::vector<std::string>{row.key} : std::vector<std::string>{}}};
      std::ofstream(path) << gx::settings_store::replace_lines(complete, change);
      if (gx::settings_store::reload_window(window, {}) != 1) mismatch += " " + row.key + (cleared ? "[clear-took]" : "[remove-took]");
      note(row.key + (cleared ? "[clear]" : "[remove]"), lines_for(lines_of(window), row.key), row.standard);
    }
  }
  if (!mismatch.empty()) std::printf("reload mismatch:%s\n", mismatch.c_str());
  CHECK(seen.size() > 120u && tried > (shard < 0 ? 120u : 120u / kReloadShards - 2u) && mismatch.empty());

  // Volume at 0 when the window opens; removing or clearing restores 70, and saving 0 keeps unknown keys.
  if (shard > 0) return;
  for (const bool cleared : {false, true}) {
    std::ofstream(path) << "volume 0\nfuture_test keep\n";
    auto window = opened(path);
    CHECK(gx::settings_store::panel_values().volume == 0);
    std::ofstream(path) << (cleared ? "volume\n" : "") << "future_test keep\n";
    CHECK(gx::settings_store::reload_window(window, {}) == 1 && gx::settings_store::panel_values().volume == 70);
    gx::settings_store::panel_values().volume = 0;
    CHECK(retry_write(window));
    const auto text = read_text(path);
    CHECK(text.find("volume 0\n") != std::string::npos && text.find("future_test keep\n") != std::string::npos);
  }
}
}

int main(int argc, char** argv) {
  if (argc >= 2 && std::string_view(argv[1]) == "--reload-defaults") {
    int shard = -1;
    if (argc == 3 && std::strlen(argv[2]) == 1 && argv[2][0] >= '0' && argv[2][0] < '0' + kReloadShards)
      shard = argv[2][0] - '0';
    else if (argc != 2)
      return 2;
    check_reload_defaults(shard);
    return g_failures != 0;
  }
  if (argc > 3 && std::string_view(argv[1]).rfind("--interface-test-", 0) == 0) {
    using namespace gx::settings_interface;
    const std::string_view fixture(argv[1]);
    const auto platform = fixture == "--interface-test-linux" ? Platform::Linux :
                          fixture == "--interface-test-macos" ? Platform::MacOS :
                          fixture == "--interface-test-windows" ? Platform::Windows : kPlatform;
    host::options.quiet = true;
    std::string output, error;
    const int result = run(argc - 1, argv + 1, output, error, platform);
    if (!output.empty()) std::fputs(output.c_str(), stdout);
    if (!error.empty()) std::fprintf(stderr, "%s\n", error.c_str());
    return result;
  }
  if (argc == 3) {
    const std::string writer = argv[1];
    const std::filesystem::path path = argv[2];
    gx::RenderOptions options;
    options.settings_path = path.string();
    int volume = 70;
    gx::load_pc_settings(options, volume);
    if (writer == "--check-merge") {
      CHECK(gecko::option_no_screen_shake && options.hide_match_hud);
      CHECK(volume == 38);
      CHECK(gx::settings_store::display_menu_option(MU_DISPLAY_SETTING_LCANCEL_FLASH, -1) == 1);
      CHECK(lcancel::automatic_enabled());
      CHECK(options.community_codes == (MU_DISPLAY_OPTION_NANA_PERCENT | MU_DISPLAY_OPTION_HUD_FADE |
                                         MU_DISPLAY_OPTION_INSTANT_MELEE));
      CHECK(read_text(path).find("future_setting words go here") != std::string::npos);
      return g_failures != 0;
    }
    std::puts("writer ready");
    std::fflush(stdout);
    if (std::getchar() != '\n') return 2;
    if (writer == "--pc-writer") {
      gx::settings_store::panel_values().volume = 38;
      options.hide_match_hud = true;
      options.community_codes |= MU_DISPLAY_OPTION_NANA_PERCENT;
      return retry_write(options) ? 0 : 1;
    }
    CHECK(writer == "--game-writer");
    CHECK(gx::settings_store::display_menu_option(MU_DISPLAY_SETTING_LCANCEL_FLASH, -1) == 3);
    CHECK(gx::settings_store::display_menu_option(MU_DISPLAY_SETTING_LCANCEL_FLASH, 0) == 0);
    CHECK(gx::settings_store::display_menu_option(MU_DISPLAY_SETTING_LCANCEL_FLASH, 1) == 1);
    CHECK(gx::settings_store::display_menu_option(MU_DISPLAY_SETTING_NO_SHAKE, 1) == 1);
    CHECK(gx::settings_store::display_menu_option(MU_DISPLAY_SETTING_AUTO_LCANCEL, 1, true) == 0);
    CHECK(gx::settings_store::display_menu_option(MU_DISPLAY_SETTING_AUTO_LCANCEL, 1) == 1);
    CHECK(gx::settings_store::display_menu_option(MU_DISPLAY_SETTING_HUD_FADE, 1, true) == 1);
    CHECK(gx::settings_store::display_menu_option(MU_DISPLAY_SETTING_VCANCEL_SOUND, 1, true) == 0);
    CHECK(gx::settings_store::display_menu_option(MU_DISPLAY_SETTING_HQ_FOD_REFLECTIONS, 1, true) == 0);
    for (int id : {MU_DISPLAY_SETTING_SHOW_HITBOXES, MU_DISPLAY_SETTING_HITBOX_ID_ORDER,
                   MU_DISPLAY_SETTING_HITBOX_ANGLES, MU_DISPLAY_SETTING_HITBOX_ID_COLORS}) {
      using gx::settings_store::display_menu_option;
      CHECK(display_menu_option(id, 1, true) == 1);
      CHECK(display_menu_option(id, -1, true, true) == 0);
      CHECK(display_menu_option(id, 0, true, true) == 0);
      CHECK(display_menu_option(id, -1, true) == 1);  // Ranked didn't clear the saved choice.
      CHECK(display_menu_option(id, 0, true) == 0);
      CHECK(display_menu_option(id, 1, true, true) == 0);
      CHECK(display_menu_option(id, -1, true) == 0);
    }
    CHECK(gx::settings_store::display_menu_option(MU_DISPLAY_SETTING_INSTANT_MELEE, 1) == 1);
    CHECK(gx::settings_store::display_menu_option(MU_DISPLAY_SETTING_INSTANT_MELEE, 0, true) == 0);
    bool automatic = false;
    CHECK(gx::settings_store::collect_game_changes(options));
    CHECK(retry_write(options));
    return g_failures != 0;
  }

  check_settings_view();
  {
    // A first detection and a later change on a fixed-refresh display must save exactly the
    // settings a full rewrite would, including defaults and migrations of a sparse older file.
    const auto path = test_dir() / "auto.ini";
    const auto snapshot_path = test_dir() / "auto-full.ini";
    for (const bool has_vrr : {true, false}) {
      if (!has_vrr) {
        std::ofstream f(path);
        f << "volume 44\nvrrfound 1\ncpu_20xx 1\nproaistronger 1\n";
      }
      gx::RenderOptions o;
      o.settings_path = path.string();
      int volume = 70;
      gx::load_pc_settings(o, volume);
      gx::RenderOptions::live_variable_refresh() = has_vrr ? 1 : 0;
      CHECK(gx::settings_store::follow_display_refresh(o));
      CHECK(o.vrr_found == has_vrr);
      CHECK(gx::settings_store::write(o, true));
      o.settings_path = snapshot_path.string();
      CHECK(gx::save_pc_settings(o, volume));
      CHECK(sorted_settings(path) == sorted_settings(snapshot_path));
    }
    gx::RenderOptions::live_variable_refresh() = -1;
  }

  {
    const auto path = test_dir() / "auto-merge.ini";
    const auto expected_path = test_dir() / "auto-merge-full.ini";
    const auto reloaded_path = test_dir() / "auto-merge-reloaded.ini";
    const std::string old_settings = "vrrfound 1\ncpu_20xx 1\ninputoverlayport 2\n";
    std::ofstream(path) << old_settings << "volume 44\nhide_match_hud 1\n";
    gx::RenderOptions o;
    o.settings_path = path.string();
    int volume = 70;
    gx::load_pc_settings(o, volume);

    // Another writer changed the volume and removed the optional Hide HUD key after load.
    const std::string edited_settings = old_settings + "volume 38\n";
    std::ofstream(path) << edited_settings;
    gx::RenderOptions::live_variable_refresh() = 0;
    CHECK(gx::settings_store::follow_display_refresh(o));
    CHECK(gx::settings_store::write(o, true));

    std::ofstream(expected_path) << edited_settings;
    gx::RenderOptions expected;
    expected.settings_path = expected_path.string();
    gx::load_pc_settings(expected, volume);
    CHECK(gx::settings_store::follow_display_refresh(expected));
    CHECK(gx::save_pc_settings(expected, volume));
    CHECK(sorted_settings(path) == sorted_settings(expected_path));

    gx::RenderOptions reloaded;
    reloaded.settings_path = path.string();
    gx::load_pc_settings(reloaded, volume);
    CHECK(volume == 38 && !reloaded.hide_match_hud && !reloaded.vrr_found);
    CHECK(reloaded.cpu_20xx);
    CHECK(reloaded.input_overlay_ports == (1 << 2));
    reloaded.settings_path = reloaded_path.string();
    CHECK(gx::save_pc_settings(reloaded, volume));
    CHECK(sorted_settings(reloaded_path) == sorted_settings(expected_path));
    gx::RenderOptions::live_variable_refresh() = -1;
  }

#ifdef _WIN32
  {
    const auto path = test_dir() / "busy.ini";
    std::ofstream(path) << "volume 70\n";
    gx::RenderOptions o;
    o.settings_path = path.string();
    int volume = 70;
    gx::load_pc_settings(o, volume);
    gx::settings_store::panel_values().volume = 42;
    const auto lock_path = path.wstring() + L".lock";
    const HANDLE lock = CreateFileW(lock_path.c_str(), GENERIC_WRITE, 0, nullptr, OPEN_ALWAYS,
                                    FILE_ATTRIBUTE_TEMPORARY | FILE_FLAG_DELETE_ON_CLOSE, nullptr);
    CHECK(lock != INVALID_HANDLE_VALUE);
    if (lock != INVALID_HANDLE_VALUE) {
      const auto start = std::chrono::steady_clock::now();
      CHECK(!gx::settings_store::write(o));
      CHECK(std::chrono::steady_clock::now() - start < std::chrono::milliseconds(250));
      CHECK(!gx::settings_store::save_error().empty());
      CHECK(read_text(path) == "volume 70\n");
      CloseHandle(lock);
      CHECK(gx::settings_store::write(o));
      CHECK(gx::settings_store::save_error().empty());
      CHECK(read_text(path) == "volume 42\n");
    }
  }
#endif

  {
    // The settings window takes what another writer saved (reload_window), a cleared value and a
    // removed line too, and a value then picked again is saved. Another writer clears the replay
    // folder (an empty folder, as the settings interface writes it), or removes its line and Month
    // folders' line; the window then picks the same folder (and ticks Month folders) again.
    const auto folder = (test_dir() / "Reload Replays").u8string();
    for (const bool removed : {false, true}) {
      const auto path = test_dir() / (removed ? "reload-removed.ini" : "reload-cleared.ini");
      std::ofstream(path) << "volume 70\nreplay_folder " << folder << "\nreplay_month_folders 1\n";
      gx::RenderOptions o;
      o.settings_path = path.string();
      int volume = 70;
      gx::load_pc_settings(o, volume);
      gx::settings_store::begin_session(o);
      CHECK(o.replay_folder == folder && o.replay_month_folders == true);
      std::ofstream(path) << (removed ? "volume 70\n" : "volume 70\nreplay_folder\nreplay_month_folders 1\n");
      CHECK(gx::settings_store::reload_window(o, {}) == (removed ? 2u : 1u));
      CHECK(o.replay_folder.empty() && o.replay_month_folders.has_value() == !removed);
      std::string error;
      CHECK(gx::settings_interface::edit_window(o, "replay_folder", folder, error));
      if (removed) CHECK(gx::settings_interface::edit_window(o, "replay_month_folders", true, error));
      CHECK(retry_write(o));
      const auto text = read_text(path);
      CHECK(text.find("\nreplay_folder " + folder + "\n") != std::string::npos);
      CHECK(text.find("\nreplay_folder\n") == std::string::npos);
      CHECK(text.find("\nreplay_month_folders 1\n") != std::string::npos);
    }
  }

  if (argc != 2 || std::string_view(argv[1]) != "--skip-reload-defaults")
    check_reload_defaults();

  {
    // A file from before the Chat Messages page was cut still loads: its "chatmessages" line (the old
    // D-pad bindings) is skipped and the lines after it load.
    const auto path = test_dir() / "chat-settings.ini";
    std::ofstream(path) << "chatmessages 4123456789abcdef\nrankdisplay 1\nquickchat 1\nfuture_test keep\n";
    gx::RenderOptions o;
    o.settings_path = path.string();
    int volume = 70;
    gx::load_pc_settings(o, volume);
    auto& chat = slippi::online::config().chat_settings;
    CHECK(chat.snapshot().rank_display == MU_RANK_SHOW_SELF && chat.snapshot().chat == 1);
    // The game thread changes Rank Display while the renderer is saving. The save writes the copy it
    // took, the change does not wait for the file, and the next save writes it. The first save (a
    // plain one, which merges into the file) also takes the old "chatmessages" line out.
    auto& changes = gx::RenderOptions::live_online_option_changes();
    bool automatic = false;
    CHECK(chat.set_rank_display(MU_RANK_SHOW_OPPONENT) == MU_RANK_SHOW_SELF);
    changes.fetch_add(1);
    CHECK(gx::settings_store::collect_game_changes(o));
    bool changed_during_save = false;
    CHECK(gx::settings_store::write(o, false, [&] {
      auto game = std::async(std::launch::async, [&] {
        const uint8_t before = chat.set_rank_display(0);
        changes.fetch_add(1);
        return before;
      });
      changed_during_save = game.wait_for(std::chrono::seconds(2)) == std::future_status::ready &&
                            game.get() == MU_RANK_SHOW_OPPONENT;
    }));
    CHECK(changed_during_save);
    const auto saved = read_text(path);
    CHECK(saved.find("rankdisplay 2\n") != std::string::npos);
    CHECK(!has_key_line(saved, "chatmessages"));
    CHECK(saved.find("future_test keep\n") != std::string::npos);   // an unknown key another build may own stays
    CHECK(gx::settings_store::collect_game_changes(o));
    CHECK(gx::settings_store::write(o, false));
    CHECK(read_text(path).find("rankdisplay 0\n") != std::string::npos);
    chat.set_rank_display(MU_RANK_SHOW_BOTH);
    chat.set_chat(0);
  }

  // The Slippi version gate's comparison: numeric per part, not text.
  CHECK(slippi::version_newer("3.6.5", "3.6.4") && slippi::version_newer("3.6.10", "3.6.4") && slippi::version_newer("3.7.0", "3.6.9"));
  CHECK(slippi::version_newer("4.0", "3.9.9") && slippi::version_newer("3.6.4.1", "3.6.4"));
  CHECK(!slippi::version_newer("3.6.4", "3.6.4") && !slippi::version_newer("3.6.3", "3.6.4") && !slippi::version_newer("", "3.6.4"));
  CHECK(!slippi::version_newer("3.6.4-beta", "3.6.4") && !slippi::version_newer("garbage", "3.6.4"));
  namespace fs = std::filesystem;
  host::AudioBufferPolicy audio;
  audio.configure(0, 40);
  CHECK(audio.gap(160, 32000) && audio.target_ms == 44);
  CHECK(!audio.gap(32000, 32000) && audio.target_ms == 44);
  audio.clean(320000, 32000);
  CHECK(audio.target_ms == 43);
  audio.configure(1, 5);
  CHECK(!audio.gap(160, 32000) && audio.target_ms == 5);
  audio.configure(0, -100);
  CHECK(audio.target_ms == 10);   // Auto's floor
  audio.configure(2, 8);
  CHECK(!audio.adaptive && !audio.gap(160, 32000) && audio.target_ms == 8);   // Exclusive stays fixed
  audio.configure(0, 10000);
  CHECK(!audio.gap(160, 32000) && audio.target_ms == 120);
  // Exclusive has no buffer control. Neither a saved 120 ms Low target nor the default
  // 40 ms may override its device-derived 18 ms floor. Low still respects the saved target.
  audio.configure_for_output(2, 40, 18);
  CHECK(!audio.adaptive && audio.target_ms == 18);
  // Shared engine period: a 96 kHz endpoint offering 2 ms (192 frames, fundamental 192) gets 6 ms;
  // 10 ms endpoints keep 10 ms; 48 kHz with a 128-frame fundamental lands on the next multiple at or
  // above 6 ms; a driver whose maximum is under 6 ms gets its largest legal period.
  CHECK(host::shared_period_frames(192, 192, 960, 96000) == 576);
  CHECK(host::shared_period_frames(480, 480, 480, 48000) == 480);
  CHECK(host::shared_period_frames(960, 192, 1920, 96000) == 960);
  CHECK(host::shared_period_frames(128, 128, 480, 48000) == 384);
  CHECK(host::shared_period_frames(192, 192, 384, 96000) == 384);
  CHECK(host::shared_period_frames(130, 0, 0, 48000) == 390);   // no fundamental or maximum reported
  CHECK(host::shared_period_frames(192, 192, 960, 96000, 0) == 192);   // 0 = the driver's minimum
  audio.configure_for_output(2, 120, 18);
  CHECK(audio.target_ms == 18);
  audio.configure_for_output(2, 5, 18);
  CHECK(audio.target_ms == 18);
  audio.configure_for_output(1, 40, 18);
  CHECK(audio.target_ms == 40);
  audio.configure_for_output(1, 5, 18);
  CHECK(audio.target_ms == 18);
  // The driver receives signed packed PCM: silence, both polarities and both full-scale limits.
  const int16_t samples24[] = {0, 1, -1, INT16_MAX, INT16_MIN};
  const uint32_t expected24[] = {0x000000u, 0x000100u, 0xFFFF00u, 0x7FFF00u, 0x800000u};
  for (size_t i = 0; i < sizeof(samples24) / sizeof(samples24[0]); ++i) {
    uint8_t guarded[] = {0xA5, 0, 0, 0, 0x5A};
    host::audio_store_pcm24_le(guarded + 1, samples24[i]);
    CHECK(guarded[0] == 0xA5 && guarded[4] == 0x5A);
    CHECK((static_cast<uint32_t>(guarded[1]) | (static_cast<uint32_t>(guarded[2]) << 8) |
           (static_cast<uint32_t>(guarded[3]) << 16)) == expected24[i]);
  }
  gx::Frame event_frame{};
  CHECK(gx::frame_scene_draw(event_frame) == nullptr);
  event_frame.draws.resize(3);
  event_frame.draws[0].xf_regs[0x26] = 1; // orthographic UI
  CHECK(gx::frame_scene_draw(event_frame) == &event_frame.draws[1]);
  event_frame.draws[2].owner_player = 0;
  event_frame.draws[2].skinned = true;
  CHECK(gx::frame_scene_draw(event_frame) == &event_frame.draws[2]);
  event_frame.scene_major = 0x2B;
  CHECK(!gx::frame_in_match(event_frame));
  event_frame.scene_minor = 2;
  CHECK(!gx::frame_in_match(event_frame));
  event_frame.scene_minor = 1;
  CHECK(gx::frame_in_match(event_frame));
  event_frame.scene_major = 0x0E;
  event_frame.scene_minor = 0;
  CHECK(!gx::frame_in_match(event_frame));
  event_frame.scene_minor = 1;
  CHECK(gx::frame_in_match(event_frame));
  event_frame.scene_minor = 3;
  CHECK(!gx::frame_in_match(event_frame));
  gx::RenderOptions aspect_options;
  CHECK(aspect_options.vsync); // New installs start with synchronized presentation.
  CHECK(gx::selected_aspect(aspect_options, 1920, 1080) == gx::kNativeAspect);
  CHECK(gx::native_widescreen_aspect(aspect_options, 1920, 1080) == 0.0f);
  aspect_options.aspect = gx::AspectMode::Standard4_3;
  CHECK(gx::selected_aspect(aspect_options, 1920, 1080) == gx::kStandardAspect);
  CHECK(gx::native_widescreen_aspect(aspect_options, 1920, 1080) == 0.0f);
  aspect_options.aspect = gx::AspectMode::Wide16_9;
  CHECK(gx::native_widescreen_aspect(aspect_options, 1920, 1080) == 16.0f / 9.0f);
  aspect_options.aspect = gx::AspectMode::Wide16_10;
  CHECK(gx::native_widescreen_aspect(aspect_options, 1920, 1080) == 16.0f / 10.0f);
  CHECK(gx::presented_aspect(aspect_options, 0.0f) == gx::kStandardAspect);
  aspect_options.aspect = gx::AspectMode::Fill;
  CHECK(gx::native_widescreen_aspect(aspect_options, 2100, 900) == 21.0f / 9.0f);
  CHECK(gx::native_widescreen_aspect(aspect_options, 3200, 900) == gx::kMaxWideAspect);
  CHECK(gx::native_widescreen_aspect(aspect_options, 900, 2100) == gx::kStandardAspect);
  // A queued frame keeps the camera aspect it was drawn with while the window is resized.
  CHECK(gx::presented_aspect(aspect_options, 16.0f / 10.0f) == 16.0f / 10.0f);
  aspect_options.aspect = gx::AspectMode::Custom;
  CHECK(gx::native_widescreen_aspect(aspect_options, 1920, 1080) == 21.0f / 9.0f);

  const fs::path path = test_dir() / "melee_unlocked_settings_load_test.ini";
  {
    const auto audio_path = test_dir() / "live-audio.ini";
    std::ofstream(audio_path) << "volume 70\nmusic 80\nvsync 0\n";
    gx::RenderOptions o;
    o.settings_path = audio_path.string();
    int volume = 0;
    gx::load_pc_settings(o, volume);
    // Match launch order: --music and --volume override the levels after the file is loaded.
    volume = 0;
    slippi::jukebox::set_user_volume(25);
    gx::settings_store::begin_session(o);
    host::audio_set_volume(volume);
    auto poll_audio = gx::settings_store::live_audio_poll(o.settings_path);
    const auto music_output = [] { return host::audio_music_volume(slippi::jukebox::user_volume()); };
    poll_audio();
    CHECK(host::audio_volume() == 0 && music_output() == 25);

    const auto stamp = fs::last_write_time(audio_path);
    const auto audio_matches = [&](int master, int music, int output) {
      return host::audio_volume() == master && slippi::jukebox::user_volume() == music &&
             music_output() == output;
    };
    const auto replace_audio = [&](const std::string& settings, bool hold_lock = false) {
      const auto temp = test_dir() / "live-audio.tmp";
      std::ofstream(temp) << settings;
      fs::last_write_time(temp, stamp);
      auto lock_path = audio_path;
      lock_path += ".lock";
#ifdef _WIN32
      const HANDLE lock = CreateFileW(lock_path.c_str(), GENERIC_WRITE, 0, nullptr, OPEN_ALWAYS,
                                      FILE_ATTRIBUTE_TEMPORARY | FILE_FLAG_DELETE_ON_CLOSE, nullptr);
      CHECK(lock != INVALID_HANDLE_VALUE);
      if (lock == INVALID_HANDLE_VALUE) return;
#else
      const int lock = open(lock_path.c_str(), O_CREAT | O_RDWR | O_CLOEXEC, 0666);
      CHECK(lock >= 0);
      if (lock < 0) return;
      const int result = flock(lock, LOCK_EX | LOCK_NB);
      CHECK(result == 0);
      if (result != 0) { close(lock); return; }
#endif
      std::error_code ec;
      fs::rename(temp, audio_path, ec);
      CHECK(!ec && fs::last_write_time(audio_path) == stamp);
      if (hold_lock) {
        poll_audio();
        CHECK(audio_matches(35, 80, 80));
      }
#ifdef _WIN32
      CloseHandle(lock);
#else
      close(lock);
#endif
    };

    replace_audio("volume\t31  \nmusic 40\nmusic_muted 1\nvsync 1\n");
    CHECK(gx::settings_store::record_vulkan_probe(o, true));
    CHECK(read_text(audio_path).find("vulkanfound 1\n") != std::string::npos);
    poll_audio();
    CHECK(audio_matches(31, 40, 0));
    // A separate writer removes the probe result after the game's startup write.
    replace_audio("volume 35\nmusic 80\nmusic_muted 0\nvsync 1\n");
    poll_audio();
    CHECK(audio_matches(35, 80, 80));
    CHECK(!o.vsync);
    o.hide_match_hud = true;
    CHECK(retry_write(o, true));
    const auto saved = read_text(audio_path);
    CHECK(saved.find("volume 35\n") != std::string::npos);
    CHECK(saved.find("music 80\n") != std::string::npos && saved.find("music 25\n") == std::string::npos);
    CHECK(saved.find("music_muted 0\n") != std::string::npos);
    CHECK(saved.find("vsync 1\n") != std::string::npos);
    CHECK(saved.find("hide_match_hud 1\n") != std::string::npos);
    CHECK(!has_key_line(saved, "vulkanfound"));
    CHECK(audio_matches(35, 80, 80));

    // Hold the same sidecar lock as a writer through a poll, then let the next poll see the edit.
    replace_audio("volume 36\nmusic 80\nmusic_muted 1\n", true);
    poll_audio();
    CHECK(audio_matches(36, 80, 0));
    o.hide_match_hud = false;
    CHECK(retry_write(o));
    const auto saved_while_muted = read_text(audio_path);
    CHECK(saved_while_muted.find("volume 36\n") != std::string::npos);
    CHECK(saved_while_muted.find("music 80\n") != std::string::npos);
    CHECK(saved_while_muted.find("music_muted 1\n") != std::string::npos);

    replace_audio("volume 55\nvolume 4oops\nmusic 90\nmusic 101\nmusic_muted 0\nmusic_muted garbage\n");
    poll_audio();
    CHECK(audio_matches(36, 80, 0));
    replace_audio("volume 36\nmusic 80\n");
    poll_audio();
    CHECK(audio_matches(36, 80, 0));
    replace_audio("volume 99\nmusic 99\nmusic_muted 0\n" + std::string(1024 * 1024, ' '));
    poll_audio();
    CHECK(audio_matches(36, 80, 0));
    replace_audio("volume 36\nmusic 80\nmusic_muted 0\n");
    poll_audio();
    CHECK(audio_matches(36, 80, 80));

    replace_audio("volume 35\nmusic 42\nmusic_muted 1\n");
    gx::load_pc_settings(o, volume);
    poll_audio = gx::settings_store::live_audio_poll(o.settings_path);
    CHECK(music_output() == 0 && slippi::jukebox::user_volume() == 42);

    // The last mute value at startup leaves the running game unmuted. Correcting it must mute.
    replace_audio("music_muted 1\nmusic_muted garbage\n");
    gx::load_pc_settings(o, volume);
    host::audio_set_volume(volume);
    poll_audio = gx::settings_store::live_audio_poll(o.settings_path);
    CHECK(music_output() == 42);
    replace_audio("music_muted 1\n");
    poll_audio();
    CHECK(audio_matches(35, 42, 0));

    // An audio edit must not advance the full-file baseline. A save still restores the default
    // fps line if another writer deletes it after the first save added it.
    CHECK(retry_write(o, true));
    const auto with_fps = read_text(audio_path);
    CHECK(has_key_line(with_fps, "fps"));
    std::istringstream lines(with_fps);
    std::string line, without_fps;
    while (std::getline(lines, line)) {
      if (line.rfind("fps ", 0) != 0) without_fps += line + '\n';
    }
    replace_audio(without_fps);
    CHECK(!has_key_line(read_text(audio_path), "fps"));
    CHECK(retry_write(o, true));
    CHECK(has_key_line(read_text(audio_path), "fps"));

    // The CRT look changes in a running game too, and the game's own save leaves the new line alone.
    const auto crt_look = [] { return gx::RenderOptions::live_crt_filter().load(); };
    CHECK(crt_look() == 0);
    replace_audio("volume 35\ncrt_filter 2\n");
    poll_audio();
    CHECK(crt_look() == 2);
    o.hide_match_hud = !o.hide_match_hud;
    CHECK(retry_write(o, true));
    CHECK(read_text(audio_path).find("crt_filter 2\n") != std::string::npos);
    replace_audio("volume 35\ncrt_filter 3\n");   // a look this version does not have
    poll_audio();
    CHECK(crt_look() == 0);

    host::audio_set_music_volume_override(-1);
    slippi::jukebox::set_user_volume(100);
    host::audio_set_volume(0);
    gx::settings_store::panel_values().volume = 70;
  }
  {
    std::ofstream f(path);
    // The order the game writes: the preset line sits above the controls.
    f << "fps -1\nscale 2\nvsync 0\n"
         "texpackoff HD Textures Pack\n"
         "fodreflections 0\n"
         "discord 0\n"
         "backend d3d11\n"
         "audio_mode 1\naudio_buffer_ms 17\n"
         // Keys of the removed in-game overlay and its looks: unknown now and skipped.
         "overlaystyle 2\nlegacymenu 1\noverlaypalette0 1\noverlaypalette2 3\noverlaypalette4 99\n"
         // Keys of the removed path tracing, Ray Reconstruction and RTX Pack renderers: skipped.
         "pathtracing 1\nrayreconstruction 1\nrtxlook 40\nrtxshadows 1\nrtxpreset 3\nrtxintegrator 2\n"
         "rtxbrightness abc\nrtxmodfloors 9\n"
         // Keys of the removed Lab view, looks, lightweight levels, effects and saved Custom preset:
         // skipped without shifting the bindings that follow the multi-number custompreset line.
         "labview 1\nlabskipscene 1\nlook_lab_fighters 1\nlook_lab_stage 1\nlab_colour_p1 FF0000\n"
         "effects 2\nlightweight 3\nlowspec 1\nlook_fighter 2\ncustompreset 2 1 4 0 144 1\n"
         "key_A 88\n"
         "port0 2\nport1 18\n"
         "portname1 GRAM_Slim\n";
  }
  gx::D3D12Options options;
  options.settings_path = path.string();
  int volume = 0;
  gx::load_pc_settings(options, volume);
  CHECK(!options.vsync); // Preserve an existing explicit VSync-off preference.

  // With no pack loaded the panel's skin lines and the online notice have nothing to show: no pack
  // skins, standard view off. Loading settings does not change that.
  CHECK(gx::save_pc_settings(options, volume));
  gx::RenderOptions reloaded;
  reloaded.settings_path = path.string();
  gx::load_pc_settings(reloaded, volume);
  CHECK(!reloaded.vsync);
  // Omitting a replay key inherits the launch default, while an explicit Off stays saved.
  CHECK(reloaded.replay_folder.empty() && !reloaded.replay_month_folders.has_value());
  {
    gx::RenderOptions replay = options;
    replay.replay_folder = (test_dir() / fs::u8path("My r\xC3\xA9plays ")).u8string();
    replay.replay_month_folders = false;
    CHECK(gx::save_pc_settings(replay, volume));
    gx::load_pc_settings(reloaded, volume);
    CHECK(reloaded.replay_folder == replay.replay_folder && reloaded.replay_month_folders == false);
    for (const char* invalid : {"\nSecond line", "\rSecond line"}) {
      auto with_break = replay;
      with_break.replay_folder += invalid;
      gx::set_replay_folder(reloaded, with_break.replay_folder);
      CHECK(reloaded.replay_folder.empty() && reloaded.replay_folder_warning);
      CHECK(gx::save_pc_settings(with_break, volume));
      CHECK(!has_key_line(read_text(path), "replay_folder"));
      gx::load_pc_settings(reloaded, volume);
      CHECK(reloaded.replay_folder.empty());
    }
    const auto settings_without_replay_folder = read_text(path);
    for (const char* network : {R"(\\server\share\Replays)", R"(\\?\UNC\server\share\Replays)", "//server/share/Replays"}) {
      std::ofstream(path) << settings_without_replay_folder << "\nreplay_folder " << network << '\n';
      gx::load_pc_settings(reloaded, volume);
      CHECK(reloaded.replay_folder.empty());
      CHECK(reloaded.replay_folder_warning && std::string(reloaded.replay_folder_warning).find("Network") != std::string::npos);
    }
#ifdef _WIN32
    const DWORD drives = GetLogicalDrives();
    CHECK(drives != 0);
    std::string missing_folder;
    for (int letter = 'Z'; letter >= 'A'; --letter) {
      if ((drives & (1u << (letter - 'A'))) == 0) {
        missing_folder = static_cast<char>(letter) + std::string(R"(:\Melee Replays)");
        break;
      }
    }
    CHECK(!missing_folder.empty());
    if (!missing_folder.empty()) {
      const std::string line = "replay_folder " + missing_folder + '\n';
      std::ofstream(path) << settings_without_replay_folder << '\n' << line;
      gx::load_pc_settings(reloaded, volume);
      CHECK(reloaded.replay_folder == missing_folder);
      CHECK(reloaded.replay_folder_warning && std::string(reloaded.replay_folder_warning).find("unavailable") != std::string::npos);
      CHECK(!gx::replay_folder_available(reloaded.replay_folder));
      CHECK(gx::save_pc_settings(reloaded, volume));
      CHECK(read_text(path).find('\n' + line) != std::string::npos);
    }

    wchar_t volume_root[64] = {};
    if (GetVolumeNameForVolumeMountPointW(test_dir().root_path().c_str(), volume_root, static_cast<DWORD>(std::size(volume_root)))) {
      const auto volume_folder = (fs::path(volume_root) / "Melee Replays").u8string();
      std::ofstream(path) << settings_without_replay_folder << "\nreplay_folder " << volume_folder << '\n';
      gx::load_pc_settings(reloaded, volume);
      CHECK(reloaded.replay_folder == volume_folder && !reloaded.replay_folder_warning);
      CHECK(gx::replay_folder_available(reloaded.replay_folder));
    } else {
      CHECK(false && "Could not resolve the test drive's volume GUID");
    }
    for (const char* malformed : {R"(1:\Replays)", R"(C:Replays)", R"(\\?\Volume{bad}\Replays)"}) {
      gx::set_replay_folder(reloaded, malformed);
      CHECK(reloaded.replay_folder.empty() && reloaded.replay_folder_warning);
    }
#endif
    CHECK(gx::save_pc_settings(options, volume));
    gx::load_pc_settings(reloaded, volume);
    CHECK(reloaded.replay_folder.empty() && !reloaded.replay_month_folders.has_value());
  }
  {
    // A removed feature's keys are not written back.
    std::ifstream saved(path);
    const std::string text((std::istreambuf_iterator<char>(saved)), std::istreambuf_iterator<char>());
    CHECK(text.find("\npathtracing") == std::string::npos && text.find("\nrayreconstruction") == std::string::npos);
    CHECK(text.find("\nrtx") == std::string::npos);
    CHECK(text.find("\nlabview") == std::string::npos && text.find("\nlabskipscene") == std::string::npos);
    CHECK(text.find("\nlook_lab_") == std::string::npos && text.find("\nlab_colour_") == std::string::npos);
  }
  // The automatic VSync default must not erase a player's saved choice in either direction.
  for (bool enabled : {true, false}) {
    options.vsync = enabled;
    CHECK(gx::save_pc_settings(options, volume));
    reloaded = gx::RenderOptions{};
    reloaded.settings_path = path.string();
    gx::load_pc_settings(reloaded, volume);
    CHECK(reloaded.vsync == enabled);
  }
  // The volume a player set survives a save and a restart. It came back at full volume before.
  CHECK(gx::save_pc_settings(options, 35));
  int restarted = 70;
  gx::load_pc_settings(reloaded, restarted);
  CHECK(restarted == 35);
  // Discord presence turned off stays off after a save and a restart. The choice was saved under a
  // key the load does not read, so it came back on at every start.
  {
    gx::D3D12Options off = options;
    off.discord_presence = false;
    CHECK(gx::save_pc_settings(off, 35));
    gx::RenderOptions fresh;
    fresh.settings_path = path.string();
    int v = 0;
    gx::load_pc_settings(fresh, v);
    CHECK(!fresh.discord_presence);
    off.discord_presence = true;
    CHECK(gx::save_pc_settings(off, 35));
    gx::RenderOptions again;
    again.settings_path = path.string();
    gx::load_pc_settings(again, v);
    CHECK(again.discord_presence);
    CHECK(gx::save_pc_settings(options, 35));
  }

  CHECK(options.efb_scale == 2);
  CHECK(!options.fod_reflections);
  CHECK(options.api == gx::RenderApi::D3D11);                       // after both multi-word lines
  CHECK(options.audio_mode == 1 && options.audio_buffer_ms == 17);
  CHECK(options.audio_asio_driver.empty() && options.audio_asio_buffer == 0);   // files without the ASIO keys
  CHECK(slippi::online::config().delay == 2);
  {
    // The old manual online value wins over the offline values, regardless of order.
    const auto delay_path = path.parent_path() / "delay-migration.ini";
    const std::string cases[] = {
      "offline_delay 1\nonlinedelay 4\n",
      "onlinedelay 4\noffline_delay 1\n",
      "offline_delay_frames 3\nonlinedelay 6\noffline_delay 1\nonlinedelayauto 1\n",
      "onlinedelay 6\noffline_delay 1\nonlinedelayauto 1\noffline_delay_frames 3\n",
      "offline_delay 1\noffline_delay_frames 99\n",
      "offline_delay_frames 7\nonlinedelayauto 0\nonlinedelay 1\n",
      "onlinedelay 0\nonlinedelayauto 0\n",
      "onlinedelay 99999999999999999999\n"
    };
    const int expected[] = {4, 4, 2, 2, 2, 1, 2, 2};
    for (size_t i = 0; i < std::size(cases); ++i) {
      { std::ofstream f(delay_path); f << cases[i]; }
      gx::RenderOptions migrated;
      migrated.settings_path = delay_path.string();
      gx::load_pc_settings(migrated, volume);
      CHECK(slippi::online::config().delay == expected[i]);
      CHECK(gx::save_pc_settings(migrated, volume));
      slippi::online::config().delay = 8;
      gx::load_pc_settings(migrated, volume);
      CHECK(slippi::online::config().delay == expected[i]);
    }
    fs::remove(delay_path);
    gx::load_pc_settings(reloaded, volume);
  }
  CHECK(host::g_key_bindings.vk[(int)host::BindAction::A] == 88);
  CHECK(host::g_port_sources[0].kind == host::DeviceKind::XInputPad && host::g_port_sources[0].index == 0);
  CHECK(host::g_port_sources[1].kind == host::DeviceKind::HidPad && host::g_port_sources[1].index == 0);
  CHECK(host::g_port_device_names[1] == "GRAM_Slim");
  const auto off = gx::texture_replacements::disabled_sources();
  CHECK(std::find(off.begin(), off.end(), "HD Textures Pack") != off.end());

  // A file from before the in-game overlay was removed: its keys load silently, the settings around
  // them still read, and a save no longer writes them.
  {
    static const char* const removed[] = {"autoopenoverlay", "settingsreminder", "skin_online_notice", "legacymenu",
                                          "legacymenustyle", "menusounds", "menucustom", "menucolor", "overlaystyle",
                                          "settingstransparency", "overlaypalette0", "overlaypalette6"};
    { std::ofstream f(path);
      f << "showfps 1\nautoopenoverlay 1\nsettingsreminder 1\nskin_online_notice 0\nlegacymenu 1\n"
           "legacymenustyle 6\nmenusounds 1\nmenucustom 1\nmenucolor 0.1 0.2 0.3\noverlaystyle 5\n"
           "settingstransparency 40\noverlaypalette0 2\noverlaypalette6 1\nshowping 0\n"; }
    gx::RenderOptions old;
    old.settings_path = path.string();
    gx::load_pc_settings(old, volume);
    CHECK(old.show_fps && !old.show_ping);
    CHECK(gx::save_pc_settings(old, volume));
    const std::string written = read_text(path);
    for (const char* key : removed) CHECK(!has_key_line(written, key));
    CHECK(has_key_line(written, "showfps") && has_key_line(written, "showping"));
  }

  // A legacy Ping choice is held once a second. Either key order preserves Live and Off.
  {
    gx::RenderOptions ping;
    ping.settings_path = path.string();
    { std::ofstream f(path); f << "liveping 1\nshowping 1\n"; }
    gx::load_pc_settings(ping, volume);
    CHECK(ping.show_ping && ping.live_ping);
    CHECK(gx::save_pc_settings(ping, volume));
    ping = gx::RenderOptions{};
    ping.settings_path = path.string();
    gx::load_pc_settings(ping, volume);
    CHECK(ping.show_ping && ping.live_ping);
    { std::ofstream f(path); f << "showping 1\n"; }
    gx::load_pc_settings(ping, volume);
    CHECK(ping.show_ping && !ping.live_ping);
    { std::ofstream f(path); f << "showping 0\nliveping 1\n"; }
    gx::load_pc_settings(ping, volume);
    CHECK(!ping.show_ping && ping.live_ping);
  }

  // Legacy emblem settings and the new Hidden mode share the same damage-percent row.
  {
    gx::RenderOptions damage;
    damage.settings_path = path.string();
    gx::set_hud_scales(120, 85, false);
    const uint32_t scales = 120u | (85u << 8);
    { std::ofstream f(path); f << "hide_hud_emblems 1\n"; }
    gx::load_pc_settings(damage, volume);
    CHECK(damage.hide_hud_emblems && !damage.hide_percents && gx::hud_scales_packed() == scales);
    { std::ofstream f(path); f << "hide_percents 1\nhide_hud_emblems 1\n"; }
    gx::load_pc_settings(damage, volume);
    CHECK(!damage.hide_hud_emblems && damage.hide_percents && gx::hud_scales_packed() == (scales | (1u << 16)));
    CHECK(gx::save_pc_settings(damage, volume));
    gx::load_pc_settings(damage, volume);
    CHECK(!damage.hide_hud_emblems && damage.hide_percents);
    { std::ofstream f(path); f << "volume 50\n"; }
    gx::load_pc_settings(damage, volume);
    CHECK(!damage.hide_hud_emblems && !damage.hide_percents && gx::hud_scales_packed() == scales);
    gx::set_hud_scales(100, 100, false);
  }

  { std::ofstream f(path); f << "cpu_20xx 0\n"; }
  gx::load_pc_settings(options, volume);

  std::error_code ec;
  fs::remove(path, ec);
  // The Lossless adapter lag test arms one launch. 0.9.62's switch stayed on, so every launch after
  // it booted to an FFA character select that rumbled and turned the picture black and white on X/A.
  {
    const fs::path diagnostic_path = test_dir() / "melee_unlocked_settings_lagtest_test.ini";
    { std::ofstream f(diagnostic_path); f << "losslesslagtest 1\nfps 144\n"; }
    gx::RenderOptions o;
    o.settings_path = diagnostic_path.string();
    o.lossless_lag_test = true;
    int vol = 100;
    gx::load_pc_settings(o, vol);
    CHECK(!o.lossless_lag_test && o.fps_cap == 144);   // the old always-on switch is read as off
    o.lossless_lag_test = true;                        // the player arms the next launch
    CHECK(gx::save_pc_settings(o, vol));
    const std::string armed = read_text(diagnostic_path);
    CHECK(!has_key_line(armed, "losslesslagtest") && armed.find("\nlagtestnext 1\n") != std::string::npos);
    gx::RenderOptions next;
    next.settings_path = diagnostic_path.string();
    gx::load_pc_settings(next, vol);
    CHECK(next.lossless_lag_test && next.fps_cap == 144);
    CHECK(gx::consume_lag_test_launch(diagnostic_path.string()));   // that launch clears it
    const std::string consumed = read_text(diagnostic_path);
    CHECK(consumed.find("\nlagtestnext 0\n") != std::string::npos && consumed.find("lagtestnext 1") == std::string::npos);
    CHECK(consumed.size() == armed.size());   // nothing else in the file changed
    gx::RenderOptions after;
    after.settings_path = diagnostic_path.string();
    gx::load_pc_settings(after, vol);
    CHECK(!after.lossless_lag_test && after.fps_cap == 144);   // the launch after the test is normal
    fs::remove(diagnostic_path, ec);
  }

  // Settings audit (0.8.5): Video and Overlays were regrouped (one Display choice, one Widescreen
  // choice, an Advanced group on each) and 20XX TE's screen rumble and input display were linked with
  // ours, all with the settings file's keys unchanged. A file in 0.8.1's format loads the same values,
  // saving writes every key it had (but those of removed features: pathtracing, rayreconstruction,
  // labview, labskipscene),
  // and the two new keys (the Advanced groups) default to closed.
  {
    const fs::path old_path = test_dir() / "melee_unlocked_settings_081_test.ini";
    {
      std::ofstream f(old_path);
      f << "fps 144\nscale 3\nfullscreen 1\nexclusivefullscreen 0\nvsync 0\nwidescreen 0\n"
           "fodreflections 0\ntruewidescreen 1\ntruewsaspect 1\naspect 4\nwindow 1440x1080\nvolume 80\n"
           "performance 1\nshowfps 1\nshowvram 0\nshowping 1\n"
           "pathtracing 1\nrayreconstruction 1\ninputoverlay 1\ninputoverlayports 3\nlabview 1\nlabskipscene 0\n"
           "noscreenshake 1\noverlaystyle 3\n";
    }
    gx::RenderOptions o;
    o.settings_path = old_path.string();
    int vol = 0;
    gx::load_pc_settings(o, vol);
    CHECK(o.fps_cap == 144 && o.efb_scale == 3 && o.fullscreen && !o.exclusive_fullscreen && !o.vsync);
    CHECK(o.aspect == gx::AspectMode::Wide16_10 && !o.fod_reflections);
    CHECK(o.window_pinned && o.window_w == 1440 && o.window_h == 1080 && vol == 80);
    CHECK(o.performance_overlay && o.show_fps && o.show_ping);
    CHECK(o.input_overlay && o.input_overlay_ports == 3);
    CHECK(gecko::option_no_screen_shake);
    CHECK(gx::save_pc_settings(o, vol));
    const std::string written = read_text(old_path);
    for (const char* key : {"fps", "scale", "fullscreen", "exclusivefullscreen", "vsync", "fodreflections",
                            "aspect_ratio", "window", "volume", "performance", "showfps", "showvram",
                            "showping",
                            "inputoverlay", "inputoverlayports",
                            "noscreenshake"})
      CHECK(has_key_line(written, key));
    CHECK(!has_key_line(written, "overlaystyle"));   // the removed overlay's look: not written again
    for (const char* key : {"widescreen", "truewidescreen", "truewsaspect", "aspect"})
      CHECK(!has_key_line(written, key));
    CHECK(written.find("\nadvancedvideo 0\n") != std::string::npos);
    CHECK(written.find("\nadvancedoverlays 0\n") != std::string::npos);
    gx::RenderOptions again;
    again.settings_path = old_path.string();
    gx::load_pc_settings(again, vol);
    CHECK(again.fullscreen == o.fullscreen && again.exclusive_fullscreen == o.exclusive_fullscreen &&
          again.aspect == o.aspect);
    CHECK(again.input_overlay == o.input_overlay && again.fod_reflections == o.fod_reflections &&
          again.hide_percents == o.hide_percents);
    std::error_code ec;
    fs::remove(old_path, ec);
  }
  // A file with both legacy choices on still loads as exclusive fullscreen and native 16:9.
  {
    const fs::path pair_path = test_dir() / "melee_unlocked_settings_pairs_test.ini";
    { std::ofstream f(pair_path); f << "fullscreen 1\nexclusivefullscreen 1\nwidescreen 1\ntruewidescreen 1\n"; }
    gx::RenderOptions o;
    o.settings_path = pair_path.string();
    int vol = 0;
    gx::load_pc_settings(o, vol);
    CHECK(o.exclusive_fullscreen && !o.fullscreen);
    CHECK(o.aspect == gx::AspectMode::Wide16_9);
    CHECK(gx::selected_aspect(o, 1920, 1080) == 16.0f / 9.0f);
    std::error_code ec;
    fs::remove(pair_path, ec);
  }
  // A transient DXGI refusal must not make the next unrelated settings save turn exclusive off.
  // Both renderers use this session state for the fallback window and Present's tearing flag.
  {
    const fs::path display_path = test_dir() / "melee_unlocked_exclusive_retry_test.ini";
    gx::RenderOptions requested;
    requested.settings_path = display_path.string();
    requested.exclusive_fullscreen = true;
    requested.fullscreen = false;
    gx::FullscreenState actual;
    CHECK(!actual.enter_exclusive([] { return false; }));   // Windows refuses this attempt
    CHECK(!actual.exclusive_active && actual.borderless(requested));
    requested.show_fps = true;   // saving an unrelated change while using the fallback
    CHECK(gx::save_pc_settings(requested, 80));
    gx::RenderOptions next_launch;
    next_launch.settings_path = display_path.string();
    int vol = 0;
    gx::load_pc_settings(next_launch, vol);
    CHECK(next_launch.exclusive_fullscreen && !next_launch.fullscreen && next_launch.show_fps);
    CHECK(actual.enter_exclusive([] { return true; }));   // a later activation/relaunch can retry
    CHECK(actual.exclusive_active && !actual.borderless(next_launch));
    CHECK(!actual.enter_exclusive([] { return false; }));
    CHECK(actual.borderless(next_launch));   // another refusal still preserves the user's choice
    CHECK(next_launch.exclusive_fullscreen && !next_launch.fullscreen);
    next_launch.exclusive_fullscreen = false;   // an explicit Window choice takes effect
    CHECK(!actual.borderless(next_launch));
    next_launch.fullscreen = true;
    CHECK(actual.borderless(next_launch));
    next_launch.fullscreen = false;
    next_launch.exclusive_fullscreen = true;
    CHECK(actual.borderless(next_launch, true));   // D3D12 defers a mid-session request until launch
    std::error_code ec;
    fs::remove(display_path, ec);
  }
  // A saved Slippi switch migrates to the native 16:9 choice.
  {
    const fs::path ws_path = test_dir() / "melee_unlocked_settings_slippi_ws_test.ini";
    { std::ofstream f(ws_path); f << "widescreen 1\ntruewidescreen 0\ntruewsaspect 1\ntruewsfit 1\n"; }
    gx::RenderOptions o;
    o.settings_path = ws_path.string();
    int vol = 0;
    gx::load_pc_settings(o, vol);
    CHECK(o.aspect == gx::AspectMode::Wide16_9);
    CHECK(gx::save_pc_settings(o, vol));
    const std::string saved = read_text(ws_path);
    CHECK(saved.find("\naspect_ratio 2\n") != std::string::npos);
    for (const char* key : {"widescreen", "truewidescreen", "truewsaspect", "truewsfit"})
      CHECK(!has_key_line(saved, key));
    std::error_code ec;
    fs::remove(ws_path, ec);
  }
  // The Advanced groups remember being opened, and a file without their keys reads as closed again.
  {
    const fs::path adv_path = test_dir() / "melee_unlocked_settings_advanced_test.ini";
    { std::ofstream f(adv_path); f << "advancedvideo 1\nadvancedoverlays 0\n"; }
    gx::RenderOptions o;
    o.settings_path = adv_path.string();
    int vol = 0;
    gx::load_pc_settings(o, vol);
    CHECK(gx::save_pc_settings(o, vol));
    std::string written = read_text(adv_path);
    CHECK(written.find("\nadvancedvideo 1\n") != std::string::npos);
    CHECK(written.find("\nadvancedoverlays 0\n") != std::string::npos);
    { std::ofstream f(adv_path); f << "advancedoverlays 1\n"; }
    gx::load_pc_settings(o, vol);
    CHECK(gx::save_pc_settings(o, vol));
    written = read_text(adv_path);
    CHECK(written.find("\nadvancedvideo 0\n") != std::string::npos);
    CHECK(written.find("\nadvancedoverlays 1\n") != std::string::npos);
    std::error_code ec;
    fs::remove(adv_path, ec);
  }
  // Reloading preferences replaces the texture-pack choice list rather than doubling it.
  {
    const fs::path path = test_dir() / "melee_texture_reload_test.ini";
    { std::ofstream out(path); out << "texpackoff HD Textures\ntexpackoff HD Textures\n"; }
    gx::RenderOptions o;
    o.settings_path = path.string();
    int volume = 0;
    for (int i = 0; i < 4; ++i) {
      gx::load_pc_settings(o, volume);
      CHECK(gx::texture_replacements::disabled_sources() == std::vector<std::string>{"HD Textures"});
      CHECK(gx::save_pc_settings(o, volume));
    }
    { std::ofstream out(path); out << "volume 0\n"; }
    gx::load_pc_settings(o, volume);
    CHECK(gx::texture_replacements::disabled_sources().empty());
    std::error_code ec;
    fs::remove(path, ec);
  }
  // Trigger values per family: saved only when changed, read back, clamped; a file without them
  // leaves every trigger at Full (255) and saving writes no trigger line.
  {
    const fs::path trig_path = test_dir() / "melee_unlocked_settings_trigger_test.ini";
    { std::ofstream f(trig_path); f << "trigger_switch_l 100\ntrigger_xbox_r 999\n"; }
    gx::RenderOptions o;
    o.settings_path = trig_path.string();
    int vol = 0;
    gx::load_pc_settings(o, vol);
    CHECK(host::g_deadzones[(size_t)host::PadFamily::Switch].trig_l == 100);
    CHECK(host::g_deadzones[(size_t)host::PadFamily::Switch].trig_r == 255);
    CHECK(host::g_deadzones[(size_t)host::PadFamily::Xbox].trig_r == 255);   // clamped
    CHECK(gx::save_pc_settings(o, vol));
    host::g_deadzones[(size_t)host::PadFamily::Switch].trig_l = 255;
    gx::RenderOptions again;
    again.settings_path = trig_path.string();
    gx::load_pc_settings(again, vol);
    CHECK(host::g_deadzones[(size_t)host::PadFamily::Switch].trig_l == 100);
    host::g_deadzones[(size_t)host::PadFamily::Switch].trig_l = 255;
    CHECK(gx::save_pc_settings(again, vol));
    std::string text;
    { std::ifstream f(trig_path); text.assign(std::istreambuf_iterator<char>(f), {}); }
    CHECK(text.find("trigger_") == std::string::npos);
    std::error_code ec;
    fs::remove(trig_path, ec);
  }
  // Stick radius per family: saved only when below 100, read back, clamped to 50..100, and applied
  // as a plain scale that leaves a stick at 100 untouched.
  {
    const fs::path radius_path = test_dir() / "melee_unlocked_settings_radius_test.ini";
    { std::ofstream f(radius_path); f << "radius_xbox_main 80\nradius_switch_c 10\n"; }
    gx::RenderOptions o;
    o.settings_path = radius_path.string();
    int vol = 0;
    gx::load_pc_settings(o, vol);
    host::Deadzone& xbox = host::g_deadzones[(size_t)host::PadFamily::Xbox];
    host::Deadzone& sw = host::g_deadzones[(size_t)host::PadFamily::Switch];
    CHECK(xbox.radius_main == 80);
    CHECK(xbox.radius_c == 100);
    CHECK(sw.radius_c == 50);   // clamped
    int8_t x = 127, y = -127;
    host::apply_stick_radius(xbox, x, y, false);
    CHECK(x == 102 && y == -102);
    x = 127; y = -64;
    host::apply_stick_radius(xbox, x, y, true);   // the C-stick is at 100: untouched
    CHECK(x == 127 && y == -64);
    CHECK(gx::save_pc_settings(o, vol));
    xbox.radius_main = 100; sw.radius_c = 100;
    gx::RenderOptions again;
    again.settings_path = radius_path.string();
    gx::load_pc_settings(again, vol);
    CHECK(xbox.radius_main == 80 && sw.radius_c == 50);
    xbox.radius_main = 100; sw.radius_c = 100;
    CHECK(gx::save_pc_settings(again, vol));
    std::string text;
    { std::ifstream f(radius_path); text.assign(std::istreambuf_iterator<char>(f), {}); }
    CHECK(text.find("radius_") == std::string::npos);
    std::error_code ec;
    fs::remove(radius_path, ec);
  }
  // Per-binding levels: read beside their bindings, clamped, saved only when set; a file without
  // them leaves every binding at its default and saving writes no level line.
  {
    const fs::path level_path = test_dir() / "melee_unlocked_settings_level_test.ini";
    const int L = (int)host::BindAction::L, R = (int)host::BindAction::R, Z = (int)host::BindAction::Z, A = (int)host::BindAction::A;
    // A file from before L and R were split: a leveled L was "press the trigger this deep", which is L analog now.
    const int LA = (int)host::BindAction::LAnalog;
    { std::ofstream f(level_path);
      f << "ds40_Z 2048\nds40_Z_level 120\nkey_L_level 90\nswpro2_R_level 999\nhid1_L_level 70\npad3_A_level 150\ngc0_R_level -4\n"; }
    gx::RenderOptions o;
    o.settings_path = level_path.string();
    int vol = 0;
    gx::load_pc_settings(o, vol);
    CHECK(host::g_ds4_bindings[0].mask[Z] == 2048 && host::g_ds4_bindings[0].level[Z] == 120);
    CHECK(host::g_key_bindings.level[LA] == 90 && host::g_key_bindings.level[L] == 0 && host::g_key_bindings.level[R] == 0);
    CHECK(host::g_swpro_bindings[2].level[R] == 255 && host::g_gc_bindings[0].level[R] == 0);   // clamped
    CHECK(host::g_hid_bindings[1].level[LA] == 70 && host::g_pad_bindings[3].level[A] == 150);
    CHECK(gx::save_pc_settings(o, vol));
    host::g_key_bindings.level[LA] = 0; host::g_ds4_bindings[0].level[Z] = 0;
    gx::RenderOptions again;
    again.settings_path = level_path.string();
    gx::load_pc_settings(again, vol);
    CHECK(host::g_key_bindings.level[LA] == 90 && host::g_ds4_bindings[0].level[Z] == 120);
    CHECK(host::g_ds4_bindings[0].mask[Z] == 2048);                     // the binding itself is untouched
    const std::string written = read_text(level_path);
    CHECK(written.find("\nkey_LAnalog_level 90\n") != std::string::npos && written.find("\nds40_Z_level 120\n") != std::string::npos);
    CHECK(written.find("\nhid1_LAnalog_level 70\n") != std::string::npos && written.find("\ngc0_R_level") == std::string::npos);
    { std::ofstream f(level_path); f << "volume 50\n"; }
    gx::load_pc_settings(again, vol);
    CHECK(host::g_key_bindings.level[L] == 0 && host::g_ds4_bindings[0].level[Z] == 0 &&
          host::g_swpro_bindings[2].level[R] == 0 && host::g_hid_bindings[1].level[L] == 0 && host::g_pad_bindings[3].level[A] == 0);
    CHECK(gx::save_pc_settings(again, vol));
    CHECK(read_text(level_path).find("_level ") == std::string::npos);
    std::error_code ec;
    fs::remove(level_path, ec);
  }
  // HID axis choices and stick inversion survive a settings round trip.
  {
    const fs::path invert_path = test_dir() / "melee_unlocked_settings_hid_invert_test.ini";
    { std::ofstream f(invert_path); f << "hid2_axes -1 -1 3 -1 2 5\nhid2_invert 5\n"; }
    gx::RenderOptions o;
    o.settings_path = invert_path.string();
    int vol = 0;
    gx::load_pc_settings(o, vol);
    auto roles = host::kHidAutomaticAxes;
    roles[host::HID_ROLE_CSTICK_X] = 3;
    roles[host::HID_ROLE_TRIGGER_L] = 2;
    roles[host::HID_ROLE_TRIGGER_R] = 5;
    CHECK(host::hidpad_axis_roles(2) == roles);
    CHECK(host::g_hid_stick_invert[2].load() == 5);
    CHECK(gx::save_pc_settings(o, vol));
    const std::string saved = read_text(invert_path);
    CHECK(saved.find("\nhid2_invert 5\n") != std::string::npos);
    CHECK(saved.find("\nhid2_axes -1 -1 3 -1 2 5\n") != std::string::npos);
    host::hidpad_set_axis_roles(2, host::kHidAutomaticAxes);
    host::g_hid_stick_invert[2].store(0);
    gx::RenderOptions again;
    again.settings_path = invert_path.string();
    gx::load_pc_settings(again, vol);
    CHECK(host::hidpad_axis_roles(2) == roles && host::hidpad_axis_roles(0) == host::kHidAutomaticAxes);
    CHECK(host::g_hid_stick_invert[2].load() == 5 && host::g_hid_stick_invert[0].load() == 0);
    { std::ofstream f(invert_path); f << "volume 50\n"; }
    gx::load_pc_settings(again, vol);
    CHECK(host::hidpad_axis_roles(2) == host::kHidAutomaticAxes && host::g_hid_stick_invert[2].load() == 0);
    std::error_code ec;
    fs::remove(invert_path, ec);
  }
  // Audio mode 3 (ASIO) with its driver name (spaces) and buffer round-trips; out-of-range modes clamp.
  {
    const fs::path asio_path = test_dir() / "melee_unlocked_settings_asio_test.ini";
    { std::ofstream f(asio_path); f << "audio_mode 3\naudio_asio_driver MOTU M Series\naudio_asio_buffer 64\n"; }
    gx::RenderOptions o;
    o.settings_path = asio_path.string();
    int vol = 0;
    gx::load_pc_settings(o, vol);
    CHECK(o.audio_mode == 3 && o.audio_asio_driver == "MOTU M Series" && o.audio_asio_buffer == 64);
    CHECK(gx::save_pc_settings(o, vol));
    gx::RenderOptions again;
    again.settings_path = asio_path.string();
    gx::load_pc_settings(again, vol);
    CHECK(again.audio_mode == 3 && again.audio_asio_driver == "MOTU M Series" && again.audio_asio_buffer == 64);
    { std::ofstream f(asio_path); f << "audio_mode 7\n"; }
    gx::RenderOptions high;
    high.settings_path = asio_path.string();
    gx::load_pc_settings(high, vol);
    CHECK(high.audio_mode == 3);
    std::error_code ec;
    fs::remove(asio_path, ec);
  }

  // Each mode keeps its Windows endpoint and ASIO preference independently. Opening a
  // missing driver later must not erase the requested driver or the selected buffer.
  {
    const fs::path path = test_dir() /
      ("melee_audio_choice_" + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()) + ".ini");
    const int choices[] = {0, 64, 96, 128, 192, 256, 384, 512};
    const std::string endpoint = "{0.0.0.00000000}.{12345678-1234-1234-1234-123456789abc}";
    const std::string driver = "Unavailable Test ASIO Driver";
    int volume = 0;
    for (int mode = 0; mode < 4; ++mode) for (int buffer : choices) {
      { std::ofstream out(path); out << "audio_mode " << mode << "\naudio_buffer_ms 17\naudio_device "
        << endpoint << "\naudio_asio_driver " << driver << "\naudio_asio_buffer " << buffer << "\nvolume 0\n"; }
      gx::RenderOptions first;
      first.settings_path = path.string();
      gx::load_pc_settings(first, volume);
      CHECK(first.audio_mode == mode && first.audio_buffer_ms == 17);
      CHECK(first.audio_device == endpoint && first.audio_asio_driver == driver && first.audio_asio_buffer == buffer);
      CHECK(gx::save_pc_settings(first, volume));
      gx::RenderOptions restarted;
      restarted.settings_path = path.string();
      gx::load_pc_settings(restarted, volume);
      CHECK(restarted.audio_mode == mode && restarted.audio_buffer_ms == 17);
      CHECK(restarted.audio_device == endpoint && restarted.audio_asio_driver == driver && restarted.audio_asio_buffer == buffer);
    }
    const int requested_buffers[] = {-4, 1, 0, 33, 2049};
    const int expected_buffers[] = {32, 32, 0, 33, 2048};
    for (size_t i = 0; i < sizeof(requested_buffers) / sizeof(requested_buffers[0]); ++i) {
      { std::ofstream out(path); out << "audio_asio_buffer " << requested_buffers[i] << "\n"; }
      gx::RenderOptions o;
      o.settings_path = path.string();
      gx::load_pc_settings(o, volume);
      CHECK(o.audio_asio_buffer == expected_buffers[i]);
    }
    { std::ofstream out(path); out << "audio_mode -1\naudio_asio_buffer nonsense\naudio_asio_driver "
                                  << driver << "\naudio_buffer_ms 23\n"; }
    gx::RenderOptions malformed;
    malformed.settings_path = path.string();
    gx::load_pc_settings(malformed, volume);
    CHECK(malformed.audio_mode == 0 && malformed.audio_asio_buffer == 0);
    CHECK(malformed.audio_asio_driver == driver && malformed.audio_buffer_ms == 23);
    std::error_code ec;
    fs::remove(path, ec);
  }

  // "20XX CPUs" (Game tab) round-trips as cpu_20xx on both the option and the host's atomic, a file
  // without the key reads as off, and a file from when it was 20XX TE's word 2 bit 0x800000 turns the
  // option on once: the bit itself is cleared, not saved again, and the other TE bits stay.
  {
    const fs::path cpu_path = test_dir() / "melee_unlocked_settings_cpu20xx_test.ini";
    int vol = 0;
    gx::RenderOptions o;
    o.settings_path = cpu_path.string();
    { std::ofstream f(cpu_path); f << "cpu_20xx 1\n"; }
    gx::load_pc_settings(o, vol);
    CHECK(o.cpu_20xx && gx::RenderOptions::live_cpu_20xx());
    CHECK(gx::save_pc_settings(o, vol));
    CHECK(read_text(cpu_path).find("\ncpu_20xx 1\n") != std::string::npos);
    gx::RenderOptions again;
    again.settings_path = cpu_path.string();
    gx::load_pc_settings(again, vol);
    CHECK(again.cpu_20xx);
    { std::ofstream f(cpu_path); f << "volume 50\n"; }
    gx::load_pc_settings(o, vol);
    CHECK(!o.cpu_20xx && !gx::RenderOptions::live_cpu_20xx());
    { std::ofstream f(cpu_path); f << "cpu_20xx 1\n"; }
    gx::load_pc_settings(o, vol);
    CHECK(o.cpu_20xx && gx::RenderOptions::live_cpu_20xx());
    CHECK(gx::save_pc_settings(o, vol));
    const std::string written = read_text(cpu_path);
    CHECK(written.find("\ncpu_20xx 1\n") != std::string::npos);
    gx::RenderOptions migrated;
    migrated.settings_path = cpu_path.string();
    gx::load_pc_settings(migrated, vol);
    CHECK(migrated.cpu_20xx);
    { std::ofstream f(cpu_path); f << "cpu_20xx 0\n"; }
    gx::load_pc_settings(o, vol);
    CHECK(!o.cpu_20xx && !gx::RenderOptions::live_cpu_20xx());
    std::error_code ec;
    fs::remove(cpu_path, ec);
  }

  {
    // A saved PlayStation layout survives the start: the settings are read before the window is
    // made, and making it used to put the default DualSense buttons back over them.
    const fs::path ds = test_dir() / "mu_settings_ds4_test.ini";
    { std::ofstream f(ds); f << "ds40_A " << host::DS4_SQUARE << "\n"; }
    gx::RenderOptions o; o.settings_path = ds.string(); int vol = 70;
    gx::load_pc_settings(o, vol);
    CHECK(host::g_ds4_bindings[0].mask[(int)host::BindAction::A] == host::DS4_SQUARE);
    host::ds4_bindings_defaults();   // what creating the window does
    CHECK(host::g_ds4_bindings[0].mask[(int)host::BindAction::A] == host::DS4_SQUARE);
    CHECK(host::g_ds4_bindings[1].mask[(int)host::BindAction::A] == host::DS4_CROSS);   // the others keep the defaults
    std::error_code ec; fs::remove(ds, ec);
  }

  // Restrictions are not settings. Saving volume/video in a vanilla listing must keep
  // the training choices and input assist for the next normal launch.
  {
    const auto vanilla_path = test_dir() / "mu_settings_vanilla_listing_test.ini";
    {
      std::ofstream f(vanilla_path);
      f << "cpu_20xx 1\ncpu_tech 5\nautolcancel 1\n";
    }
    gx::RenderOptions o; o.settings_path = vanilla_path.string(); int vol = 70;
    host::gameplay::vanilla_only_session = true;
    gx::load_pc_settings(o, vol);
    CHECK(!gx::RenderOptions::mod_features_available());
    CHECK(o.cpu_20xx && o.cpu_tech == 5 && lcancel::automatic_enabled());
    CHECK(gx::save_pc_settings(o, 35));
    gx::load_pc_settings(o, vol);
    CHECK(host::gameplay::vanilla_only() && !gx::RenderOptions::mod_features_available());
    host::gameplay::vanilla_only_session = false;
    gx::load_pc_settings(o, vol);
    CHECK(gx::RenderOptions::mod_features_available() && vol == 35);
    CHECK(o.cpu_20xx && o.cpu_tech == 5);
    CHECK(lcancel::automatic_enabled());
    fs::remove(vanilla_path);
  }
  {
    // A file saved while the retired named-player AI played: the Practice CPU on with a pro preset
    // (0x80 | pro), a slot holding the replay takeover's 0xFF, and the "Stronger Pro AI" key. It loads
    // as the default preset (still on, the Training tools kept), and the next save drops the old key.
    const auto pro_path = test_dir() / "pro-preset.ini";
    MuPcConfig pro;
    mu_pc_defaults(&pro);
    pro.enabled = 1;
    pro.preset = 0x82;
    pro.aggression = 3;
    pro.tools = MU_PC_TOOL_DPAD;
    MuPcConfig takeover = pro;
    takeover.preset = 0xFF;
    {
      std::ofstream f(pro_path);
      f << "practicecpu " << practice_cpu::to_text(pro) << "\npracticecpuslot1 " << practice_cpu::to_text(takeover)
        << "\nproaistronger 1\n";
    }
    gx::RenderOptions o; o.settings_path = pro_path.string(); int vol = 70;
    gx::load_pc_settings(o, vol);
    MuPcConfig balanced;
    mu_pc_preset(0, &balanced);
    const MuPcConfig now = practice_cpu::config();
    CHECK(now.preset == 1 && now.enabled == 1 && now.tools == MU_PC_TOOL_DPAD);
    CHECK(now.aggression == balanced.aggression);
    MuPcConfig slot{};
    CHECK(practice_cpu::slot(0, slot) && slot.preset == 1 && slot.enabled == 1);
    CHECK(gx::save_pc_settings(o, vol));
    const std::string saved = read_text(pro_path);
    CHECK(!has_key_line(saved, "proaistronger"));
    CHECK(saved.find("practicecpu " + practice_cpu::to_text(now)) != std::string::npos);
    fs::remove(pro_path);
  }
  {
    using Json = nlohmann::ordered_json;
    using gx::settings_interface::edit_window;
    using gx::settings_interface::window_description;
    const auto path = test_dir() / "window-round-trip.ini";
    std::ofstream(path) << "future_preference keep this value\n";
    gx::RenderOptions options;
    options.settings_path = path.string();
    int volume = 70;
    gx::load_pc_settings(options, volume);
    const std::vector<std::pair<std::string, Json>> edits = {
      {"vsync", true}, {"aspect_ratio", 5}, {"truewscustomw", 23}, {"volume", 43},
      {"shield_colorp1", "#3388FF"},
      {"rumble2", true}, {"stick_modifier_percent", 61},
      {"blockcode1", "TEST#123"},
    };
    std::string error;
    for (const auto& [id, value] : edits) CHECK(edit_window(options, id, value, error));
    CHECK(error.empty());
    CHECK(retry_write(options));
    CHECK(read_text(path).find("future_preference keep this value") != std::string::npos);

    gx::RenderOptions reopened;
    reopened.settings_path = path.string();
    gx::load_pc_settings(reopened, volume);
    const Json view = window_description(reopened);
    for (const auto& [id, value] : edits) {
      const auto& rows = view["settings"];
      const auto row = std::find_if(rows.begin(), rows.end(), [&](const Json& entry) { return entry["id"] == id; });
      CHECK(row != rows.end() && (*row)["value"] == value);
    }
    CHECK(edit_window(reopened, "stick_modifier_percent", 50, error));
    CHECK(retry_write(reopened));
    gx::RenderOptions cleared;
    cleared.settings_path = path.string();
    gx::load_pc_settings(cleared, volume);
    CHECK(host::g_stick_modifier_percent == 50);
  }
  {
    const auto path = test_dir() / "shield-color-round-trip.ini";
    std::ofstream(path) << "shield_colorp1 4DE6E6\nshield_colorp2 -\n"
                          "shield_colorp3 12aB03\nshield_color_online PORT\n";
    gx::RenderOptions options;
    options.settings_path = path.string();
    int volume = 70;
    gx::load_pc_settings(options, volume);
    CHECK(options.shield_color[0] == 0x14DE6E6u);
    CHECK(options.shield_color[1] == 0);
    CHECK(options.shield_color[2] == 0x112AB03u);
    CHECK(options.shield_color[3] == 0);
    CHECK(options.shield_color_online == gx::kShieldPortColor);

    gx::set_shield_colors(options.shield_color, options.shield_color_online);
    CHECK(gx::settings_store::css_shield_color(2, UINT32_MAX) == 0x112AB03u);
    CHECK(gx::settings_store::css_shield_color(1, 0x1000000u) == 0x1000000u);
    CHECK(gx::settings_store::css_shield_color(4, 0x101FF80u) == 0x101FF80u);
    CHECK(gx::settings_store::collect_game_changes(options));
    CHECK(retry_write(options));
    const std::string saved = read_text(path);
    CHECK(saved.find("shield_colorp2 000000\n") != std::string::npos);
    CHECK(saved.find("shield_color_online 01FF80\n") != std::string::npos);

    gx::RenderOptions reopened;
    reopened.settings_path = path.string();
    gx::load_pc_settings(reopened, volume);
    CHECK(reopened.shield_color[0] == 0x14DE6E6u);
    CHECK(reopened.shield_color[1] == 0x1000000u);
    CHECK(reopened.shield_color[2] == 0x112AB03u);
    CHECK(reopened.shield_color_online == 0x101FF80u);

    // Choosing Default online must override the legacy fallback to P1, even after restart.
    gx::set_shield_colors(reopened.shield_color, 0);
    CHECK(gx::settings_store::css_shield_color(4, UINT32_MAX) == 0x14DE6E6u);
    CHECK(gx::settings_store::css_shield_color(4, 0) == 0);
    CHECK(gx::settings_store::collect_game_changes(reopened));
    CHECK(retry_write(reopened));
    CHECK(read_text(path).find("shield_color_online PORT\n") != std::string::npos);
    CHECK(gx::settings_store::css_shield_color(0, UINT32_MAX) == 0x14DE6E6u);
  }
  {
    gx::RenderOptions options;
    options.settings_path = (test_dir() / "color-overlays.ini").string();
    { std::ofstream old(options.settings_path); old << "volume 70\n"; }
    int volume = 70;
    gx::load_pc_settings(options, volume);
    const int landing = MU_OVERLAY_SETTING_BASE + MU_OVERLAY_LCANCEL_SUCCESS;
    const int actionable = MU_OVERLAY_SETTING_BASE + MU_OVERLAY_ACTIONABLE;
    CHECK(gx::settings_store::display_menu_option(landing, -1) == 0);
    CHECK(gx::settings_store::display_menu_option(landing, 2) == 2);
    CHECK(gx::settings_store::display_menu_option(actionable, 6) == 6);
    CHECK(gx::settings_store::display_menu_option(actionable, 0, true) == 0);
    CHECK(gx::settings_store::display_menu_option(landing, MU_OVERLAY_COLOR_COUNT) == 2);
    CHECK(gx::settings_store::collect_game_changes(options));
    CHECK(gx::settings_store::write(options, true));
    gx::RenderOptions::live_color_overlays().store(0);
    gx::load_pc_settings(options, volume);
    CHECK(gx::settings_store::display_menu_option(landing, -1) == 2);
    CHECK(gx::settings_store::display_menu_option(actionable, -1) == 6);
    gx::RenderOptions::live_color_overlays().store(0);
  }
  if (g_failures == 0) std::printf("settings load: all checks passed\n");
  { std::error_code ec; fs::remove_all(test_dir(), ec); }
  return g_failures == 0 ? 0 : 1;
}
