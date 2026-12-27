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
#include "effect_mesh.h"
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

  auto incompatible = paint;
  incompatible[0x14] ^= 1;  // different archive version
  const auto rejected = inspect_effect_parts({"EfCaData.dat", incompatible});
  check(rejected.size() == 1 && rejected.front().bytes.empty() &&
        rejected.front().reason == "Incompatible file. Try another mod.",
        "an incompatible layout gives a short next step in Particles");
  auto mixed = paint;
  mixed[clean.gen4001] ^= 1;
  const auto refused = inspect_effect_parts({"EfCaData.dat", mixed});
  check(refused.size() == 2 && refused[0].name == "Falcon Punch" &&
        refused[0].reason == "This could affect gameplay." && refused[0].bytes.empty(),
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
  check(host::skins::local_effects(1, 0).empty() && host::skins::local_effects(2, 0).empty(),
        "offline slot changes never announce a different pick");
  check(set_effect_pick("EfCaData.dat", "Falcon Punch", kEffectOnline, second.asset_id, &error), "change Online alone");
  configure(settings);
  check(effect_pick("EfCaData.dat", "Falcon Punch", kEffectOnline).texture == second.asset_id &&
        effect_pick("EfCaData.dat", "Falcon Punch", 1) == EffectPick{} &&
        effect_pick("EfCaData.dat", "Falcon Punch", 3).texture == applied.asset_id, "Online survives restart independently");
  const auto announced = host::skins::local_effects(1, 0);
  check(announced.legacy.size() == 1 && announced.legacy[0].file.mod_id == 104 &&
        announced.website == announced.legacy && !announced.direct.count &&
        host::skins::local_effects(2, 0).website == announced.website &&
        host::skins::local_effects(0, 0).website == announced.website &&
        host::skins::local_effects(3, 0).website == announced.website,
        "only the part installed with sharing info is announced");
  check(compose_effect_file_locked(g_profile, "EfCaData.dat", clean.bytes, &served, nullptr, &error) &&
        served == clean.bytes, "a disagreed part uses Standard on the global draw path");
  check(!set_effect_pick("EfCaData.dat", "Falcon Punch", 0, applied.asset_id, &error), "an owned part has no Everyone pick");

  auto blue = parts[0], red = variant[0];
  blue.origin = {104, 2, std::string(64, 'b')};
  blue.variant = "Blue";
  red.variant = "Red";
  check(install_effect_parts("Punch pack", {blue, red}).ok, "reinstall a pack with two looks for one move");
  configure(settings);
  const auto saved = assets();
  const auto named = [&](const auto& id, const char* name) {
    return std::any_of(saved.begin(), saved.end(), [&](const auto& a) { return a.id == id && a.name == name; });
  };
  check(named(applied.asset_id, "Blue - Punch pack") && named(second.asset_id, "Red - Punch pack"),
        "pack variants remain distinguishable after restarting");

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

// Indexed triangle with its own material and texture. Give the retail copy
// a different display list and image format, with no external game assets.
void mesh_checks() {
  using namespace host::cosmetics;
  using namespace effect_mesh;
  Bytes data(0x340);
  std::vector<unsigned> links;
  const auto link = [&](unsigned at, unsigned to) { put32(data, at, to); links.push_back(at); };
  link(12, 0x20);
  link(0x30, 0x60);
  link(0x68, 0x70);
  link(0x6c, 0x90);
  link(0x78, 0x180);
  link(0x7c, 0x100);
  link(0x98, 0xb0);
  put32(data, 0x9c, 1);
  link(0xa0, 0x140);
  put32(data, 0xb0, 9);
  put32(data, 0xb4, 2);
  put32(data, 0xb8, 1);
  put32(data, 0xbc, 3);
  put32(data, 0xc0, 6);
  link(0xc4, 0x120);
  put32(data, 0xc8, 255);
  put32(data, 0x104, 0xffffffff);
  put32(data, 0x120, 0x00010002);
  put32(data, 0x140, 0x90000300);
  put32(data, 0x144, 0x01020000);
  link(0x1cc, 0x200);
  link(0x200, 0x220);
  put32(data, 0x204, 0x80008);
  const auto retail = archive(data, links, {{"effFoxDataTable", 0}});
  g_disc["EfFxData.dat"] = retail;
  put32(data, 0x208, 6);
  put32(data, 0x220, 0xff22ff33);
  data[0x145] = 0;
  const auto mod = archive(data, links, {{"Models_0_(SBM_EffectModel[])", 8}});
  const auto parts = inspect_effect_parts({"loose.dat", mod});
  check(parts.size() == 1 && parts.front().reason.empty() && parts.front().components == EffectPart::Model,
        "a loose textured replacement is a model pick");
  if (parts.empty() || parts.front().bytes.empty()) return;
  {
    const auto remote = peer_draw_parts(20, mod, {cosmetic_internal::sha256(parts.front().bytes)});
    check(remote.size() == 1 && remote[0].patches.size() == 1 && remote[0].patches[0].offset == 0x60 &&
          remote[0].patches[0].kind == MU_FX_MESH, "the website peer binds only to the disc's draw object");
    if (!remote.empty() && !remote.front().patches.empty()) {
      const auto& bytes = remote.front().patches.front().bytes;
      check(bytes.size() == 384 && bytes[64] == 255 && bytes[65] == 0x22 && get32(bytes, 320) == 0x900003 &&
            get32(bytes, 324) == 0x00200040, "the draw contains converted pixels and decoded vertex coordinates");
      for (unsigned n = 0; n < bytes.size(); ++n)
        check(!mu_mesh_valid(bytes.data(), n), "no record prefix is drawable");
      auto animated = bytes;
      animated[41] = 2;
      check(!mu_mesh_valid(animated.data(), unsigned(animated.size())), "a second frame must be in bounds");
      animated.insert(animated.begin() + 320, bytes.begin() + 64, bytes.begin() + 320);
      put32(animated, 0, unsigned(animated.size()));
      check(mu_mesh_valid(animated.data(), unsigned(animated.size())), "two complete frames draw");
      animated[41] = 9;
      check(!mu_mesh_valid(animated.data(), unsigned(animated.size())), "bound the animation table");
      for (unsigned at : {0u, 32u, 36u, 320u}) {
        auto damaged = bytes;
        put32(damaged, at, UINT32_MAX);
        check(!mu_mesh_valid(damaged.data(), unsigned(damaged.size())), "reject corrupt batch sizes or primitives");
      }
    }
  }
  for (unsigned type : {0x80u, 0x98u, 0xa0u}) {
    auto strip = mod;
    put32(strip, 32 + 0x140, (type << 24) | 0x400);
    put32(strip, 32 + 0x144, 0x01020000);
    auto part = inspect_effect_parts({"loose.dat", strip});
    check(part.size() == 1 && part.front().bytes.size() >= 333 &&
          get32(part.front().bytes, 329) == 0x900006, "one quad, strip or fan yields two triangles");
  }
  for (const auto& [target, root, slot, name] : {
           std::tuple{"PlFc.dat", "ftDataFalco", 0, "Laser"},
           std::tuple{"PlFx.dat", "ftDataFox", 1, "Blaster model"},
           std::tuple{"PlFc.dat", "ftDataFalco", 3, "Falco Phantasm"},
           std::tuple{"PlDr.dat", "ftDataDrmario", 1, "Pill"},
           std::tuple{"PlMr.dat", "ftDataMario", 2, "Cape"},
           std::tuple{"PlPe.dat", "ftDataPeach", 1, "Turnip"}}) {
    // Move the ftData root beyond the display list. The mod adds a UV
    // array and changes the image. The old part cannot express the layout.
    auto article = data;
    article.resize(0x480);
    auto pointers = links;
    const auto connect = [&](unsigned field, unsigned to) {
      put32(article, field, to);
      pointers.push_back(field);
    };
    connect(0x388, 0x3a0);
    connect(0x3a0 + 4 * slot, 0x3c0);
    connect(0x3d0, 0x3e0);
    connect(0x3e0, 0x20);
    put32(article, 0x208, 0);
    g_disc[target] = archive(article, pointers, {{root, 0x340}});
    put32(article, 0x208, 6);
    put32(article, 0xc8, 13);
    put32(article, 0xcc, 2);
    put32(article, 0xd0, 1);
    put32(article, 0xd4, 3);
    put32(article, 0xd8, 4);
    connect(0xdc, 0x130);
    put32(article, 0xe0, 255);
    article[0x144] = 0;
    article[0x145] = 1;
    const auto result = inspect_effect_parts({target, archive(article, pointers, {{root, 0x340}})});
    check(std::any_of(result.begin(), result.end(), [&](const EffectPart& part) {
      return part.name == name && part.reason.empty() && part.components == EffectPart::Model;
    }), name);
  }
  for (const auto& [target, root, name] : {
           std::tuple{"EfCaData.dat", "effCaptainDataTable", "Falcon Punch"},
           std::tuple{"EfLkData.dat", "effLinkDataTable", "Spin Attack"},
           std::tuple{"EfKbData.dat", "effKirbyDataTable", "Final Cutter"},
           std::tuple{"EfFxData.dat", "effFoxDataTable", "Shine"}}) {
    auto original = data;
    put32(original, 0x208, 0);
    g_disc[target] = archive(original, links, {{root, 0}});
    auto other = data;
    other.resize(data.size() + 32);
    auto result = inspect_effect_parts({target, archive(other, links, {{root, 0}})});
    check(result.size() == 1 && result[0].name == name && result[0].components == EffectPart::Model, name);
    put32(other, 0x6c, 0);
    auto deleted = links;
    deleted.erase(std::find(deleted.begin(), deleted.end(), 0x6c));
    result = inspect_effect_parts({target, archive(other, deleted, {{root, 0}})});
    check(result.size() == 1 && result[0].name == name && result[0].components == EffectPart::Model,
          "an empty model hides only the corresponding draw");
  }
  for (auto [at, value] : {std::pair{0x28u, 0x20u}, {0x64u, 0x60u}, {0x94u, 0x90u},
                          {0xc4u, 0x33fu}, {0x9cu, 65535u}, {0x140u, 0x90ffff00u},
                          {0x204u, 0xffffffffu}, {0x208u, 7u}, {0x208u, 9u}}) {
    auto malformed = mod;
    put32(malformed, 32 + at, value);
    check(peer_draw_parts(20, malformed, {cosmetic_internal::sha256(parts.front().bytes)}).empty(),
          "cycles, invalid vertex spans and truncated or unsupported textures cannot match");
  }
  // Mutate both the archive and its list. Every successful conversion must
  // pass the independent game reader, including truncated and cyclic inputs.
  unsigned seed = 3119, accepted = 0, rejected = 0;
  const auto random = [&]() { return seed = seed * 1664525 + 1013904223; };
  for (unsigned n = 0; n < 10000; ++n) {
    auto sample = mod;
    for (unsigned j = 0; j < 1 + n % 4; ++j) sample[random() % sample.size()] ^= uint8_t(1 + random() % 255);
    if (!(n % 7)) sample.resize(random() % sample.size());
    Archive a(sample);
    std::vector<unsigned> calls;
    Bytes record(32);
    bool valid = a.parse() && draws(a, 0x20, calls) && !calls.empty();
    Compiler compiler{a, sample};
    for (auto draw : calls) valid = valid && compiler.compile(draw, record);
    put32(record, 0, unsigned(record.size()));
    if (valid && mu_mesh_valid(record.data(), unsigned(record.size()))) ++accepted;
    else ++rejected;
  }
  check(accepted && rejected, "mutation fuzzing exercises both outcomes");
  // Replace a pulsing disc attachment with an independent child. A
  // half-turn must trail below the fighter, even when the disc joint grows.
  data.resize(0x520);
  put32(data, 12, 0x340);
  link(0x348, 0x20);
  for (unsigned axis : {0u, 4u, 8u}) {
    put32(data, 0x360+axis, 0x3f800000);
    put32(data, 0x40+axis, 0x40b0f5c3); // 5.53 on the retail child
  }
  put32(data, 0x208, 0);
  put32(data, 0x10c, 0x3f800000);
  g_disc["EfFxData.dat"] = archive(data, links, {{"effFoxDataTable", 0}});
  put32(data, 0x208, 6);
  for (unsigned axis : {0u, 4u, 8u}) put32(data, 0x40+axis, 0x3f800000);
  put32(data, 0x34, 0x40490fdb); // half-turn around X
  put32(data, 0x4c, 0x40000000);
  put32(data, 0x19c, 0x3f800000);
  put32(data, 0x1a0, 0x3f800000);
  put32(data, 0x1bc, 0x01010000);
  link(16, 0x380);
  link(0x380, 0x390);
  link(20, 0x3a0);
  link(0x3a0, 0x3b0);
  link(0x3b8, 0x3c0);
  link(0x3c8, 0x3d0);
  const auto track = [&](unsigned field, unsigned aobj, unsigned type, unsigned last) {
    link(field, aobj);
    put32(data, aobj, 0x20000000);
    put32(data, aobj+4, 0x40800000);
    link(aobj+8, aobj+16);
    put32(data, aobj+20, 5);
    put32(data, aobj+28, type << 24 | 0x820000);
    link(aobj+32, aobj+36);
    put32(data, aobj+36, 0x12000400 | last);
  };
  track(0x398, 0x400, 6, 16); // rise by one unit each tick
  track(0x3c4, 0x440, 10, 4); // transparency
  track(0x3d8, 0x480, 2, 4); // U translation
  std::sort(links.begin(), links.end());
  const auto moving = archive(data, links, {{"Models_0_(SBM_EffectModel[])", 8}});
  auto selected = inspect_effect_parts({"moving.dat", moving});
  check(selected.size() == 1 && selected[0].reason.empty(), "an animated replacement installs");
  if (!selected.empty() && !selected[0].bytes.empty()) {
    auto remote = peer_draw_parts(20, moving, {cosmetic_internal::sha256(selected[0].bytes)});
    check(remote.size() == 1 && remote[0].patches.size() == 1, "one root-relative pose per retail trigger");
    if (remote.size() == 1 && remote[0].patches.size() == 1) {
      auto record = remote[0].patches[0].bytes;
      const unsigned at = 64+2*MU_POSE_BYTES;
      check(record.size() > at+77 && (record[43]&3) == 3 && record[42] == 3 &&
            get32(record, at) == 65536 && get32(record, at+20) == unsigned(-65536) &&
            get32(record, at+40) == unsigned(-65536) && get32(record, at+12) == 2*65536 &&
            get32(record, at+28) == 2*65536 && get32(record, at+56) == unsigned(-32768) &&
            record[at+75] == 127 && record[at+77],
            "source rotation, unit scale, moving offset, UV and alpha survive the 5.53x retail joint");
      if (record.size() > at+77) {
        record[40] = 2;
        check(!mu_mesh_valid(record.data(), unsigned(record.size())), "all attachment matrices must fit");
        record[40] = 0;
        record[4] = 1;
        check(!mu_mesh_valid(record.data(), unsigned(record.size())), "only a sprite batch can replace a burst");
        record[4] = 0;
        record[at+76] = 1;
        check(!mu_mesh_valid(record.data(), unsigned(record.size())), "a sampled image must exist");
        record[at+76] = 0;
        put32(record, at+12, 0x7fffffff);
        check(!mu_mesh_valid(record.data(), unsigned(record.size())), "bound the mesh translation");
      }
    }
  }
  auto animation_only = moving;
  put32(animation_only, 32+0x208, 0);
  auto motion = inspect_effect_parts({"motion.dat", animation_only});
  check(motion.size() == 1 && motion.front().reason.empty() && (motion.front().components & EffectPart::Model),
        "a pose change survives identical triangles and pixels");
  for (auto [offset, value] : std::array<std::pair<unsigned, unsigned>, 4>{{
           {0x380, 0x380}, {0x404, 0x7fc00000}, {0x414, 0xffffffff}, {0x424, 0x1f000000}}}) {
    auto corrupt = moving;
    put32(corrupt, 32+offset, value);
    Archive a(corrupt);
    check(!a.parse() || !Pose(a).read(8), "reject circular animation, NaN time, bad length or opcode");
  }
  accepted = rejected = 0;
  for (unsigned n = 0; n < 10000; ++n) {
    auto sample = moving;
    for (unsigned j = 0; j <= n % 4; ++j)
      sample[32 + 0x340 + random()%0x170] ^= uint8_t(1 + random()%255);
    if (!(n%9)) sample.resize(random()%sample.size());
    Archive a(sample);
    Pose pose(a);
    Bytes record(32);
    bool ok = a.parse() && pose.read(8) && pose.surfaces.count(0x60) &&
              Compiler{a,sample}.compile(0x60, record, &pose);
    if (ok) {
      put32(record, 0, unsigned(record.size()));
      check(mu_mesh_valid(record.data(), unsigned(record.size())), "sampled poses satisfy the game reader");
      ++accepted;
    } else ++rejected;
  }
  check(accepted && rejected, "animation mutation fuzz reaches successful and refused reads");
}

// A tiny model, an extra image descriptor for the disc checker, and no game assets.
void compatibility_checks() {
  using namespace host::cosmetics;
  std::vector<uint8_t> data(0x240);
  std::vector<uint32_t> links;
  const auto link = [&](uint32_t at, uint32_t to) { put32(data, at, to); links.push_back(at); };
  put32(data, 8, 0x3dcccccd);
  link(12, 0x1c);
  link(0x24, 0x5c);
  link(0x6c, 0x9c);
  link(0xa4, 0xac);
  link(0xb8, 0xc4);
  link(0xd8, 0x200);
  put32(data, 0xdc, 0x00080008);
  const auto stock = archive(data, links, {{"effFoxDataTable", 0}});
  g_disc["EfFxData.dat"] = stock;
  auto expected = stock;
  expected[32 + 0xc8] = data[0xc8] = 255;
  const auto model = archive(data, links, {{"Models_0_(SBM_EffectModel[]) (pink)", 8}});
  const auto loose = inspect_effect_parts({"fragment.dat", model});
  check(loose.size() == 1 && loose[0].bytes == expected, "an exported model gives only its stock-backed color");
  auto bad_time = model;
  bad_time[40] ^= 1;
  const auto wrong = inspect_effect_parts({"fragment.dat", bad_time});
  check(wrong.size() == 1 && wrong[0].bytes.empty(), "different lifetime cannot identify the exported model");
  const auto inside = inspect_effect_parts({"pack.dat", with_pointer(expected, 0x1f0, 0x220)});
  check(inside.size() == 1 && inside[0].bytes.empty(), "a new link in the material prevents matching that model");
  const auto extra = with_pointer(expected, 0, 0x220); // Separate bank pointer in the table.
  const auto isolated = inspect_effect_parts({"pack.dat", extra});
  check(isolated.size() == 1 && isolated[0].bytes == expected, "an independent extra object stays outside a recolor");

  link(0xb4, 0x100);
  link(0x14c, 0xd8);
  link(0xa8, 0x160);
  link(0x170, 0x180);
  put32(data, 0x180, 0x90000300);
  put32(data, 0x18c, 0x90000300);
  data[0x200] = 0xff;
  auto quad = archive(data, links, {{"effFoxDataTable", 0}});
  const auto logo = inspect_effect_parts({"quad.dat", quad});
  check(logo.size() == 1 && logo[0].components == EffectPart::Texture &&
        logo[0].bytes.size() > MU_FX_SHINE_BYTES && logo[0].bytes.back() == 0,
        "an added textured quad extracts an image");
  if (logo.size() == 1 && !logo[0].bytes.empty()) {
    const auto peer = peer_draw_parts(2, quad, {cosmetic_internal::sha256(logo[0].bytes)});
    check(peer.size() == 1 && peer[0].patches.size() == 1 && peer[0].patches[0].kind == MU_FX_SHINE &&
          peer[0].patches[0].offset == 0x9c && peer[0].patches[0].bytes.size() == MU_FX_SHINE_BYTES &&
          peer[0].patches[0].bytes[0] == 255, "the peer receives just pixels at the retail draw object");
  }
  put32(quad, 32 + 0xdc, 0x01000100);
  const auto short_image = inspect_effect_parts({"quad.dat", quad});
  check(short_image.size() == 1 && short_image[0].bytes.empty(), "reject a quad with truncated pixels");

  const auto bank = effect_slots_fixture::make(0, nullptr, true);
  g_disc["EfCaData.dat"] = bank.bytes;
  auto repacked = with_pointer(bank.bytes, 0x1e8 + 4, 0x1e8 + 12);
  repacked[bank.image0] ^= 1;
  const auto pixels = inspect_effect_parts({"pack.dat", repacked});
  auto only_image = bank.bytes;
  only_image[bank.image0] ^= 1;
  check(pixels.size() == 1 && pixels[0].bytes == only_image, "repacked models leave particle textures installable");

  data.assign(0x300, 0);
  links.clear();
  link(4, 0x200);
  link(0x48, 0x60);
  link(0x6c, 0x70); // Falco's fourth item, leaving the third absent.
  link(0x80, 0x98);
  link(0x98, 0xa0);
  link(0xb0, 0xe0);
  link(0xe8, 0xf0);
  link(0xfc, 0x108);
  link(0x120, 0x140);
  put32(data, 0x124, 0x80008);
  for (const auto& [file, name, label] : {std::tuple{"PlFc.dat", "ftDataFalco", "Falco Phantasm"},
       std::tuple{"PlSk.dat", "ftDataSeak", "All effects"}, std::tuple{"PlMs.dat", "ftDataMars", "Sword trail"}}) {
    auto before = archive(data, links, {{name, 0}});
    g_disc[file] = before;
    const bool trail = std::strcmp(file, "PlMs.dat") == 0;
    auto after = before;
    after[32 + (trail ? 0x280 : 0x10c)] = 42;
    auto mixed = after;
    if (std::strcmp(file, "PlFc.dat")) mixed[32 + 0x72] = 99;
    if (std::strcmp(file, "PlSk.dat") == 0) mixed = effect_slots_fixture::move_root(mixed, 32);
    const auto result = inspect_effect_parts({file, mixed});
    check(std::any_of(result.begin(), result.end(), [&](const EffectPart& p) {
      return p.name == label && p.bytes == after;
    }), label);
  }
  link(0xe4, 0x170);
  link(0x178, 0x180);
  link(0x18c, 0x198);
  link(0xf8, 0x210);
  link(0x25c, 0x120);
  put32(data, 0x24c, 0x01010000);
  auto two = archive(data, links, {{"ftDataSeak", 0}});
  g_disc["PlSk.dat"] = two;
  two[32 + 0x19c] = 67;
  auto converted = two;
  put32(converted, 32 + 0x128, 14); // I4 -> CMPR, same length but different encoding.
  converted[32 + 0x140] = 71;
  const auto adjacent = inspect_effect_parts({"PlSk.dat", effect_slots_fixture::move_root(converted, 32)});
  check(adjacent.size() == 1 && adjacent[0].bytes == two, "keep the next recolor without misreading converted pixels");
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
  compatibility_checks();
  mesh_checks();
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
  // Build standalone resources from the pinned retail bank. Compare the
  // entire reconstructed file, including commands next to the operands.
  for (const auto& [label, start, bytes, pixel] : {
           std::tuple{"Particles", 0x80, 1344, 0x107},
           std::tuple{"Particles_0_(HSD_Particle[])", 0xb8, 128, 0x107},
           std::tuple{"ParticleImages_0_(HSD_TexGraphic[])", 0x600, 4128, 0x620}}) {
    auto expected = stock;
    expected[32 + pixel] ^= 0x40;
    std::vector<uint8_t> data(expected.begin() + 32 + start, expected.begin() + 32 + start + bytes);
    if (pixel == 0x620) {
      put32(data, 24, 32);
      put32(data, 28, bytes);
    }
    if (start == 0x80) data[0x52a] ^= 1;
    auto parts = inspect_effect_parts({"loose.dat", archive(data, {}, {{label, 0}})});
    check(parts.size() == 1 && parts[0].bytes == expected, "only the loose color or image reaches the renderer");
    data[0] ^= 1;
    parts = inspect_effect_parts({"loose.dat", archive(data, {}, {{label, 0}})});
    check(parts.size() == 1 && !parts[0].reason.empty(), "reject a different particle header");
  }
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
        check(refused.size() == 1 && refused.front().reason == "This could affect gameplay." &&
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
      check(!mixed.empty() && std::all_of(mixed.begin(), mixed.end(), [](const auto& p) {
              return p.bytes.empty() && p.reason == "This could affect gameplay.";
            }), "a projectile attribute edit refuses the mixed article file");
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
