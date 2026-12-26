// The effect checker (host::cosmetics::check_effect, cosmetic_effect_check.cpp): each verdict from small
// files made here against a stand-in disc, what an effect would take from one installed, and the import
// refusing what the checker refuses.
//   effect_check_test          the files made here (always)
//   effect_check_test --real   the effects study's real files (MU_FX_SLOTS_DIR: pm-test\mods-ui\fx-particles,
//                              its retail\ copies standing in for the disc): the Honduran Falcon Punch works,
//                              the Jigglypuff Turnips is a model swap; skips (77) without the folder
// No file is "works_after_restart": every effect file the game has is read again for each match
// (effect_file_live), so none is made here.
// SPDX-License-Identifier: GPL-2.0-or-later
#define NOMINMAX
#include "cosmetic_mods.h"
#include "cosmetic_mods_internal.h"
#include "host_disc.h"
#include "host_events.h"
#include "host_log.h"
#include "opponent_skins.h"
#include "release_scope.h"
#include "../runtime/abi/mu_effect_draw.h"
#include "effect_slots_fixture.h"
#include "effect_slots.h"
#include "disc_file_fixture.h"
#include "stored_zip_fixture.h"
#include "nlohmann/json.hpp"

#include <windows.h>

#include <cstdarg>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <map>
#include <string>
#include <tuple>
#include <vector>

namespace fs = std::filesystem;
using effect_slots_fixture::put32;

// The stand-in disc: file name -> bytes, each at its own offset.
static std::map<std::string, std::vector<uint8_t>> g_disc;
static bool g_quiet = true;
static unsigned fixture_reads = 0;
static std::shared_ptr<const host::cosmetics::EffectParts> fixture_effects;
namespace host {
void log(const char* format, ...) {
  if (g_quiet) return;
  va_list args; va_start(args, format); std::vfprintf(stdout, format, args); va_end(args);
  std::fputc('\n', stdout);
}
DiscFileResult disc_find_file(const std::string& path, uint32_t* offset, uint32_t* size) {
  uint32_t at = 0;
  for (const auto& [name, bytes] : g_disc) {
    if (name == path) { *offset = at << 24; *size = (uint32_t)bytes.size(); return DiscFileResult::Found; }
    ++at;
  }
  return DiscFileResult::Missing;
}
bool disc_read(uint32_t offset, void* out, uint32_t size) {
  ++fixture_reads;
  uint32_t at = 0;
  for (const auto& [name, bytes] : g_disc)
    if (at++ == offset >> 24) {
      const uint32_t from = offset & 0xFFFFFF;
      if ((uint64_t)from + size > bytes.size()) return false;
      std::memcpy(out, bytes.data() + from, size);
      return true;
    }
  return false;
}
}  // namespace host

namespace {
int failures = 0;
void check(bool ok, const char* what) {
  if (!ok) { std::fprintf(stderr, "FAIL: %s\n", what); ++failures; }
}
void write_file(const fs::path& path, const std::vector<uint8_t>& bytes) {
  std::ofstream out(path, std::ios::binary | std::ios::trunc);
  out.write((const char*)bytes.data(), (std::streamsize)bytes.size());
}
bool read_file(const fs::path& path, std::vector<uint8_t>* out) {
  std::ifstream in(path, std::ios::binary);
  if (!in) return false;
  out->assign(std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>());
  return true;
}
uint32_t get32(const std::vector<uint8_t>& b, size_t at) { return effect_slots_fixture::get32(b, at); }

// An archive: its data block, its pointer fields (data offsets: each holds the offset it points to) and
// its roots.
std::vector<uint8_t> archive(const std::vector<uint8_t>& data, const std::vector<uint32_t>& pointers,
                             const std::vector<std::pair<std::string, uint32_t>>& roots) {
  size_t names = 0;
  for (const auto& r : roots) names += r.first.size() + 1;
  std::vector<uint8_t> b(0x20 + data.size() + 4 * pointers.size() + 8 * roots.size() + names);
  put32(b, 4, (uint32_t)data.size());
  put32(b, 8, (uint32_t)pointers.size());
  put32(b, 12, (uint32_t)roots.size());
  std::memcpy(b.data() + 0x20, data.data(), data.size());
  size_t at = 0x20 + data.size();
  for (uint32_t p : pointers) { put32(b, at, p); at += 4; }
  size_t name = 0;
  for (const auto& r : roots) {
    put32(b, at, r.second); put32(b, at + 4, (uint32_t)name); at += 8;
    name += r.first.size() + 1;
  }
  for (const auto& r : roots) { std::memcpy(b.data() + at, r.first.c_str(), r.first.size() + 1); at += r.first.size() + 1; }
  put32(b, 0, (uint32_t)b.size());
  return b;
}

// A fighter's own file (PlPe.dat): ftData (0x60 bytes of fields) with x0 pointing at one block and x48
// (its items) at another. `items`, `attributes`: the byte the block's pattern starts at; `pad` zero bytes
// after the x0 block (another writer's alignment).
std::vector<uint8_t> fighter_file(uint8_t attributes, uint8_t items, uint32_t pad = 0) {
  const uint32_t at = 0x80 + pad;
  std::vector<uint8_t> data(at + 0x20, 0);
  put32(data, 0x00, 0x60);
  put32(data, 0x48, at);
  for (uint32_t i = 0; i < 0x20; ++i) { data[0x60 + i] = uint8_t(attributes + i); data[at + i] = uint8_t(items + i); }
  return archive(data, {0x00, 0x48}, {{"ftDataPeach", 0}});
}

// One more pointer field in an archive (its relocation table grows by one entry).
std::vector<uint8_t> with_pointer(std::vector<uint8_t> b, uint32_t field, uint32_t target) {
  const uint32_t data_size = get32(b, 4), count = get32(b, 8);
  const size_t at = 0x20 + data_size + 4ull * count;
  b.insert(b.begin() + (std::ptrdiff_t)at, 4, 0);
  put32(b, at, field);
  put32(b, 0x20 + field, target);
  put32(b, 8, count + 1);
  put32(b, 0, (uint32_t)b.size());
  return b;
}

host::cosmetics::EffectVerdict judge(const fs::path& folder, const char* name, const std::vector<uint8_t>& bytes) {
  const fs::path file = folder / name;
  write_file(file, bytes);
  return host::cosmetics::check_effect(file.u8string());
}

void parts_checks(const fs::path& folder) {
  using namespace host::cosmetics;
  using namespace host::cosmetics::cosmetic_internal;
  const auto clean = effect_slots_fixture::make(0, nullptr, true);
  g_disc["EfCaData.dat"] = clean.bytes;
  const auto settings = (folder / "parts" / "settings.ini").u8string();
  configure(settings);
  uint8_t request[] = {19, 0, 1, 'E', 'f', 'C', 'a', 'D', 'a', 't', 'a', '.', 'd', 'a', 't'};
  const auto no_peer = [](int) -> std::shared_ptr<const EffectParts> { return {}; };
  std::vector<uint8_t> reply;
  effect_draw_command(request, sizeof(request), no_peer, reply);
  check(reply.empty() && host::skins::local_effects(0, 0).empty(),
        "a fresh install has no draw payload or effect announcement");
  auto paint = clean.bytes;
  paint[clean.image0] ^= 1;
  paint[clean.image0 + 32] ^= 1;
  auto parts = inspect_effect_parts({"EfCaData.dat", paint});
  check(parts.size() == 2 && parts[0].name == "Falcon Punch" && parts[1].name == "Shared effects",
        "only changed parts are offered");
  if (parts.size() != 2) return;
  const auto applied = install_effect_parts("Two textures", {parts[0]});
  check(applied.ok && assets().size() == 1 && assets()[0].effect_part == "Falcon Punch",
        "only the checked part is installed");
  if (!applied.ok) return;
  configure(settings);
  effect_draw_command(request, sizeof(request), nullptr, reply);
  check(reply.size() == MU_FX_HEADER, "a part saved without sharing info loads for offline draws");
  reply.clear();
  effect_draw_command(request, sizeof(request), no_peer, reply);
  check(reply.size() == MU_FX_HEADER && host::skins::local_effects(0, 0).empty(),
        "a part saved without sharing info draws locally online and sends no reference");
  reply.clear();
  request[1] = 1;
  effect_draw_command(request, sizeof(request), no_peer, reply);
  check(reply.size() >= MU_FX_HEADER + MU_FX_RECORD &&
        effect_slots_fixture::get32(reply, MU_FX_HEADER + 12) == (1u << 1),
        "the online draw payload only targets the local player");
  reply.clear();
  request[1] = 0;
  host::release_scope::set_setting(host::release_scope::kParticles, false);
  effect_draw_command(request, sizeof(request), no_peer, reply);
  check(reply.empty(), "disabling Particles skips a saved draw pick");
  host::release_scope::reset_settings();
  std::vector<uint8_t> served;
  std::string error;
  check(compose_effect_file_locked(g_profile, "EfCaData.dat", clean.bytes, &served, nullptr, &error) &&
        served == parts[0].bytes && served[clean.image0] == clean.bytes[clean.image0],
        "unanimous picks publish exactly the checked part");

  auto mixed = paint;
  mixed[clean.gen4001] ^= 1;
  const auto refused = inspect_effect_parts({"EfCaData.dat", mixed});
  check(refused.size() == 2 && refused[0].name == "Falcon Punch" &&
        refused[0].reason == "It changes data used by the game." && refused[0].bytes.empty(),
        "a texture in a part with a particle program edit is refused");
  auto forged = parts[0];
  forged.bytes[clean.gen4001] ^= 1;
  check(!install_effect_parts("Mixed", {forged}).ok && assets().size() == 1, "install checks the bytes again");
  auto cut = paint;
  cut.pop_back();
  const auto broken = inspect_effect_parts({"broken.dat", cut});
  check(broken.size() == 1 && broken[0].broken && broken[0].bytes.empty(), "a damaged download is Broken");

  paint[clean.image0 + 32] ^= 2;
  const auto variant = inspect_effect_parts({"EfCaData.dat", paint, {104, 1, std::string(64, 'a')}});
  const auto second = install_effect_parts("Another color", {variant[0]});
  check(second.ok && second.asset_id != applied.asset_id, "a different look for the same part installs");
  check(set_effect_pick("EfCaData.dat", "Falcon Punch", 2, second.asset_id, &error) &&
        set_effect_pick("EfCaData.dat", "Falcon Punch", 1, "", &error), "choose a part for P2 and reset P1");
  configure(settings);
  check(effect_pick("EfCaData.dat", "Falcon Punch", 1) == EffectPick{} &&
        effect_pick("EfCaData.dat", "Falcon Punch", 2).texture == second.asset_id &&
        effect_pick("EfCaData.dat", "Falcon Punch", 3).texture == applied.asset_id &&
        effect_pick("EfCaData.dat", "Falcon Punch", 4).texture == applied.asset_id, "four picks survive reload independently");
  const auto announced = host::skins::local_effects(1, 0);
  check(announced.legacy.size() == 1 && announced.legacy[0].file.mod_id == 104 &&
        announced.website == announced.legacy && !announced.direct.count && host::skins::local_effects(2, 0).empty(),
        "only the part installed with sharing info is announced");
  check(compose_effect_file_locked(g_profile, "EfCaData.dat", clean.bytes, &served, nullptr, &error) &&
        served == clean.bytes, "a disagreed part uses Standard on the global draw path");
  check(!set_effect_pick("EfCaData.dat", "Falcon Punch", 0, applied.asset_id, &error), "an owned part has no Everyone pick");

  auto common_dat = effect_slots_fixture::make(0, nullptr, true, "effCommonDataTable");
  g_disc["EfCoData.dat"] = common_dat.bytes;
  common_dat.bytes[common_dat.image0] ^= 1;
  const auto zip = folder / "Multi-DAT post.zip";
  write_file(zip, zip_fixture::stored_zip({{"EfCaData.dat", paint}, {"EfCoData.dat", common_dat.bytes}}));
  std::vector<EffectFile> files;
  check(read_effect_files(zip.u8string(), &files, &error) && files.size() == 2 &&
        inspect_effect_parts(files[0]).size() == 2 && inspect_effect_parts(files[1]).size() == 1,
        "a multi-DAT download lists each file's parts");
  const auto shared = inspect_effect_parts({"EfCoData.dat", common_dat.bytes});
  const auto common = install_effect_parts("Shared texture", shared);
  check(common.ok && effect_pick("EfCoData.dat", "Shared effects", 0).texture == common.asset_id &&
        !set_effect_pick("EfCoData.dat", "Shared effects", 1, common.asset_id, &error), "ownerless picks apply to Everyone");
  const auto survivor = install_effect_parts("Falcon texture", {parts[1]});
  check(survivor.ok, "another part of the same DAT installs");
  for (unsigned player = 1; player <= 4; ++player)
    check(set_effect_pick("EfCaData.dat", "Falcon Punch", player, applied.asset_id, &error),
          "restore unanimous picks before corrupting an installed part");
  write_file(folder / "parts" / "CosmeticMods" / "assets" / applied.asset_id / "EfCaData.dat", cut);
  configure(settings);
  const auto catalog = assets();
  const auto damaged = std::find_if(catalog.begin(), catalog.end(), [&](const auto& a) { return a.id == applied.asset_id; });
  check(damaged != catalog.end() && !damaged->available && damaged->effect_part == "Falcon Punch",
        "a damaged saved part stays listed as unavailable");
  check(compose_effect_file_locked(g_profile, "EfCaData.dat", clean.bytes, &served, nullptr, &error) &&
        served == parts[1].bytes, "the damaged part falls back and its neighbor still loads");
}

int made_here(const fs::path& folder) {
  using host::cosmetics::check_effect;
  const auto clean = effect_slots_fixture::make(0, nullptr, true);
  g_disc.clear();
  g_disc["EfCaData.dat"] = clean.bytes;
  g_disc["EfCoData.dat"] = clean.bytes;   // (only looked up: the disc is there)
  g_disc["PlPe.dat"] = fighter_file(0x10, 0x40);

  // works: a Falcon Punch generator changed, the disc file's layout kept.
  auto punch = clean.bytes, all = clean.bytes;
  punch[clean.gen4001] ^= 0x55;
  all[clean.gen4001] ^= 0x11; all[clean.kick] ^= 0x01;
  auto v = judge(folder, "Honduran Punch.dat", punch);
  check(v.verdict == "works" && v.reason.empty(), "a changed punch works");
  check(v.target == "EfCaData.dat" && v.character == "Captain Falcon", "its file and fighter");
  check(v.slots == std::vector<std::string>{"Falcon Punch"} && !v.whole, "it changes the Falcon Punch slot alone");
  check(v.overrides.empty(), "nothing installed: it overrides nothing");
  const auto line = host::cosmetics::effect_verdict_json(v);
  const auto parsed = nlohmann::json::parse(line, nullptr, false);
  check(line.find('\n') == std::string::npos && parsed.is_object() && parsed.value("verdict", "") == "works" &&
            parsed.value("target", "") == "EfCaData.dat" && parsed["slots"].size() == 1 && parsed.value("checks", 0) == 1,
        "its JSON line");

  // overrides: one installed that changes every slot loses its Falcon Punch to this one.
  host::cosmetics::configure((folder / L"port-settings.ini").string());
  write_file(folder / "American Falcon.dat", all);
  const auto installed = host::cosmetics::import_effect((folder / "American Falcon.dat").u8string());
  check(installed.ok, "an effect of every slot installs");
  v = check_effect((folder / "Honduran Punch.dat").u8string());
  check(v.verdict == "works" && v.overrides.size() == 1 && v.overrides[0].asset_id == installed.asset_id &&
            v.overrides[0].slots == std::vector<std::string>{"Falcon Punch"},
        "it would take the Falcon Punch from the installed effect");
  v = check_effect((folder / "American Falcon.dat").u8string());
  check(v.verdict == "works" && v.overrides.empty(), "an installed effect takes nothing from itself");

  // broken: cut short, the disc's own file, fewer model effects than the disc's, an added fighter's.
  auto cut = punch;
  cut.resize(cut.size() / 2);
  v = judge(folder, "cut.dat", cut);
  check(v.verdict == "broken" && v.reason == "It is damaged: not a whole game file.", "a file cut short is broken");
  v = judge(folder, "same.dat", clean.bytes);
  check(v.verdict == "broken" && v.reason == "It is the game's own file.", "the disc's own file is broken");
  // (a pointer at the table's third model effect ends the table there: two model effects, the disc's three)
  v = judge(folder, "short.dat", with_pointer(punch, 0x44, 0x30));
  check(v.verdict == "broken" && v.reason == "It has fewer effects than the game's file.",
        "fewer model effects than the disc's is broken");
  auto added = punch;
  const size_t root = added.size() - std::strlen("effCaptainDataTable") - 1;
  std::memcpy(added.data() + root, "effCaptaiXDataTable", 19);
  v = judge(folder, "added.dat", added);
  check(v.verdict == "broken" && v.reason == "Its fighter is not in this game.", "an added fighter's effects are broken");
  v = judge(folder, "junk.dat", std::vector<uint8_t>(64, 0xAB));
  check(v.verdict == "broken", "junk is broken");

  // not_an_effect: a fighter file that swaps only its items' models (Jigglypuff Turnips), one that changes
  // more, a costume, and a file of no effect at all.
  // (laid out anew with its blocks padded, as the real one is: padding is no change)
  v = judge(folder, "Jigglypuff Turnips.dat", fighter_file(0x10, 0x77, 0x20));
  check(v.verdict == "not_an_effect" && v.really == "a model swap of Peach's items" &&
            v.reason == "Not an effect: it is a model swap of Peach's items.",
        "items alone changed: a model swap");
  v = judge(folder, "Peach mod.dat", fighter_file(0x22, 0x77));
  check(v.verdict == "not_an_effect" && v.really == "a change to Peach's fighter file", "more changed: a fighter file mod");
  std::vector<uint8_t> joint(0x40, 0);
  const auto skin = archive(joint, {}, {{"PlyPeach5K_Share_joint", 0}});
  v = judge(folder, "skin.dat", skin);
  check(v.verdict == "not_an_effect" && v.really.rfind("a character skin (Peach", 0) == 0, "a costume is a skin");
  v = judge(folder, "readme.txt", {'h', 'i'});
  check(v.verdict == "not_an_effect", "a text file is no effect");

  // The import refuses what the checker refuses, with its verdict.
  const auto refused = host::cosmetics::import_effect((folder / "Jigglypuff Turnips.dat").u8string());
  check(!refused.ok && refused.verdict == "not_an_effect" && refused.message == "Not an effect: it is a model swap of Peach's items.",
        "the import refuses a model swap");
  const auto broken = host::cosmetics::import_effect((folder / "short.dat").u8string());
  check(!broken.ok && broken.verdict == "broken", "the import refuses fewer model effects");

  // A folder is one mod: the worst of its files.
  fs::create_directories(folder / "pack");
  write_file(folder / "pack" / "EfCaData.dat", punch);
  write_file(folder / "pack" / "skin.dat", skin);
  v = check_effect((folder / "pack").u8string());
  check(v.verdict == "not_an_effect" && v.parts.size() == 2, "a folder with a skin in it is refused");

  // Without the disc it is not checked.
  g_disc.clear();
  v = check_effect((folder / "Honduran Punch.dat").u8string());
  check(v.verdict.empty() && v.reason == "The game disc is needed to check it.", "no disc: not checked");
  parts_checks(folder);
  return failures;
}

int schema_checks(const fs::path& iso) {
  namespace fx = slippi::effect_patch;
  using namespace host::cosmetics;
  using cosmetic_internal::derive_effect_patch;
  const auto targets = effect_slots::table_files();
  static_assert(fx::kVersion == 2, "Review the pinned retail schemas for a new wire version.");
  constexpr uint32_t pinned[] = {
      0x9e22f33d, 0x9c17923e, 0x50630790, 0xde940a5a, 0xb6ca831f,
      0x6ae0b178, 0x7821cbfd, 0x01449435, 0xd11b5521, 0x0d534121,
      0x3f3957ed, 0xe5372278, 0xace89b4d, 0x17d899d9, 0xb7a4c275,
      0x19ad918b, 0xc5084adc, 0x6e7ccb84, 0x19d32650, 0x39425cac,
  };
  check(targets.size() == std::size(pinned), "the file numbering is pinned for this wire version");
  for (const auto& target : targets)
    check(disc_fixture::disc_file(iso, target, &g_disc[target]), "load the schema's retail effect archive");
  for (const auto* file : {"PlFx.dat", "PlFc.dat"})
    check(disc_fixture::disc_file(iso, file, &g_disc[file]), "load the blaster article");
  if (failures) return failures;
  prepare_effect_patches();
  for (size_t i = 0; i < targets.size(); ++i) {
    const auto hash = effect_patch_schema_hash(targets[i]);
    std::printf("%s %08x\n", targets[i].c_str(), hash);
    check(hash == pinned[i], "the file's slot numbers and value schema match this wire version");
  }
  const auto moves = effect_slots::ColorDraft::choices();
  check(moves.size() == 53, "all editable moves");
  size_t layers = 0;
  for (size_t i = 0; i < moves.size(); ++i) {
    auto draft = effect_slots::ColorDraft::open(i);
    const auto& [file, move] = moves[i];
    check(!draft.bytes.empty() && draft.name == move && draft.target == file, move.c_str());
    layers += draft.layers.size();
    for (auto& layer : draft.layers) {
      layer.tint = 1;
      for (auto& c : layer.colors) c.rgb = 0x88ffff;
    }
    check(draft.paint() && draft.changed <= fx::kMaxEntries, move.c_str());
    if (move == "Laser") {
      std::printf("%s Laser %08x: %u values\n", file.c_str(), effect_patch_schema_hash(file), draft.changed);
      check(effect_patch_schema_hash(file) == (file == "PlFx.dat" ? 0x1e1d7c20u : 0xbe51d285u),
            "the beam schema is pinned to its own stock file");
      check(draft.article_joint && draft.changed == 95 && draft.layers.size() == 1,
            "the shot has its own editable model");
      const auto parts = inspect_effect_parts({file, draft.bytes});
      check(parts.size() == 1 && parts.front().name == move && parts.front().bytes == draft.bytes,
            "a beam recolor is also installable as a single Laser part");
      auto mixed = draft.bytes;
      mixed[0x20 + (file == "PlFx.dat" ? 80896 : 78368)] ^= 1;
      fx::Patch unsafe;
      check(!derive_effect_patch(file, move, draft.stock, mixed, &unsafe), "beam vertices cannot move through a color edit");
    }
    std::string code = file.substr(2, 2);
    std::vector<std::string> folders{code == "Ic" ? "Pp" : code};
    if (file == "EfFxData.dat") folders.push_back("Fc");
    if (code == "Mr") folders.push_back("Dr");
    if (code == "Zd") folders.push_back("Sk");
    if (code == "Lk") folders.push_back("Cl");
    if (code == "Pk") folders.push_back("Pc");
    for (const auto& actor : folders) {
      for (const auto& ext : {".dat", "Nr.dat", "AJ.dat"}) {
        auto name = "Pl" + actor + ext;
        if (!g_disc.count(name)) check(disc_fixture::disc_file(iso, name, &g_disc[name]), name.c_str());
      }
      const std::string roster[] = {"Ca","Dk","Fx","Gw","Kb","Kp","Lk","Lg","Mr","Ms","Mt","Ns","Pe",
                                    "Pk","Pp","Pr","Ss","Ys","Zd","Sk","Fc","Cl","Dr","Fe","Pc","Gn"};
      const auto fighter = std::find(std::begin(roster), std::end(roster), actor) - std::begin(roster);
      check(cosmetic_internal::effect_fighter_matches(uint8_t(fighter), file), ("online " + actor + "/" + move).c_str());
      std::vector<uint8_t> packet;
      check(draft.actor("Pl" + actor, packet) && packet.size() <= 960 * 1024 && packet[0], (actor + "/" + move).c_str());
      if (!draft.changed) continue;
      fx::Patch sent;
      fx::Batch received;
      received.count = 1;
      check(derive_effect_patch(file, move, draft.stock, draft.bytes, &sent), move.c_str());
      check((sent.part >= fx::kFirstArticle) == (move == "Laser"), "only new part IDs need an article reader");
      if (move == "Falcon Punch") check(sent.count > fx::kLegacyEntries, "a multi-layer palette needs a wide reader");
      const auto wire = fx::encode(sent);
      check(fx::decode(wire.bytes.data(), wire.size, effect_patch_slot, received.parts[0]), "receive whole palette");
      cosmetic_internal::AssetRecord saved;
      saved.info.kind = "effect_visual";
      saved.info.target_path = file;
      saved.info.costume = move;
      saved.info.sha256 = cosmetic_internal::sha256(draft.bytes);
      saved.source_id = "effect-part:1:editor:" + saved.info.sha256;
      EffectParts remote;
      uint32_t root;
      std::vector<EffectDrawPatch> local;
      check(cosmetic_internal::effect_draw_patches(saved, draft.stock, draft.bytes, &root, &local) &&
            effect_patch_draw(uint8_t(fighter), received, &remote) && remote.size() == 1 && root == remote[0]->root &&
            !local.empty() && local.size() == remote[0]->patches.size() &&
            std::equal(local.begin(), local.end(), remote[0]->patches.begin(), [](const auto& a, const auto& b) {
              return a.offset == b.offset && a.kind == b.kind && a.bytes == b.bytes;
            }), "local and received palette build identical renderer records");
      if (move == "Laser") {
        check(!effect_patch_draw(fighter == 2 ? 20 : 2, received, &remote), "the other blaster cannot use this beam");
        check(local.size() == 4 && std::all_of(local.begin(), local.end(), [](const auto& draw) {
          return draw.kind == MU_FX_MODEL;
        }), "four packed color lists, including the core");
      }
      if (fx::needs_wide(sent)) {
        received.parts[0].schema = effect_patch_schema_hash(file);
        check(!effect_patch_draw(uint8_t(fighter), received, &remote), "a wide palette cannot use the old stock schema");
      }
    }
  }
  check(layers == 199, "all named layers");
  const auto& stock = g_disc.at("EfFxData.dat");
  for (const auto& [target, fighter, name, offset, kind, invalid] : {
           std::tuple{"EfFxData.dat", 2, "Shine", 0x1C284u, fx::Kind::Rgba, 0x01020304u},
           std::tuple{"EfFxData.dat", 2, "Laser ring", get32(stock, 0x20 + 0x1D96C) + 1, fx::Kind::TevValue, 0xFFFFu},
           std::tuple{"EfFxData.dat", 2, "Fox Illusion", 0x48bu, fx::Kind::ParticleColor, 0u},
           std::tuple{"EfYsData.dat", 17, "Egg Throw", 0x199u, fx::Kind::ParticleColor, 0x100u}}) {
    const auto& retail = g_disc.at(target);
    auto edited = retail;
    edited[0x20 + offset] ^= 0x10;
    fx::Batch batch;
    batch.count = 1;
    auto& patch = batch.parts[0];
    if (!derive_effect_patch(target, name, retail, edited, &patch)) {
      check(false, name);
      continue;
    }
    check(patch.count == 1 && patch.entries[0].kind == kind, "one change encodes as its real stock kind");
    EffectParts parts;
    check(effect_patch_draw(fighter, batch, &parts) && parts.size() == 1 && parts.front()->patches.size() == 1,
          "real stock value produces one draw record");
    if (kind == fx::Kind::ParticleColor) {
      check(!parts.empty() && !parts.front()->patches.empty() &&
            parts.front()->patches.front().kind == MU_FX_PARTICLE_COLOR &&
            parts.front()->patches.front().bytes.size() == (invalid ? 1 : 4),
            "particle operands use the draw-only record kind");
    }
    if (offset == 0x48bu) {
      cosmetic_internal::AssetRecord saved;
      saved.info.kind = "effect_visual";
      saved.info.target_path = target;
      saved.info.costume = name;
      saved.info.sha256 = cosmetic_internal::sha256(edited);
      saved.source_id = "effect-part:1:editor:" + saved.info.sha256;
      std::string error;
      const auto accepts = [&](const auto& bytes) {
        return cosmetic_internal::validate_effect_part(saved, bytes, &error);
      };
      check(accepts(edited), "a saved color survives a reload");
      auto damaged = edited;
      damaged[0x20 + offset] ^= 1;
      check(!accepts(damaged), "a damaged saved color is refused even if still drawable");
      damaged.resize(17);
      check(!accepts(damaged), "a truncated save is refused");
      auto wrong = retail;
      wrong[0x20 + 0x468] ^= 1;
      damaged = edited;
      damaged[0x20 + 0x468] ^= 1;
      saved.info.sha256 = cosmetic_internal::sha256(damaged);
      saved.source_id = "effect-part:1:editor:" + saved.info.sha256;
      check(!accepts(damaged), "a matching digest cannot authorize a generator rate edit");
      fx::Patch unsafe_patch;
      check(!derive_effect_patch(target, name, wrong, damaged, &unsafe_patch),
            "a non-retail generator cannot become the sender's base for a retail patch");
      const auto relaid = effect_slots_fixture::move_root(edited, 40);
      saved.info.sha256 = cosmetic_internal::sha256(relaid);
      saved.source_id = "effect-part:1:editor:" + saved.info.sha256;
      check(!accepts(relaid), "oversized saved DAT is refused even when import could normalize it");
      const auto rows = inspect_effect_parts({"EfFxData.dat", relaid});
      check(rows.size() == 1 && rows.front().name == name && rows.front().bytes == edited,
            "the same particle operand edit installs from a relocated retail archive");
      // This literal is immediately preceded by its duration and opcode. The
      // same generator's emission rate is in the fixed 0x3c-byte list header.
      for (const uint32_t protected_byte : {offset - 1, offset - 2, 0x468u}) {
        auto unsafe = edited;
        unsafe[0x20 + protected_byte] ^= 1;
        const auto refused = inspect_effect_parts({"EfFxData.dat", effect_slots_fixture::move_root(unsafe, 40)});
        check(refused.size() == 1 && refused.front().reason == "It changes data used by the game." &&
              refused.front().bytes.empty(), "timing, opcode and generator rate edits are refused");
      }
    }
    const auto rejects = [&](const char* reason) {
      const auto wire = fx::encode(patch);
      fx::Patch decoded;
      check(!fx::decode(wire.bytes.data(), wire.size, effect_patch_slot, decoded), reason);
      EffectParts draw;
      check(!effect_patch_draw(fighter, batch, &draw) && draw.empty(), "direct callers cannot bypass the wire check");
    };
    const auto valid = patch;
    if (kind != fx::Kind::ParticleColor || invalid) {
      patch.entries[0].value = invalid;
      rejects("reject a noncanonical packed color or a value wider than its stock slot");
    }
    patch = valid;
    patch.entries[0].slot = UINT16_MAX;
    rejects("reject a hostile slot number");
    patch = valid;
    patch.entries[0].kind = kind == fx::Kind::ParticleColor ? fx::Kind::Rgba : fx::Kind::ParticleColor;
    rejects("reject a hostile slot kind");
    patch = valid;
    patch.schema ^= 1;
    rejects("reject a different file schema hash");
  }
  return failures;
}

int real(const fs::path& folder) {
  const char* iso = std::getenv("MELEE_TEST_ISO");
  if (iso && *iso && !fs::is_regular_file(fs::u8path(iso))) {
    std::fprintf(stderr, "Bad MELEE_TEST_ISO: %s\n", iso);
    return 1;
  }
  const char* dir = std::getenv("MU_FX_SLOTS_DIR");
  if (!dir || !*dir) { std::puts("MU_FX_SLOTS_DIR unset; skipping the real files"); return 77; }
  if (iso && *iso && schema_checks(fs::u8path(iso))) return failures;
  const fs::path root = fs::u8path(dir);
  g_disc.clear();
  for (const char* name : {"EfCaData.dat", "EfFxData.dat", "PlPe.dat"})
    if (!read_file(root / "retail" / name, &g_disc[name])) { std::fprintf(stderr, "no retail\\%s in %s\n", name, dir); return 1; }
  g_disc["EfCoData.dat"] = g_disc["EfCaData.dat"];   // (only looked up: the disc is there)
  host::cosmetics::configure((folder / L"real-settings.ini").string());
  const auto honduran = host::cosmetics::check_effect((root / "standin-data2" / "files" / "EfCaData.dat").u8string());
  std::printf("%s\n", host::cosmetics::effect_verdict_json(honduran).c_str());
  check(honduran.verdict == "works" && honduran.target == "EfCaData.dat" && !honduran.slots.empty(),
        "the Honduran Falcon Punch works");
  const auto turnips = host::cosmetics::check_effect((root / "real-files" / "10854.dat").u8string());
  std::printf("%s\n", host::cosmetics::effect_verdict_json(turnips).c_str());
  check(turnips.verdict == "not_an_effect" && turnips.really == "a model swap of Peach's items",
        "the Jigglypuff Turnips is a model swap");
  std::vector<uint8_t> blue;
  check(read_file(root / "real-files" / "17101.dat", &blue), "read Blue Laser Ring");
  const auto parts = host::cosmetics::inspect_effect_parts({"Blue Laser Ring.dat", blue});
  for (const auto& part : parts)
    std::printf("Blue Laser Ring: %s %s\n", part.name.c_str(), part.reason.c_str());
  check(parts.size() == 2 && parts[0].name == "Shine" && parts[1].name == "Laser ring" &&
        parts[0].reason.empty() && parts[1].reason.empty(), "Blue Laser Ring offers Shine and Laser ring");
  namespace fx = slippi::effect_patch;
  using namespace host::cosmetics;
  using host::cosmetics::cosmetic_internal::derive_effect_patch;
  prepare_effect_patches();
  for (const auto& part : parts) {
    const auto& stock = g_disc.at("EfFxData.dat");
    fx::Patch patch;
    if (!derive_effect_patch(part.target, part.name, stock, part.bytes, &patch)) {
      check(false, "installed Blue Laser Ring part does not rebuild exactly");
      continue;
    }
    check(patch.count == (part.name == "Shine" ? 10 : 8), "all audited entries round trip");
    const auto wire = fx::encode(patch);
    const auto reads = fixture_reads;
    fx::Inbox peer;
    check(peer.receive(wire.bytes.data(), wire.size, 1, effect_patch_slot) == fx::Inbox::Result::Accepted,
          "receiver uses the stock schema for the part");
    EffectParts direct, wrong_fighter;
    const auto batch = peer.take();
    check(effect_patch_draw(2, batch, &direct) && direct.size() == 1, "Fox's locked pick gets the direct draw part");
    check(!effect_patch_draw(0, batch, &wrong_fighter) && wrong_fighter.empty(), "another fighter gets Standard");
    fixture_effects = std::make_shared<const EffectParts>(direct);
    const uint8_t request[] = {19, 0, 1, 'E', 'f', 'F', 'x', 'D', 'a', 't', 'a', '.', 'd', 'a', 't'};
    std::vector<uint8_t> header;
    effect_draw_command(request, sizeof(request), [](int port) { return port == 1 ? fixture_effects : nullptr; }, header);
    check(header.size() == MU_FX_HEADER && reads == fixture_reads, "receive and peer-only draw binding make no disc reads");
    fixture_effects.reset();
    cosmetic_internal::AssetRecord asset;
    asset.info.target_path = part.target;
    asset.info.costume = part.name;
    EffectDrawPart installed;
    check(cosmetic_internal::effect_draw_patches(asset, stock, part.bytes, &installed.root, &installed.patches),
          "installed part passes draw validation");
    if (!direct.empty()) {
      check(direct.front()->root == installed.root && direct.front()->patches.size() == installed.patches.size() &&
            std::all_of(installed.patches.begin(), installed.patches.end(), [&](const auto& p) {
              return std::any_of(direct.front()->patches.begin(), direct.front()->patches.end(), [&](const auto& r) {
                return p.offset == r.offset && p.kind == r.kind && p.bytes == r.bytes;
              });
            }), "direct and installed produce identical render payloads");
    }
    auto texture_or_structure = part.bytes;
    texture_or_structure[32] ^= 1;
    check(!derive_effect_patch(part.target, part.name, stock, texture_or_structure, &patch), "one untyped byte keeps the website route");
    std::printf("%s: %u entries, %zu wire bytes, %zu archive bytes rebuilt exactly\n",
                part.name.c_str(), patch.count, wire.size + 1, part.bytes.size());
  }
  const auto& stock = g_disc.at("EfFxData.dat");
  check(stock.size() == 123588, "the value fixtures use the NTSC 1.02 archive");
  if (stock.size() == 123588) {
    for (const auto& [part, offset, kind, draw_kind] : {
         std::tuple{"Shine", 0x1C284u, fx::Kind::Rgba, unsigned(MU_FX_MODEL)},
         std::tuple{"Laser ring", get32(stock, 0x20 + 0x1D96C) + 1, fx::Kind::TevValue, unsigned(MU_FX_KEYFRAME)}}) {
      auto bytes = stock;
      bytes[0x20 + offset] ^= 0x10;
      fx::Batch batch;
      batch.count = 1;
      auto& patch = batch.parts[0];
      check(derive_effect_patch("EfFxData.dat", part, stock, bytes, &patch) && patch.count == 1 &&
            patch.entries[0].kind == kind, "one stock vertex color or keyframe value round trips exactly");
      EffectParts direct;
      check(effect_patch_draw(2, batch, &direct) && direct.size() == 1 && direct[0]->patches.size() == 1 &&
            direct[0]->patches[0].kind == draw_kind, "typed value becomes one stock-backed renderer record");
      const auto checked = inspect_effect_parts({"EfFxData.dat", bytes});
      check(checked.size() == 1 && checked[0].name == part && checked[0].bytes == bytes,
            "the same edit is installable through Particles");
      std::printf("%s additional value fixture: %u typed entries\n", part, patch.count);
    }
    auto glow = stock;
    glow[0x20 + 0x107] ^= 0x80;
    const auto shine = inspect_effect_parts({"EfFxData.dat", glow});
    check(shine.size() == 1 && shine[0].name == "Shine" && shine[0].bytes == glow,
          "Shine accepts literal colors in a particle script with forces");
    glow[0x20 + 0x115] ^= 1;
    const auto force = inspect_effect_parts({"EfFxData.dat", glow});
    check(force.size() == 1 && !force[0].reason.empty(), "a force operand is not a color");
  }
  if (iso && *iso) {
    // NTSC 1.02 indexed XYZ position arrays for the laser and blaster meshes.
    for (const auto& [file, laser, blaster, article] : {
         std::tuple{"PlFx.dat", 80896u, 82144u, 0x97b8u},
         std::tuple{"PlFc.dat", 78368u, 79616u, 0x989cu}}) {
      auto& retail = g_disc[file];
      check(disc_fixture::disc_file(fs::u8path(iso), file, &retail), "read retail article models");
      if (retail.size() <= 0x20 + blaster + 1) continue;
      if (std::strcmp(file, "PlFc.dat") == 0) {
        // Reproduce file 8026 from the disc. Pin it to the test catalog's download digest.
        auto blue_laser = retail;
        for (auto list : {0x13420, 0x134c0, 0x13560})
          for (int v = 0; v < 23; ++v)
            blue_laser[0x20 + list + 4 + v * 4] = blue_laser[0x20 + list + 5 + v * 4] = 0x0f;
        const auto digest = cosmetic_internal::sha256(blue_laser);
        check(digest == "b63707c768f20aa56883c24d5136e1b5ecc33b9e2b9c98397fbc0f3eeb6b368d", "real Falco download");
        const auto laser_parts = inspect_effect_parts({file, blue_laser, {13417, 8026, digest}});
        const auto installed = install_effect_parts("Blue Lasers - Falco", laser_parts);
        check(installed.ok && effect_pick(file, "Laser", 1).model == installed.asset_id,
              "Blue Lasers installs and selects the beam");
        const auto picks = host::skins::local_effects(0, 20);
        check(picks.website.size() == 1 && picks.website[0].file.file_id == 8026 && !picks.direct.count,
              "the installed beam retains its verified website route");
        std::printf("Blue Lasers - Falco, 8026: %s\n", installed.message.c_str());
      }
      auto model = retail;
      model[0x20 + laser + 1] ^= 8;
      model[0x20 + blaster + 1] ^= 8;
      const auto meshes = host::cosmetics::inspect_effect_parts({file, model});
      for (const auto& part : meshes)
        std::printf("%s: %s %s\n", file, part.name.c_str(), part.reason.c_str());
      check(meshes.size() == 2 && meshes[0].name == "Laser" && meshes[1].name == "Blaster model" &&
            meshes[0].components == host::cosmetics::EffectPart::Model && meshes[0].reason.empty() &&
            meshes[1].components == host::cosmetics::EffectPart::Model && meshes[1].reason.empty(),
            "the projectile and gun geometry can change independently");
      const auto altered_attr = get32(retail, 0x20 + article + 4);
      model[0x20 + altered_attr] ^= 1;
      const auto mixed = host::cosmetics::inspect_effect_parts({file, model});
      check(!mixed.empty() && std::all_of(mixed.begin(), mixed.end(), [](const auto& p) { return p.bytes.empty(); }),
            "a projectile attribute edit refuses the mixed article file");
    }
    auto tint = g_disc.at("PlFx.dat");
    // Laser files saved by an editor can move every object and switch a
    // vertex-colored layer to a constant material with its own opacity.
    put32(tint, 0x20 + 0x13da4, 0x60000000);
    put32(tint, 0x20 + 0x13d90, 0x1e90ffff);
    put32(tint, 0x20 + 0x13d98, 0x3e000000);
    tint[0x20 + 0x13e04] = 0x0f;  // Ignored by the constant material.
    const auto offered = inspect_effect_parts({"PlFx.dat", effect_slots_fixture::move_root(tint, 32)});
    check(offered.size() == 1 && offered[0].name == "Laser" && offered[0].reason.empty() &&
          offered[0].bytes.size() == tint.size() && get32(offered[0].bytes, 0x20 + 0x13e04) >> 8 == 0x1e4fc8 &&
          get32(offered[0].bytes, 0x20 + 0x13da4) == 0x60000002,
          "a repacked laser tint reaches the retail display list");
    tint[0x20 + get32(tint, 0x20 + 0x97b8 + 4)] ^= 1;
    const auto bad = inspect_effect_parts({"PlFx.dat", effect_slots_fixture::move_root(tint, 32)});
    check(bad.size() == 1 && !bad.front().reason.empty(), "repacking cannot hide an article attribute change");
    auto both = g_disc.at("PlFx.dat");
    both[0x20 + 0x13e04] ^= 8;
    both[0x20 + 0x2202c] ^= 8;
    const auto paired = inspect_effect_parts({"PlFx.dat", both});
    check(paired.size() == 2 && paired[0].name == "Laser" && paired[1].name == "Fox Illusion" &&
          paired[0].reason.empty() && paired[1].reason.empty() &&
          paired[0].bytes[0x20 + 0x2202c] == 0 && paired[1].bytes[0x20 + 0x13e04] == 0xfc,
          "Illusion and Laser install independently");
  }
  return failures;
}
}  // namespace

int main(int argc, char** argv) {
  if (argc == 3 && std::strcmp(argv[1], "--schema") == 0)
    return schema_checks(fs::u8path(argv[2])) ? 1 : 0;
  const bool real_files = argc > 1 && std::strcmp(argv[1], "--real") == 0;
  wchar_t temp[MAX_PATH];
  GetTempPathW(MAX_PATH, temp);
  const fs::path folder = fs::path(temp) / (L"effect_check_test_" + std::to_wstring(GetCurrentProcessId()));
  std::error_code ec;
  fs::remove_all(folder, ec);
  fs::create_directories(folder, ec);
  const int result = real_files ? real(folder) : made_here(folder);
  fs::remove_all(folder, ec);
  if (failures) { std::fprintf(stderr, "%d failed\n", failures); return 1; }
  if (result) return result;
  std::puts(real_files ? "effect checks: the real files as the study found them" : "effect checks: every verdict as expected");
  return 0;
}
