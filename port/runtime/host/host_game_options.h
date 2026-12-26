// SPDX-License-Identifier: GPL-2.0-or-later
#pragma once
#include <atomic>
#include <cstdint>

namespace host {

// The game's language as chosen in the PC settings (Game tab): 0 leaves the game's own choice
// (Options > Language, kept in its save), 1 Japanese, 2 English. It is answered wherever the game
// asks for its saved language, so the save itself is never changed, and it takes effect as each
// screen loads.
extern std::atomic<int> g_game_language;
// "Hide KO explosions" spawns the blast-zone explosion out of sight.
extern std::atomic<bool> g_hide_ko_explosions;
// "Hide emblems behind percents" hides the emblem behind each damage percent.
extern std::atomic<bool> g_hide_hud_emblems;
// "Community codes" (HUD tab): the native versions of players' favourite Gecko codes, as the
// MU_DISPLAY_OPTION_* bits in MU_DISPLAY_OPTION_CODES_ALL. Source Port only; picture and sound only.
extern std::atomic<uint32_t> g_community_codes;

}  // namespace host
