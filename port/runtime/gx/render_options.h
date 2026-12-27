// Render options shared by every backend, the presentation thread and the settings panel.
// Nothing here belongs to one graphics API: a backend reads what applies to it and ignores the rest.
// SPDX-License-Identifier: GPL-2.0-or-later
#pragma once
#include "../host/gameplay_policy.h"
#include <atomic>
#include <array>
#include <cstdint>
#include <map>
#include <memory>
#include <optional>
#include <string>
#include <vector>

namespace gx {
struct ReplayRecording;

// Authored = predict ahead from the latest game frame (no delay); AuthoredInterpolate = exact
// in-betweens of the last two game frames (one frame of display delay, no overshoot).
enum class SubFrameMode { Off, Extrapolate, Interpolate, Authored, AuthoredInterpolate };

// D3D12 is also the saved value for the OpenGL backend on SDL platforms. Vulkan is the default
// everywhere; D3D12 (OpenGL on SDL platforms) is what a start falls back to when Vulkan cannot run.
enum class RenderApi { D3D12, D3D11, Vulkan };

// The choice order is shared with the settings registry and stored as "aspect_ratio".
enum class AspectMode { Native, Standard4_3, Wide16_9, Wide16_10, Fill, Custom };
constexpr float kNativeAspect = 73.0f / 60.0f;
constexpr float kStandardAspect = 4.0f / 3.0f;
// At 32:9 the character select backdrop and several stage backgrounds end before the screen edge.
constexpr float kMaxWideAspect = 64.0f / 27.0f;

struct RenderOptions {
  bool background_prewarm = false;   // a peer is already waiting, or a device is being replaced
  bool prewarm_only = false;   // device and startup caches only; never present or start the game
  // The decompiled Source Port shares the host UI and renderers with Legacy, but it does not run
  // the translated guest's Slippi/Gecko patch hooks. Keep that distinction explicit in the UI and
  // in presentation defaults without changing the user's saved Legacy settings.
  bool native_source = false;
  RenderApi api = RenderApi::Vulkan;
  bool backend_migrated = false;   // this load moved an old default "backend d3d12" line to Vulkan
  std::optional<bool> vulkan_cached_available;   // Last startup probe, if one has run.
  int audio_mode = 0;              // 0 Auto (adaptive, remembered per device), 1 Low latency (fixed), 2 Exclusive, 3 ASIO
  std::string audio_asio_driver;   // ASIO driver name (HKLM\SOFTWARE\ASIO); used in mode 3 only
  int audio_asio_buffer = 0;       // ASIO buffer in frames; 0 = the driver's preferred size
  std::string audio_device;        // output endpoint id; empty = Windows default
  int audio_buffer_ms = 40;        // software output buffer; independent of the game mixer
  // Presentation timeline (threaded renderer only). fps_cap 0 = uncapped, which the presentation
  // loop holds at twice the display's refresh rate (MELEE_PRESENT_UNCAPPED=1 removes that limit for
  // tests). With a SubFrameMode other than Off the renderer presents new sub-frames between 60 Hz
  // simulation frames.
  // The defaults are the port's whole point: the monitor's rate (a 144 Hz display gets 144; not
  // uncapped, which spun fans up on the menus for frames nobody sees) with sub-frame animation
  // predicting ahead. Automated runs set 60 Hz and Off (app/main.cpp); a saved setting wins.
  double fps_cap = -1; // -1 follows the active monitor, 0 = uncapped
  bool fullscreen = false;
  bool exclusive_fullscreen = false;
  bool vulkan_legacy_sdr = false;    // command-line override for Windows desktop color handling
  // Off by default: Slippi's Lagless FoD, as the Source Port always runs it. A player's report found
  // the reflection pass costly on the Static Recomp (0.8.99), and Slippi players expect the code on.
  bool fod_reflections = false;
  // The character select background plays its animation through instead of starting over every 200
  // frames (fn_80263354). Menu visuals only, so it is the viewer's own in every mode.
  bool css_background_free = false;
  bool latency_test = false;
  bool lossless_lag_test = false;   // the Lossless adapter's lag test at the next launch (main.cpp, shim/mu_lagtest.c)   // gx_core.h set_latency_test: X + D-pad Down paints the picture black or white
  bool pc_settings = false, performance_overlay = false;
  bool show_vram = false;
  bool show_fps = false, show_ping = true;
  bool live_ping = false;
  int stock_hud_scale = 100;       // percent of the original stock HUD root scale
  int damage_hud_scale = 100;      // percent of the original damage HUD root scale
  bool show_player_nicknames = false; // screen-space names anchored to Melee's player tags
  // The Practice menu hint in Training (saved as matchmakinghint, its old name). The menu stays available.
  bool matchmaking_hint = true;
  // The Practice menu's look in Training (practice_menu.h: 0 Main Menu bars, 1 side rails, 2 slots,
  // 3 strip, 4 the full window).
  int practice_style = 0;
  // Times the Practice menu has been opened: the "Start + D-pad Up + Z" hint stops after the third.
  int practice_opens = 0;
  bool input_overlay = false;     // on-screen controller display, for streaming
  // Clean replays: while a replay plays, none of ours is drawn over the game (controller and input
  // displays, readouts, graphs, notices, hitboxes, the combo counter) and the replay bar starts
  // hidden (H shows it). For tournament VODs and clips. The game's own HUD and the chosen look stay.
  bool clean_replays = false;
  int input_overlay_ports = 1;    // bitmask of the controller ports it shows (bit 0 = port 1)
  bool input_overlay_values = false;
  int input_overlay_stick = 5;
  // Where each port's controller overlay was last left (x, y, width, height in window pixels); width 0: not
  // moved yet (it starts in the bottom left corner of the picture). Saved, so it comes back where it was.
  float input_overlay_rect[4][6] = {};   // x, y, width, height, screen width, screen height
  bool input_overlay_hide_border = false;  // draw the pads with no panel background or resize grip
  // "Freeze Pokemon Stadium (offline only)" (Game tab, Stages): it changes the match, so never online.
  // Slippi's Frozen Pokemon Stadium, on the Source Port (MU_GAME_OPTION2_STADIUM_FROZEN); a replay
  // records it as its isFrozenPS, so it plays back frozen here and in Slippi's player.
  bool stadium_frozen = false;
  static bool& live_stadium_frozen() { static bool value = false; return value; }
  // The P1 / P2 markers over the fighters stay up all match (the game shows them only at the start,
  // off screen, or with a name tag). Display only, so it is each player's own online. Both engines
  // (if/ifnametag.c; host.cpp apply_player_tags_always).
  int player_tags_always = 0;
  bool arcade_look = false;
  // The CRT look (crt_shader.h): 0 off, 1 studio monitor, 2 home television. Renderers read the live
  // value, which the settings watcher changes while the game runs.
  int crt_filter = 0;
  static std::atomic<int>& live_crt_filter() { static std::atomic<int> value{0}; return value; }
  // "Shield colours": per port 0 for the port's own, else 0x1000000 | RGB; and the player's own colour in
  // online matches, which Melee Unlocked opponents are sent too. Display only.
  uint32_t shield_color[4] = {0, 0, 0, 0};
  uint32_t shield_color_online = 0;
  static std::atomic<uint64_t>& live_color_overlays() { static std::atomic<uint64_t> value{0}; return value; }
  // Discord Rich Presence: it tells the player's Discord friends what they are playing. It runs only
  // in a build with its own Discord application (product_identity.h kDiscordAppId, the one id used,
  // registered once for the whole program; none yet, so no presence). A "discord_app_id" saved by an
  // older build (Melee Unlocked's application) is ignored.
  bool discord_presence = true;   // on by default (owner, 0.9.210), where the build has an application
  static uint32_t& live_practice_options() { static uint32_t value = 0u; return value; }
  static bool mod_features_available() { return !host::gameplay::vanilla_only(); }
  // "20XX CPUs" (Game tab, ini key cpu_20xx): CPUs play with the 20XX Hack Pack's AI, offline only.
  // The native implementation (shim/mu_20xx_ai.c) reads MU_GAME_OPTION2_20XX_CPUS.
  bool cpu_20xx = false;
  static bool& live_cpu_20xx() { static bool value = false; return value; }
  // The CPU AI picker (a CPU name plate on the VS character select, shim/mu_cpu_ai.c, ini key cpu_ai):
  // each port's last choice, four bits a port from port 1 up, 0 = Default. The game sets a port's
  // choice through host command 0xE7 and bumps live_cpu_ai_changes; the settings panel then saves it.
  uint32_t cpu_ai = 0;
  static std::atomic<uint32_t>& live_cpu_ai() { static std::atomic<uint32_t> value{0}; return value; }
  static std::atomic<uint32_t>& live_cpu_ai_changes() { static std::atomic<uint32_t> value{0}; return value; }
  // "Freeze Final Destination" (Game tab, ini key freeze_fd, both engines): the background stays on
  // its first form, with no transformations or white flash. The player's own, online too.
  bool freeze_fd = false;
  static bool& live_freeze_fd() { static bool value = false; return value; }
  // "Hide KO explosions" (Video tab, ini key hide_ko_explosions, both engines): the blast-zone
  // explosion runs out of sight, so the match is unchanged (host::g_hide_ko_explosions). The player's
  // own, online and in replays too.
  bool hide_ko_explosions = false;
  // Damage percents (Game page): hide only the emblem or the entire damage readout.
  bool hide_hud_emblems = false;
  bool hide_percents = false;
  bool hide_match_hud = false;
  static std::atomic<bool>& live_hide_match_hud() { static std::atomic<bool> value{false}; return value; }
  // "Community codes" (HUD tab, ini key community_codes, Source Port): MU_DISPLAY_OPTION_CODES_ALL
  // bits, the native versions of players' Gecko codes (host::g_community_codes). Picture and sound.
  uint32_t community_codes = 0;
  // "Unlock everything" (Game tab, ini key unlock_all, on unless the file says 0): Slippi's "Unlock
  // All Characters and Stages". Off, the save file decides what is unlocked, offline only: a network
  // session always has everything (MU_GAME_OPTION3_LOCKED_CONTENT, shim/mu_gecko.c).
  bool unlock_all = true;
  static bool& live_unlock_all() { static bool value = true; return value; }
  // "Zelda starts as Sheik" (Game tab, ini key zelda_as_sheik): offline, a human's Zelda starts the
  // match as Sheik (source_host CMD_ZELDA_AS_SHEIK).
  bool zelda_as_sheik = false;
  static bool& live_zelda_as_sheik() { static bool value = false; return value; }
  // "Show results screen" (Game tab, ini key results_screen, on unless the file says 0). Off, an
  // offline match goes straight back to character select (MU_GAME_OPTION3_SKIP_RESULTS).
  bool results_screen = true;
  static bool& live_results_screen() { static bool value = true; return value; }
  // "Show Training mode's HUD" (ini key training_hud, on unless the file says 0). Off, Training's own
  // speed, enemy and damage panels are not drawn while its menu is closed (MU_DISPLAY_HIDE_TRAINING_HUD).
  bool training_hud = true;
  static bool& live_training_hud() { static bool value = true; return value; }
  // Faster sound effects (Audio): each new sound starts in the sound frame mixed now, 5 ms sooner.
  // Offline only (the host gives the game 0 online and in replays).
  static bool& live_audio_early_keyon() { static bool value = false; return value; }
  // Audio > Mute character voices (Source Port): the fighters' voices play silent.
  static bool& live_mute_voices() { static bool value = false; return value; }
  // Early inputs (Online, ini key early_inputs3, on unless the file says 0): controller changes go
  // to the other player the moment they happen (host/early_input.h). Applied with
  // host::early_input::set_enabled when the file is read and when the toggle changes. On by default
  // (owner 11-22); 1.0.2 to 1.0.5 saved it off for everyone under early_inputs2, which is not read.
  bool early_inputs = true;
  // Slippi Dolphin's spectator server (Game tab, Online; ini keys slippi_spectator, on unless the
  // file says 0, and slippi_spectator_port, 51441): the game's recording events on a local ENet
  // port for the Slippi Launcher's Broadcast tab and stream overlays (hle/slippi_spectate.cpp).
  // Read once when the game starts, as Dolphin creates its server once.
  bool slippi_spectator = true;
  static bool& live_slippi_spectator() { static bool value = true; return value; }
  // After an online session ends (the opponent left, Z held to leave, the connection dropped) with at
  // least one match played, go to Training mode's character select (Game tab, Online; ini key
  // online_return_training, off by default). native_practice.cpp does it, on both engines.
  bool online_return_training = false;
  static bool& live_online_return_training() { static bool value = false; return value; }
  int slippi_spectator_port = 51441;
  static int& live_slippi_spectator_port() { static int value = 51441; return value; }
  // 20XX Hack Pack training options for CPUs (Game tab, Source Port only, offline only), native in
  // shim/mu_20xx_cpu.c. Plain options like "20XX CPUs": no pack or save needed. They go to the game
  // packed in option word 3 (MU_GAME_OPTION3_CPU_*, host API 17) and into a replay as "muOptions3".
  // Ini keys: cpu_tech, cpu_getup, cpu_di, cpu_sdi, cpu_notaunt, cpu_lcancel, cpu_nojab,
  // cpu_notransform.
  int cpu_tech = 0;     // 0 off, 1 in place, 2 roll forward, 3 roll back, 4 miss, 5 random
  int cpu_getup = 0;    // 0 off, 1 stand, 2 roll forward, 3 roll back, 4 getup attack, 5 random
  int cpu_di = 0;       // 0 off, 1 none, 2 random, 3 survival
  int cpu_sdi = 0;      // 0 off, 1 none, 2 random, 3 with the hit, 4 against it, 5 up, 6 down
  // The game's (20XX Hack Pack's) SDI modes 3 and 4 are the other way round: its 3 holds the stick
  // toward the attacker, into the hit (shim/mu_20xx_cpu.c, the stick at dmg.facing_dir_1). The rows
  // keep their names and the word gets the mode that does what the row says; both directions.
  static int cpu_sdi_game_mode(int row) { return row == 3 ? 4 : row == 4 ? 3 : row; }
  bool cpu_no_taunt = false;
  bool cpu_lcancel = false;
  bool cpu_no_rapid_jab = false;
  bool cpu_no_transform = false;
  // The packed word (the bit layout of MU_GAME_OPTION3_CPU_* in mu_host.h; out of range values
  // count as off).
  uint32_t cpu_training_word() const {
    const auto field = [](int value, int max, int shift) {
      return value >= 1 && value <= max ? (uint32_t)value << shift : 0u;
    };
    return field(cpu_tech, 5, 0) | field(cpu_getup, 5, 3) | field(cpu_di, 3, 6) | field(cpu_sdi_game_mode(cpu_sdi), 6, 8) |
           (cpu_no_taunt ? 0x800u : 0u) | (cpu_lcancel ? 0x1000u : 0u) | (cpu_no_rapid_jab ? 0x2000u : 0u) |
           (cpu_no_transform ? 0x4000u : 0u);
  }
  // What the game is given: set from cpu_training_word() when the settings load and when a row
  // changes (it takes effect on the next frame, like "20XX CPUs").
  static uint32_t& live_cpu_training() { static uint32_t value = 0; return value; }
  // Bumped when the online character select's Options (host command 0xDA with two bytes) changes a
  // setting; the settings panel then saves the file.
  static std::atomic<uint32_t>& live_online_option_changes() { static std::atomic<uint32_t> value{0}; return value; }
  // Gecko codes switched on by the player: Slippi's own switchable codes by id, and codes the
  // player supplied in the GeckoCodes folder. Both default to off, so a list holds what is on.
  // Widescreen is not in here: it has its own setting and its own control under Video.
  std::vector<std::string> gecko_enabled;
  std::vector<std::string> user_gecko_enabled;
  // Watches every presented frame for a single frame that differs from the one before and the one
  // after it while those two agree, which is what a one-frame visual glitch looks like and what no
  // human can catch with a screenshot key. Diagnostic only: it costs a small downsample and readback
  // per presented frame, so it is off unless --flicker-scan asks for it.
  bool flicker_scan = false;
  double pin_phase = -1;
  std::string settings_path = "port-settings.ini";
  std::string replay_folder;                 // absolute UTF-8 path, empty to use the launch default
  const char* replay_folder_warning = nullptr;  // settings page message, never saved
  bool replay_offline = true;
  std::optional<bool> replay_month_folders;  // unset to use the launch default
  std::string frame_times; // optional buffered CSV of CPU presentation timing
  SubFrameMode subframe = SubFrameMode::Authored;   // Predict ahead
  static std::atomic<bool>& live_clean_replays() { static std::atomic<bool> value{false}; return value; }
  int efb_scale = 0;          // internal resolution multiplier; 0 = auto (integer scale covering the window, like Dolphin "Auto (Window Size)")
  int window_w = 1280, window_h = 960;  // initial client size
  // The player picked a fixed window size ("window WxH" in the ini, or --window): the panel keeps
  // the window at it. Off = the window is whatever size it has been dragged to.
  bool window_pinned = false;
  AspectMode aspect = AspectMode::Native;
  int custom_aspect_w = 21, custom_aspect_h = 9;
  bool vsync = true;  // Fresh installs synchronize scanout; a saved explicit choice still wins.
  // The player never chose V-Sync (no "vsyncchoice 1" in the file): off once the display is found to
  // run G-Sync or FreeSync (frames are held under its refresh, so nothing tears), on otherwise.
  bool vsync_auto = false;
  // The last session found G-Sync or FreeSync ("vrrfound 1" in the file). With vsync_auto this launch
  // then starts with V-Sync off instead of on: finding it again takes several seconds of every launch,
  // and those seconds ran with V-Sync's delay. A display found to be fixed turns it back on.
  bool vrr_found = false;
  // The display's variable refresh as the frame pacer last detected it: 1 on, 0 off, -1 not known yet.
  static std::atomic<int>& live_variable_refresh() { static std::atomic<int> value{-1}; return value; }
  // Custom texture packs: replace game textures with PNGs from Load/Textures/GALE01, using
  // Dolphin's filenames and hashes so existing packs work unchanged. Off by default, and while it
  // is off no pack directory is opened or scanned. Display only, so it is safe online and the two
  // players may differ.
  bool custom_textures = false;
  // Decode every replacement when the game starts rather than the first time each texture appears,
  // as Dolphin's "Prefetch Custom Textures" does. A large pack costs about half a minute once here
  // instead of a stutter each time a new texture comes on screen.
  bool prefetch_textures = true;
  bool video_backgrounds = true;
  int border_edge = 1;        // border art: 0 = cut off sharp at the picture, 1 = the picture casts a soft shadow on it
  std::string border_art;     // file in the Borders folder shown behind the picture (border_art.h); empty = black bars
  int anisotropy = 4;         // texture anisotropic filtering 1..16 (4: the High preset, the default)
  int msaa = 1;               // multisampling: 1 off, 2/4/8 samples (EFB drawn multisampled, resolved before every read)
  int ssaa = 1;               // supersampling factor per side: 1 off, 2/3/4 = 4x/9x/16x SSAA (EFB rendered larger, box filtered)
  std::shared_ptr<const ReplayRecording> replay_recording;
  std::string capture_path;   // write a PPM of the presented image at capture_frame
  uint32_t capture_frame = 0;
  uint32_t capture_every = 0;  // if set, capture every N presented frames as <capture_path>_<frame>.ppm
  uint32_t capture_burst = 0;  // if set, capture this many consecutive presented frames from capture_frame
  uint64_t capture_sim_frame = 0;  // if set, the burst starts at the first presented frame whose simulation sequence >= this
  std::string shader_cache = "shadercache";   // directory for compiled shader blobs and the D3D12 pipeline library
  bool shader_cache_shared = false;  // --shader-cache named it: another build may use it too, so
                                     // the other builds' shader folders are never pruned from it
  std::string dump_path;      // write a text dump of draw state + shaders at dump_frame
  uint32_t dump_frame = 0;
};

// Compatibility name retained for tests and backend-facing callers from before the shared options
// header existed. It is the same object type, not a second settings layout.
using D3D12Options = RenderOptions;

// Sub-frame animation only means anything when the display shows more frames than the simulation
// produces. At a cap of 60 or below there is one presented frame per 60 Hz tick either way, so
// re-posing buys no smoothness at all and costs three things: the solver's time, a frame of display
// delay in the Interpolate modes, and poses taken at an arbitrary fraction of a tick instead of the
// exact ones the game computed. That last one is visible: players running a 60 cap with sub-frame
// animation on reported stage geometry glitching on Yoshi's Story, Dream Land and Fountain of
// Dreams, and switching sub-frame animation off fixed it. So the two are not allowed to combine.
//
// A cap of 0 is uncapped and -1 follows the monitor, and both of those can exceed 60.
inline bool subframe_useful(double fps_cap) { return fps_cap <= 0.0 || fps_cap > 60.0; }

// Target for the game's draw camera. Zero keeps the authored camera for Native and 4:3.
inline float native_widescreen_aspect(const RenderOptions& options, int client_w, int client_h) {
  float a = 16.0f / 9.0f;
  switch (options.aspect) {
    case AspectMode::Native:
    case AspectMode::Standard4_3: return 0.0f;
    case AspectMode::Wide16_9: return a;
    case AspectMode::Wide16_10: return 16.0f / 10.0f;
    case AspectMode::Custom:
      a = options.custom_aspect_h > 0 ? (float)options.custom_aspect_w / (float)options.custom_aspect_h : a; break;
    case AspectMode::Fill:
      a = client_w > 0 && client_h > 0 ? (float)client_w / (float)client_h : a; break;
  }
  return a < kStandardAspect ? kStandardAspect : a > kMaxWideAspect ? kMaxWideAspect : a;
}

// Fit the completed frame to its camera's aspect, including during resize or while changing modes.
inline float presented_aspect(const RenderOptions& options, float frame_widescreen_aspect) {
  if (frame_widescreen_aspect > 0.0f) return frame_widescreen_aspect;
  return options.aspect == AspectMode::Native ? kNativeAspect : kStandardAspect;
}

inline float selected_aspect(const RenderOptions& options, int client_w, int client_h) {
  return presented_aspect(options, native_widescreen_aspect(options, client_w, client_h));
}

// Ask the renderer to write the next `frames` presented frames to capture/blink_<n>.ppm. Bound to
// F2 so a defect that only appears in a real session can be caught by the person watching it:
// four scripted captures of the stage blinking reproduced nothing, because a headless run never
// falls behind and never sees the conditions it needs.
void request_frame_capture(unsigned frames);
// The pending count, shared by both backends so F2 behaves identically on each.
unsigned gx_capture_request();
void gx_capture_request_set(unsigned frames);

}  // namespace gx
