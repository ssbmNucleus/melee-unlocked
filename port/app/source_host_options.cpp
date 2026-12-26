// Source Port host: settings the game reads. Display, game and audio options, practice tools and Zelda as Sheik.
// SPDX-License-Identifier: GPL-2.0-or-later
#include "host_state_observers.h"
#include "mod_content_wiring.h"
#include "source_host_internal.h"
#include "mu_wire.gen.h"
#include "gecko_data.h"
#include "settings_store.h"

namespace source_port {
namespace host_internal {
// The HUD sliders (stock icon and damage number size), display only, as the backend last set them.
uint32_t h_hud_scales() { return gx::hud_scales_packed(); }
static_assert(gx::kArcadeHitboxes == 0x20u && gx::kArcadeProjectileHitboxes == 0x40u && gx::kArcadeHitboxesBehind == 0x80u,
              "user_gecko::arcade_bits_of_codes");
static_assert(gx::kArcadeHitboxes == MU_DISPLAY_OPTION_HITBOXES &&
              gx::kArcadeProjectileHitboxes == MU_DISPLAY_OPTION_PROJECTILE_HITBOXES &&
              gx::kArcadeHitboxesBehind == MU_DISPLAY_OPTION_HITBOXES_BEHIND && gx::kArcadeGrid == MU_DISPLAY_OPTION_GRID,
              "Arcade look bits");
// "Show Training mode's HUD" off. MELEE_TEST_TRAINING_HUD=0|1 (tests) overrides the setting.
bool training_hud_hidden() {
  static const int env = [] { const char* v = host::test_env::getenv("MELEE_TEST_TRAINING_HUD"); return v && *v ? (*v == '0' ? 0 : 1) : -1; }();
  return env >= 0 ? env == 0 : !gx::RenderOptions::live_training_hud();
}
// Display-only options (MU_DISPLAY_OPTION_*), read live by the native game's draw code. Never part
// of a replay or of the match the opponent plays: the viewer's own, as the HUD sizes are.
uint32_t h_display_options() {
  const int mode = slippi::online::session_mode();
  const bool network = mode >= 0 || source_p2p::requested();
  uint32_t codes = host::g_community_codes.load(std::memory_order_relaxed);
  if (network) codes &= ~MU_DISPLAY_OPTION_BLOCKED_CODES(mode == slippi::Matchmaking::RANKED);
  uint32_t arcade = network ? 0u : gx::arcade_display() & gx::kArcadeGameBits;
  if ((codes & MU_DISPLAY_OPTION_HITBOXES) && !gx::clean_replay_active())
    arcade |= MU_DISPLAY_OPTION_HITBOXES | MU_DISPLAY_OPTION_PROJECTILE_HITBOXES;
  codes &= MU_DISPLAY_OPTION_CODES_ALL | MU_DISPLAY_OPTION_OFFLINE_CODES;
  return (training_hud_hidden() ? MU_DISPLAY_OPTION_NO_TRAINING_HUD : 0u) |
         (slippi::online::port_colour_bits() & MU_DISPLAY_OPTION_PORT_COLOURS) |   // online 1v1 port colours
         (gx::player_tags_always_active() ? MU_DISPLAY_OPTION_PLAYER_TAGS : 0u) |
         (gx::fod_reflections_active() ? MU_DISPLAY_OPTION_FOD_REFLECTIONS : 0u) |
         (gx::css_background_free_active() ? MU_DISPLAY_OPTION_CSS_BACKGROUND_FREE : 0u) |
         (mod_css_background_active() ? MU_DISPLAY_OPTION_CUSTOM_CSS_BACKGROUND : 0u) |
         (gx::RenderOptions::live_freeze_fd() ? MU_DISPLAY_OPTION_FREEZE_FD : 0u) |
         (host::g_hide_ko_explosions.load(std::memory_order_relaxed) ? MU_DISPLAY_OPTION_NO_KO_EXPLOSIONS : 0u) |
         (host::g_hide_hud_emblems.load(std::memory_order_relaxed) ? MU_DISPLAY_OPTION_NO_HUD_EMBLEMS : 0u) |
         codes |
         // Only the explicit Codes choice can add attack bubbles online.
         arcade |
         // Its 2D camera, offline: the game runs the 2D-style build's camera code; online the renderer's
         // flat projection stands in (gx_shader.cpp build_projection).
         (network || !(gx::arcade_display() & gx::kArcadeCamera2d)
              ? 0u : MU_DISPLAY_OPTION_ARCADE_CAMERA) |
         (gx::arcade_display() & gx::kArcadeGrid);
}
uint32_t h_shield_color(int32_t slot) { return gx::shield_color(slot); }
uint32_t h_css_shield_color(int32_t profile, uint32_t color) {
  return gx::settings_store::css_shield_color(profile, color);
}
float h_screen_shake_scale() { return gecko::option_screen_shake_percent / 100.0f; }
uint32_t h_grid_color() { return gx::kArcadeGridColor; }
void h_hud_combo(int32_t slot, int32_t link_slot, float percent, int32_t stunned) {
  gx::set_native_hud_combo(slot, link_slot, percent, stunned != 0);
}
void h_hud_extras(int32_t slot, int32_t nana_damage, int32_t team) { gx::set_native_hud_extras(slot, nana_damage, team); }
void h_hud_player(int32_t slot, int32_t present, int32_t damage, int32_t stocks, float tag_x, float tag_y,
                  int32_t tag_visible) {
  gx::set_native_hud_player(slot, present != 0, damage, stocks, tag_x, tag_y, tag_visible != 0);
}

uint32_t cpu_20xx_bit() { return gx::RenderOptions::live_cpu_20xx() ? MU_GAME_OPTION2_20XX_CPUS : 0u; }
// What settings_file.cpp apply_practice_tools sets in the options word for the Training tools.
constexpr uint32_t kPracticeLabBits = MU_GAME_OPTION_LAB | MU_GAME_OPTION_LAB_BUBBLES | MU_GAME_OPTION_LAB_BUBBLES_ONLY |
                                      MU_GAME_OPTION_LAB_OVERLAY | MU_GAME_OPTION_LAB_LOOP;
uint32_t h_game_options2() {

   // Ranked-style play, no offline CPU modifiers
  if (host::gameplay::vanilla_only()) return 0;
  if (g_replaying) return g_replay_feature_options2;
  return cpu_20xx_bit() |
         (gx::RenderOptions::live_stadium_frozen() ? MU_GAME_OPTION2_STADIUM_FROZEN : 0u);
}
float h_widescreen_aspect() { return gecko::option_widescreen_aspect; }
// Faster sound effects (MU_AUDIO_OPTION_EARLY_KEYON) follow the setting;
// never during an online match or a replay (see mu_host.h).
uint32_t h_audio_options() {
  // Mute character voices: everywhere (online and replays too); it changes no timing.
  static const int mute_env = [] { const char* v = host::test_env::getenv("MELEE_TEST_MUTE_VOICES"); return v && *v ? (*v == '1' ? 1 : 0) : -1; }();
  const bool mute = mute_env >= 0 ? mute_env == 1 : gx::RenderOptions::live_mute_voices();
  static int mute_logged = -1;
  if ((int)mute != mute_logged) { host::log("audio: character voices %s", mute ? "muted" : "on"); mute_logged = mute; }
  const uint32_t voices = mute ? MU_AUDIO_OPTION_MUTE_VOICES : 0u;

  if (g_replaying || slippi::online::session_mode() >= 0 || source_p2p::requested()) return voices;
  const bool on = gx::RenderOptions::live_audio_early_keyon();
  static int logged = -1;
  if ((int)on != logged) { host::log("audio: faster sound effects %s", on ? "on" : "off"); logged = on; }
  return (on ? MU_AUDIO_OPTION_EARLY_KEYON : 0u) | voices;
}

uint32_t h_game_options3() {
  // A console session unlocks every fighter and stage for both players, as a network
  // session does; a locked word would hand the roster to whichever card is loaded.


  if (g_replaying) return g_replay_feature_options3;
  return (host::gameplay::vanilla_only() ? 0u :
          (gx::RenderOptions::live_cpu_training() & MU_GAME_OPTION3_CPU_ALL)) |
         (gx::RenderOptions::live_unlock_all() ? 0u : MU_GAME_OPTION3_LOCKED_CONTENT) |
         (gx::RenderOptions::live_results_screen() ? 0u : MU_GAME_OPTION3_SKIP_RESULTS);
}
uint32_t h_game_options() {
   // canonical normal menus and language
  return (gecko::option_no_screen_shake ? MU_GAME_OPTION_NO_SCREEN_SHAKE : 0u) |
         (gecko::option_pal_stock_icons ? MU_GAME_OPTION_PAL_STOCK_ICONS : 0u) |
         (((uint32_t)host::g_game_language.load(std::memory_order_relaxed) << MU_GAME_OPTION_LANGUAGE_SHIFT) &
          MU_GAME_OPTION_LANGUAGE_MASK) |   // the player's language choice: text, names and voices only
         (host::options.vanilla_game ? MU_GAME_OPTION_VANILLA : 0u) |
         (g_slippi_menus ? MU_GAME_OPT_SLIPPI_MENUS : 0u) |
         (!host::gameplay::vanilla_only() && !g_training_files.empty() && !g_replaying ? MU_GAME_OPTION_TMCE : 0u) |
         (host::gameplay::vanilla_only() || g_replaying || slippi::online::session_mode() >= 0 || source_p2p::requested()
              ? 0u : gx::RenderOptions::live_practice_options() & kPracticeLabBits);
}
// MU_CMD_ZELDA_AS_SHEIK, from h_slippi_command (source_host.cpp).
bool zelda_as_sheik_command(std::vector<uint8_t>& reply) {
  static const int test = [] { const char* v = host::test_env::getenv("MELEE_TEST_ZELDA_SHEIK"); return v && *v ? (*v == '1' ? 1 : 0) : -1; }();
  const bool want = test >= 0 ? test == 1 : gx::RenderOptions::live_zelda_as_sheik();
  const bool on = want && !g_replaying && slippi::online::session_mode() < 0 && !source_p2p::requested() &&
                  !host::gameplay::vanilla_only();
  if (on) host::log("game: Zelda starts as Sheik (setting)");
  uint8_t byte = 0;
  muw_zelda_as_sheik_rx_set_enabled(&byte, on ? 1 : 0);
  reply.push_back(byte);
  return true;
}

}  // namespace host_internal
}  // namespace source_port
