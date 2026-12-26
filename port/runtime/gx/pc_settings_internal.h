// The settings window's shared declarations: what its files use from one another. Internal to the
// window: pc_settings.cpp (its frame and settings_frame), the pc_settings_<job>.cpp files beside it,
// and the pages, settings_page_<page>.cpp. Code outside the window uses pc_settings.h; the values the
// window edits are the settings store's (settings_store.h).
// SPDX-License-Identifier: GPL-2.0-or-later
#pragma once
#include "settings_search.h"
#include "test_env.h"
#include "pc_settings.h"
#include "settings_store.h"      // the values the panel shows, and the settings file
#include "settings_controls.h"   // controller tables, port devices, profiles
#include "settings_imgui_input.h"
#include "settings_page_navigation.h"
#ifdef __APPLE__
#include "../../mac/platform_paths.h"
#endif
#include <mutex>
#include <thread>
#include <unordered_map>
#include "texture_replacements.h"
#include "border_art.h"
#include <atomic>
#include <memory>
#include <cstring>
#include <cstdarg>
#include <cstdio>
#include <cfloat>
#include <sstream>
#include "pc_settings_shared.h"
#include "gx_backend.h"
#include "gx_vulkan.h"
#include "gx_shader.h"
#include "gx_d3d12.h"
#include "jukebox.h"
#include "slippi_online.h"
#include "slippi_spectate.h"
#include "native_practice.h"
#include "practice_cpu.h"
#include "window.h"
#include "audio.h"
#include "host_input.h"
#include <vector>
#include "early_input.h"
#include "input_bindings.h"
#include "settings_nav.h"
#include "lcancel.h"
#include "../abi/mu_lcancel_flash.h"
#include "user_gecko.h"

#include "gecko_data.h"
#include <chrono>
#include "hid_pad.h"
#include "phob_menu.h"
#include "opponent_skins.h"   // the "opponentskins" setting
#include "lobby_directory.h"  // the "doubleslobbies" setting
#include "discord_presence.h"

#include "controller_profiles.h"
#include "settings_profile_bindings.h"
#include "dolphin_profile.h"
#include "cosmetic_mods.h"
#include "training_overlay.h"
#include "net_overlay.h"
#include "replay_bar.h"
#include "replay_control.h"
#include "replay_coach.h"
#include "replay_hud.h"
#include "practice_menu.h"
#ifndef MELEE_PORT_VERSION
#define MELEE_PORT_VERSION "dev"
#endif
#include "imgui.h"
#include "imgui_internal.h"
#include <windows.h>
#include <commdlg.h>
#include <xinput.h>
#include <mmsystem.h>
#ifdef _WIN32
#include <d3d12.h>
#include <wrl/client.h>
#else
#include "backends/imgui_impl_sdl2.h"
#include <SDL.h>
#endif
#include <array>
#include <functional>
#include <map>
#include <optional>
#include <string>
#include <filesystem>
#include <fstream>
#include <algorithm>
#include <cctype>
#include <cmath>
namespace gx {

// ---- pc_settings.cpp: the window's frame, its ImGui context, settings_frame ----
extern std::atomic<bool> g_textures_dirty;   // a texture pack was switched on or off (settings_textures_dirty)
extern std::atomic<float> g_frame_ui_scale;  // the scale the last frame was laid out at
extern ImVec2 g_frame_pixel_size;            // the window's client area in pixels, before the division
// Widgets shared with the controller tools and the in-game Practice menu.
extern ImFont* g_settings_heading_font;
extern ImFont* g_settings_body_font;
extern ImFont* g_settings_old_font;
extern ImFont* g_settings_old_vector_font;
ImFont* settings_old_font();
ImFont* settings_heading_font();
void settings_desktop_font(ImGuiIO& io);
void settings_desktop_style(void* window);
void settings_help(const char* text);
void settings_tip(const char* format, ...);
void settings_hint(const char* format, ...);
bool settings_toggle(const char* label, bool* value);
bool settings_begin_combo(const char* label, const char* preview);
void settings_end_combo();
bool settings_slider(const char* label, int* value, int low, int high,
                     const char* format = "%d", ImGuiSliderFlags flags = 0);
bool gecko_add_code_button(SettingsState& state);

int settings_page_id(int page);
const char* settings_page_name(int page);

// ---- pc_settings_bindings.cpp: binding labels, press levels and profiles (the Controls page) ----
extern const char* kActionTitles[(size_t)host::BindAction::Count];
std::string binding_label(host::CaptureDevice kind, int index, int action);
uint32_t live_actions(const host::InputDebugSnapshot& snap, host::CaptureDevice kind, int index);
void autosave_profile(int tab);
bool draw_profile_row(host::CaptureDevice kind, int index, int tab, SettingsState& state);
bool binding_level_slider(host::CaptureDevice kind, int index, int action);
bool binding_press_at_slider(host::CaptureDevice kind, int index, int action, float width);

// ---- pc_settings_controller_picture.cpp: the controllers to rebind by pointing at them ----
enum { kCStickModeBox = 100 };   // the single C-stick box of an analog controller: shows and toggles the mode
extern double g_show_dz_main_until, g_show_dz_c_until;   // the deadzone view shows until then
int draw_gc_bind_picture(uint32_t live, int capturing, int* right_clicked, int* hovered_out,
                         const std::function<std::string(int)>& label, bool analog_c,
                         const char* c_mode_text, ImVec2 stick_pos, ImVec2 c_pos, float dz_main, float dz_c);
bool draw_swpro_bind_picture(int index, uint16_t raw, ImVec2 lstick, ImVec2 rstick, float dz_main, float dz_c);

// ---- pc_settings_practice.cpp: the Practice menu (Training) and the replay viewer's controller layer ----
namespace practice_ui {
// The practice CPU's tabs 1 to 6 (draw_practice_cpu_tabs), shown as pages 0 to 5.
inline const char* const kTabs[] = {"CPU", "Defense", "Hit reactions", "Ledge", "Tools", "Presets"};
constexpr int kTabCount = (int)(sizeof kTabs / sizeof kTabs[0]);
extern int g_tab_request;
}  // namespace practice_ui
void draw_native_practice(SettingsState& state, RenderOptions& options,
                          const slippi::native_practice::Snapshot& practice,
                          const host::PadState& pad, bool have_pad);
void draw_replay_practice(RenderOptions& options, const host::PadState& pad, bool have_pad);

// ---- pc_settings_game_overlays.cpp: what settings_frame draws over the game ----
struct OverlayBounds { float left, top, right, bottom; };
OverlayBounds overlay_bounds();
void clamp_overlay_window();
void draw_combo_counter();
void draw_community_code_overlays();
void draw_player_nicknames();
void draw_input_overlay(int port, int row, bool lone, bool editable, bool borderless, bool values, int knob,
                        float (*rects)[6], bool* moved);
void log_game_notices();

// ---- the pages, settings_page_<page>.cpp, drawn by settings_frame ----
// What a page of the panel draws with: the panel's state, the options it edits, and whether a
// setting changed this frame (saved once the control is released).
struct SettingsPageContext {
  SettingsState& state;
  RenderOptions& options;
  bool& changed;
  bool refresh = false;
  bool advanced = false;
};
void settings_draw_dialog(SettingsPageContext& page);
// What the dialog was editing in its last frame: the settings file keys of the control being edited,
// and whether something no key names is being edited (a reload of the file waits for it).
struct SettingsEditing {
  std::set<std::string> keys;
  bool other = false;
};
const SettingsEditing& settings_dialog_editing();
void settings_test_input();
void settings_draw_action(const std::string& id, const char* label, SettingsPageContext& page);
bool settings_video_action(const std::string& id, const char* label, SettingsPageContext& page);
bool settings_audio_action(const std::string& id, const char* label, SettingsPageContext& page);
bool settings_game_action(const std::string& id, const char* label, SettingsPageContext& page);
// The desktop's folder dialog, for a folder row (settings_page_game.cpp): the chosen folder, empty
// when canceled; nullopt, with `problem` saying why, when no dialog can open.
std::optional<std::string> settings_choose_folder(const std::string& title, std::string& problem);
bool settings_overlay_action(const std::string& id, const char* label, SettingsPageContext& page);
void settings_page_controls(SettingsPageContext& page);
struct ControllerSearchControl {
  enum class Device { Current, Keyboard, Analog, Snapback, Adapter, Box };
  std::string label;
  std::string widget;
  Device device = Device::Current;
};
const std::vector<ControllerSearchControl>& settings_controller_search_controls();
void settings_focus_controller_control(const ControllerSearchControl& control);

}  // namespace gx
