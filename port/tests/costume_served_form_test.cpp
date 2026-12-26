// costume_served_form (host/costume_served_form.h) on synthetic costume files: what is served, what is
// refused, and that a served skeleton is the retail one bit for bit.
// SPDX-License-Identifier: GPL-2.0-or-later
#include "costume_served_form.h"

#include "cosmetic_mods.h"
#include "host.h"
#include "old_rename_roots.h"

#include <algorithm>
#include <cstdarg>
#include <cstdio>
#include <cstring>
#include <functional>
#include <string>
#include <tuple>
#include <utility>
#include <vector>

#define MU_TEST_MISSING_DISC
#include "test_fixtures.h"
#undef MU_TEST_MISSING_DISC

// The cosmetic catalog (cosmetic_*.cpp, linked for its identity, structure and skeleton checks) needs these three.
namespace host {
void log(const char* format, ...) {
  va_list args; va_start(args, format); std::vfprintf(stdout, format, args); va_end(args);
  std::fputc('\n', stdout);
}
}

namespace {
int failures = 0;
void check(bool condition, const std::string& message) {
  if (!condition) { std::fprintf(stderr, "FAIL: %s\n", message.c_str()); ++failures; }
}

using test_fixture::costume;
using test_fixture::Dat;
using test_fixture::get32;
using test_fixture::kPi;
using test_fixture::Options;
using test_fixture::put32;

void expect(const host::skins::ServedForm& r, bool ok, const std::string& reason_part, const std::string& name) {
  check(r.ok == ok, name + ": ok " + (r.ok ? "true" : "false") + " (" + r.reason + ")");
  if (!reason_part.empty()) check(r.reason.find(reason_part) != std::string::npos, name + ": reason \"" + r.reason + "\" lacks \"" + reason_part + "\"");
  if (r.ok) check(!r.bytes.empty(), name + ": no bytes served");
  else check(r.bytes.empty(), name + ": bytes served on refusal");
  std::printf("%-34s %s: %s\n", name.c_str(), r.ok ? "served" : "refused", r.reason.c_str());
}

bool has_symbol(const std::vector<uint8_t>& f, const std::string& symbol) {
  return std::search(f.begin(), f.end(), symbol.begin(), symbol.end()) != f.end();
}

}  // namespace

int main() {
  using host::skins::costume_served_form;
  using host::skins::ServedFormPolicy;
  const auto retail = costume({});
  const std::string slot = "PlFxGr.dat";

  {
    Options o; o.texture = 0x77;
    const auto skin = costume(o);
    const auto r = costume_served_form(retail, skin, slot);
    expect(r, true, "5 joints in 1 skeleton roots", "same slot, new textures");
    check(r.bytes == skin, "same slot: served bytes are the skin's own");
    check(r.snapped == 0, "same slot: nothing snapped");
    check(r.source_slot == "PlFxGr.dat", "same slot: source slot");
  }
  {
    Options o; o.colour = "Or"; o.texture = 0x55;
    const auto r = costume_served_form(retail, costume(o), slot);
    expect(r, true, "", "renamed from Orange");
    check(has_symbol(r.bytes, "PlyFox5KGr_Share_joint") && has_symbol(r.bytes, "PlyFox5KGr_Share_matanim_joint") &&
              !has_symbol(r.bytes, "PlyFox5KOr_"), "renamed: symbols are the target slot's");
    check(r.source_slot == "PlFxOr.dat", "renamed: source slot");
    check(host::cosmetics::testing::inspect_dat(r.bytes).target_path == "PlFxGr.dat", "renamed: identifies as the target");
  }
  {
    Options o; o.colour = "Nr";
    expect(costume_served_form(retail, costume(o), slot), true, "", "renamed from the default colour");
  }
  {
    Options o; o.rest_delta = 0.0005f;
    const auto skin = costume(o);
    const auto r = costume_served_form(retail, skin, slot);
    expect(r, true, "1 rest poses replaced", "rest pose within tolerance");
    std::string why;
    check(host::skins::skeleton_identical(retail, r.bytes, &why), "within tolerance: skeleton is retail's: " + why);
    check(!host::skins::skeleton_identical(retail, skin, nullptr), "within tolerance: the skin itself was not");
  }
  {
    Options o; o.rest_delta = 0.5f;
    const auto skin = costume(o);
    expect(costume_served_form(retail, skin, slot), false, "rest pose differs", "rest pose beyond tolerance");
    ServedFormPolicy snap; snap.snap_any_rest_pose = true;
    const auto r = costume_served_form(retail, skin, slot, snap);
    expect(r, true, "1 rest poses replaced", "beyond tolerance, snap any size");
    check(host::skins::skeleton_identical(retail, r.bytes, nullptr), "snap any size: skeleton is retail's");
    // Only the rest pose changed: everything else is the skin's.
    size_t differing = 0;
    for (size_t i = 0; i < skin.size(); ++i) differing += skin[i] != r.bytes[i];
    check(r.bytes.size() == skin.size() && differing > 0 && differing <= 4, "snap any size: only the rest pose bytes change");
  }
  { Options o; o.cut = true; expect(costume_served_form(retail, costume(o), slot), false, "joint count differs", "cut skeleton (L1)"); }
  { Options o; o.extra_skeleton_root = true; expect(costume_served_form(retail, costume(o), slot), false, "unknown skeleton root", "unknown skeleton symbol (L2)"); }
  { Options o; o.extra_matanim_root = true; expect(costume_served_form(retail, costume(o), slot), false, "unknown joint root", "unknown matanim joint root"); }
  { Options o; o.extra_data_root = true; o.colour = "La";
    const auto r = costume_served_form(retail, costume(o), slot);
    expect(r, true, "", "extra data root (mexCostume)");
    check(has_symbol(r.bytes, "mexCostume"), "extra data root: kept, unread"); }
  { Options o; o.reshape = true; expect(costume_served_form(retail, costume(o), slot), false, "hierarchy differs", "shape mismatch (L3)"); }
  { Options o; o.odd_flags = true; expect(costume_served_form(retail, costume(o), slot), false, "flags differ", "non-visual joint flags"); }
  { Options o; o.constraint = true; expect(costume_served_form(retail, costume(o), slot), false, "constraint", "joint constraint"); }
  // The importer's structure rule (mod_data_safety.h): the particle flag is a visual flag, so the skeleton
  // walk lets it through, but the importer refuses a particle joint with a particle list; so does serving.
  { Options o; o.particle_joint = true;
    expect(costume_served_form(retail, costume(o), slot), false, "particle joint", "particle joint (importer rule)"); }
  { Options o; o.unbound_envelope = true;
    // The retail file must carry the same extra joint for the trees to match; the loose joint is not in the tree.
    expect(costume_served_form(retail, costume(o), slot), false, "bind matrix", "envelope on an unbound joint"); }
  {
    Options o; o.dobjs = 124;
    const auto many = costume(o);
    expect(costume_served_form(retail, many, slot), true, "", "124 display objects");
    o.dobjs = 125;
    expect(costume_served_form(retail, costume(o), slot), false, "display objects", "125 display objects");
  }
  { Options o; o.fighter = "Falco"; o.colour = "Gr"; expect(costume_served_form(retail, costume(o), slot), false, "not a Fox costume", "another fighter's skin"); }
  { expect(costume_served_form(retail, costume({}), "PlFxOr.dat"), false, "not the retail PlFxOr.dat", "reference for another slot"); }
  {
    Options o; o.colour = "Bk";   // m-ex's extra colours: Fox has no black on the retail disc
    expect(costume_served_form(retail, costume(o), slot), false, "no retail slot", "extra colour source (default)");
    ServedFormPolicy extra; extra.allow_extra_colour_source = true;
    Options nr; nr.colour = "Nr";
    expect(costume_served_form(costume(nr), costume(o), "PlFxNr.dat", extra), true, "", "extra colour source (allowed), Default");
    expect(costume_served_form(costume(nr), costume(o), "PlFxNr.dat", host::skins::peer_skin_policy()), true, "",
           "extra colour source (peer rule, since 2026-11-30), Default");
    expect(costume_served_form(retail, costume(o), slot, extra), false, "plays in its Default slot only",
           "extra colour source (allowed), another color");
  }
  {
    // A skin made for a color its fighter does not have plays over the fighter's Default slot (owner,
    // 2026-11-30). inspect_costume names that slot; the catalog hands the costume slots the file renamed
    // to it (cosmetic_profile.cpp load_runtime_asset_locked), and an opponent's machine renames the file
    // as published the same way (served form step 3): the wearer's form and the opponent's are one.
    namespace t = host::cosmetics::testing;
    using host::skins::peer_skin_policy;
    using host::skins::wearer_form;
    Options nr; nr.colour = "Nr";
    const auto retail_nr = costume(nr);
    const std::string nr_slot = "PlFxNr.dat";
    check(t::inspect_dat(retail_nr).target_path == nr_slot, "extra colour: the Default fixture is PlFxNr.dat");
    // As m-ex exports one (post 15866's PlFxPr.dat: PlyFox5KPr_Share_joint and its matanim), with its
    // mexCostume root; "Bk" is a color another fighter has, Fox not.
    for (const char* code : {"Pr", "Bk"}) {
      const std::string c = code;
      Options extra = nr; extra.colour = c; extra.texture = 0x29; extra.extra_data_root = true;
      const auto file = costume(extra);
      check(!t::inspect_dat(file).ok, "extra colour " + c + ": no retail slot by its own roots");
      std::vector<uint8_t> installed;
      const auto id = t::inspect_costume(file, &installed);
      check(id.ok && id.target_path == nr_slot && id.extra_colour == c && id.character == "Fox" && id.costume == "Default",
            "extra colour " + c + ": installed as Fox's Default (" + id.target_path + ", " + id.extra_colour + ", " + id.error + ")");
      check(std::find(id.roots.begin(), id.roots.end(), "PlyFox5K" + c + "_Share_joint") != id.roots.end(),
            "extra colour " + c + ": the catalog keeps the file's own roots");
      check(has_symbol(installed, "PlyFox5K_Share_joint") && has_symbol(installed, "PlyFox5K_Share_matanim_joint") &&
                !has_symbol(installed, "PlyFox5K" + c + "_") && has_symbol(installed, "mexCostume") &&
                t::inspect_dat(installed).target_path == nr_slot,
            "extra colour " + c + ": handed to the game renamed to the Default slot's names");
      std::vector<uint8_t> untouched{1, 2, 3};
      check(t::inspect_costume(retail_nr, &untouched).extra_colour.empty() && untouched == std::vector<uint8_t>{1, 2, 3},
            "extra colour: a retail slot's file is not renamed");

      // Online: the wearer (the file as installed) and an opponent (the file as published).
      const auto own = wearer_form(retail_nr, installed, nr_slot, true);
      const auto peer = costume_served_form(retail_nr, file, nr_slot, peer_skin_policy());
      expect(own, true, "5 joints in 1 skeleton roots match PlFxNr.dat", "extra colour " + c + ": online, own");
      expect(peer, true, "5 joints in 1 skeleton roots match PlFxNr.dat", "extra colour " + c + ": online, peer");
      check(own.bytes == peer.bytes, "extra colour " + c + ": own and peer forms are the same bytes");
      check(wearer_form(retail_nr, file, nr_slot, true).bytes == own.bytes, "extra colour " + c + ": the published file, worn: the same");
      check(host::skins::skeleton_identical(retail_nr, peer.bytes, nullptr), "extra colour " + c + ": the retail Default skeleton");
      check(peer.source_slot == "PlFx" + c + ".dat", "extra colour " + c + ": made for PlFx" + c + ".dat (" + peer.source_slot + ")");
      // Offline: the strict form (its rest pose is the Default's), the same bytes from either file.
      const auto off = wearer_form(retail_nr, installed, nr_slot, false);
      expect(off, true, "5 joints in 1 skeleton roots match PlFxNr.dat", "extra colour " + c + ": offline");
      check(off.bytes == installed && wearer_form(retail_nr, file, nr_slot, false).bytes == off.bytes,
            "extra colour " + c + ": offline, the renamed file from either");
      // The importer's tolerance on its own (no policy) still names no retail slot for the published file.
      expect(costume_served_form(retail_nr, file, nr_slot), false, "no retail slot", "extra colour " + c + ": default policy");
      // Teams in green (any color played but the Default): an extra color plays in its Default slot
      // only, so the opponent's machine refuses to rebuild it there and serves the retail costume; the
      // wearer's builds no other color for it (costume_slots.cpp prepare, build: climbers_install_test
      // --extra-teams), and offline the same.
      expect(costume_served_form(retail, file, slot, peer_skin_policy()), false, "plays in its Default slot only",
             "extra colour " + c + ": in the color played (green), peer");
      expect(host::skins::costume_offline_form(retail, file, slot), false, "plays in its Default slot only",
             "extra colour " + c + ": in green, offline");
    }
    {
      // m-ex's own codes for a fighter's added colors (post 14455's Falco PlFcYx.dat).
      Options fnr; fnr.fighter = "Falco"; fnr.colour = "Nr";
      Options yx = fnr; yx.colour = "Yx"; yx.texture = 0x31;
      std::vector<uint8_t> installed;
      const auto id = t::inspect_costume(costume(yx), &installed);
      check(id.ok && id.target_path == "PlFcNr.dat" && id.extra_colour == "Yx", "Falco Yx: Falco's Default slot");
      const auto peer = costume_served_form(costume(fnr), costume(yx), "PlFcNr.dat", peer_skin_policy());
      expect(peer, true, "", "Falco Yx: online, peer");
      check(peer.bytes == wearer_form(costume(fnr), installed, "PlFcNr.dat", true).bytes, "Falco Yx: own and peer the same");
      // Post 17418's Builder Mario: its matanim root already has the Default's name.
      Options mnr; mnr.fighter = "Mario"; mnr.colour = "Nr";
      Options bd = mnr; bd.colour = "Bd";
      auto mixed = costume(bd);
      const std::string from = "PlyMario5KBd_Share_matanim_joint", to = "PlyMario5K_Share_matanim_joint";
      auto at = std::search(mixed.begin(), mixed.end(), from.begin(), from.end());
      check(at != mixed.end(), "Builder Mario: the fixture names its matanim");
      // (rename in place by moving the tail: "Bd" out of the matanim's name, then the header's size)
      mixed.erase(at + 10, at + 12);
      put32(mixed, 0, (uint32_t)mixed.size());
      std::vector<uint8_t> mixed_installed;
      check(t::inspect_costume(mixed, &mixed_installed).target_path == "PlMrNr.dat" && has_symbol(mixed, to),
            "Builder Mario: a mixed file is Mario's Default");
      const auto mario_peer = costume_served_form(costume(mnr), mixed, "PlMrNr.dat", peer_skin_policy());
      expect(mario_peer, true, "", "Builder Mario: online, peer");
      check(mario_peer.bytes == wearer_form(costume(mnr), mixed_installed, "PlMrNr.dat", true).bytes,
            "Builder Mario: own and peer the same in the Default slot");
      // In blue (Teams): the retail costume on the opponent's machine (the wearer's builds none).
      Options mbu = mnr; mbu.colour = "Bu";
      expect(costume_served_form(costume(mbu), mixed, "PlMrBu.dat", peer_skin_policy()), false, "plays in its Default slot only",
             "Builder Mario in blue: peer");
    }
    {
      // Offline as installed (one joint more than the Default: no online form): its own bones, with the
      // Default slot's names, the game finds its joints by.
      Options more = nr; more.colour = "Bk"; more.extra_joint = true;
      const auto file = costume(more);
      const auto off = host::skins::costume_offline_form(retail_nr, file, nr_slot);
      expect(off, true, "as installed", "extra colour, one joint more: offline");
      check(has_symbol(off.bytes, "PlyFox5K_Share_joint") && !has_symbol(off.bytes, "PlyFox5KBk_"),
            "extra colour, one joint more: offline, renamed to the Default slot");
      expect(wearer_form(retail_nr, file, nr_slot, true), false, "joint count differs", "extra colour, one joint more: online, own");
      expect(costume_served_form(retail_nr, file, nr_slot, peer_skin_policy()), false, "joint count differs",
             "extra colour, one joint more: online, peer");
      // What the simulation reads still refuses online, extra colour or not.
      Options flags = nr; flags.colour = "Bk"; flags.odd_flags = true;
      expect(costume_served_form(retail_nr, costume(flags), nr_slot, peer_skin_policy()), false, "flags differ", "extra colour, a flag: peer");
      expect(wearer_form(retail_nr, costume(flags), nr_slot, false), true, "as installed", "extra colour, a flag: offline");
      Options rod = nr; rod.colour = "Bk"; rod.constraint = true;
      expect(costume_served_form(retail_nr, costume(rod), nr_slot, peer_skin_policy()), false, "constraint", "extra colour, a constraint: peer");
      expect(wearer_form(retail_nr, costume(rod), nr_slot, false), false, "constraint", "extra colour, a constraint: offline");
    }
    {
      // The refusals that stay.
      Options two = nr; two.colour = "Bk"; two.also_colour = "Pr";   // a file naming two extra colours
      const auto both = costume(two);
      const auto id = t::inspect_costume(both);
      check(!id.ok && id.extra_colour.empty(), "two extra colours: no slot (" + id.error + ")");
      expect(costume_served_form(retail_nr, both, nr_slot, peer_skin_policy()), false, "names more than one", "two extra colours: peer");
      expect(wearer_form(retail_nr, both, nr_slot, false), false, "", "two extra colours: offline");
      Options mixed = nr; mixed.colour = "Gr"; mixed.also_colour = "Bk";   // a retail colour and an extra one
      check(t::inspect_costume(costume(mixed)).target_path == "PlFxGr.dat" && t::inspect_costume(costume(mixed)).extra_colour.empty(),
            "a retail colour and an extra one: the retail slot, as before");
      expect(costume_served_form(retail, costume(mixed), slot, peer_skin_policy()), false, "names more than one", "a retail and an extra colour: peer");
      Options low = nr; low.colour = "bk";   // not a color code
      check(!t::inspect_costume(costume(low)).ok, "a lowercase code: no slot");
      expect(costume_served_form(retail_nr, costume(low), nr_slot, peer_skin_policy()), false, "not a Fox costume", "a lowercase code: peer");
      Options falco = nr; falco.fighter = "Falco"; falco.colour = "Yx";
      expect(costume_served_form(retail_nr, costume(falco), nr_slot, peer_skin_policy()), false, "not a Fox costume",
             "another fighter's extra colour: peer");
      Options other_root = nr; other_root.colour = "Bk"; other_root.extra_skeleton_root = true;
      expect(costume_served_form(retail_nr, costume(other_root), nr_slot, peer_skin_policy()), false, "unknown skeleton root",
             "extra colour with another skeleton root: peer");
      // An extra colour's root and any other root ending in _Share_joint (the review of 2026-11-30): the
      // game looks the Default root up by name, while the offline joint and mesh checks walked the first
      // such root in name order, a tree with too few parts here. No slot, as before extra colours: not
      // installed, not served offline or online.
      for (const char* odd : {"PlyFox5KBkx_Share_joint", "PlyFoxAlt5K_Share_joint", "Extra_Share_joint", "PlyFalco5KYx_Share_joint",
                              "PlyFox5Kbk_Share_joint", "AAA_Share_joint"}) {
        Options two_trees = nr; two_trees.colour = "Bk"; two_trees.odd_share_root = odd;
        const auto file = costume(two_trees);
        std::vector<uint8_t> untouched{9};
        const auto id = t::inspect_costume(file, &untouched);
        check(!id.ok && id.extra_colour.empty() && untouched == std::vector<uint8_t>{9},
              std::string("an extra colour with ") + odd + ": no slot (" + id.error + ")");
        expect(host::skins::costume_offline_form(retail_nr, file, nr_slot), false, "",
               std::string("an extra colour with ") + odd + ": offline");
        expect(costume_served_form(retail_nr, file, nr_slot, peer_skin_policy()), false, "",
               std::string("an extra colour with ") + odd + ": peer");
        // The identity check comes first whatever the policy: the flag lets a recognized extra colour
        // through, never a file with no slot.
        ServedFormPolicy flag; flag.allow_extra_colour_source = true;
        expect(costume_served_form(retail_nr, file, nr_slot, flag), false, "no retail slot",
               std::string("an extra colour with ") + odd + ": the extra-colour flag alone");
      }
    }
    {
      // Jigglypuff: her Default has no hat. An extra colour without one (posts 14521, 16888: PlPrLa.dat,
      // PlyPurin5KLa_Share_joint, its matanim and mexCostume) plays online; one with a hat has its hat
      // root renamed to PlyPurinHat_TopN_joint, which the Default has not: online the retail costume,
      // offline as installed (the game never asks for that root).
      Options pnr; pnr.fighter = "Purin"; pnr.colour = "Nr";
      const auto retail_pnr = costume(pnr);
      Options la = pnr; la.colour = "La"; la.extra_data_root = true;
      std::vector<uint8_t> installed;
      check(t::inspect_costume(costume(la), &installed).target_path == "PlPrNr.dat", "Jigglypuff La: her Default slot");
      const auto peer = costume_served_form(retail_pnr, costume(la), "PlPrNr.dat", peer_skin_policy());
      expect(peer, true, "", "Jigglypuff La, no hat: peer");
      check(peer.bytes == wearer_form(retail_pnr, installed, "PlPrNr.dat", true).bytes, "Jigglypuff La: own and peer the same");
      Options hat = la; hat.hat = true;
      std::vector<uint8_t> hat_installed;
      check(t::inspect_costume(costume(hat), &hat_installed).target_path == "PlPrNr.dat" &&
                has_symbol(hat_installed, "PlyPurinHat_TopN_joint") && !has_symbol(hat_installed, "PlyPurinLaHat_"),
            "Jigglypuff La with a hat: the hat renamed with her");
      expect(costume_served_form(retail_pnr, costume(hat), "PlPrNr.dat", peer_skin_policy()), false,
             "unknown skeleton root PlyPurinHat_TopN_joint", "Jigglypuff La with a hat: peer");
      expect(wearer_form(retail_pnr, hat_installed, "PlPrNr.dat", true), false, "unknown skeleton root", "Jigglypuff La with a hat: own");
      expect(wearer_form(retail_pnr, hat_installed, "PlPrNr.dat", false), true, "as installed", "Jigglypuff La with a hat: offline");
      // In Red (Teams): an extra colour plays in its Default slot only, hat or not: the retail costume.
      Options pre = pnr; pre.colour = "Re"; pre.hat = true;
      expect(costume_served_form(costume(pre), costume(hat), "PlPrRe.dat", peer_skin_policy()), false, "plays in its Default slot only",
             "Jigglypuff La with a hat, in red: peer");
    }
    {
      // Ice Climbers: post 16888's "Mint Chocolate" is Popo Br with Nana Gr (Nana has no green), both
      // extra colours: each over its Default, and so each the other's partner file (costume_partner_slot).
      Options popo_nr; popo_nr.fighter = "Popo"; popo_nr.colour = "Nr";
      Options nana_nr; nana_nr.fighter = "Nana"; nana_nr.colour = "Nr";
      Options popo_br = popo_nr; popo_br.colour = "Br"; popo_br.texture = 0x41;
      Options nana_gr = nana_nr; nana_gr.colour = "Gr"; nana_gr.texture = 0x42;
      std::vector<uint8_t> popo_installed, nana_installed;
      const auto popo = t::inspect_costume(costume(popo_br), &popo_installed);
      const auto nana = t::inspect_costume(costume(nana_gr), &nana_installed);
      check(popo.target_path == "PlPpNr.dat" && nana.target_path == "PlNnNr.dat" &&
                host::cosmetics::costume_partner_slot(popo.target_path) == nana.target_path,
            "Ice Climbers Br/Gr: Popo's and Nana's Defaults, each the other's partner");
      for (const auto& [retail_half, file, installed_half, target] :
           {std::make_tuple(costume(popo_nr), costume(popo_br), popo_installed, std::string("PlPpNr.dat")),
            std::make_tuple(costume(nana_nr), costume(nana_gr), nana_installed, std::string("PlNnNr.dat"))}) {
        const auto peer = costume_served_form(retail_half, file, target, peer_skin_policy());
        expect(peer, true, "", "Ice Climbers extra colour: " + target + ", peer");
        check(peer.bytes == wearer_form(retail_half, installed_half, target, true).bytes, "Ice Climbers " + target + ": own and peer the same");
      }
      // Popo Br with a Nana colour she has (Yellow, the partner of Popo's green): not the Default's partner.
      Options nana_ye = nana_nr; nana_ye.colour = "Ye";
      check(t::inspect_costume(costume(nana_ye)).target_path == "PlNnYe.dat" &&
                host::cosmetics::costume_partner_slot(popo.target_path) != "PlNnYe.dat",
            "Ice Climbers Br with Nana's yellow: not Popo's Default partner");
      // Both climbers in another color played (Teams): the retail pair, each refused there.
      Options popo_gr = popo_nr; popo_gr.colour = "Gr";
      expect(costume_served_form(costume(popo_gr), costume(popo_br), "PlPpGr.dat", peer_skin_policy()), false,
             "plays in its Default slot only", "Ice Climbers Br in green: Popo, peer");
      expect(costume_served_form(costume(nana_ye), costume(nana_gr), "PlNnYe.dat", peer_skin_policy()), false,
             "plays in its Default slot only", "Ice Climbers Br in green: Nana in yellow, peer");
    }
  }
  {
    // rename_costume_colour takes its colors literally, "" for the Default (whose symbols have no code),
    // as the served form's own rename did before it (old_rename_roots.h, 34cab308): the same bytes for
    // every retail rename these fixtures make, and for the extra colors' rename to the Default.
    using host::cosmetics::rename_costume_colour;
    const std::vector<std::string> retail_codes = {"", "Re", "Bu", "Gr", "Or", "La", "Bk", "Wh", "Ye", "Pi", "Aq", "Gy"};
    const std::vector<std::string> extra_codes = {"Yx", "Bd", "Br", "Pr", "Nr"};
    int compared = 0, differ = 0;
    for (const char* fighter : {"Fox", "Falco", "Mario", "Purin", "Popo", "Nana", "Captain"}) {
      for (const auto& from : retail_codes) {
        Options o; o.fighter = fighter; o.colour = from.empty() ? "Nr" : from; o.hat = std::string(fighter) == "Purin" && !from.empty();
        o.texture = (uint8_t)(0x20 + compared % 64);
        const auto file = costume(o);
        for (const auto& to : retail_codes) {
          if (to == from) continue;
          std::vector<uint8_t> now, before;
          std::string e1, e2;
          const bool a = rename_costume_colour(file, fighter, from, to, &now, &e1), b = old_rename::rename_colour(file, fighter, from, to, &before, &e2);
          ++compared;
          if (a != b || now != before) { ++differ; check(false, std::string("rename ") + fighter + " " + from + " -> " + to + ": not the old bytes"); }
        }
      }
      for (const auto& from : extra_codes) {
        Options o; o.fighter = fighter; o.colour = from; o.literal_colour = true; o.extra_data_root = true;
        const auto file = costume(o);
        std::vector<uint8_t> now, before;
        std::string e1, e2;
        const bool a = rename_costume_colour(file, fighter, from, "", &now, &e1), b = old_rename::rename_colour(file, fighter, from, "", &before, &e2);
        ++compared;
        if (a != b || now != before) { ++differ; check(false, std::string("rename ") + fighter + " " + from + " -> Default: not the old bytes"); }
      }
    }
    std::printf("%-34s %d renames compared with the old code, %d differ\n", "literal rename", compared, differ);
    check(compared == 7 * (12 * 11 + 5) && differ == 0, "literal rename: every rename the same bytes as before");
    // "Nr" is two letters: a file whose roots spell PlyFox5KNr_ (no retail slot has that name) is
    // renamed from "Nr", not from the Default's "".
    Options lit; lit.colour = "Nr"; lit.literal_colour = true;
    const auto spelled = costume(lit);
    std::vector<uint8_t> out, old;
    std::string error;
    check(rename_costume_colour(spelled, "Fox", "Nr", "Gr", &out, &error) && has_symbol(out, "PlyFox5KGr_Share_joint") &&
              !has_symbol(out, "PlyFox5KNr_") && old_rename::rename_colour(spelled, "Fox", "Nr", "Gr", &old, &error) && out == old,
          "literal rename: from \"Nr\" renames PlyFox5KNr_ roots, as the old code did");
    check(rename_costume_colour(spelled, "Fox", "", "Gr", &out, &error) && out == spelled,
          "literal rename: from \"\" (the Default) leaves PlyFox5KNr_ roots as they are");
    expect(costume_served_form(retail, spelled, slot, host::skins::peer_skin_policy()), false, "no retail slot",
           "roots spelled PlyFox5KNr_: peer");
  }
  {
    auto skin = costume({});
    skin.resize(skin.size() - 3);
    expect(costume_served_form(retail, skin, slot), false, "structure", "truncated file");
    expect(costume_served_form(retail, {}, slot), false, "structure", "empty file");
    auto lying = costume({});
    put32(lying, 4, 0x7FFFFFF0);   // data block size past the file
    expect(costume_served_form(retail, lying, slot), false, "structure", "data size past the file");
  }
  {
    // Jigglypuff: the hat is a skeleton root of its own and is checked like the body.
    Options re; re.fighter = "Purin"; re.colour = "Re"; re.hat = true;
    const auto retail_re = costume(re);
    Options bu = re; bu.colour = "Bu"; bu.texture = 0x33;
    const auto r = costume_served_form(retail_re, costume(bu), "PlPrRe.dat");
    expect(r, true, "2 skeleton roots", "Jigglypuff Blue skin on Red");
    check(has_symbol(r.bytes, "PlyPurinReHat_TopN_joint") && !has_symbol(r.bytes, "PlyPurinBuHat_"), "Jigglypuff: hat renamed");
    Options hatless = re; hatless.hat = false;
    expect(costume_served_form(retail_re, costume(hatless), "PlPrRe.dat"), false, "missing root PlyPurinReHat_TopN_joint", "Jigglypuff skin without a hat");
    Options odd_hat = re; odd_hat.hat_reshaped = true;
    expect(costume_served_form(retail_re, costume(odd_hat), "PlPrRe.dat"), false, "PlyPurinReHat_TopN_joint:", "Jigglypuff hat of another shape");
    Options nr = re; nr.colour = "Nr"; nr.hat = false;
    expect(costume_served_form(retail_re, costume(nr), "PlPrRe.dat"), false, "missing root PlyPurinReHat_TopN_joint", "Jigglypuff default (no hat) on Red");
  }
  {
    // Offline (costume_offline_form): the strict form when it passes, else the skin as installed when the
    // game can load it; online stays costume_served_form.
    using host::skins::costume_offline_form;
    Options o; o.rest_delta = 0.0005f;
    expect(costume_offline_form(retail, costume(o), slot), true, "1 rest poses replaced", "offline: within tolerance, strict form");
    o = {}; o.extra_joint = true;
    const auto more = costume(o);
    expect(costume_served_form(retail, more, slot), false, "joint count differs", "one joint more: no online form");
    expect(costume_served_form(retail, more, slot, host::skins::own_skin_policy()), false, "joint count differs",
           "one joint more: no online form (own rule)");
    const auto r = costume_offline_form(retail, more, slot);
    expect(r, true, "6 joints, the retail costume 5", "offline: one joint more, as installed");
    check(r.bytes == more, "offline: one joint more is served byte for byte");
    o = {}; o.cut = true;
    expect(costume_offline_form(retail, costume(o), slot), false, "fewer than the fighter's 5", "offline: one joint fewer (the game stops)");
    o = {}; o.colour = "Or";
    expect(costume_offline_form(retail, costume(o), slot), true, "", "offline: another colour's skin, strict form renamed");
    o = {}; o.colour = "Or"; o.extra_joint = true;
    expect(costume_offline_form(retail, costume(o), slot), false, "made for PlFxOr.dat", "offline: as installed only in its own slot");
    o = {}; o.particle_joint = true;
    expect(costume_offline_form(retail, costume(o), slot), false, "particle joint", "offline: particle list (memory safety)");
    o = {}; o.unbound_envelope = true;
    expect(costume_offline_form(retail, costume(o), slot), false, "bind matrix", "offline: unbound envelope (the game stops)");
    o = {}; o.extra_joint = true; o.dobjs = 125;
    expect(costume_offline_form(retail, costume(o), slot), false, "125 meshes", "offline: 125 listed meshes (the game stops)");
    o = {}; o.odd_flags = true;
    expect(costume_offline_form(retail, costume(o), slot), true, "as installed", "offline: odd flags load");
    // A constraint is data the structure check does not read (model_check.h): refused offline as well.
    o = {}; o.constraint = true;
    expect(costume_offline_form(retail, costume(o), slot), false, "constraint", "offline: a constraint is not loaded");
  }
  {
    // A physics chain's bones (Marth's cape or hair worn as another model's hair): nothing looks at them
    // apart from the rest of the skeleton. Moved past the tolerance, the skin has no strict form; online
    // (the own rule, which is the peer rule) the chain gets the retail rest pose, as the desktop app's
    // own fix does; offline it keeps its own.
    Options o; o.chain_delta = 0.4f;
    const auto hair = costume(o);
    expect(costume_served_form(retail, hair, slot), false, "Skeleton joint 4 rest pose differs", "physics chain moved: strict");
    const auto online = costume_served_form(retail, hair, slot, host::skins::own_skin_policy());
    expect(online, true, "1 rest poses replaced", "physics chain moved: online (own rule)");
    check(host::skins::skeleton_identical(retail, online.bytes, nullptr), "physics chain online: the retail rest pose");
    const auto offline = host::skins::costume_offline_form(retail, hair, slot);
    expect(offline, true, "as installed", "physics chain moved: offline");
    check(offline.bytes == hair, "physics chain offline: its own rest pose, byte for byte");
  }
  {
    // An opponent's skin (peer_skin_policy): a rest pose never refuses, since every joint gets the retail
    // one (proven bit for bit) before the game sees it; whatever else the simulation reads stays strict.
    using host::skins::peer_skin_policy;
    Options re; re.euler = 1;
    const auto retail_euler = costume(re);
    Options sk = re; sk.euler = 2; sk.texture = 0x44;
    const auto sunshine = costume(sk);
    // The rule before 2026-11-25 (the importer's tolerance) refused it: "Skeleton joint 30 rest pose
    // differs from the vanilla costume (rotated)" on the real file. Offline still takes that path first.
    expect(costume_served_form(retail_euler, sunshine, slot), false, "rest pose differs", "Sunshine pattern: importer's tolerance");
    const auto r = costume_served_form(retail_euler, sunshine, slot, peer_skin_policy());
    expect(r, true, "2 rest poses replaced (2 past the importer's tolerance, joints 2, 3: the same placement written as other angles)",
           "Sunshine pattern: peer rule");
    check(r.past_tolerance == 2 && r.placed_elsewhere == 0, "Sunshine pattern: two joints past the tolerance, both the same placement");
    std::string why;
    check(host::skins::skeleton_identical(retail_euler, r.bytes, &why), "Sunshine pattern: skeleton is retail's: " + why);
    size_t differing = 0;
    for (size_t i = 0; i < sunshine.size(); ++i) differing += sunshine[i] != r.bytes[i];
    check(r.bytes.size() == sunshine.size() && differing > 0 && differing <= 4 * 4, "Sunshine pattern: only the rest pose bytes change");

    Options moved; moved.rest_delta = 0.5f;
    const auto elsewhere = costume_served_form(retail, costume(moved), slot, peer_skin_policy());
    expect(elsewhere, true, "1 past the importer's tolerance, joint 2: 1 placed elsewhere, drawn on the retail bones",
           "bone placed elsewhere: peer rule");
    check(host::skins::skeleton_identical(retail, elsewhere.bytes, nullptr), "placed elsewhere: skeleton is retail's");

    // What the simulation reads beyond the rest pose: each still refuses, so the opponent sees the retail costume.
    const std::pair<const char*, std::function<void(Options&)>> refused[] = {
        {"joint count differs", [](Options& o) { o.cut = true; }},
        {"joint count differs", [](Options& o) { o.extra_joint = true; }},
        {"hierarchy differs", [](Options& o) { o.reshape = true; }},
        {"flags differ", [](Options& o) { o.odd_flags = true; }},
        {"flags differ", [](Options& o) { o.joint2_flags = 1u << 17; }},   // a quaternion rotation
        {"flags differ", [](Options& o) { o.joint2_flags = 3u << 21; }},   // an IK effector
        {"constraint", [](Options& o) { o.constraint = true; }},
        {"class name differs", [](Options& o) { o.class_name = "jobj"; }},
        {"class name differs", [](Options& o) { o.class_raw = 0x1234; }},
        {"unknown skeleton root", [](Options& o) { o.extra_skeleton_root = true; }},
        {"names more than one", [](Options& o) { o.colour = "Bk"; o.also_colour = "Pr"; }},
        {"bind matrix", [](Options& o) { o.unbound_envelope = true; }},
    };
    int n = 0;
    for (const auto& c : refused) {
      Options o = sk;   // the Sunshine pattern too: a rest pose difference does not hide the rest
      c.second(o);
      expect(costume_served_form(retail_euler, costume(o), slot, peer_skin_policy()), false, c.first,
             "peer rule refuses " + std::to_string(++n) + " (" + c.first + ")");
    }
    Options purin; purin.fighter = "Purin"; purin.colour = "Re"; purin.hat = true;
    Options hatless = purin; hatless.hat = false;
    expect(costume_served_form(costume(purin), costume(hatless), "PlPrRe.dat", peer_skin_policy()), false,
           "missing root PlyPurinReHat_TopN_joint", "peer rule refuses a missing hat root");
  }
  {
    // The wearer's own machine (wearer_form: what the costume slots hand the player's own port). Online
    // the peer rule itself (2026-11-25): a non-visual flag or a constraint, which an opponent's machine
    // refuses, is the retail costume on the wearer's side too; offline the skin as installed, as before
    // (but for a constraint, which nothing loads since the structure check: model_check.h).
    // The disc-slot rule (a mod disc, a pack, an L / R pick: cosmetic_mods.h costume_online_form) refuses
    // them too.
    using host::skins::wearer_form;
    const std::pair<const char*, std::function<void(Options&)>> sim[] = {
        {"flags differ", [](Options& o) { o.odd_flags = true; }},
        {"flags differ", [](Options& o) { o.joint2_flags = 1u << 17; }},   // a quaternion rotation
        {"constraint", [](Options& o) { o.constraint = true; }},
    };
    for (const auto& c : sim) {
      Options o; o.texture = 0x66; c.second(o);
      const auto skin = costume(o);
      const std::string what = std::string(" (") + c.first + ")";
      expect(wearer_form(retail, skin, slot, true), false, c.first, "wearer online: retail" + what);
      const auto offline = wearer_form(retail, skin, slot, false);
      if (std::string(c.first) == "constraint") {
        // The structure check does not read a constraint: such a file is not loaded offline either.
        expect(offline, false, "constraint", "wearer offline: refused" + what);
      } else {
        expect(offline, true, "as installed", "wearer offline: the skin" + what);
        check(offline.bytes == skin, "wearer offline: the skin byte for byte" + what);
      }
      std::vector<uint8_t> fixed;
      std::string detail;
      check(!host::cosmetics::costume_online_form(retail, skin, &fixed, &detail) && detail.find(c.first) != std::string::npos,
            "disc slot online: retail" + what + ": " + detail);
    }
    // The joint's class name (+0x00): HSD_JObjLoadJoint builds a joint whose description names a
    // registered class as that class. Compared online (both no name, or the same text); offline unchanged.
    Options named; named.class_name = "jobj"; named.texture = 0x22;
    expect(wearer_form(retail, costume(named), slot, true), false, "class name differs", "wearer online: a class name retail lacks");
    expect(wearer_form(retail, costume(named), slot, false), true, "", "wearer offline: a class name, the strict form as before");
    Options named_retail; named_retail.class_name = "jobj";
    const auto retail_named = costume(named_retail);
    expect(wearer_form(retail_named, costume(named), slot, true), true, "", "wearer online: the same class name as retail");
    Options other_name = named; other_name.class_name = "jobx";
    expect(wearer_form(retail_named, costume(other_name), slot, true), false, "class name differs", "wearer online: another class name");
  }
  {
    // The invariant (character-skins.md): online, a skin is either shown on both machines on a skeleton
    // bit-equal to retail, or on neither. For every fixture: the wearer's online form and the form an
    // opponent's machine builds (the peer rule) give the same verdict and the same bytes, and a served
    // form is the retail skeleton in all the simulation reads (skeleton_identical). The disc-slot rule
    // gives the same verdict, and the same bytes, for a skin the importer takes in the slot it was made for.
    using host::skins::peer_skin_policy;
    using host::skins::wearer_form;
    Options euler_base; euler_base.euler = 1;
    const auto retail_euler = costume(euler_base);
    struct Case { std::string name; const std::vector<uint8_t>* retail; Options skin; };
    std::vector<Case> cases;
    auto add = [&](const std::string& name, const std::function<void(Options&)>& f, bool euler = false) {
      Options o = euler ? euler_base : Options{};
      o.texture = 0x5A;
      if (euler) o.euler = 2;
      f(o);
      cases.push_back({name, euler ? &retail_euler : &retail, o});
    };
    add("new textures", [](Options&) {});
    add("made for orange", [](Options& o) { o.colour = "Or"; });
    add("made for the default colour", [](Options& o) { o.colour = "Nr"; });
    add("rest pose within tolerance", [](Options& o) { o.rest_delta = 0.0005f; });
    add("bone placed elsewhere", [](Options& o) { o.rest_delta = 0.5f; });
    add("physics chain moved", [](Options& o) { o.chain_delta = 0.4f; });
    add("one joint fewer", [](Options& o) { o.cut = true; });
    add("one joint more", [](Options& o) { o.extra_joint = true; });
    add("another shape", [](Options& o) { o.reshape = true; });
    add("non-visual flag", [](Options& o) { o.odd_flags = true; });
    add("quaternion", [](Options& o) { o.joint2_flags = 1u << 17; });
    add("IK effector", [](Options& o) { o.joint2_flags = 3u << 21; });
    add("visual flag only", [](Options& o) { o.joint2_flags = 0x8; });
    add("constraint", [](Options& o) { o.constraint = true; });
    add("class name", [](Options& o) { o.class_name = "jobj"; });
    add("class name slot not relocated", [](Options& o) { o.class_raw = 0x1234; });
    add("unknown skeleton root", [](Options& o) { o.extra_skeleton_root = true; });
    add("unknown matanim root", [](Options& o) { o.extra_matanim_root = true; });
    add("mexCostume root", [](Options& o) { o.extra_data_root = true; });
    add("m-ex extra colour", [](Options& o) { o.colour = "Bk"; });
    add("unbound envelope", [](Options& o) { o.unbound_envelope = true; });
    add("particle joint", [](Options& o) { o.particle_joint = true; });
    add("125 display objects", [](Options& o) { o.dobjs = 125; });
    add("Sunshine pattern", [](Options&) {}, true);
    add("Sunshine pattern, quaternion", [](Options& o) { o.joint2_flags = 1u << 17; }, true);
    add("Sunshine pattern, constraint", [](Options& o) { o.constraint = true; }, true);
    int shown = 0, neither = 0, disc_compared = 0;
    for (const auto& c : cases) {
      const auto skin = costume(c.skin);
      const auto own = wearer_form(*c.retail, skin, slot, true);
      const auto peer = costume_served_form(*c.retail, skin, slot, peer_skin_policy());
      check(own.ok == peer.ok && own.bytes == peer.bytes, "invariant: own and peer agree: " + c.name + " (own: " + own.reason +
                                                              "; peer: " + peer.reason + ")");
      std::string why;
      if (own.ok) check(host::skins::skeleton_identical(*c.retail, own.bytes, &why), "invariant: served on the retail skeleton: " + c.name + " " + why);
      (own.ok ? shown : neither) += 1;
      std::string unsafe;
      if (c.skin.colour != "Gr" || !host::cosmetics::testing::costume_structure_safe(skin, c.retail, &unsafe)) continue;
      ++disc_compared;
      std::vector<uint8_t> fixed;
      std::string detail;
      const bool disc = host::cosmetics::costume_online_form(*c.retail, skin, &fixed, &detail);
      check(disc == peer.ok && (!disc || fixed == peer.bytes), "invariant: the disc-slot rule agrees: " + c.name + " (disc: " +
                                                                detail + "; peer: " + peer.reason + ")");
    }
    std::printf("invariant: %zu fixtures, %d shown on both machines, %d on neither; disc-slot rule compared on %d\n",
                cases.size(), shown, neither, disc_compared);
  }
  std::printf("%s\n", failures ? "costume_served_form: FAILED" : "costume_served_form: all passed");
  return failures ? 1 : 0;
}
