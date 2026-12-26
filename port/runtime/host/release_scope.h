// Per-category release switches for the Mods menu (`kTable`, matching shim/mu_mods_categories.c).
// Overridable via INI (`modsparticles`, `modsfighters`, `modsnewstages`, `modsmenus`) or, in dev
// automated runs only, `MELEE_TEST_MODS_SCOPE`. Off categories are unloaded and hidden from Manage.
// Browse hides disabled Fighters and dims other disabled categories. See docs/guide/areas/mods-menu-core.md.
// SPDX-License-Identifier: GPL-2.0-or-later
#pragma once
#include <cstdint>
#include <string>

namespace host::release_scope {

enum Category { kCharacters = 0, kStages = 1, kParticles = 2, kFighters = 3, kNewStages = 4, kCategories = 6 };

struct Entry {
  const char* name;      // as the menu's row reads ("Particles": the effects)
  const char* key;       // MELEE_TEST_MODS_SCOPE's word for it; nullptr: always on
  const char* setting;   // its settings file line; nullptr: always on
  bool on_by_default;    // in a player's run with no line
};

extern const Entry kTable[kCategories];

// Whether `category` is on in this run (false for a number outside the table).
bool on(int category);
// Bit c: category c is on (MU_CMD_MOD_BROWSER 8's second byte, before launch restrictions).
uint8_t mask();
// on(category); when it is off, the first time a path asks says so in the log, once a category:
// "<what>" is what is not loaded ("installed fighters and their plugins are not loaded").
bool gate(int category, const char* what);
// One line for the log: "Characters, Stages, Particles, New Stages on; Fighters coming soon"
// and where that comes from. `off_this_launch`: the on categories (bits as mask()) this launch cannot
// use, listed apart ("; Fighters off in this launch": no fighters folder, --fighters-dir none).
std::string describe(uint8_t off_this_launch = 0);

// ---- the settings file (gx/settings_file.cpp) ----
// Before a file is read: every switch as the table says.
void reset_settings();
// A settings line ("modsparticles", "1"; also "modsparticles=1" as the key with no value). True when
// it was one of these.
bool load_setting(const std::string& key, const std::string& value);
// The lines to write for settings that differ from the default.
std::string settings_lines();
// The file's own choice for `category` (the table's default without a line).
bool setting(int category);
void set_setting(int category, bool on);   // tests

}  // namespace host::release_scope
