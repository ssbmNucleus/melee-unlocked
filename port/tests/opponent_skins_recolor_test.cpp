// An opponent's skin in the color played (host/opponent_skins.h costume_of_slot, recolor_form): Teams
// puts a player in their team's color after the pick that named the skin, so the receiving machine is
// asked for another costume file of the same fighter than the one the skin was fetched for. It must
// serve the same skin there, built for that slot (its symbols that slot's, its skeleton and rest pose
// that slot's retail ones), not the retail costume. Synthetic costume files (as
// costume_served_form_test.cpp builds them); offline, no disc.
// SPDX-License-Identifier: GPL-2.0-or-later
#include "opponent_skins.h"

#include "cosmetic_mods.h"
#include "costume_served_form.h"
#include "test_fixtures.h"

#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <memory>
#include <string>
#include <utility>
#include <vector>

namespace {
int failures = 0;
void check(bool condition, const std::string& message) {
  if (!condition) { std::fprintf(stderr, "FAIL: %s\n", message.c_str()); ++failures; }
  else std::printf("ok   %s\n", message.c_str());
}

std::vector<uint8_t> fox(const std::string& colour, float rest_delta, uint8_t texture, uint32_t joint2_flags = 0) {
  test_fixture::Options options;
  options.colour = colour;
  options.rest_delta = rest_delta;
  options.texture = texture;
  options.joint2_flags = joint2_flags;
  return test_fixture::costume(options);
}

bool has(const std::vector<uint8_t>& f, const std::string& s) { return std::search(f.begin(), f.end(), s.begin(), s.end()) != f.end(); }

uint32_t crc32_of(const std::vector<uint8_t>& b) {
  uint32_t c = 0xFFFFFFFFu;
  for (const uint8_t byte : b) {
    c ^= byte;
    for (int k = 0; k < 8; ++k) c = (c >> 1) ^ (0xEDB88320u & (0u - (c & 1)));
  }
  return ~c;
}

// A zip of stored files (as skin_fetch_test.cpp builds one), names exactly as given (bytes, any code page).
std::vector<uint8_t> stored_zip(const std::vector<std::pair<std::string, std::vector<uint8_t>>>& files) {
  std::vector<uint8_t> out, central;
  const auto u16 = [](std::vector<uint8_t>& v, uint32_t x) { v.push_back((uint8_t)x); v.push_back((uint8_t)(x >> 8)); };
  const auto u32 = [&](std::vector<uint8_t>& v, uint32_t x) { u16(v, x & 0xFFFF); u16(v, x >> 16); };
  for (const auto& [name, data] : files) {
    const uint32_t offset = (uint32_t)out.size(), crc = crc32_of(data), size = (uint32_t)data.size();
    u32(out, 0x04034b50); u16(out, 20); u16(out, 0); u16(out, 0); u16(out, 0); u16(out, 0x21);
    u32(out, crc); u32(out, size); u32(out, size); u16(out, (uint32_t)name.size()); u16(out, 0);
    out.insert(out.end(), name.begin(), name.end());
    out.insert(out.end(), data.begin(), data.end());
    u32(central, 0x02014b50); u16(central, 20); u16(central, 20); u16(central, 0); u16(central, 0); u16(central, 0);
    u16(central, 0x21); u32(central, crc); u32(central, size); u32(central, size); u16(central, (uint32_t)name.size());
    u16(central, 0); u16(central, 0); u16(central, 0); u16(central, 0); u32(central, 0); u32(central, offset);
    central.insert(central.end(), name.begin(), name.end());
  }
  const uint32_t at = (uint32_t)out.size();
  out.insert(out.end(), central.begin(), central.end());
  u32(out, 0x06054b50); u16(out, 0); u16(out, 0); u16(out, (uint32_t)files.size()); u16(out, (uint32_t)files.size());
  u32(out, (uint32_t)central.size()); u32(out, at); u16(out, 0);
  return out;
}

}  // namespace

int main() {
  using host::skins::costume_of_slot;
  bool partner = true;

  // Which costume a slot is, for a pick's fighter (CSS numbers: 2 Fox, 14 Ice Climbers, 18 Zelda, 19 Sheik).
  check(costume_of_slot(2, "PlFxOr.dat", false, &partner) == 1 && !partner, "Fox: PlFxOr.dat is costume 1");
  check(costume_of_slot(2, "plfxgr.dat", false, &partner) == 3 && !partner, "Fox: any case");
  check(costume_of_slot(2, "PlFcNr.dat", true, &partner) == -1, "Fox: Falco's file is none of his");
  check(costume_of_slot(2, "", true, &partner) == -1, "no slot");
  const std::string nana = host::skins::partner_slot(14, 1);
  check(!nana.empty() && costume_of_slot(14, nana, true, &partner) == 1 && partner, "Ice Climbers: Nana's " + nana + " is the partner of costume 1");
  check(costume_of_slot(14, nana, false, &partner) == -1, "Ice Climbers: no partner file kept, no partner slot");
  const std::string sheik = host::cosmetics::costume_slot_file(19, 2);
  check(!sheik.empty() && costume_of_slot(18, sheik, true, &partner) == 2 && partner, "Zelda: Sheik's " + sheik + " is the partner of costume 2");

  // The opponent picked Fox's default color with a skin made for it; Teams plays them in orange.
  host::skins::PortSkin remote;
  remote.state = host::skins::PortState::kReady;
  remote.character = 2;
  remote.costume = 0;
  remote.slot = "PlFxNr.dat";
  remote.generation = 7;
  const std::vector<uint8_t> skin = fox("Nr", 0, 0x77);
  remote.source = std::make_shared<const std::vector<uint8_t>>(skin);
  remote.bytes = remote.source;
  // Orange's retail skeleton differs a little from the default's (within the importer's tolerance).
  const std::vector<uint8_t> retail_or = fox("Or", 0.0005f, 0x11);
  // The lookup before 2026-11-24 asked for the picked file's name only: orange found nothing.
  check(remote.slot != "PlFxOr.dat", "the picked file is not the one played (the case that showed the retail costume)");
  std::string why;
  const auto served = host::skins::recolor_form(remote, "PlFxOr.dat", retail_or, &why);
  check(served != nullptr, "served in orange: " + why);
  if (served) {
    check(has(*served, "PlyFox5KOr_Share_joint") && has(*served, "PlyFox5KOr_Share_matanim_joint") && !has(*served, "PlyFox5K_Share"),
          "served in orange: its symbols are orange's");
    check(host::cosmetics::testing::inspect_dat(*served).target_path == "PlFxOr.dat", "served in orange: identifies as PlFxOr.dat");
    std::string differ;
    check(host::skins::skeleton_identical(retail_or, *served, &differ), "served in orange: the skeleton and rest pose are orange's retail ones " + differ);
    std::vector<uint8_t> marks;   // compared as bytes (a std::string's chars past 0x7F are negative)
    for (uint8_t i = 0; i < 0x20; ++i) marks.push_back((uint8_t)(0x77 + i));
    check(std::search(served->begin(), served->end(), marks.begin(), marks.end()) != served->end(),
          "served in orange: the skin's own textures");
  }
  // Not the fighter's costume, or no skin ready: nothing (the retail costume).
  // (Each call before its message: the reason printed is that call's own.)
  bool none = host::skins::recolor_form(remote, "PlFcOr.dat", retail_or, &why) == nullptr;
  check(none && why.find("no costume of this pick's fighter") != std::string::npos, "another fighter's slot: nothing (" + why + ")");
  host::skins::PortSkin working = remote;
  working.state = host::skins::PortState::kWorking;
  none = host::skins::recolor_form(working, "PlFxOr.dat", retail_or, &why) == nullptr;
  check(none, "a skin not ready: nothing (" + why + ")");
  host::skins::PortSkin no_source = remote;
  no_source.source.reset();
  none = host::skins::recolor_form(no_source, "PlFxOr.dat", retail_or, &why) == nullptr;
  check(none && why.find("no costume file kept") != std::string::npos, "no costume file kept: nothing (" + why + ")");
  // The color played's retail rest pose far from the skin's: served all the same, on that color's retail
  // skeleton (the peer rule, as in the color picked; before 2026-11-25 this was refused).
  {
    const std::vector<uint8_t> far_or = fox("Or", 0.5f, 0x11);
    const auto far = host::skins::recolor_form(remote, "PlFxOr.dat", far_or, &why);
    std::string differ;
    check(far && host::skins::skeleton_identical(far_or, *far, &differ),
          "beyond tolerance in the color played: served on that color's retail skeleton (" + why + differ + ")");
  }
  // What the simulation reads beyond the rest pose still refuses there: the color played's retail joint
  // has a non-visual flag (a quaternion rotation) the skin's does not.
  none = host::skins::recolor_form(remote, "PlFxOr.dat", fox("Or", 0, 0x11, 1u << 17), &why) == nullptr;
  check(none && why.find("served form") != std::string::npos && why.find("flags differ") != std::string::npos,
        "another non-visual flag in the color played: refused (" + why + ")");

  // A skin download whose files are named in a legacy code page (CP437 0x82, not UTF-8): the costume is
  // still found, and nothing throws (the fetch worker had no handler; the review of 2026-11-24).
  {
    const std::vector<uint8_t> orange = fox("Or", 0, 0x33);
    const auto zip = stored_zip({{"Caf\x82 Fox/read me \x82.txt", {'h', 'i'}}, {"Caf\x82 Fox/PlFxOr \x82t\x82.dat", orange}});
    std::vector<uint8_t> dat;
    bool threw = false, found = false;
    try {
      found = host::skins::costume_from_download(zip, "PlFxOr.dat", "", &dat, &why);
    } catch (...) {
      threw = true;
    }
    check(!threw && found && dat == orange, "legacy-encoded names in a download: the costume found, nothing thrown");
  }

  // An extra color (a Fox skin made for "Bk", which Fox has no file for; owner, 2026-11-30) plays in its
  // Default slot only: picked there, then played in orange by Teams, the receiver does not rebuild it
  // (the retail costume, as on the wearer's machine).
  {
    host::skins::PortSkin extra = remote;
    const std::vector<uint8_t> bk = fox("Bk", 0, 0x55), retail_nr = fox("Nr", 0, 0x11);
    extra.source = std::make_shared<const std::vector<uint8_t>>(bk);
    none = host::skins::recolor_form(extra, "PlFxOr.dat", retail_or, &why) == nullptr;
    check(none && why.find("plays in its Default slot only") != std::string::npos, "an extra color in the color played: nothing (" + why + ")");
    // In its Default slot: the same bytes as the wearer's own form from the file as installed.
    std::vector<uint8_t> installed;
    const auto identity = host::cosmetics::testing::inspect_costume(bk, &installed);
    const auto peer = host::skins::costume_served_form(retail_nr, bk, "PlFxNr.dat", host::skins::peer_skin_policy());
    const auto own = host::skins::wearer_form(retail_nr, installed, "PlFxNr.dat", true);
    check(identity.extra_colour == "Bk" && peer.ok && own.ok && peer.bytes == own.bytes,
          "an extra color in its Default slot: receiver and wearer build the same bytes");
  }

  // The test hook's download (costume_from_download): retail costumes first, as before extra colors.
  {
    const std::vector<uint8_t> nr = fox("Nr", 0, 0x21), bk = fox("Bk", 0, 0x22), pr = fox("Pr", 0, 0x23), gr = fox("Gr", 0, 0x24);
    std::vector<uint8_t> dat;
    // The download's choice, then the reason it gave (read after the call).
    const auto from = [&](std::vector<std::pair<std::string, std::vector<uint8_t>>> files, const char* slot) {
      dat.clear();
      why.clear();
      return host::skins::costume_from_download(stored_zip(files), slot, "", &dat, &why);
    };
    check(from({{"PlFxNr.dat", nr}, {"PlFxBk.dat", bk}}, "PlFxNr.dat") && dat == nr,
          "hook: retail Default and an extra color, the Default asked for: the retail file");
    check(from({{"PlFxBk.dat", bk}, {"PlFxNr.dat", nr}}, "PlFxGr.dat") && dat == nr,
          "hook: retail Default and an extra color, green asked for: the only retail file, as before");
    check(from({{"PlFxBk.dat", bk}}, "PlFxNr.dat") && dat == bk, "hook: an extra color alone: taken");
    const bool none = !from({{"PlFxBk.dat", bk}, {"PlFxPr.dat", pr}}, "PlFxNr.dat");
    check(none, "hook: two extra colors and no retail file: none (" + why + ")");
    check(from({{"PlFxGr.dat", gr}, {"PlFxBk.dat", bk}, {"PlFxNr.dat", nr}}, "PlFxGr.dat") && dat == gr,
          "hook: the exact retail file among several: taken");
  }

  // What an opponent's pick may wear: the listed file itself, one costume file of the pick's fighter
  // (of any color: the served form is built for the slot played, as before this rule).
  {
    const std::vector<uint8_t> green = fox("", 0, 0x33), orange = fox("Or", 0, 0x33);
    check(host::skins::pick_costume_file(orange, "PlFxOr.dat", &why), "pick's file: the costume made for the pick's slot is taken");
    check(host::skins::pick_costume_file(green, "PlFxOr.dat", &why), "pick's file: the fighter's costume of another color is taken too");
    check(!host::skins::pick_costume_file(orange, "PlFcOr.dat", &why) && why.find("not for the fighter") != std::string::npos,
          "pick's file: a costume of another fighter refused (" + why + ")");
    check(!host::skins::pick_costume_file(stored_zip({{"PlFxOr.dat", orange}}), "PlFxOr.dat", &why) &&
              why.find("archive") != std::string::npos,
          "pick's file: an archive refused, whatever it holds (" + why + ")");
    check(!host::skins::pick_costume_file({'n', 'o', 't', ' ', 'a', ' ', 'f', 'i', 'l', 'e'}, "PlFxOr.dat", &why),
          "pick's file: bytes that are no costume file refused");
  }

  // A costume file's name as the game gives it: Captain Falcon's red costume is "PlCaRe." in the
  // game's own table, and is PlCaRe.dat here; every other name is left as it is.
  {
    using host::skins::costume_file_name;
    check(costume_file_name("PlCaRe.") == "PlCaRe.dat", "the game's name PlCaRe. is the costume file PlCaRe.dat");
    check(costume_file_name("PlCaRe.dat") == "PlCaRe.dat" && costume_file_name("PlFxGr.dat") == "PlFxGr.dat" &&
              costume_file_name("PlPs.usd") == "PlPs.usd" && costume_file_name("PlCaRe").empty() == false &&
              costume_file_name("PlCaRe") == "PlCaRe" && costume_file_name("").empty(),
          "a name with an extension, with none, or empty is left as it is");
    check(costume_of_slot(0, costume_file_name("PlCaRe."), false, &partner) == 2 && costume_of_slot(0, "PlCaRe.", false, &partner) == -1,
          "...: as PlCaRe.dat it is Captain Falcon's costume 2; with the bare dot it names none");
  }

  // Where opponents' skins apply: the "opponentskins" setting's three values, in each online mode
  // (0 Ranked, 1 Unranked, 2 Direct, 3 Teams; -1 no session).
  {
    using host::skins::Scope;
    using host::skins::scope_applies;
    for (int mode = -1; mode <= 3; ++mode) {
      const std::string m = " (mode " + std::to_string(mode) + ")";
      check(scope_applies(Scope::kEverywhere, mode), "scope everywhere: applies" + m);
      check(!scope_applies(Scope::kOff, mode), "scope off: never applies" + m);
      check(scope_applies(Scope::kDirectTeams, mode) == (mode != 0 && mode != 1),
            "scope Direct and Teams only: not in Ranked or Unranked" + m);
    }
    check(host::skins::kDefaultScope == Scope::kEverywhere && host::skins::scope() == Scope::kEverywhere,
          "the default scope: everywhere (unchanged from 0.1.1)");
    check(host::skins::scope_of_setting("0") == Scope::kOff && host::skins::scope_of_setting("1") == Scope::kEverywhere &&
              host::skins::scope_of_setting("2") == Scope::kDirectTeams && host::skins::scope_of_setting("") == Scope::kEverywhere &&
              host::skins::scope_of_setting("7") == Scope::kEverywhere,
          "the setting's text: 0 off, 2 Direct and Teams only, anything else everywhere (a 0.1.1 file's 1)");
    // The session's mode decides while the scope is Direct and Teams only: what is sent, and what an
    // opponent's pick starts.
    static int mode_now = 2;
    host::skins::set_mode_probe([]() -> int { return mode_now; });
    slippi::skin_wire::Record record;
    // The scope controls whether the job starts. A mismatched record then refuses locally,
    // before the worker can look up the fixture's fake IDs on the site.
    record.port = 1; record.character = 3; record.costume = 1;
    record.file.mod_id = 5; record.file.file_id = 6; record.file.sha256.fill(0x22);
    const auto asks = [&](Scope scope, int mode) {
      host::skins::reset();
      host::skins::set_scope(scope);
      mode_now = mode;
      host::skins::opponent_selected(1, 2, 1, {record});
      return host::skins::port_skin(1).state != host::skins::PortState::kNone;   // a fetch was started for it
    };
    check(asks(Scope::kEverywhere, 1) && asks(Scope::kEverywhere, 0) && asks(Scope::kEverywhere, 2),
          "scope everywhere: an opponent's skin is asked for in Unranked, Ranked and Direct");
    check(asks(Scope::kDirectTeams, 2) && asks(Scope::kDirectTeams, 3), "scope Direct and Teams only: asked for in Direct and Teams");
    check(!asks(Scope::kDirectTeams, 1) && !asks(Scope::kDirectTeams, 0),
          "scope Direct and Teams only: not asked for in Unranked or Ranked");
    check(!asks(Scope::kOff, 2) && !asks(Scope::kOff, 1), "scope off: never asked for");
    mode_now = 1;
    host::skins::set_scope(Scope::kDirectTeams);
    check(!host::skins::enabled(), "scope Direct and Teams only: does not apply in an Unranked session");
    std::vector<uint8_t> payload;
    check(!host::skins::local_payload(0, 2, 1, &payload) && payload.empty(), "...: nothing is sent for the player's own pick there");
    mode_now = 2;
    check(host::skins::enabled(), "...: applies in a Direct session");
    host::skins::set_enabled(false);
    check(host::skins::scope() == Scope::kOff, "set_enabled(false) is scope off");
    host::skins::set_enabled(true);
    check(host::skins::scope() == Scope::kEverywhere, "set_enabled(true) is scope everywhere");
    host::skins::set_mode_probe(nullptr);
    host::skins::reset();
  }

  std::printf("%s (%d failure%s)\n", failures ? "FAIL" : "PASS", failures, failures == 1 ? "" : "s");
  std::fflush(nullptr);
  // Like the game host, exit without unwinding globals used by the detached skin worker.
  std::_Exit(failures ? 1 : 0);
}
