// The Mods categories' release switches (host/release_scope.h), the host's half: the table's
// defaults (Fighters off), settings overrides and writeback, MELEE_TEST_MODS_SCOPE, the byte the game's
// menu gets (MU_CMD_MOD_BROWSER 8), and Fighters off advertising nothing online (no custom-fighters
// capability bit in SendBuild, no content list). The game's rows: sourceport/game/tests/mods_release.c.
// SPDX-License-Identifier: GPL-2.0-or-later
#include "gx/pc_settings.h"
#include "host/host.h"
#include "host/online_fighters.h"
#include "host/public_build.h"
#include "host/release_scope.h"
#include "host/test_env.h"
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <process.h>
#include <string>

namespace {
int g_failures = 0;
#define CHECK(cond) do { if (!(cond)) { std::printf("FAIL %s:%d  %s\n", __FILE__, __LINE__, #cond); ++g_failures; } } while (0)

namespace rs = host::release_scope;

std::filesystem::path g_path;

// Loads a settings file holding `text`; returns the mask the menu would get.
unsigned load(const std::string& text) {
  { std::ofstream f(g_path, std::ios::binary | std::ios::trunc); f << text; }
  gx::RenderOptions options;
  options.settings_path = g_path.string();
  int volume = 0;
  gx::load_pc_settings(options, volume);
  return rs::mask();
}

std::string saved_text() {
  gx::RenderOptions options;
  options.settings_path = g_path.string();
  int volume = 0;
  gx::load_pc_settings(options, volume);
  CHECK(gx::save_pc_settings(options, volume));
  std::ifstream f(g_path, std::ios::binary);
  return std::string((std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>());
}

void set_scope(const char* v) { _putenv_s("MELEE_TEST_MODS_SCOPE", v ? v : ""); }
}  // namespace

int main() {
  host::options.quiet = true;   // gate() logs; no log file from a test
  host::test_env::automated = false;   // a player's run
  set_scope(nullptr);
  const std::filesystem::path dir =
      std::filesystem::temp_directory_path() / ("mu_release_scope_test_" + std::to_string(_getpid()));
  std::filesystem::create_directories(dir);
  g_path = dir / "settings.txt";

  // The table: registered categories in the game's order, with a gap before New Stages.
  CHECK(std::string(rs::kTable[rs::kCharacters].name) == "Characters" && rs::kTable[rs::kCharacters].setting == nullptr);
#ifdef MU_STAGE_SKINS_DISABLED
  constexpr unsigned look_bit = 0;
  CHECK(!rs::kTable[rs::kStages].name);
#else
  constexpr unsigned look_bit = 0x02;
  CHECK(std::string(rs::kTable[rs::kStages].name) == "Stages" && rs::kTable[rs::kStages].setting == nullptr);
#endif
  CHECK(std::string(rs::kTable[rs::kParticles].setting) == "modsparticles" && rs::kTable[rs::kParticles].on_by_default);
  CHECK(std::string(rs::kTable[rs::kFighters].setting) == "modsfighters" && !rs::kTable[rs::kFighters].on_by_default);
  constexpr unsigned stage_bit = MU_NEW_STAGES ? 0x10 : 0;
  if (stage_bit)
    CHECK(std::string(rs::kTable[rs::kNewStages].setting) == "modsnewstages" && rs::kTable[rs::kNewStages].on_by_default);
  else
    CHECK(!rs::kTable[rs::kNewStages].name && !rs::gate(rs::kNewStages, "test"));
  constexpr unsigned menu_bit = MU_EXTRA_MOD_CATEGORY ? 0x20 : 0;
  constexpr unsigned particle_bit = 1u << rs::kParticles;
  constexpr unsigned fighter_bit = 1u << rs::kFighters;
  constexpr unsigned defaults = 0x01 | look_bit | particle_bit | stage_bit | menu_bit;
  constexpr unsigned all = defaults | fighter_bit;
  const std::string description = std::string("Characters") + (look_bit ? ", Stages" : "") +
                                  ", Particles" + (stage_bit ? ", New Stages" : "") +
                                  (menu_bit ? ", Menus" : "") + " on; Fighters coming soon";
  if (menu_bit) {
    CHECK(rs::kTable[5].setting && std::string(rs::kTable[5].setting) == "modsmenus" && rs::kTable[5].on_by_default);
  } else {
    CHECK(!rs::kTable[5].name && !rs::gate(5, "test"));
  }
  rs::reset_settings();
  CHECK(rs::mask() == defaults);
  CHECK(rs::on(rs::kCharacters) && rs::on(rs::kStages) == (look_bit != 0));
  CHECK(rs::on(rs::kParticles) && !rs::on(rs::kFighters) && rs::on(rs::kNewStages) == (stage_bit != 0) && rs::on(5) == (menu_bit != 0));
  CHECK(!rs::gate(rs::kFighters, "test") && rs::gate(rs::kCharacters, "test"));
  CHECK(!host::online_fighters::enabled());
  CHECK(!rs::on(-1) && !rs::on(rs::kCategories));
  CHECK(rs::describe() == description);

  // Both INI forms can override the defaults. Write back only values that differ.
  CHECK(load("vsync 1\n") == defaults);
  CHECK(load("modsparticles 0\nmodsfighters\nmodsmenus 2\n") == (defaults & ~(particle_bit | menu_bit)));
  CHECK(load("modsmenus 0\n") == (defaults & ~menu_bit));
  CHECK((saved_text().find("\nmodsmenus 0") != std::string::npos) == (menu_bit != 0));
  const struct { const char* key; const char* value; unsigned overridden; } lines[] = {
      {"modsparticles", "0", defaults & ~particle_bit}, {"modsfighters", "1", all}};
  for (const auto& l : lines) {
    const std::string line = std::string(l.key) + " " + l.value;
    CHECK(load("vsync 1\n" + line + "\n") == l.overridden);
    CHECK(load(std::string(l.key) + "=" + l.value + "\r\n") == l.overridden);
    const std::string text = saved_text();
    CHECK(text.find("\n" + line) != std::string::npos);
    CHECK(rs::mask() == l.overridden);
  }
  CHECK(load("modsparticles 1\nmodsfighters 1\nmodsnewstages 1\nmodsmenus 1\n") == all);
  CHECK(host::online_fighters::enabled() && rs::gate(rs::kFighters, "test"));
  CHECK(rs::describe(fighter_bit).find("; Fighters off in this launch") != std::string::npos);
  CHECK(saved_text().find("\nmodsparticles") == std::string::npos);
  CHECK(load("modsnewstages=0\nmodsfighters 0\nmodsmenus 1\n") == (defaults & ~stage_bit));
  CHECK(!host::online_fighters::enabled());
  CHECK((saved_text().find("\nmodsnewstages 0") != std::string::npos) == (stage_bit != 0));
  // A file read again without the line goes back to the defaults (nothing sticks from the last file).
  CHECK(load("vsync 1\n") == defaults);
  {
    // The defaults are not written: the next release's own table applies to a file saved by this one.
    const std::string text = saved_text();
    CHECK(text.find("\nmodsparticles") == std::string::npos && text.find("\nmodsfighters") == std::string::npos);
    CHECK(text.find("\nmodsnewstages") == std::string::npos && text.find("\nmodsmenus") == std::string::npos);
  }

  rs::set_setting(rs::kFighters, true);
  CHECK(host::online_fighters::enabled());
  rs::reset_settings();
  CHECK(!host::online_fighters::enabled());

  if (host::public_build::kOn) {
    // A public build: an automated run is a player's run (the table plus the file's lines), and
    // MELEE_TEST_MODS_SCOPE does nothing.
    host::test_env::automated = true;
    CHECK(rs::mask() == defaults && !host::online_fighters::enabled());
    rs::set_setting(rs::kParticles, false);
    for (const char* scope : {"all", "particles,fighters"}) {
      set_scope(scope);
      CHECK(rs::mask() == (defaults & ~particle_bit) && !host::online_fighters::enabled());
    }
    rs::set_setting(rs::kFighters, true);
    CHECK(rs::mask() == (all & ~particle_bit) && host::online_fighters::enabled());
    rs::reset_settings();
    CHECK(rs::describe() == description);
    set_scope(nullptr);
    host::test_env::automated = false;
    std::error_code ec;
    std::filesystem::remove_all(dir, ec);
    if (g_failures == 0) std::printf("release scope (public build): all checks passed\n");
    return g_failures == 0 ? 0 : 1;
  }

  // An automated run (--hidden, --headless, --script): every category unless MELEE_TEST_MODS_SCOPE
  // says otherwise ("release": the table and the file's lines; a list adds categories; "all").
  host::test_env::automated = true;
  rs::set_setting(rs::kParticles, false);
  CHECK(rs::mask() == all && host::online_fighters::enabled());
  set_scope("release");
  CHECK(rs::mask() == (defaults & ~particle_bit) && !host::online_fighters::enabled());
  set_scope("particles");
  CHECK(rs::mask() == defaults && !host::online_fighters::enabled());
  set_scope("fighters,modsmenus");
  CHECK(rs::mask() == (all & ~particle_bit) && host::online_fighters::enabled());
  set_scope("all");
  CHECK(rs::mask() == all);
  rs::reset_settings();
  set_scope(nullptr);
  host::test_env::automated = false;
  CHECK(rs::mask() == defaults);

  std::error_code ec;
  std::filesystem::remove_all(dir, ec);
  if (g_failures == 0) std::printf("release scope: all checks passed\n");
  return g_failures == 0 ? 0 : 1;
}
