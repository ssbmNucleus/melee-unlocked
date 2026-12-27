// Loopback `site_standin.h` tests for two-file costume installs/removes via `mods_menu` (Ice Climbers
// Popo/Nana and paired Zelda/Sheik across card/export/zip/vault shapes and extra colors).
// SPDX-License-Identifier: GPL-2.0-or-later
#include "cosmetic_mods.h"
#include "costume_slots.h"
#include "costume_served_form.h"
#include "sha256.h"
#include "mod_browser.h"
#include "disc_image_reader.h"
#include "mods_menu.h"
#include "opponent_skins.h"
#include "public_build.h"
#include "skin_fetch.h"
#include "test_env.h"
#include "site_standin.h"
#include "sound_bank_fixture.h"
#undef near  // The Windows SDK macro conflicts with stage_graft.h.
#include "cosmetic_mods_internal.h"
#include "test_fixtures.h"

#define STB_IMAGE_WRITE_STATIC
#define STBI_WRITE_NO_STDIO
#define STB_IMAGE_WRITE_IMPLEMENTATION
#include "stb/stb_image_write.h"

#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <string>
#include <thread>
#include <vector>

namespace {
namespace fs = std::filesystem;
using namespace test_site;
int failures = 0;
void check(bool ok, const std::string& what) {
  std::printf("%s %s\n", ok ? "ok  " : "FAIL", what.c_str());
  if (!ok) ++failures;
}
std::string sha(const std::vector<uint8_t>& b) { return host::sha256_hex(b.data(), b.size()); }
void be32(std::vector<uint8_t>& out, size_t offset, uint32_t value) {
  out[offset] = (uint8_t)(value >> 24); out[offset + 1] = (uint8_t)(value >> 16);
  out[offset + 2] = (uint8_t)(value >> 8); out[offset + 3] = (uint8_t)value;
}
// A costume file for one slot ("PlyPopo5KGr" is Popo's green costume, PlPpGr.dat): an archive whose
// root symbols name it, each a zeroed joint. `salt` makes otherwise equal files differ.
std::vector<uint8_t> costume_dat(const std::string& root, uint8_t salt) {
  const std::vector<std::string> roots{root + "_Share_joint", root + "_Share_matanim_joint"};
  const uint32_t data_size = 0x60 + 4 * (uint32_t)roots.size();
  const size_t root_table = 0x20 + data_size, strings = root_table + roots.size() * 8;
  size_t string_bytes = 0;
  for (const auto& r : roots) string_bytes += r.size() + 1;
  std::vector<uint8_t> bytes(strings + string_bytes, 0);
  be32(bytes, 0, (uint32_t)bytes.size()); be32(bytes, 4, data_size);
  be32(bytes, 12, (uint32_t)roots.size());
  bytes[0x20 + data_size - 1] = salt;
  size_t name_offset = 0;
  for (size_t i = 0; i < roots.size(); ++i) {
    be32(bytes, root_table + i * 8, (uint32_t)(i * 4));
    be32(bytes, root_table + i * 8 + 4, (uint32_t)name_offset);
    std::memcpy(bytes.data() + strings + name_offset, roots[i].c_str(), roots[i].size() + 1);
    name_offset += roots[i].size() + 1;
  }
  return bytes;
}

// A white PNG `width` pixels wide and 8 high (its width tells pictures apart).
std::vector<uint8_t> small_png(int width) {
  const std::vector<uint8_t> rgba(width * 8 * 4, 255);
  int size = 0;
  auto* bytes = stbi_write_png_to_mem(rgba.data(), width * 4, width, 8, 4, &size);
  if (!bytes) return {};
  const std::vector<uint8_t> result(bytes, bytes + size);
  std::free(bytes);
  return result;
}

// One file of a post as the API lists it.
struct File {
  int id;
  std::string filename, character, color;
  std::vector<uint8_t> bytes;
  bool own_download = false;   // a download_url of its own (an older post); else the export only
  bool listed = true;          // the site lists its size and SHA-256
  std::string preview;
  std::vector<uint8_t> voice;  // the sound bank the site lists for its export ("voice": its hash and size)
};
struct Site {
  StandIn* server;
  std::string base;
  // The post /mods/<mod> (also served, for the menu's own read of a post), as JSON.
  std::string post(int mod, const std::vector<File>& files) const {
    std::string s = "{\"data\":{\"id\":" + std::to_string(mod) + ",\"title\":\"Climbers " + std::to_string(mod) +
                    "\",\"author\":\"a\",\"creator\":\"a\",\"description\":\"\",\"download_count\":1,\"files\":[";
    for (size_t i = 0; i < files.size(); ++i) {
      const File& f = files[i];
      const std::string dl = "/api/public/v1/mods/" + std::to_string(mod) + "/download?file=" + std::to_string(f.id);
      if (f.own_download) {
        server->route(dl, {302, base + "/media/" + std::to_string(f.id) + ".dat", {}});
        server->route("/media/" + std::to_string(f.id) + ".dat", {200, "", f.bytes});
      }
      s += std::string(i ? "," : "") + "{\"id\":" + std::to_string(f.id) + ",\"filename\":\"" + f.filename +
           "\",\"file_type\":\"character_dat\",\"character\":\"" + f.character + "\",\"color\":\"" + f.color +
           "\",\"download_url\":" + (f.own_download ? "\"" + base + dl + "\"" : std::string("null")) +
           ",\"export_url\":\"" + base + "/api/posts/" + std::to_string(mod) + "/export-nucleus/" + std::to_string(f.id) +
           "\",\"size\":" + (f.listed ? std::to_string(f.bytes.size()) : std::string("null")) + ",\"sha256\":" +
           (f.listed ? "\"" + sha(f.bytes) + "\"" : std::string("null")) +
           (f.preview.empty() ? "" : ",\"preview_url\":\"" + f.preview + "\"") +
           (f.voice.empty() ? "" : ",\"voice\":{\"sha256\":\"" + sha(f.voice) + "\",\"size\":" + std::to_string(f.voice.size()) + "}") + "}";
    }
    s += "]}}";
    server->route("/api/public/v1/mods/" + std::to_string(mod), {200, "", std::vector<uint8_t>(s.begin(), s.end())});
    return s;
  }
  // The site's export of one card: the zip it packs, or the status it answers when it cannot.
  void pack(int mod, int file, const std::vector<std::pair<std::string, std::vector<uint8_t>>>& files) const {
    server->route("/api/posts/" + std::to_string(mod) + "/export-nucleus/" + std::to_string(file), {200, "", stored_zip(files)});
  }
  void cannot_pack(int mod, int file) const {
    const std::string body = "{\"error\":\"Ice Climbers file must be Popo (PlPp) or Nana (PlNn)\"}";
    server->route("/api/posts/" + std::to_string(mod) + "/export-nucleus/" + std::to_string(file),
                  {400, "", std::vector<uint8_t>(body.begin(), body.end())});
  }
};

void browser_pictures(const Site& site, const fs::path& work) {
  namespace menu = host::mods_menu;
  using namespace std::chrono_literals;
  const auto wait_for = [](const auto& ready) {
    const auto until = std::chrono::steady_clock::now() + 25s;
    do {
      if (ready()) return true;
      std::this_thread::sleep_for(10ms);
    } while (std::chrono::steady_clock::now() < until);
    return false;
  };
  const auto picture = [&](int row) {
    std::vector<uint8_t> reply;
    const bool ready = wait_for([&] {
      menu::detail(row, reply);
      return reply.size() > 1 && reply[1] != menu::kLoading;
    });
    if (ready) menu::picture(row, reply);
    return reply;
  };
  const auto width = [](const auto& reply) {
    // The reply header (9), DAT header (0x20), and the image descriptor's width (0xE4).
    constexpr size_t at = 9 + 0x20 + 0xE4;
    return reply.size() > at + 1 ? reply[at] * 256 + reply[at + 1] : 0;
  };
  site.server->route("/media/listing.png", {200, "", small_png(16)});
  site.server->route("/media/missing.png", {404, "", {}});
  site.server->route("/media/older.png", {200, "", small_png(20)});
  std::string page = "{\"data\":[";
  for (int i = 0; i < 4; ++i) {
    const int mod = 200 + i, file = 300 + i;
    auto dat = costume_dat("PlyFox5KGr", (uint8_t)i);
    if (i == 3) {
      // A real costume layout with an oversized texture whose pixels are missing.
      test_fixture::Dat d;
      const auto joint = d.alloc(0x40), display = d.alloc(16), material = d.alloc(24);
      const auto texture = d.alloc(0x5C), image = d.alloc(24);
      d.ptr(joint + 16, display); d.ptr(display + 8, material);
      d.ptr(material + 8, texture); d.ptr(material + 12, d.alloc(20));
      d.word(texture + 0x3C, 0x01010000); d.ptr(texture + 0x4C, image);
      d.word(image + 4, (2368u << 16) | 857); d.word(image + 8, 14);
      d.root(joint, "PlyFox5KGr_Share_joint");
      d.root(d.alloc(32), "PlyFox5KGr_Share_matanim_joint");
      dat = d.build();
    }
    const std::string url = i < 2 ? site.base + "/media/listing.png" :
                            i == 3 ? site.base + "/media/missing.png" : "";
    const auto post = site.post(mod, {{file, "PlFxGr.dat", "Fox", "Green", dat, false, true, url}});
    page += (i ? "," : "") + post.substr(8, post.size() - 9);
    if (i == 1) site.pack(mod, file, {{"PlFxGr.dat", dat}, {"csp.png", small_png(12)}});
    else site.pack(mod, file, {{"PlFxGr.dat", dat}});
  }
  page += "],\"next_cursor\":null,\"total\":4}";
  site.server->route("/api/public/v1/mods?type=costume&sort=downloads&limit=10", {200, "", {page.begin(), page.end()}});
  menu::open(0, 0);
  check(menu::change(9, 0), "open Browse Characters, All fighters");
  std::vector<uint8_t> reply;
  check(wait_for([&] { menu::list(0, 4, reply); return !reply.empty() && reply[0] == menu::kReady; }),
        "read the loopback listing");
  const auto browse = picture(0);
  check(width(browse) == 16, "Browse shows the listing picture");
  for (int i = 0; i < 4; ++i) {
    check(menu::action(i, 300 + i), "install through the Browse viewer");
    check(wait_for([&] {
      menu::detail(i, reply);
      return reply.size() > 1 && reply[0] == menu::kInstalled;
    }), "install finishes, including when the listing picture is missing or fails");
    if (i == 3)
      check(std::string(reply.begin(), reply.end()).find("Unusable. Texture exceeds 1024 pixels.") != std::string::npos,
            "the install line explains why the costume cannot be used");
  }
  const auto older = costume_dat("PlyFox5KGr", 4);
  site.post(204, {{304, "PlFxGr.dat", "Fox", "Green", older, false, true, site.base + "/media/older.png"}});
  site.pack(204, 304, {{"PlFxGr.dat", older}});
  host::mod_browser::CardKind kind;
  kind.fighter = "PlFx";
  check(host::mod_browser::install_export(204, 304, "", "PlFxGr.dat", "Older skin", sha(older), kind).ok,
        "seed an older install with its origin and no picture");

  menu::open(1, 0);
  check(wait_for([&] { menu::list(0, 5, reply); return !reply.empty() && reply[0] == menu::kReady; }),
        "open Manage Characters");
  // A portrait can be installed even when neither mode can load the costume (no disc here).
  uint32_t generation;
  int color;
  const auto fox = host::costume_slots::list(2, &generation);
  check(!fox.empty() && host::costume_slots::pick(0, 2, 1, false, generation, &color) == 0,
        "character select refuses the installed Fox model without a retail reference");
  menu::detail(0, reply);
  const std::string details(reply.begin(), reply.end());
  check(details.find("Unavailable") != std::string::npos && details.find("Offline only") == std::string::npos,
        "Manage marks a skin that character select skips as unavailable");
  const auto kept = picture(0);
  check(width(kept) == 16 && kept.size() == browse.size() &&
        std::equal(kept.begin() + 9, kept.end(), browse.begin() + 9), "Manage shows the same listing picture as Browse");
  check(width(picture(1)) == 12, "the ZIP picture wins");
  check(width(picture(2)) == 4, "the stand stays empty when there is no picture");
  check(width(picture(3)) == 4 && site.server->saw("/media/missing.png"), "a failed picture leaves the stand empty");
  menu::detail(3, reply);
  check(std::string(reply.begin(), reply.end()).find("Unavailable. Texture exceeds 1024 pixels.") != std::string::npos,
        "Manage explains the same rejected texture");
  check(width(picture(4)) == 20 && site.server->saw("/media/older.png"), "Manage fills in an older install's picture");
  const auto saved = work / "CosmeticMods" / "nucleus-pictures";
  std::error_code ec;
  const auto count_saved = [&](const fs::path& extension) {
    int count = 0;
    for (fs::directory_iterator it(saved, ec), end; !ec && it != end; it.increment(ec))
      count += it->path().extension() == extension;
    return count;
  };
  check(count_saved(".png") == 2 && count_saved(".missing") == 2,
        "the pictures and definite missing-picture results (including 404) persist with the installs");

  const char* failures[] = {"offline", "503", "429"};   // 429 last: it sets the site's Retry-After pause
  for (int i = 0; i < 3; ++i) {
    const int mod = 205 + i, file = 305 + i;
    const auto dat = costume_dat("PlyFox5KGr", (uint8_t)(5 + i));
    site.pack(mod, file, {{"PlFxGr.dat", dat}});
    check(host::mod_browser::install_export(mod, file, "", "PlFxGr.dat", "Retry skin " + std::to_string(i), sha(dat), kind).ok,
          "seed an older install for " + std::string(failures[i]));
  }
  site.server->route("/api/public/v1/mods/205", {0, "", {}});
  site.server->route("/api/public/v1/mods/206", {503, "", {}});
  site.server->route("/api/public/v1/mods/207", {429, "", {}});
  menu::open(1, 0);
  check(wait_for([&] { menu::list(0, 8, reply); return !reply.empty() && reply[0] == menu::kReady; }),
        "open Manage with the older installs");
  for (int i = 0; i < 3; ++i) {
    const int markers = count_saved(".missing");
    check(width(picture(5 + i)) == 4, "the stand stays empty after " + std::string(failures[i]));
    check(site.server->saw("/api/public/v1/mods/" + std::to_string(205 + i)),
          "the listing attempted " + std::string(failures[i]));
    check(count_saved(".missing") == markers, std::string(failures[i]) + " leaves no missing-picture marker");
  }
}

const host::cosmetics::AssetInfo* asset_for(const std::vector<host::cosmetics::AssetInfo>& all, const std::vector<uint8_t>& bytes) {
  for (const auto& a : all)
    if (a.sha256 == sha(bytes)) return &a;
  return nullptr;
}
// Both files installed and recorded as one costume, each the other's partner.
bool one_costume(const std::vector<uint8_t>& main, const std::string& main_slot, const std::vector<uint8_t>& other,
                 const std::string& other_slot) {
  const auto all = host::cosmetics::assets();
  const auto* a = asset_for(all, main);
  const auto* b = asset_for(all, other);
  return a && b && a->target_path == main_slot && b->target_path == other_slot && a->partner_id == b->id && b->partner_id == a->id &&
         host::cosmetics::partner_skin(a->id, other_slot) == b->id && host::cosmetics::partner_skin(b->id, main_slot) == a->id;
}
bool installed(const std::vector<uint8_t>& bytes) { return asset_for(host::cosmetics::assets(), bytes) != nullptr; }
std::string id_of(const std::vector<uint8_t>& bytes) {
  const auto all = host::cosmetics::assets();
  const auto* a = asset_for(all, bytes);
  return a ? a->id : std::string();
}
bool manage_has(const std::string& row) {
  for (const auto& r : host::mods_menu::manage_rows_for_test(0))
    if (r == row) return true;
  return false;
}
bool has_origin(const std::vector<uint8_t>& bytes, uint32_t mod, uint32_t file) {
  slippi::skin_wire::FileRef ref;
  return host::skins::origin_of(id_of(bytes), &ref) && ref.mod_id == mod && ref.file_id == file &&
         slippi::skin_wire::hex(ref.sha256) == sha(bytes);
}

#ifdef _WIN32
// A disc of only the retail files under test, copied from the retail disc, opened as the game's disc.
// Each file's offset in it (for byte-range locks) in *offsets.
bool open_test_disc(const fs::path& iso, const std::vector<std::string>& names, const std::vector<std::vector<uint8_t>>& files,
                    std::vector<uint32_t>* offsets) {
  const uint32_t table_at = 0x8000, records = (uint32_t)(names.size() + 1) * 12;
  std::vector<uint8_t> image(0x10000), table(records);
  std::memcpy(image.data(), "GALE01", 6);
  table[0] = 1;
  be32(table, 8, (uint32_t)names.size() + 1);
  offsets->assign(names.size(), 0);
  for (size_t i = 0; i < names.size(); ++i) {
    const size_t row = (i + 1) * 12;
    (*offsets)[i] = (uint32_t)image.size();
    be32(table, row, (uint32_t)table.size() - records);
    be32(table, row + 4, (*offsets)[i]);
    be32(table, row + 8, (uint32_t)files[i].size());
    table.insert(table.end(), names[i].begin(), names[i].end());
    table.push_back(0);
    image.insert(image.end(), files[i].begin(), files[i].end());
    image.resize((image.size() + 0xffff) & ~size_t(0xffff));
  }
  be32(image, 0x424, table_at);
  be32(image, 0x428, (uint32_t)table.size());
  std::copy(table.begin(), table.end(), image.begin() + table_at);
  std::ofstream(iso, std::ios::binary).write((const char*)image.data(), image.size());
  return host::disc_open(iso.u8string());
}

void read_retry(const Site& site, const fs::path& work, const fs::path& retail) {
  namespace slots = host::costume_slots;
  namespace skins = host::skins;
  const std::string names[] = {"PlPpNr.dat", "PlNnNr.dat", "PlPpGr.dat"};
  std::vector<uint8_t> costume[3];
  for (size_t i = 0; i < std::size(names); ++i)
    check(host::DiscImageReader(retail.u8string()).read_file(names[i], costume[i]) && !costume[i].empty(),
          "read the original " + names[i]);
  if (failures) return;

  // Copy only the references under test. The real disc never takes a lock.
  std::vector<uint32_t> offsets;
  const auto iso = work / "refs.iso";
  check(open_test_disc(iso, {std::begin(names), std::end(names)}, {std::begin(costume), std::end(costume)}, &offsets),
        "open the test disc references");
  const HANDLE disc = CreateFileW(iso.c_str(), GENERIC_READ | GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE,
                                  nullptr, OPEN_EXISTING, 0, nullptr);
  check(disc != INVALID_HANDLE_VALUE, "open a second handle for byte-range locks");
  const auto lock = [&](size_t i) {
    OVERLAPPED r{};
    r.Offset = offsets[i];
    check(LockFileEx(disc, LOCKFILE_EXCLUSIVE_LOCK | LOCKFILE_FAIL_IMMEDIATELY, 0, 64, 0, &r),
          "lock " + names[i] + " on the test disc");
  };
  const auto unlock = [&](size_t i) {
    OVERLAPPED r{};
    r.Offset = offsets[i];
    check(UnlockFileEx(disc, 0, 64, 0, &r), "unlock " + names[i] + " on the test disc");
  };
  const auto zip = work / "pair.zip";
  const auto zipped = stored_zip({{names[0], costume[0]}, {names[1], costume[1]}});
  std::ofstream(zip, std::ios::binary).write((const char*)zipped.data(), zipped.size());
  host::cosmetics::CardCostume card;
  card.fighter = "PlPp";
  card.unlisted_partner = true;
  const auto installed_pair = host::cosmetics::import_costume_card(zip.u8string(), card);
  check(installed_pair.result.ok && one_costume(costume[0], names[0], costume[1], names[1]),
        "install both costume-slot files (" + installed_pair.result.message + ")");
  host::cosmetics::set_imports_as_costume_slots(true);
  const int fighter = host::cosmetics::costume_slot_address(names[0]).fighter;
  uint32_t generation = 0;
  int index = -1;
  check(slots::list(fighter, &generation).size() == 1 &&
        slots::pick(0, fighter, 1, false, generation, &index) == 1, "build the offline pick first");
  for (size_t i = 0; i < std::size(names); ++i) lock(i);
  check(slots::pick(0, fighter, 1, true, generation, &index, true) == 1, "prepare the Teams pick with locked references");
  std::string asset;
  for (size_t i = 0; i < std::size(names); ++i) {
    check(!slots::served_for(0, names[i], true, 0, &asset), "local load falls back while " + names[i] + " is locked");
    unlock(i);
    check(bool(slots::served_for(0, names[i], true, 0, &asset)), "same local pick recovers " + names[i] + " on its next load");
  }
  slots::clear();

  // Run Manage's verdict in a fresh catalog generation. The sharing lock keeps the file's stamp.
  host::cosmetics::configure((work / "settings.ini").u8string());
  const auto id = id_of(costume[0]);
  fs::path stored;
  {
    namespace catalog = host::cosmetics::cosmetic_internal;
    std::lock_guard<std::mutex> guard(catalog::g_mutex);
    for (const auto& a : catalog::g_assets)
      if (a.info.id == id) stored = catalog::stored_asset_path(a.stored_path);
  }
  const HANDLE stored_lock = CreateFileW(stored.c_str(), GENERIC_READ, 0, nullptr, OPEN_EXISTING, 0, nullptr);
  check(stored_lock != INVALID_HANDLE_VALUE, "lock the stored costume before Manage checks it");
  check(slots::playability(id, names[0]).status == slots::Playability::ReadFailed, "Manage sees a transient stored-DAT read failure");
  if (stored_lock != INVALID_HANDLE_VALUE) CloseHandle(stored_lock);
  const auto retry = slots::playability(id, names[0]);
  check(retry.status == slots::Playability::Online && retry.reason.empty(), "Manage's next check recovers without changing the catalog");

  site.post(190, {{1, names[0], "Ice Climbers", "Default", costume[0], true},
                  {2, names[1], "Ice Climbers (Nana)", "Default", costume[1], true}});
  site.server->route("/api/public/v1/mods/190/download?file=1&view=1", {200, "", costume[0]});
  site.server->route("/api/public/v1/mods/190/download?file=2&view=1", {200, "", costume[1]});
  slippi::skin_wire::Record record{};
  record.port = 1;
  record.character = (uint8_t)fighter;
  record.has_partner = true;
  record.file = {190, 1};
  record.partner = {190, 2};
  check(slippi::skin_wire::from_hex(sha(costume[0]), &record.file.sha256) &&
        slippi::skin_wire::from_hex(sha(costume[1]), &record.partner.sha256), "announce both costumes by their content hash");
  lock(0);
  lock(1);
  skins::opponent_selected(1, record.character, 0, {record});
  check(skins::wait_port(1, 5000) == skins::PortState::kRetryRead, "the opponent's pick awaits retry instead of recording a refusal");
  std::shared_ptr<const std::vector<uint8_t>> bytes;
  check(!skins::served_costume(1, names[0], true, &bytes), "the splash falls back while the opponent's reference is locked");
  unlock(0);
  unlock(1);
  check(skins::served_costume(1, names[0], true, &bytes) && bytes &&
        skins::served_costume(1, names[1], true, &bytes) && bytes, "the next match load serves both files of the same opponent pick");
  if (disc != INVALID_HANDLE_VALUE) CloseHandle(disc);
}

// An extra color (owner, 2026-11-30: it plays in its Default slot only) from the online lock-in to the
// opponent's machine, on the disc's retail files. Picked and played in the fighter's Default slot, the
// wearer wears and announces it and the receiver builds the same bytes. Played in a Teams color, the
// wearer neither wears nor announces it and the receiver does not rebuild it: the retail costume on
// both machines. The Ice Climbers' two files alike; their pair only through an explicit association.
void extra_teams(const Site& site, const fs::path& work, const fs::path& retail) {
  namespace slots = host::costume_slots;
  namespace skins = host::skins;
  namespace wire = slippi::skin_wire;
  const std::vector<std::string> names = {"PlFcNr.dat", "PlFcBu.dat", "PlPpNr.dat", "PlNnNr.dat", "PlPpGr.dat", "PlNnYe.dat"};
  std::vector<std::vector<uint8_t>> costume(names.size());
  for (size_t i = 0; i < names.size(); ++i)
    check(host::DiscImageReader(retail.u8string()).read_file(names[i], costume[i]) && !costume[i].empty(),
          "read the original " + names[i]);
  if (failures) return;
  std::vector<uint32_t> offsets;
  check(open_test_disc(work / "refs.iso", names, costume, &offsets), "open the test disc references");
  // The extra colors: retail Default files with their roots renamed to a code the fighter has no file for.
  std::vector<uint8_t> yx, popo_br, nana_gr;
  std::string error;
  check(host::cosmetics::rename_costume_colour(costume[0], "Falco", "", "Yx", &yx, &error) &&
            host::cosmetics::rename_costume_colour(costume[2], "Popo", "", "Br", &popo_br, &error) &&
            host::cosmetics::rename_costume_colour(costume[3], "Nana", "", "Gr", &nana_gr, &error),
        "make Falco Yx, Popo Br and Nana Gr " + error);
  const auto import = [&](const std::string& name, const std::vector<uint8_t>& bytes) {
    const auto file = work / name;
    std::ofstream(file, std::ios::binary).write((const char*)bytes.data(), bytes.size());
    const auto result = host::cosmetics::import_file(file.u8string());
    check(result.ok, "import " + name + " (" + result.message + ")");
    return result.asset_id;
  };
  const auto receive = [&](int port, int mod, const std::vector<File>& files, uint8_t character) {
    site.post(mod, files);
    wire::Record record{};
    record.port = (uint8_t)port;
    record.character = character;
    record.file = {(uint32_t)mod, (uint32_t)files[0].id};
    wire::from_hex(sha(files[0].bytes), &record.file.sha256);
    if (files.size() > 1) {
      record.has_partner = true;
      record.partner = {(uint32_t)mod, (uint32_t)files[1].id};
      wire::from_hex(sha(files[1].bytes), &record.partner.sha256);
    }
    for (const auto& f : files)
      site.server->route("/api/public/v1/mods/" + std::to_string(mod) + "/download?file=" + std::to_string(f.id) + "&view=1",
                         {200, "", f.bytes});
    skins::opponent_selected(port, character, 0, {record});
    return skins::wait_port(port, 5000) == skins::PortState::kReady;
  };
  host::cosmetics::set_imports_as_costume_slots(true);
  std::string asset, partner;
  uint32_t generation = 0;
  int index = -1;
  std::shared_ptr<const std::vector<uint8_t>> bytes;

  // Falco Yx, locked in online in a Teams lobby.
  const std::string falco_id = import("PlFcYx.dat", yx);
  const int falco = host::cosmetics::costume_slot_address("PlFcNr.dat").fighter;
  const int blue = host::cosmetics::costume_slot_address("PlFcBu.dat").costume;
  check(slots::list(falco, &generation).size() == 1 && slots::pick(0, falco, 1, true, generation, &index, true) == 1 && index == 0,
        "Falco Yx: locked in online in Teams, in Falco's Default slot");
  const auto worn = slots::served_for(0, "PlFcNr.dat", true, 0, &asset);
  check(worn && asset == falco_id && slots::online_announce(falco, 0, &partner) == falco_id,
        "Falco Yx, the Default color played: worn and announced");
  check(!slots::served_for(0, "PlFcBu.dat", true, 0, &asset) && asset.empty() && slots::online_announce(falco, blue, &partner).empty(),
        "Falco Yx, the blue team's color played: not worn, not announced (the retail costume)");
  check(receive(1, 194, {{1, "PlFcYx.dat", "Falco", "", yx, true}}, (uint8_t)falco), "the receiver fetches Falco Yx");
  check(skins::served_costume(1, "PlFcNr.dat", true, &bytes) && bytes && worn && *bytes == *worn,
        "the receiver, the Default color played: the wearer's bytes");
  check(!skins::served_costume(1, "PlFcBu.dat", true, &bytes) && !bytes,
        "the receiver, blue played after the Default pick: not rebuilt (the retail costume)");
  skins::opponent_selected(1, (uint8_t)falco, (uint8_t)blue, {});   // the wearer announced nothing in blue
  check(!skins::served_costume(1, "PlFcBu.dat", true, &bytes) && !bytes, "the receiver, locked in blue: the retail costume");
  slots::clear();

  // Ice Climbers Br with Nana Gr, both extra colors, imported one by one from the same post: no pair is
  // recorded, and Popo's pick finds no Nana (no guess by the post): Nana plays the retail costume.
  const std::string popo_id = import("PlPpBr.dat", popo_br), nana_id = import("PlNnGr.dat", nana_gr);
  skins::record_origin(popo_id, 195, 1, sha(popo_br), "");
  skins::record_origin(nana_id, 195, 2, sha(nana_gr), "");
  const int ics = host::cosmetics::costume_slot_address("PlPpNr.dat").fighter;
  const int green = host::cosmetics::costume_slot_address("PlPpGr.dat").costume;
  check(slots::list(ics, &generation).size() == 1 && slots::pick(0, ics, 1, true, generation, &index) == 1,
        "Popo Br: locked in online, no pair recorded");
  check(slots::served_for(0, "PlPpNr.dat", true, 0, &asset) && asset == popo_id && !slots::served_for(0, "PlNnNr.dat", true, 0, &asset) &&
            slots::online_announce(ics, 0, &partner) == popo_id && partner.empty(),
        "Popo Br with no pair: Popo worn, no Nana guessed from the post");
  slots::clear();
  check(host::cosmetics::remove_asset(popo_id) && host::cosmetics::remove_asset(nana_id), "remove the unpaired climbers");

  // The package's pair (a card's download with both files): one costume, worn and announced together in
  // the Default pair; in the green team's colors neither climber.
  const auto pair_zip = work / "Mint Chocolate.zip";
  {
    const auto zipped = stored_zip({{"PlPpBr.dat", popo_br}, {"PlNnGr.dat", nana_gr}});
    std::ofstream(pair_zip, std::ios::binary).write((const char*)zipped.data(), zipped.size());
  }
  host::cosmetics::CardCostume card;
  card.fighter = "PlPp";
  card.unlisted_partner = true;
  const auto paired = host::cosmetics::import_costume_card(pair_zip.u8string(), card);
  check(paired.result.ok && one_costume(popo_br, "PlPpNr.dat", nana_gr, "PlNnNr.dat"), "the package's pair: one costume (" + paired.result.message + ")");
  const std::string pair_popo = id_of(popo_br), pair_nana = id_of(nana_gr);
  check(slots::list(ics, &generation).size() == 1 && slots::pick(0, ics, 1, true, generation, &index, true) == 1,
        "Popo Br and Nana Gr: locked in online in Teams");
  const auto popo_worn = slots::served_for(0, "PlPpNr.dat", true, 0, &asset);
  const auto nana_worn = slots::served_for(0, "PlNnNr.dat", true, 0, &asset);
  check(popo_worn && nana_worn && slots::online_announce(ics, 0, &partner) == pair_popo && partner == pair_nana,
        "the pair, the Default colors played: both worn and announced");
  check(!slots::served_for(0, "PlPpGr.dat", true, 0, &asset) && !slots::served_for(0, "PlNnYe.dat", true, 0, &asset) &&
            slots::online_announce(ics, green, &partner).empty(),
        "the pair, the green team's colors played: neither worn nor announced");
  check(receive(2, 196, {{1, "PlPpBr.dat", "Ice Climbers", "", popo_br, true}, {2, "PlNnGr.dat", "Ice Climbers (Nana)", "", nana_gr, true}},
                (uint8_t)ics),
        "the receiver fetches the pair");
  std::shared_ptr<const std::vector<uint8_t>> nana_bytes;
  check(skins::served_costume(2, "PlPpNr.dat", true, &bytes) && skins::served_costume(2, "PlNnNr.dat", true, &nana_bytes) && bytes &&
            nana_bytes && popo_worn && nana_worn && *bytes == *popo_worn && *nana_bytes == *nana_worn,
        "the receiver, the Default pair played: the wearer's bytes for both");
  check(!skins::served_costume(2, "PlPpGr.dat", true, &bytes) && !skins::served_costume(2, "PlNnYe.dat", true, &bytes),
        "the receiver, green played: neither rebuilt (the retail pair)");
  slots::clear();
}

// This focused fixture uses genuine retail references so every successful load is observable.
void project_costumes(const fs::path& work, const fs::path& iso) {
  namespace slots = host::costume_slots;
  namespace skins = host::skins;
  const auto settings = (work / "settings.ini").u8string();
  const auto manifest = work / "CosmeticMods/project-costumes.json";
  const std::vector<std::string> names{"PlPpGr.dat", "PlNnYe.dat", "PlZdRe.dat", "PlSkRe.dat"};
  std::vector<std::vector<uint8_t>> retail(names.size());
  host::DiscImageReader reader(iso.u8string());
  for (size_t i = 0; i < names.size(); ++i) {
    if (!reader.read_file(names[i], retail[i]) || retail[i].size() < 32) {
      check(false, "read the retail reference " + names[i]);
      return;
    }
  }
  const auto iso_path = work / "costumes.iso";
  std::vector<uint32_t> offsets;
  if (!open_test_disc(iso_path, names, retail, &offsets)) {
    check(false, "open the fixture disc");
    return;
  }
  std::vector<std::string> ids;
  for (size_t i = 0; i < names.size() - 1; ++i) {
    auto costume = retail[i];
    costume[31] ^= 1;
    const auto stock = small_png(12);
    const auto archive = stored_zip({{names[i], costume}, {"stc.png", stock}, {"csp.png", stock}});
    const auto zip = work / (names[i] + ".zip");
    std::ofstream(zip, std::ios::binary).write((const char*)archive.data(), archive.size());
    check(host::cosmetics::import_file(zip.u8string()).ok, "import " + names[i]);
    ids.push_back(id_of(costume));
    skins::record_origin(ids.back(), 1, static_cast<int>(i + 1), sha(costume));
  }
  const auto write_manifest = [&](bool zelda_replacement) {
    std::ofstream file(manifest);
    file << "{\"version\":1,\"removed\":{\"PlPpNr.dat\":4,\"PlZdNr.dat\":8,\"PlSkNr.dat\":16},"
            "\"replacements\":{\"PlPpGr.dat:1\":\"" << ids[0] << "\",\"PlNnYe.dat:1\":\"" << ids[1] << "\"";
    if (zelda_replacement) file << ",\"PlZdRe.dat:1\":\"" << ids[2] << "\"";
    file << "}}";
  };

  std::string id;
  const auto transform = [&](const char* label) {
    const auto stock = slots::worn_stock(0);
    check(stock && !stock->empty(), std::string(label) + ": Zelda wears her stock icon");
    check(!slots::served_for(0, names[3], false, 0, &id, 1), std::string(label) + ": Sheik has no partner skin");
    check(stock && slots::worn_stock(0) == stock, std::string(label) + ": transform preserves the worn stock icon");
  };
  for (bool with_manifest : {false, true}) {
    if (with_manifest) write_manifest(false);
    slots::configure_project(settings);
    slots::clear();
    uint32_t generation;
    const auto ring = slots::list(18, &generation);
    int color = -1;
    check(ring.size() == 1 && slots::pick(0, 18, 1, false, generation, &color) == 1 && color == 1 &&
              slots::served_for(0, names[2], false, 0, &id, color) && id == ids[2],
          "pick the unpaired Zelda skin through the regular ring");
    transform(with_manifest ? "installed skin with manifest" : "installed skin without manifest");
  }

  // Populate the legacy disc selection path, as a profile first booted before Unlocked releases
  // its saved costume picks. Prove that an ordinary selected skin would actually be announced.
  slots::clear();
  host::cosmetics::set_imports_as_costume_slots(false);
  check(host::cosmetics::select_variant(names[0], ids[0]), "save a disc-level costume selection");
  const auto publish = [&] {
    std::vector<uint8_t> fst(host::disc_fst_size());
    check(host::disc_read(host::disc_fst_offset(), fst.data(), static_cast<uint32_t>(fst.size())), "read the fixture FST");
    host::cosmetics::apply_to_fst(fst.data(), static_cast<uint32_t>(fst.size()));
  };
  fs::remove(manifest);
  slots::configure_project(settings);
  publish();
  std::vector<uint8_t> payload;
  skins::set_enabled(true);
  check(host::cosmetics::applied_asset(offsets[0]) == ids[0] &&
            skins::local_payload(0, 14, 1, &payload) && !payload.empty(),
        "legacy selected ordinary skin is published and announced");
  write_manifest(true);
  slots::configure_project(settings);
  check(!skins::local_payload(0, 14, 1, &payload) && payload.empty(),
        "an already published project asset is excluded from the Direct announcement");
  publish();
  check(host::cosmetics::applied_asset(offsets[0]).empty(),
        "Vanilla boot skips the saved project asset at the disc level");
  host::cosmetics::freeze_for_online_session();
  publish();
  check(host::cosmetics::applied_asset(offsets[0]).empty(),
        "replay boot skips the saved project asset at the disc level");
  host::cosmetics::thaw_after_online_session();

  host::cosmetics::set_imports_as_costume_slots(true);
  uint32_t generation;
  const auto ring = slots::list(14, &generation);
  int index = -1;
  check(slots::removed_colors(14) == 4 && slots::removed_colors(18) == 24 && slots::removed_colors(19) == 24 &&
            ring.size() == 1 && ring[0].replacement && ring[0].costume == 1 &&
            slots::pick(0, 14, 1, true, generation, &index) == 0,
        "the paired forms share removals and the replacement stays in the retail slot");
  for (size_t i = 0; i < 2; ++i) {
    const auto ours = slots::served_for(0, names[i], true, 0, &id, 1);
    check(ours && id == ids[i] && *ours != retail[i] && skins::skeleton_identical(retail[i], *ours, nullptr),
          "the local port draws its project replacement for " + names[i] + " on the retail skeleton");
    check(!slots::served_for(1, names[i], true, 0, &id, 1) && id.empty(),
          "the other port wears retail " + names[i]);
  }
  check(!slots::served_for(0, names[0], false, 0, &id, 2), "a different retail slot stays retail");
  check(slots::served_for(0, names[2], false, 0, &id, 1) && id == ids[2],
        "the per-form Zelda project replacement loads");
  transform("project replacement");

  bool stale = false, pending = false;
  auto pixels = slots::picture(14, 1, 1, generation, 0, &stale, &pending);
  check(!pixels && !stale && pending, "the game does not wait for the replacement portrait");
  for (int i = 0; i < 100 && pending; ++i) {
    std::this_thread::sleep_for(std::chrono::milliseconds(10));
    pixels = slots::picture(14, 1, 1, generation, 0, &stale, &pending);
  }
  check(!stale && !pending && pixels && !pixels->empty(), "the worker publishes the replacement portrait");

  // A fresh catalog with a transient retail read failure. Clearing the CSS picture cache and
  // removing the byte-range lock must leave the refusal cached for this catalog generation.
  host::cosmetics::configure(settings);
  slots::list(14, &generation);
  const auto disc = CreateFileW(iso_path.c_str(), GENERIC_READ | GENERIC_WRITE,
                                FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr, OPEN_EXISTING, 0, nullptr);
  OVERLAPPED range{};
  range.Offset = offsets[0];
  const bool locked = disc != INVALID_HANDLE_VALUE &&
      LockFileEx(disc, LOCKFILE_EXCLUSIVE_LOCK | LOCKFILE_FAIL_IMMEDIATELY, 0, 64, 0, &range);
  check(locked, "lock the retail reference for the refusal check");
  if (locked) {
    const auto refused = slots::refused_project_replacements();
    check(refused.count("plppgr.dat:1") != 0, "the project reports the locked retail reference");
    check(UnlockFileEx(disc, 0, 64, 0, &range), "unlock the retail reference");
    slots::clear();
    check(slots::refused_project_replacements() == refused && !slots::served_for(0, names[0], false, 0, &id, 1),
          "the same generation keeps the project refusal after the read succeeds");
    host::cosmetics::configure(settings);
    check(slots::served_for(0, names[0], false, 0, &id, 1) != nullptr, "a new catalog generation revalidates the replacement");
  }
  if (disc != INVALID_HANDLE_VALUE) CloseHandle(disc);
}
#endif
// A skin the site lists a voice for (the file's "voice"): its card has a download of its own, which
// is the costume file alone, so the Mods menu installs it through the export, which holds the bank.
void voice_cards(const Site& site, StandIn& server) {
  const int kCharacters = 0;
  const auto voice_of = [](const std::string& id) {
    for (const auto& a : host::cosmetics::assets())
      if (a.id == id) return a.voice;
    return std::string("not installed");
  };
  const auto bank = sound_bank(50, 516, {30, 31}, 0xD1);
  const auto fox = costume_dat("PlyFox5KLa", 201), fox2 = costume_dat("PlyFox5KLa", 202), fox3 = costume_dat("PlyFox5KLa", 203);
  std::string post = site.post(140, {{1, "PlFxLa.dat", "Fox", "Lavender", fox, true, true, "", bank}});
  site.pack(140, 1, {{"PlFxLaMod.dat", fox}, {"wolf.ssm", bank}});
  std::string line = host::mods_menu::install_for_test(kCharacters, post, 1);
  check(line == "Installed with its voice." && voice_of(id_of(fox)) == "fox.ssm" &&
            server.saw("/api/posts/140/export-nucleus/1") && !server.saw("/media/1.dat"),
        "a card the site lists a voice for installs through the export, with the voice (" + line + ")");
  // The bytes in the export decide: Falco's bank is no voice for Fox, and the skin installs without it.
  const auto falco_bank = sound_bank(53, 463, {2, 33, 34}, 0xD2);
  post = site.post(141, {{1, "PlFxLa.dat", "Fox", "Lavender", fox2, true, true, "", falco_bank}});
  site.pack(141, 1, {{"PlFxLaMod.dat", fox2}, {"falco.ssm", falco_bank}});
  line = host::mods_menu::install_for_test(kCharacters, post, 1);
  check(line == "Installed. No voice: another fighter's bank." && line.size() <= 47 && installed(fox2) && voice_of(id_of(fox2)).empty(),
        "a listed voice that is another fighter's bank: the skin installs without it and its line says why (" + line + ")");
  // The export cannot be packed: the card's own download still installs the skin.
  post = site.post(142, {{1, "PlFxLa.dat", "Fox", "Lavender", fox3, true, true, "", bank}});
  site.cannot_pack(142, 1);
  line = host::mods_menu::install_for_test(kCharacters, post, 1);
  check(line == "Installed." && installed(fox3) && voice_of(id_of(fox3)).empty(),
        "a listed voice whose export the site cannot pack: the skin installs from its own download (" + line + ")");
}
}  // namespace

int main(int argc, char** argv) {
  const bool retry = argc == 2 && std::string(argv[1]) == "--read-retry";
  const bool extra = argc == 2 && std::string(argv[1]) == "--extra-teams";
  const bool pictures = argc == 2 && std::string(argv[1]) == "--pictures";
  const bool voice = argc == 2 && std::string(argv[1]) == "--voice";
  const bool project_pair = argc == 2 && std::string(argv[1]) == "--project-pair";
#ifndef _WIN32
  if (retry || extra || project_pair) {
    std::fputs("Disc fixtures are not supported on this platform\n", stderr);
    return 1;
  }
#endif
  const char* iso = std::getenv("MELEE_TEST_ISO");
  if (retry || extra || project_pair) {
    if (!iso || !*iso) { std::puts("SKIP this disc fixture needs MELEE_TEST_ISO"); return 77; }
    if (!fs::is_regular_file(fs::u8path(iso))) { std::fprintf(stderr, "Bad MELEE_TEST_ISO: %s\n", iso); return 1; }
  }
  if (host::public_build::kOn) { std::printf("SKIP public build: no stand-in for the site\n"); return 77; }
  host::test_env::automated = true;
  StandIn server;
  const char* assigned = std::getenv("MU_TEST_BASE_PORT");
  const int first_port = (retry || extra) && assigned ? std::atoi(assigned) + (retry ? 60 : 80) : 42090;
  if (!server.start("127.0.0.1", first_port, first_port + 20)) {
    std::printf("FAIL no loopback port in %d-%d\n", first_port, first_port + 19);
    return 1;
  }
  const std::string base = "http://127.0.0.1:" + std::to_string(server.port());
  _putenv_s("MELEE_TEST_MOD_BROWSER_API", (base + "/api/public/v1").c_str());
  // A previous run can leave files behind and Windows can reuse its PID.
  const auto run_id = std::chrono::steady_clock::now().time_since_epoch().count();
  const fs::path work = fs::temp_directory_path() /
      ("mu-ci-" + std::to_string(GetCurrentProcessId()) + "-" + std::to_string(run_id));
  std::error_code ec;
  if (!fs::create_directories(work, ec)) {
    std::fprintf(stderr, "FAIL creating a fresh fixture directory: %s\n", ec.message().c_str());
    server.stop();
    return 1;
  }
  host::cosmetics::configure((work / "settings.ini").u8string());
  host::cosmetics::set_imports_as_costume_slots(true);
  host::skins::set_cache_folder((work / "OpponentSkins").u8string());
  const Site site{&server, base};
  const int kCharacters = 0;
#ifdef _WIN32
  if (project_pair) {
    project_costumes(work, fs::u8path(iso));
    server.stop();
    std::printf("%s (%d project costume failures)\n", failures ? "FAIL" : "PASS", failures);
    return failures ? 1 : 0;
  }
  if (retry) {
    read_retry(site, work, fs::u8path(iso));
    server.stop();
    return failures ? 1 : 0;
  }
  if (extra) {
    extra_teams(site, work, fs::u8path(iso));
    server.stop();
    return failures ? 1 : 0;
  }
#endif
  if (pictures || voice) {
    if (voice) voice_cards(site, server);
    else browser_pictures(site, work);
    server.stop();
    fs::remove_all(work, ec);
    return failures ? 1 : 0;
  }

  // 1. A card for each climber, per color, the export only (as post 17488: "Spongebob PlPpGr.dat" is
  // Green, "Patrick PlNnYe.dat" is Yellow: the same costume, by the climbers' color orders).
  {
    const auto popo = costume_dat("PlyPopo5K", 1), nana = costume_dat("PlyNana5K", 2);
    const auto popo_gr = costume_dat("PlyPopo5KGr", 3), nana_ye = costume_dat("PlyNana5KYe", 4);
    const std::string post = site.post(101, {{2, "Patrick PlNnNr.dat", "Ice Climbers (Nana)", "Default", nana},
                                             {1, "Spongebob PlPpNr.dat", "Ice Climbers", "Default", popo},
                                             {3, "Spongebob PlPpGr.dat", "Ice Climbers", "Green", popo_gr},
                                             {4, "Patrick PlNnYe.dat", "Ice Climbers (Nana)", "Yellow", nana_ye}});
    const std::string long_partner_name = "PlNnYe-" + std::string(235, 'x') + ".dat";
    site.pack(101, 3, {{"PlPpGrMod.dat", popo_gr}, {long_partner_name, nana_ye}});
    const std::string line = host::mods_menu::install_for_test(kCharacters, post, 3);
    check(line == "Installed.", "a card for each climber: Popo's green card installs (" + line + ")");
    check(one_costume(popo_gr, "PlPpGr.dat", nana_ye, "PlNnYe.dat"), "...: both files, recorded as one costume (green with yellow)");
    check(has_origin(popo_gr, 101, 3) && has_origin(nana_ye, 101, 4),
          "...: each file keeps its own card's ids with a long partner filename");
    check(!installed(popo) && !installed(nana), "...: the post's other color is not installed with it");
    check(manage_has(id_of(popo_gr) + "+" + id_of(nana_ye)) && host::mods_menu::manage_rows_for_test(kCharacters).size() == 1,
          "...: one row in Manage, Nana's file under Popo's");
    // Nana's card of the default color, installed from her own row's id: the same pair, from the export of Popo's card.
    site.pack(101, 1, {{"PlPpNrMod.dat", popo}, {"PlNnNrMod.dat", nana}});
    check(host::mods_menu::install_for_test(kCharacters, post, 2) == "Installed." && one_costume(popo, "PlPpNr.dat", nana, "PlNnNr.dat"),
          "...: the default color's pair installs from Nana's file id too");
    const std::string removed = host::mods_menu::remove_for_test(kCharacters, id_of(popo_gr));
    check(removed == "Removed." && !installed(popo_gr) && !installed(nana_ye) && installed(popo) && installed(nana),
          "...: removing the green costume removes both of its files and no other (" + removed + ")");
    host::mods_menu::remove_for_test(kCharacters, id_of(popo));
    check(host::cosmetics::assets().empty(), "...: and the default one likewise");
  }

  // 2. A card for Popo only, with a download of its own, and Nana's file in the post's folder (as
  // post 13274). The card's own download is Popo's file alone; the site's export of it adds Nana's.
  {
    const auto popo = costume_dat("PlyPopo5K", 11), nana = costume_dat("PlyNana5K", 12);
    File card{10, "PlPpNr.dat", "Ice Climbers", "Default", popo};
    card.own_download = true;
    const std::string post = site.post(102, {card});
    site.pack(102, 10, {{"PlPpNrMod.dat", popo}, {"PlNnNrMod.dat", nana}});
    const std::string line = host::mods_menu::install_for_test(kCharacters, post, 10);
    check(line == "Installed." && one_costume(popo, "PlPpNr.dat", nana, "PlNnNr.dat"),
          "a card for Popo only, Nana in the post's folder: both files installed as one costume (" + line + ")");
    slippi::skin_wire::FileRef ref;
    check(has_origin(popo, 102, 10) && !host::skins::origin_of(id_of(nana), &ref),
          "...: Nana's file has no card, so no ids of its own (it is not announced to opponents)");
    check(server.saw("/api/posts/102/export-nucleus/10") && !server.saw("/api/public/v1/mods/102/download?file=10"),
          "...: one download, the export (the card's own download is not asked for as well)");
    check(manage_has(id_of(popo) + "+" + id_of(nana)), "...: one row in Manage, the file without a card under it");
    check(host::mods_menu::remove_for_test(kCharacters, id_of(popo)) == "Removed." && host::cosmetics::assets().empty(),
          "...: removing it removes both files");
  }

  // 2b. Post 15987's shape: four Popo-only cards in nested folders, each with its own download but
  // no listed hash. Nana has no cards; the site's fixed export adds the same color's file from the folder.
  {
    struct Color { const char* folder; const char* label; const char* popo; const char* nana; };
    const Color colors[] = {{"Red White", "Red", "Re", "Wh"}, {"Green Yellow", "Green", "Gr", "Ye"},
                            {"Orange Aqua", "Orange", "Or", "Aq"}, {"Neutral", "Default", "Nr", "Nr"}};
    const std::string folder = "ANIMELEE-AMONG-US/Character/";
    std::vector<File> cards;
    for (size_t i = 0; i < std::size(colors); ++i) {
      const auto& color = colors[i];
      const std::string suffix = i == 3 ? "" : color.popo;
      cards.push_back({12006 + (int)i, folder + color.folder + "/PlPp" + color.popo + "-ANIMELEE-POPO-" +
                          color.label + "-AMONG-US.dat", "Ice Climbers", color.label,
                       costume_dat("PlyPopo5K" + suffix, (uint8_t)(81 + i * 2)), true, false});
    }
    const std::string post = site.post(15987, cards);
    for (size_t i = 0; i < cards.size(); ++i) {
      const auto& card = cards[i];
      const auto& color = colors[i];
      const std::string suffix = i == 3 ? "" : color.nana;
      const auto nana = costume_dat("PlyNana5K" + suffix, (uint8_t)(82 + i * 2));
      const std::string nana_path = folder + color.folder + "/PlNn" + color.nana + "-ANIMELEE-NANA-AMONG-US.dat";
      site.pack(15987, card.id, {{card.filename, card.bytes}, {nana_path, nana}});
      const std::string line = host::mods_menu::install_for_test(kCharacters, post, card.id);
      check(line == "Installed." && host::cosmetics::assets().size() == 2 &&
                one_costume(card.bytes, std::string("PlPp") + color.popo + ".dat", nana, std::string("PlNn") + color.nana + ".dat"),
            std::string("unhashed Popo-only cards, ") + color.folder + ": both files installed as one costume (" + line + ")");
      check(server.saw("/api/posts/15987/export-nucleus/" + std::to_string(card.id)) &&
                !server.saw("/api/public/v1/mods/15987/download?file=" + std::to_string(card.id)),
            "...: the export is used without a listed hash, not the card's own download");
      check(manage_has(id_of(card.bytes) + "+" + id_of(nana)) && host::mods_menu::manage_rows_for_test(kCharacters).size() == 1,
            "...: one row in Manage, including Nana's file without a card");
      check(host::mods_menu::remove_for_test(kCharacters, id_of(card.bytes)) == "Removed." && host::cosmetics::assets().empty() &&
                host::mods_menu::manage_rows_for_test(kCharacters).empty(),
            "...: removing it removes both files and the Manage row");
    }

    // 2c. Today's export of the same unhashed red card brings yellow Nana instead of white Nana.
    // The card still installs Popo, with the one-climber result, and leaves the other color out.
    const auto& red = cards[0];
    const auto nana_yellow = costume_dat("PlyNana5KYe", 84);
    site.pack(15987, red.id, {{red.filename, red.bytes},
                            {folder + "Green Yellow/PlNnYe-ANIMELEE-NANA-AMONG-US.dat", nana_yellow}});
    const std::string line = host::mods_menu::install_for_test(kCharacters, post, red.id);
    check(line == "Installed. Popo only: no Nana file." && installed(red.bytes) && !installed(nana_yellow) &&
              host::cosmetics::assets().size() == 1,
          "unhashed red card with yellow Nana in the export: Popo installed, wrong-color Nana left out (" + line + ")");
    check(manage_has(id_of(red.bytes)) && host::mods_menu::manage_rows_for_test(kCharacters).size() == 1,
          "...: Popo has one row in Manage");
    check(host::mods_menu::remove_for_test(kCharacters, id_of(red.bytes)) == "Removed." && host::cosmetics::assets().empty(),
          "...: Popo can be removed normally");
  }

  // 3. Cards named without a costume code, each with a download of its own (as post 16952: "Popo.dat",
  // "Nana.dat"). The site cannot pack those (400), so each climber's card is downloaded by itself.
  {
    const auto popo = costume_dat("PlyPopo5K", 21), nana = costume_dat("PlyNana5K", 22);
    File a{20, "Popo.dat", "Ice Climbers", "Default", popo}, b{21, "Nana.dat", "Ice Climbers (Nana)", "Default", nana};
    a.own_download = b.own_download = true;
    const std::string post = site.post(103, {b, a});
    site.cannot_pack(103, 20);
    site.cannot_pack(103, 21);
    const std::string line = host::mods_menu::install_for_test(kCharacters, post, 20);
    check(line == "Installed." && one_costume(popo, "PlPpNr.dat", nana, "PlNnNr.dat"),
          "cards named Popo.dat and Nana.dat: both installed from their own downloads, as one costume (" + line + ")");
    check(has_origin(popo, 103, 20) && has_origin(nana, 103, 21), "...: each with its own card's ids");
    host::mods_menu::remove_for_test(kCharacters, id_of(popo));
    check(host::cosmetics::assets().empty(), "...: removed together");
  }

  // 4. A post that really has one climber: that one is installed, and the result line says so.
  {
    const auto popo = costume_dat("PlyPopo5KRe", 31);
    File card{30, "PlPpRe.dat", "Ice Climbers", "Red", popo};
    card.own_download = true;
    const std::string post = site.post(104, {card});
    site.pack(104, 30, {{"PlPpReMod.dat", popo}});
    const std::string line = host::mods_menu::install_for_test(kCharacters, post, 30);
    check(line == "Installed. Popo only: no Nana file." && installed(popo) && host::cosmetics::assets().size() == 1,
          "one climber only: Popo's file installed, and the line says so (" + line + ")");
    check(manage_has(id_of(popo)), "...: a row of its own in Manage");
    host::mods_menu::remove_for_test(kCharacters, id_of(popo));
  }

  // 5. The export adds Nana's file of another color (the site takes the post's first file of the other
  // climber when it lists none for the color): that is not this costume's partner. Popo only.
  {
    const auto popo = costume_dat("PlyPopo5KGr", 41), nana_default = costume_dat("PlyNana5K", 42);
    File card{40, "PlPpGr.dat", "Ice Climbers", "Green", popo};
    card.own_download = true;
    const std::string post = site.post(105, {card});
    site.pack(105, 40, {{"PlPpGrMod.dat", popo}, {"PlNnNrMod.dat", nana_default}});
    const std::string line = host::mods_menu::install_for_test(kCharacters, post, 40);
    check(line == "Installed. Popo only: no Nana file." && installed(popo) && !installed(nana_default),
          "Nana's file of another color in the package: left out, Popo's installed (" + line + ")");
    host::mods_menu::remove_for_test(kCharacters, id_of(popo));
  }

  // 6. Nana has a card, and the file the export brings for her is not the one the site lists for that
  // card: left out; her own card is then asked for, and without a download of its own nothing more comes.
  {
    const auto popo = costume_dat("PlyPopo5K", 51), nana = costume_dat("PlyNana5K", 52), other_nana = costume_dat("PlyNana5K", 53);
    const std::string post = site.post(106, {{50, "PlPpNr.dat", "Ice Climbers", "Default", popo},
                                             {51, "PlNnNr.dat", "Ice Climbers (Nana)", "Default", nana}});
    site.pack(106, 50, {{"PlPpNrMod.dat", popo}, {"PlNnNrMod.dat", other_nana}});
    site.pack(106, 51, {{"PlNnNrMod.dat", other_nana}, {"PlPpNrMod.dat", popo}});
    const std::string line = host::mods_menu::install_for_test(kCharacters, post, 50);
    check(line == "Installed. Popo only: no Nana file." && installed(popo) && !installed(other_nana) && !installed(nana),
          "a partner file that is not the one the site lists for its card: left out (" + line + ")");
    host::mods_menu::remove_for_test(kCharacters, id_of(popo));
  }

  // 7. A card of Nana whose site hash is missing cannot be installed by itself, and Popo's still can.
  {
    const auto popo = costume_dat("PlyPopo5KOr", 61), nana = costume_dat("PlyNana5KAq", 62);
    File n{61, "PlNnAq.dat", "Ice Climbers (Nana)", "Aqua/Light Blue", nana};
    n.listed = false;
    const std::string post = site.post(107, {{60, "PlPpOr.dat", "Ice Climbers", "Orange", popo}, n});
    site.pack(107, 60, {{"PlPpOrMod.dat", popo}});
    const std::string line = host::mods_menu::install_for_test(kCharacters, post, 60);
    check(line == "Installed. Popo only: no Nana file." && installed(popo) && !installed(nana),
          "Nana's card has no site hash and the export brings no file for her: Popo only (" + line + ")");
    host::mods_menu::remove_for_test(kCharacters, id_of(popo));
  }

  // 8. Zelda and Sheik: one package with both for one color is one costume; nothing is paired across cards.
  {
    const auto zelda = costume_dat("PlyZelda5KRe", 71), sheik = costume_dat("PlySeak5KRe", 72);
    const std::string post = site.post(108, {{70, "PlZdRe.dat", "Zelda", "Red", zelda}});
    site.pack(108, 70, {{"PlZdReMod.dat", zelda}, {"PlSkReMod.dat", sheik}});
    const std::string line = host::mods_menu::install_for_test(kCharacters, post, 70);
    check(line == "Installed." && one_costume(zelda, "PlZdRe.dat", sheik, "PlSkRe.dat"),
          "Zelda's card whose package holds Sheik's file for the same color: one costume (" + line + ")");
    const auto zelda_ring = host::costume_slots::list(18);
    const auto sheik_ring = host::costume_slots::list(19);
    check(zelda_ring.size() == 1 && zelda_ring[0].asset_id == id_of(zelda) &&
              sheik_ring.size() == 1 && sheik_ring[0].asset_id == id_of(sheik),
          "...: each form's ring lists its own file from the pair");
    host::mods_menu::remove_for_test(kCharacters, id_of(zelda));
    check(host::cosmetics::assets().empty(), "...: removed together");
    const auto zelda2 = costume_dat("PlyZelda5KBu", 73), sheik2 = costume_dat("PlySeak5KBu", 74);
    const std::string cards = site.post(109, {{75, "PlZdBu.dat", "Zelda", "Blue", zelda2}, {76, "PlSkBu.dat", "Sheik", "Blue", sheik2}});
    site.pack(109, 75, {{"PlZdBuMod.dat", zelda2}});
    site.pack(109, 76, {{"PlSkBuMod.dat", sheik2}});
    host::mods_menu::install_for_test(kCharacters, cards, 75);
    host::mods_menu::install_for_test(kCharacters, cards, 76);
    const auto all = host::cosmetics::assets();
    check(all.size() == 2 && all[0].partner_id.empty() && all[1].partner_id.empty(),
          "Zelda's card and Sheik's card of one post, each its own package: two installs, no pairing recorded");
    // A Sheik-only skin also belongs to Sheik's ring, alongside the same post's Sheik file.
    const auto solo = costume_dat("PlySeak5KBu", 75);
    const auto file = work / "PlSkBu.dat";
    std::ofstream out(file, std::ios::binary);
    out.write(reinterpret_cast<const char*>(solo.data()), solo.size());
    out.close();
    const auto imported = host::cosmetics::import_file(file.u8string());
    check(imported.ok, "...: a separate Sheik skin imports");
    uint32_t generation = 0, restored_generation = 0;
    const auto zelda_solo_ring = host::costume_slots::list(18, &generation);
    const auto sheik_solo_ring = host::costume_slots::list(19);
    check(zelda_solo_ring.size() == 1 && zelda_solo_ring[0].asset_id == id_of(zelda2) &&
              sheik_solo_ring.size() == 2 && sheik_solo_ring[0].asset_id == id_of(sheik2) &&
              sheik_solo_ring[1].asset_id == imported.asset_id && sheik_solo_ring[1].costume == 2,
          "...: Zelda and Sheik each list their own skins");
    host::costume_slots::clear();
    host::costume_slots::list(18, &restored_generation);
    check(generation != 0 && generation == restored_generation,
          "...: reopening the select keeps the same ring generation");
    check(host::cosmetics::remove_asset(imported.asset_id), "...: the separate Sheik skin is removed from the catalog");
  }

  // 9. pair_costumes takes only two installed costumes that are each other's partner file.
  {
    std::string why;
    const auto all = host::cosmetics::assets();   // Zelda blue and Sheik blue, from 8
    check(all.size() == 2 && !host::cosmetics::pair_costumes(all[0].id, all[0].id, &why) &&
              !host::cosmetics::pair_costumes(all[0].id, "costume-none", &why),
          "pair_costumes: a costume with itself, or with nothing installed, refused");
    check(host::cosmetics::costume_partner_slot("PlPpGr.dat") == "PlNnYe.dat" && host::cosmetics::costume_partner_slot("PlNnWh.dat") == "PlPpRe.dat" &&
              host::cosmetics::costume_partner_slot("PlZdBu.dat") == "PlSkBu.dat" && host::cosmetics::costume_partner_slot("PlFxGr.dat").empty(),
          "the partner slot: Popo green with Nana yellow, Nana white with Popo red, Zelda with Sheik, none for Fox");
  }

  // 10. Skins made for a color their fighter does not have (m-ex's extra colors; owner, 2026-11-30):
  // each installs over its fighter's Default costume, kept as published (its hash is the site's), and
  // is its own slot on the select screen. Post 14455's shape: Falco's PlFcYx.dat with a download of its
  // own. Post 16888's "Mint Chocolate": Popo Br with Nana Gr (Nana has no green) from the export.
  {
    const auto falco = costume_dat("PlyFalco5KYx", 91);
    File card{90, "PlFcYx.dat", "Falco", "", falco};
    card.own_download = true;
    const std::string post = site.post(110, {card});
    const std::string line = host::mods_menu::install_for_test(kCharacters, post, 90);
    const auto all = host::cosmetics::assets();
    const auto* a = asset_for(all, falco);
    const std::string falco_id = a ? a->id : std::string();
    check(line == "Installed." && a && a->target_path == "PlFcNr.dat" && a->available,
          "an extra color's card (Falco Yx): installed over Falco's Default (" + line + ")");
    check(has_origin(falco, 110, 90), "...: its card's ids and the hash of the file as published");
    const auto ring = host::costume_slots::list(host::cosmetics::costume_slot_address("PlFcNr.dat").fighter);
    check(a && ring.size() == 1 && ring[0].asset_id == falco_id && ring[0].costume == 0 && ring[0].target == "PlFcNr.dat",
          "...: its own slot in Falco's ring, over the Default costume");
    std::vector<uint8_t> served;
    std::string thumbnail;
    check(a && host::cosmetics::costume_file(falco_id, &served, &thumbnail) &&
              host::cosmetics::testing::inspect_dat(served).target_path == "PlFcNr.dat" && served != falco,
          "...: handed to the game renamed to the Default slot's names");
    check(manage_has(falco_id), "...: a row in Manage");
    check(host::mods_menu::remove_for_test(kCharacters, falco_id) == "Removed." && !installed(falco), "...: removed from Manage");
    // The same file imported from this machine (Mods > Import): the same.
    const auto file = work / "PlFcYx.dat";
    std::ofstream(file, std::ios::binary).write((const char*)falco.data(), falco.size());
    const auto imported = host::cosmetics::import_file(file.u8string());
    const auto again = host::cosmetics::assets();
    const auto* b = asset_for(again, falco);
    check(imported.ok && b && b->target_path == "PlFcNr.dat",
          "...: a local import of it installs over the Default too (" + imported.message + ")");
    host::cosmetics::remove_asset(imported.asset_id);

    // A ZIP with Falco's retail Default and his Yx (the review of 2026-11-30: one archive's costumes are
    // told apart by what each is as published, PlFcNr and PlFcYx): both import, each recorded for the
    // Default slot it plays in, each with the portrait its own name says.
    const auto falco_nr = costume_dat("PlyFalco5K", 95);
    const auto both_zip = work / "Falco both.zip";
    {
      const auto bytes = stored_zip({{"PlFcNr.dat", falco_nr}, {"PlFcYx.dat", falco}, {"csp_PlFcNr.png", small_png(10)},
                                     {"csp_PlFcYx.png", small_png(11)}, {"PlFcYx_stc.png", small_png(12)}});
      std::ofstream(both_zip, std::ios::binary).write((const char*)bytes.data(), bytes.size());
    }
    const auto both = host::cosmetics::import_file(both_zip.u8string());
    {
      const auto listed = host::cosmetics::assets();
      const auto* nr = asset_for(listed, falco_nr);
      const auto* yx = asset_for(listed, falco);
      check(both.ok && nr && yx && nr->id != yx->id && nr->target_path == "PlFcNr.dat" && yx->target_path == "PlFcNr.dat",
            "a ZIP of Falco's Default and Yx: both installed, each over the Default slot (" + both.message + ")");
      check(nr && yx && !nr->csp_path.empty() && !yx->csp_path.empty() && nr->stock_path.empty() && !yx->stock_path.empty(),
            "...: each with the pictures its name says (csp_PlFcYx.png, PlFcYx_stc.png for Yx)");
      check(yx && host::cosmetics::costume_extra_colour(*yx) == "Yx" && nr && host::cosmetics::costume_extra_colour(*nr).empty(),
            "...: the catalog tells the extra color from the retail Default");
      if (nr) host::cosmetics::remove_asset(nr->id);
      if (yx) host::cosmetics::remove_asset(yx->id);
    }
    // A Vault whose character archive holds both: the retail file first, as before extra colors; an
    // archive with the extra color alone gives it.
    {
      const std::string metadata =
          "{\"characters\":{\"Falco\":{\"skins\":["
          "{\"id\":\"falco-pack\",\"color\":\"Pack\",\"costume_code\":\"PlFcNr\",\"filename\":\"falco-pack.zip\"},"
          "{\"id\":\"falco-yx\",\"color\":\"Yx\",\"costume_code\":\"PlFcYx\",\"filename\":\"falco-yx.zip\"}]}}}";
      const auto vault = stored_zip({{"metadata.json", std::vector<uint8_t>(metadata.begin(), metadata.end())},
                                     {"Falco/falco-pack.zip", stored_zip({{"PlFcYx.dat", falco}, {"PlFcNr.dat", falco_nr}})},
                                     {"Falco/falco-yx.zip", stored_zip({{"PlFcYx.dat", falco}})}});
      const auto vault_path = work / "falco-vault.zip";
      std::ofstream(vault_path, std::ios::binary).write((const char*)vault.data(), vault.size());
      const auto result = host::cosmetics::import_file(vault_path.u8string());
      const auto listed = host::cosmetics::assets();
      const auto* nr = asset_for(listed, falco_nr);
      const auto* yx = asset_for(listed, falco);
      check(result.ok && nr && yx && nr->target_path == "PlFcNr.dat" && yx->target_path == "PlFcNr.dat",
            "a Vault: the archive with both gives the retail file, the one with Yx alone gives Yx (" + result.message + ")");
      if (nr) host::cosmetics::remove_asset(nr->id);
      if (yx) host::cosmetics::remove_asset(yx->id);
    }

    // (A card's download from this machine: the site's 30 requests a minute are spent by the cases
    // above.) The package's pair is an explicit association: one costume, each the other's partner,
    // each with the portrait named by its own published code.
    const auto popo = costume_dat("PlyPopo5KBr", 93), nana = costume_dat("PlyNana5KGr", 94);
    const auto pair_zip = work / "Mint Chocolate.zip";
    {
      const auto bytes = stored_zip({{"5. Akaneia Mint Chocolate/PlPpBr.dat", popo}, {"5. Akaneia Mint Chocolate/PlNnGr.dat", nana},
                                     {"5. Akaneia Mint Chocolate/csp_PlPpBr.png", small_png(13)},
                                     {"5. Akaneia Mint Chocolate/csp_PlNnGr.png", small_png(14)}});
      std::ofstream(pair_zip, std::ios::binary).write((const char*)bytes.data(), bytes.size());
    }
    host::cosmetics::CardCostume pair_card;
    pair_card.fighter = "PlPp";
    pair_card.unlisted_partner = true;
    const auto pair = host::cosmetics::import_costume_card(pair_zip.u8string(), pair_card);
    check(pair.result.ok && one_costume(popo, "PlPpNr.dat", nana, "PlNnNr.dat"),
          "Ice Climbers Br with Nana Gr, both extra colors: over the Default pair, each the other's partner (" +
              pair.result.message + ")");
    {
      const auto listed = host::cosmetics::assets();
      const auto* p = asset_for(listed, popo);
      const auto* n = asset_for(listed, nana);
      check(p && n && !p->csp_path.empty() && !n->csp_path.empty(), "...: each with its portrait, csp_PlPpBr.png and csp_PlNnGr.png");
    }
    host::mods_menu::remove_for_test(kCharacters, id_of(popo));
    check(!installed(popo) && !installed(nana), "...: removed together");
  }

  {
    using namespace host::costume_slots;
    const auto limit_dir = work / "capacity";
    fs::create_directories(limit_dir);
    host::cosmetics::configure((limit_dir / "settings.ini").u8string());
    host::cosmetics::set_imports_as_costume_slots(true);
    const int popo_kind = host::cosmetics::costume_slot_address("PlPpNr.dat").fighter;
    uint32_t read_generation = 0;
    check(list(popo_kind, &read_generation).empty(), "CSS lists zero skins");
    const auto file = limit_dir / "PlPpNr.dat";
    const auto seed = [&](const std::string& root, int begin, int end) {
      namespace catalog = host::cosmetics::cosmetic_internal;
      // Seed a large existing library with one catalog write. The installs under test below
      // still go through the importers, including the install that changes the current CSS list.
      std::lock_guard<std::mutex> lock(catalog::g_mutex);
      for (int i = begin; i < end; ++i) {
        const auto bytes = costume_dat(root, (uint8_t)i);
        const auto dat = host::cosmetics::testing::inspect_dat(bytes);
        catalog::AssetRecord asset;
        asset.info.sha256 = sha(bytes);
        asset.info.id = "costume-" + asset.info.sha256;
        asset.info.name = "Skin " + std::to_string(i);
        asset.info.kind = "character_costume";
        asset.info.target_path = dat.target_path;
        asset.info.character = dat.character;
        asset.info.costume = dat.costume;
        asset.info.roots = dat.roots;
        asset.info.available = true;
        asset.source_kind = "dat";
        asset.stored_path = "assets/" + asset.info.id + "/" + dat.target_path;
        const auto destination = catalog::stored_asset_path(asset.stored_path);
        fs::create_directories(destination.parent_path());
        std::ofstream output(destination, std::ios::binary);
        output.write(reinterpret_cast<const char*>(bytes.data()), bytes.size());
        catalog::g_assets.push_back(std::move(asset));
      }
      std::string error;
      check(catalog::save_catalog_locked(&error), "seeded an existing library " + error);
    };
    seed("PlyPopo5K", 0, 128);
    const auto first_page = list(popo_kind, &read_generation);
    check(first_page.size() == 128, "CSS lists 128 skins");
    {
      const auto bytes = costume_dat("PlyPopo5K", 128);
      std::ofstream output(file, std::ios::binary);
      output.write(reinterpret_cast<const char*>(bytes.data()), bytes.size());
      output.close();
      host::cosmetics::CardCostume card;
      card.fighter = "PlPp";
      check(host::cosmetics::import_costume_card(file.u8string(), card).result.ok, "installed a skin after reading the list");
    }
    int costume;
    bool stale = false, pending = false;
    check(pick(0, popo_kind, 1, true, read_generation, &costume) == 2 &&
              !picture(popo_kind, 1, 1, read_generation, 3840, &stale, &pending) && stale && !pending,
          "pick and an in-progress portrait refuse an old catalog generation");
    check(list(popo_kind, &read_generation).size() == 129, "CSS refreshes to 129 skins");
    seed("PlyPopo5K", 129, 255);
    check(list(popo_kind, &read_generation).size() == 255, "CSS lists 255 skins");
    check(host::mods_menu::manage_rows_for_test(kCharacters).size() == 255,
          "Manage lists the local installs counted by the cap");

    const auto popo = costume_dat("PlyPopo5K", 255), nana = costume_dat("PlyNana5K", 255);
    const auto zip = limit_dir / "pair.zip";
    const auto save_pair = [&](const std::string& a, const auto& left, const std::string& b, const auto& right) {
      const auto bytes = stored_zip({{a, left}, {b, right}});
      std::ofstream out(zip, std::ios::binary);
      out.write(reinterpret_cast<const char*>(bytes.data()), bytes.size());
    };
    save_pair("PlNnNr.dat", nana, "PlPpNr.dat", popo);
    for (const auto& fighter : {"PlNn", "PlPp"}) {
      host::cosmetics::CardCostume expect;
      expect.fighter = fighter;
      expect.unlisted_partner = true;
      const auto refused = host::cosmetics::import_costume_card(zip.u8string(), expect);
      check(!refused.result.ok && refused.result.skin_limit && !installed(nana) && !installed(popo),
            std::string("whole Ice Climbers costume refused at the cap starting from ") + fighter);
    }
    const auto local_zip = host::cosmetics::import_file(zip.u8string());
    check(!local_zip.ok && local_zip.skin_limit && !installed(nana) && !installed(popo),
          "a local ZIP import refuses both climbers before writing either file (" + local_zip.message + ")");
    check(host::mods_menu::remove_for_test(kCharacters, first_page.front().asset_id) == "Removed.",
          "a local import can be removed from Manage to free capacity");
    const bool old_pick_refused = pick(0, popo_kind, 1, false, read_generation, &costume) == 2;
    const auto after_remove = list(popo_kind, &read_generation);
    check(old_pick_refused && after_remove.size() == 254 && after_remove.front().asset_id == first_page[1].asset_id,
          "removing an earlier entry makes the old index stale and moves the next skin into it");

    seed("PlySeak5KRe", 0, 255);
    const auto sheik = costume_dat("PlySeak5KRe", 255), zelda = costume_dat("PlyZelda5KRe", 255);
    save_pair("PlZdRe.dat", zelda, "PlSkRe.dat", sheik);
    host::cosmetics::CardCostume expect;
    expect.fighter = "PlZd";
    expect.unlisted_partner = true;
    const auto refused = host::cosmetics::import_costume_card(zip.u8string(), expect);
    check(!refused.result.ok && refused.result.skin_limit && !installed(zelda) && !installed(sheik),
          "Zelda and Sheik are both refused when only Sheik is at the cap");
  }
  server.stop();
  fs::remove_all(work, ec);
  std::printf("%s (%d failure%s)\n", failures ? "FAIL" : "PASS", failures, failures == 1 ? "" : "s");
  return failures ? 1 : 0;
}
