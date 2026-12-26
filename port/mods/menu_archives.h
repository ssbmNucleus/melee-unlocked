// Menu mods: a menu screen's file from SSBM Nucleus (the character select's MnSlChr: its background,
// doors, frames and cursors), installed from the Mods menu's Menus (host/mods_menu.cpp) and served in
// place of the disc's copy through the named-file provider.
//
// MnSlChr.usd supports separate doors, icons, and backgrounds, plus the legacy whole-file path.
// MnSlMap.usd supports a separate background. MnMaAll.usd installs as a single pack.
// The provider uses the mounted Slippi presentation archives when available.
// A menu file is only looked at on its screen, never by a match, so it is the same in every view,
// online included, and the opponent never sees it.
//
// One installation per part kind. Records and content-addressed extracts live in
// <settings folder>/MenuMods alongside the legacy whole-file .dat records.
// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
#include <mu_content_service.h>
#include "menu_parts.h"

#include <cstdint>
#include <optional>
#include <string>
#include <vector>

namespace host::menu_mods {

// The largest menu file taken: about twice the disc's character select (3.8 MB). A larger one is
// refused at install and, should one be on disk, not served.
constexpr uint64_t kMaxBytes = 8u * 1024u * 1024u;

struct Installed {
  std::string id;            // "m<file id>"
  std::string target;        // the disc file it replaces ("MnSlChr.usd")
  std::string name, creator, author, description, file_name;
  int mod_id = 0, file_id = 0, downloads = 0;
  std::string picture;       // its PNG (the post's first screenshot), absolute; empty when none
  uint64_t size = 0;
  std::string sha256;
  PartKind part{};
  bool broken = false;      // session validation failed; Manage can still restore Default
};

// The disc file a site file replaces, from its name as the site's export reads it (frontend
// _lib/nucleusExport.js menuKindOf: "mnslchr" in a .dat or .usd name is the character select). Empty
// when it is not a menu screen this client takes.
std::string target_of(const std::string& file_name);
std::string part_screen_of(const std::string& file_name);
// What a menu screen file is ("Character select screen", "Stage select screen", "Pause screen", "HUD
// font"), empty when it is none.
std::string kind_of(const std::string& file_name);
// Why a menu screen file is not offered (empty when it is): one plain line.
std::string unsupported_reason(const std::string& file_name);

// The checks every menu file passes before it is installed and again before it is served: an HSD
// archive whose header, relocation table, root and reference tables and names lie inside the file,
// whose every relocated pointer points inside the file, with the same root symbols as the disc's own
// copy of `target` (`retail`), at most kMaxBytes. False with one plain line in `why`.
bool check(const std::string& target, const std::vector<uint8_t>& bytes, const std::vector<uint8_t>& retail,
           std::string* why);
bool check_screen(const std::string& target, const std::vector<uint8_t>& bytes, const std::vector<uint8_t>& retail,
                  std::string* why);
// A file whose pointers reach past its data block (DAT Texture Wizard puts a texture that grew after
// the archive's tables; the game's reader refuses a pointer past the data) made into one the game
// reads: the data block grows to hold the whole file and the tables are written again after it. True
// when `bytes` is (now) such an archive; false, unchanged, when it is no archive at all.
bool normalize(std::vector<uint8_t>* bytes);

inline constexpr char kDataDirectory[] = "MenuMods";
inline constexpr int kCategory = 5;

void configure(const std::string& settings_path, const MuContentServices* services = nullptr);
void log(const char* format, ...);
int32_t read_reference(const std::string& target, std::vector<uint8_t>* retail);
void remember_install_base(const std::string& target, std::vector<uint8_t> active);
uint64_t generation();
// Installed mods, by name.
std::vector<Installed> list();
// The mod installed for `target`, if any.
bool installed_for(const std::string& target, Installed* out);
// Installs `bytes` for `info.target` (checked against `retail`), replacing the mod installed for that
// file before (its name in `replaced`). `picture_png`: the post's picture for the lists, may be empty.
bool install(const Installed& info, const std::vector<uint8_t>& bytes, const std::vector<uint8_t>& retail,
             const std::string& picture_png, std::string* error, std::string* replaced = nullptr);
bool remove(const std::string& id, std::string* error, std::string* target = nullptr);
bool install_parts(const Installed& info, const std::vector<Part>& parts, std::string* error);
struct StoredPart {
  Installed mod;
  Part part;  // empty bytes if the file does not match the committed record
};
std::vector<StoredPart> installed_parts(const std::string& target);
void report_part(const Installed& mod, const std::string& error);

struct Candidate {
  Installed mod;
  std::string key;
  std::optional<std::vector<uint8_t>> bytes;
};

// Snapshot metadata and DAT under the same lock. No snapshot is needed for a checked key.
std::optional<Candidate> candidate_for(const std::string& target, const std::string& checked_key);
bool validate(const std::string& target, const Candidate& candidate, const std::vector<uint8_t>& retail);
// The bytes to serve for `target`: the installed mod's file, checked again against `retail`. False (the
// disc's copy is served) when none is installed or the file fails a check, said once in the log.
bool served(const std::string& target, const std::vector<uint8_t>& retail, std::vector<uint8_t>* bytes,
            std::string* name = nullptr);
// The files this client can serve a menu mod for.
const std::vector<std::string>& targets();
const std::vector<std::string>& menu_screens();

MuContentProvider provider(const MuContentServices* services, bool (*enabled)());
// True on the simulation thread when the scoped English CSS archive includes a background part.
bool css_background_active();

}  // namespace host::menu_mods
