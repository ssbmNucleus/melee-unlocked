// The settings store: port-settings.ini read into RenderOptions (and the host's own settings:
// bindings, deadzones, audio, online), written back from them, and what reading it applies. No UI.
// The settings window (pc_settings*.cpp, settings_page_*.cpp) is a view over these values: it edits them
// and saves through settings_store::write. Code: settings_file.cpp; the controller lines are
// settings_controls.cpp. The file is "key value" per line, the value to the end of the line; an
// unknown key is skipped, so an older file still loads and a newer one loads in an older version.
// SPDX-License-Identifier: GPL-2.0-or-later
#pragma once
#include "render_options.h"
#include <cstdint>
#include <functional>
#include <map>
#include <set>
#include <string>
#include <vector>

namespace gx {

// Read the file into options (and the host's settings); a missing key keeps its default.
void load_pc_settings(RenderOptions& options, int& volume);
// Keep a valid local preference and set any warning shown beside it in Settings.
void set_replay_folder(RenderOptions& options, const std::string& value);
// Whether a custom destination can be selected when starting the game.
bool replay_folder_available(const std::string& value);
// Why a replay folder cannot be saved (a network folder, not a full local path, a line break), or
// null. A folder on a drive that is not there right now is no problem: it is kept.
const char* replay_folder_problem(const std::string& value);
// Export a settings snapshot for round-trip validation.
bool save_pc_settings(const RenderOptions& options, int volume);
// The Lossless adapter lag test arms the next launch only: that launch sets the saved switch back
// off ("lagtestnext 0"), touching no other line of the file.
bool consume_lag_test_launch(const std::string& settings_path);

// "Faster sound effects" (Audio): shown since its timing was measured.
inline constexpr bool kShowFasterSoundEffects = true;

// The TE input display and the port's controller overlay share a switch.
void apply_practice_tools(RenderOptions& options);

namespace settings_store {

// Saved values that are no RenderOptions field: the panel edits them in place.
struct PanelValues {
  // The volume loaded from settings. The Audio tab runs only when it is being drawn, and ImGui runs a
  // tab's body only when it is the selected one, so saving from any other tab used to write whatever
  // that field happened to start as, which is zero. Players saw the volume set itself to 0 on a later
  // launch. 70 is what a game without a saved volume plays at (main.cpp). At 100, saving from the
  // launcher's Settings window before any volume was stored wrote 100, and the next game start was loud.
  int volume = 70;
  // The Advanced group at the bottom of Video ([0]) and Overlays ([1]): diagnostics and pack
  // making, out of the way of the everyday settings. Closed until the player opens it,
  // then remembered ("advancedvideo" and "advancedoverlays"; absent = closed).
  bool advanced_open[2] = {false, false};
  // The panel has saved which user Gecko codes are on (until then GeckoCodes.ini's own list is used).
  bool gecko_chosen = false;
  std::vector<std::string> gecko_saved_on;   // the player's own choice, kept through a lag test
  bool swpro_gc_picture = false;   // "Use GameCube controller picture" for Switch controllers
};
PanelValues& panel_values();

// Take a baseline before edits. Each save merges this process's changed keys
// into the current file under a cross-process lock, then replaces it atomically.
void begin_session(const RenderOptions& options);
// Save the one-time move of the old default renderer line to Vulkan (RenderOptions::backend_migrated).
bool record_backend_migration(RenderOptions& options);
// Save the startup probe result independently of the selected renderer.
bool record_vulkan_probe(RenderOptions& options, bool available);
// Try once to save under the cross-process lock. An unattended save also normalizes keys
// untouched by other writers since load. The caller keeps changes pending on failure.
// serialized, when given, runs after the values are copied and before the file is touched
// (settings_load_test changes Rank Display there).
bool write(const RenderOptions& options, bool automatic = false, const std::function<void()>& serialized = {});
const std::string& save_error();

// Called by the game after loading settings and opening audio, and before shutting audio down.
void start_live_audio(const std::string& path);
void stop_live_audio();

// One watcher session, initialized from the loaded INI. The background worker calls it
// on its timer. Tests drive the same poll directly after each fixture write.
std::function<void()> live_audio_poll(const std::string& path);

// The headless settings command uses the same parser and writer. Each map entry
// replaces all lines for that key. An empty vector removes those lines.
using Lines = std::map<std::string, std::vector<std::string>>;
Lines lines_by_key(const std::string& contents);
bool read_file(const std::string& path, std::string& contents);
std::string replace_lines(const std::string& contents, const Lines& changes);
bool edit_file(const std::string& path, const std::function<bool(const std::string&, Lines&)>& edit);
std::string decode_for_interface(RenderOptions& options, const std::string& contents);
std::string snapshot_for_interface(const RenderOptions& options);
std::string snapshot_for_window(const RenderOptions& options);
// The settings as they were before the file was first read, loaded over options: a later read of
// the file starts from these, so a key it lacks or leaves empty shows its default.
void load_defaults(RenderOptions& options);
// A complete snapshot applied in the settings window, from the defaults; the controller lines too
// when `controls`.
void load_window_edit(RenderOptions& options, const std::string& contents, bool controls = false);
// The settings window: when another program (the game) changed the file since this window last
// read or wrote it, take those changes into options, controller lines included. Keys in `keep` (the
// control being edited) and keys this window changed but has not saved yet are left alone and
// taken once they are free. Returns how many keys were taken.
size_t reload_window(RenderOptions& options, const std::set<std::string>& keep);

// Read (0xFF) or change a local Codes preference. Invalid ids return -1.
int display_menu_option(int id, int value, bool online = false, bool ranked = false);
uint32_t css_shield_color(int profile, uint32_t color);

// Take updates from the game and mod scans into options, returning true for player edits.
// A change made without player input sets automatic, which stays set until the save succeeds.
bool collect_game_changes(RenderOptions& options);
// Follow the automatic V-Sync rule. Return true if the detected VRR support changed.
bool follow_display_refresh(RenderOptions& options);

}  // namespace settings_store
}  // namespace gx
