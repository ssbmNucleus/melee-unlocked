// Installed skins as costume slots of their own on the character select (the Source Port).
//
// Each fighter's X / Y costume cycle is its retail colours followed by the costumes the player
// installed for it (imports: the Mods menu, the Mods tab; not a mod disc's or a look's, which keep
// L / R), in install order (the catalog's), at most kMaxPerFighter. Such a slot is presentation
// only: the game keeps the retail costume the skin was made for as the port's costume (what the
// simulation, the 0x82 pick online and every table indexed by costume see), and only that port's
// fighter is handed the skin's file in place of that costume's (served_for below; the game's half is
// sourceport/game/shim/mu_css_skins.c and mu_port_costume.c).
//
// What a port is handed online is the skin's served form (costume_served_form.h): its meshes,
// materials and textures on the retail skeleton bit for bit, so a match plays the same with or without
// skins. Only the peer form (costume_served_form.h wearer_form, by own_skin_policy, which is
// peer_skin_policy: any rest pose replaced, the other skeleton checks strict; what an opponent's machine
// builds from the same file, so a skin that passes it is announced). A skin it refuses is offline only:
// online its slot plays the retail costume it was made for, on both machines (the log says why, and the
// Mods menu's list says "Offline only", plays_online below). So online a skin is shown on both machines
// on a skeleton bit-equal to retail, or on neither. Offline (owner, 2026-11-24) the port is handed
// costume_offline_form: the strict form when the skin passes it, else the skin as installed, its own
// bones and all, whenever the game can load it; a skin that fails that cannot be picked. The forms are
// cached for recently tried skins, per retail slot and mode.
//
// Pictures: the skin's own portrait (csp.png kept at install) for the select screen, 136x188, and
// its stock icon (stc.png, or the card's stock_url) for the match HUD and the results, 24x24, both
// console RGBA8 through the roster's reader (roster.h console_picture). None: the game keeps the
// retail picture of the slot.
// SPDX-License-Identifier: GPL-2.0-or-later
#pragma once
#include "../abi/mu_css_skin_slots.h"
#include <cstdint>
#include <memory>
#include <map>
#include <set>
#include <string>
#include <vector>

namespace host::cosmetics {
// Manifest assets stay out of disc-level overrides and opponent announcements.
void set_project_costumes(std::set<std::string> assets);
bool is_project_costume(const std::string& asset);
}

namespace host::costume_slots {

constexpr int kMaxPerFighter = MU_CSS_MAX_SKINS;

struct Slot {
  std::string asset_id, name;
  std::string target;     // the retail costume file it is made for, "PlMrNr.dat"
  int costume = -1;       // that costume's number in the game's order
  bool has_csp = false, has_stock = false;
  bool replacement = false;
};

// Per-game export policy. The keys refer to retail files and slot numbers.
void configure_project(const std::string& settings_path);
uint8_t removed_colors(int character);
std::map<std::string, std::string> refused_project_replacements();

// The installed costumes of a character select fighter (0 Captain Falcon to 25 Ganondorf; the Ice
// Climbers by Popo's files), in install order, at most kMaxPerFighter. `generation` changes whenever
// the catalog does (an install, a removal).
std::vector<Slot> list(int character, uint32_t* generation = nullptr);

// A port's pick from the character select: `index` 1.. is the fighter's slot of that number in
// list(), 0 the retail colour. `local_online`: the online select screen's own door (the player's pick
// whatever port the session gives them). 0 is refused, 1 accepted (*costume is the retail
// costume it keeps), 2 means the game must refresh the list before trying again.
int pick(int port, int character, int index, bool local_online, uint32_t generation, int* costume, bool teams = false);
// Try the candidates of one press in order on a worker. 3 is pending, 1 returns the selected index.
int cycle(int port, int character, int team_color, bool online, uint32_t generation,
          const uint8_t* indices, size_t count, int* selected);
// Drop a queued press and retain the pick already published for this door.
void cancel_cycle(int port, bool online);
// Every pick forgotten (a new select screen session is not needed for this; the game re-sends its
// picks each frame they change).
void clear();

// The file `port`'s fighter loads in place of `slot` ("PlMrNr.dat", or the partner file of a
// two-file pick), from that port's pick; null when the pick does not cover that slot. `online`:
// only the local player's own pick counts (`local_port`, the session's port for this machine).
// With MELEE_TEST_SLOTS_RETAIL in a run started by automation, null always (the same picks, retail
// files: the trace comparison). *asset_id names the skin served.
std::shared_ptr<const std::vector<uint8_t>> served_for(int port, const std::string& slot, bool online, int local_port,
                                                       std::string* asset_id, int costume = -1);
// The online pick's skin for (character, costume), when the local player picked one and its peer
// form passed (what an opponent's machine would build), else "". *partner_asset: the partner file's
// skin for a two-file pick, when it has one that passes.
std::string online_announce(int character, int costume, std::string* partner_asset);

// Whether the installed skin `asset_id` has an online form for `slot` (its own slot, "PlMrNr.dat"),
// the form its slot plays online; its verdict is kept for Manage. False: offline only (*why: the
// reason), or no such skin.
bool plays_online(const std::string& asset_id, const std::string& slot, std::string* why,
                  bool* read_failed = nullptr);

// A slot's picture as a console RGBA8 texture: what 1 the portrait (136x188), 2 the stock icon
// (24x24). Empty when it has none. A project picture may be pending on the costume worker.
std::shared_ptr<const std::vector<uint8_t>> picture(int character, int index, int what, uint32_t generation,
                                                    size_t offset, bool* stale, bool* pending);
// The stock icon of the skin last served to `port` (24x24), or null.
std::shared_ptr<const std::vector<uint8_t>> worn_stock(int port);

}  // namespace host::costume_slots
