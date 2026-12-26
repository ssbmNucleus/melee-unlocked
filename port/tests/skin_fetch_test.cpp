// host::skins::fetch_skin (host/skin_fetch.h) against a stand-in for the SSBM Nucleus API that this
// test serves itself on the loopback address (127.0.0.1, ports 42050-42069), through the mod
// browser's real WinHTTP GET. Cases: a good fetch through the post's download_url and its redirect,
// the cache (hit, and a damaged cached file fetched again), a hash that differs, a file past the 8 MB
// cap and one exactly at it, a missing post and a missing file, the site's export (the DAT of the
// hash taken out of the zip; none of that hash; an export address of another card), a redirect off
// the allowed host, the server down, and bad ids or hashes (refused without a request). Both routes
// are asked for with the view marker (an opponent's skin shown, not installed): the stand-in's download
// and export routes answer only the marked address. download_view_address's forms, without a request.
// With --view (ctest port_skin_fetch_view, a process of its own, so its requests to the API stay
// within the mod browser's 30 a minute): the API's own download route asked for with &view=1; a site
// that answers 400 to the marker asked once more without it; no second retry, and none after a 404;
// an install asks for the bare route and is refused an address with the marker.
// With --listing (ctest port_skin_fetch_listing, a process of its own for the same reason): the rule
// that the hash an opponent sends must be the one the site lists for that mod and file. Refused: a
// file the site lists no hash for, a site hash that differs from the opponent's, a listing that cannot
// be read (an error status, no post, no such file), a malformed listed hash; each also with the bytes
// already in the cache. The answer is kept for the run, and a new run asks the site once.
// With --install (ctest port_card_install, its own process too): what an install from the Mods menu
// accepts. A card the site lists no hash for is refused before anything is downloaded; a download
// whose hash or size is not the site's is not installed; the listed file is, by either route.
// The skin's own stock icon (fetch_stock_icon, the card's stock_url on the same post): a good icon
// (kept beside the skin, then from the cache, and made the HUD's 24x24 texture), a larger one, a card
// with none, a WebP address, an icon another file of the post shares (and Nana's, which is not a
// sibling), and refused pictures (past 4 MB, more than 1024 pixels a side, not a PNG, a cut PNG), a
// damaged cached icon, and the server down (nothing kept).
// SPDX-License-Identifier: GPL-2.0-or-later
#include "skin_fetch.h"
#include "opponent_skins.h"
#include "cosmetic_mods.h"
#include "host.h"
#include "mod_browser.h"
#include "sha256.h"
#include "roster.h"
#include "test_env.h"
#include "public_build.h"
#include "site_standin.h"
#include "sound_bank_fixture.h"

#define STB_IMAGE_WRITE_STATIC
#define STB_IMAGE_WRITE_IMPLEMENTATION
#include "stb/stb_image_write.h"

#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <winsock2.h>
#include <ws2tcpip.h>
#include <windows.h>

#include <atomic>
#include <cstdarg>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <future>
#include <map>
#include <mutex>
#include <random>
#include <string>
#include <thread>
#include <vector>

namespace host {
void log(const char*, ...) {}
DiscFileResult disc_find_file(const std::string&, uint32_t*, uint32_t*) { return DiscFileResult::Missing; }
bool disc_read(uint32_t, void*, uint32_t) { return false; }
}

namespace {
namespace fs = std::filesystem;
int g_failures = 0;
#define CHECK(cond, what)                                                         \
  do {                                                                            \
    if (!(cond)) { ++g_failures; std::printf("FAIL %s (%s:%d)\n", what, __FILE__, __LINE__); } \
    else std::printf("ok   %s\n", what);                                          \
  } while (0)

std::string sha(const std::vector<uint8_t>& b) { return host::sha256_hex(b.data(), b.size()); }
std::vector<uint8_t> random_bytes(size_t n, uint32_t seed) {
  std::mt19937 rng(seed);
  std::vector<uint8_t> v(n);
  for (auto& c : v) c = (uint8_t)rng();
  return v;
}

using namespace test_site;   // the stand-in server and the zip maker (site_standin.h)

void set_api(int port) {
  const std::string api = "http://127.0.0.1:" + std::to_string(port) + "/api/public/v1";
  _putenv_s("MELEE_TEST_MOD_BROWSER_API", api.c_str());
}

// The post /mods/<mod> as the API answers it, with one file and the SHA-256 the site lists for it
// (`listed`; "": the site has not read the file and lists none).
std::vector<uint8_t> post_json(int mod, int file, const std::string& listed, const std::string& download_url,
                               const std::string& export_url = "") {
  std::string s = "{\"data\":{\"id\":" + std::to_string(mod) + ",\"title\":\"t\",\"files\":[{\"id\":" + std::to_string(file + 100) +
                  ",\"download_url\":\"https://elsewhere.example/x.dat\"},{\"id\":" + std::to_string(file) + ",\"download_url\":" +
                  (download_url.empty() ? std::string("null") : "\"" + download_url + "\"") +
                  (export_url.empty() ? std::string() : ",\"export_url\":\"" + export_url + "\"") +
                  (listed.empty() ? std::string(",\"sha256\":null") : ",\"sha256\":\"" + listed + "\"") + "}]}}";
  return std::vector<uint8_t>(s.begin(), s.end());
}

size_t files_in(const fs::path& folder, const std::string& ext) {
  size_t n = 0;
  std::error_code ec;
  for (fs::directory_iterator it(folder, ec), end; !ec && it != end; it.increment(ec))
    if (it->path().extension() == ext) ++n;
  return n;
}

// A width x height RGBA PNG (a fixture made here: a colored square on clear), by stb_image_write.
std::vector<uint8_t> png(int width, int height, uint8_t red = 200) {
  std::vector<uint8_t> px((size_t)width * height * 4);
  for (int y = 0; y < height; ++y)
    for (int x = 0; x < width; ++x) {
      uint8_t* p = &px[((size_t)y * width + x) * 4];
      const bool inside = x > width / 6 && x < width - width / 6 && y > height / 6 && y < height - height / 6;
      p[0] = red; p[1] = (uint8_t)(x * 255 / (width > 1 ? width - 1 : 1)); p[2] = 40; p[3] = inside ? 255 : 0;
    }
  std::vector<uint8_t> out;
  stbi_write_png_to_func([](void* ctx, void* data, int size) {
    auto* v = (std::vector<uint8_t>*)ctx;
    v->insert(v->end(), (const uint8_t*)data, (const uint8_t*)data + size);
  }, &out, width, height, 4, px.data(), width * 4);
  return out;
}

// The post /mods/<mod> with files of their own stock icons: {id, filename, stock_url ("" none)}.
struct PostFile { int id; std::string filename, stock_url; std::string sha256 = {}; std::string download_url = {}; };
std::vector<uint8_t> post_with_stock(int mod, const std::vector<PostFile>& files) {
  std::string s = "{\"data\":{\"id\":" + std::to_string(mod) + ",\"title\":\"t\",\"files\":[";
  for (size_t i = 0; i < files.size(); ++i) {
    const auto& f = files[i];
    s += std::string(i ? "," : "") + "{\"id\":" + std::to_string(f.id) + ",\"filename\":\"" + f.filename +
         "\",\"file_type\":\"character_dat\",\"download_url\":" +
         (f.download_url.empty() ? std::string("null") : "\"" + f.download_url + "\"") + ",\"stock_url\":" +
         (f.stock_url.empty() ? std::string("null") : "\"" + f.stock_url + "\"") +
         ",\"sha256\":" + (f.sha256.empty() ? std::string("null") : "\"" + f.sha256 + "\"") + "}";
  }
  s += "]}}";
  return std::vector<uint8_t>(s.begin(), s.end());
}

// --view: the view marker on the card's own download_url, the API's /mods/<mod>/download?file=<file>.
void view_cases(StandIn& server, const std::string& base, const fs::path& cache) {
  // a. Asked for with &view=1 after the route's own query (the route answers only that).
  const auto dat17 = random_bytes(50 * 1024, 71);
  const std::string route17 = "/api/public/v1/mods/17/download?file=1";
  server.route("/api/public/v1/mods/17", {200, "", post_json(17, 1, sha(dat17), base + route17)});
  server.route(route17 + "&view=1", {302, base + "/media/17-1.dat", {}});
  server.route("/media/17-1.dat", {200, "", dat17});
  int before = server.hits();
  auto r = host::skins::fetch_skin(17, 1, sha(dat17));
  std::printf("     reason: %s (%d requests)\n", r.reason.c_str(), server.hits() - before);
  CHECK(r.ok && r.bytes == dat17 && server.hits() - before == 3 && server.saw(route17 + "&view=1") && !server.saw(route17),
        "download route: an opponent's skin asked for with &view=1 (the post, the marked route, its redirect)");

  // b. A site that answers 400 to the marker on that route (the live site until it takes it): asked
  // once more as the card gives it, then taken and kept by its hash.
  const auto dat18 = random_bytes(40 * 1024, 72);
  const std::string route18 = "/api/public/v1/mods/18/download?file=1";
  server.route("/api/public/v1/mods/18", {200, "", post_json(18, 1, sha(dat18), base + route18)});
  server.route(route18 + "&view=1", {400, "", {}});
  server.route(route18, {302, base + "/media/18-1.dat", {}});
  server.route("/media/18-1.dat", {200, "", dat18});
  before = server.hits();
  r = host::skins::fetch_skin(18, 1, sha(dat18));
  std::printf("     reason: %s (%d requests)\n", r.reason.c_str(), server.hits() - before);
  CHECK(r.ok && r.bytes == dat18 && server.hits() - before == 4 && server.saw(route18 + "&view=1") && server.saw(route18) &&
            r.reason.find("without the view marker") != std::string::npos,
        "download route answers 400 to the marker: asked once without it, taken");
  CHECK(fs::exists(cache / fs::u8path(sha(dat18) + ".skin")) && files_in(cache, ".part") == 0, "...: kept under its hash");
  before = server.hits();
  r = host::skins::fetch_skin(18, 1, sha(dat18));
  CHECK(r.ok && r.from_cache && server.hits() == before, "...: then from the cache, no request");

  // c. 400 without the marker too: one retry only, refused, nothing kept.
  const auto want20 = random_bytes(100, 73);
  const std::string route20 = "/api/public/v1/mods/20/download?file=1";
  server.route("/api/public/v1/mods/20", {200, "", post_json(20, 1, sha(want20), base + route20)});
  server.route(route20 + "&view=1", {400, "", {}});
  server.route(route20, {400, "", {}});
  before = server.hits();
  r = host::skins::fetch_skin(20, 1, sha(want20));
  std::printf("     reason: %s (%d requests)\n", r.reason.c_str(), server.hits() - before);
  CHECK(!r.ok && server.hits() - before == 3 && files_in(cache, ".part") == 0 && !fs::exists(cache / fs::u8path(sha(want20) + ".skin")),
        "400 without the marker too: one retry only, refused, nothing kept");

  // d. Any other refusal of the marked route (404): not asked again without the marker.
  const auto want21 = random_bytes(100, 74);
  const std::string route21 = "/api/public/v1/mods/21/download?file=1";
  server.route("/api/public/v1/mods/21", {200, "", post_json(21, 1, sha(want21), base + route21)});
  server.route(route21, {302, base + "/media/18-1.dat", {}});   // there, but never asked for
  before = server.hits();
  r = host::skins::fetch_skin(21, 1, sha(want21));
  CHECK(!r.ok && server.hits() - before == 2 && !server.saw(route21), "the marked route answers 404: no retry without the marker");

  // e. An install from the Mods menu (mod_browser::install_file, with the card's download_url as it
  // is): the bare route, never the marker; an address with the marker is refused without a request.
  const std::string route22 = "/api/public/v1/mods/22/download?file=1";
  const std::string listed22 = sha(random_bytes(100, 75));   // the hash the card lists (the route answers 404)
  before = server.hits();
  host::mod_browser::CardKind mario;
  mario.fighter = "PlMr";
  auto installed = host::mod_browser::install_file(22, 1, base + route22, "PlMrNr.dat", "t", listed22, -1, mario);
  CHECK(!installed.ok && server.hits() - before == 1 && server.last() == route22,
        "an install: the download route as the card gives it, no view marker");
  before = server.hits();
  installed = host::mod_browser::install_file(22, 1, base + route22 + "&view=1", "PlMrNr.dat", "t", listed22, -1, mario);
  CHECK(!installed.ok && installed.message == "Not an SSBM Nucleus link." && server.hits() == before,
        "an install is refused a download address with the view marker, nothing asked");
}

// ---- fixtures for the Mods menu's installs (--install) ----
void be32(std::vector<uint8_t>& out, size_t offset, uint32_t value) {
  out[offset] = (uint8_t)(value >> 24); out[offset + 1] = (uint8_t)(value >> 16);
  out[offset + 2] = (uint8_t)(value >> 8); out[offset + 3] = (uint8_t)value;
}
// A small archive whose root symbols are `roots`, each naming a zeroed block that holds a whole joint
// (as cosmetic_mods_test's rooted_dat). `salt` makes otherwise equal files differ (unused bytes).
std::vector<uint8_t> rooted_dat(const std::vector<std::string>& roots, uint8_t salt = 0) {
  const uint32_t data_size = 0x60 + 4 * (uint32_t)roots.size();
  const size_t root_table = 0x20 + data_size, strings = root_table + roots.size() * 8;
  size_t string_bytes = 0;
  for (const auto& root : roots) string_bytes += root.size() + 1;
  std::vector<uint8_t> bytes(strings + string_bytes, 0);
  be32(bytes, 0, (uint32_t)bytes.size()); be32(bytes, 4, data_size);
  be32(bytes, 8, 0); be32(bytes, 12, (uint32_t)roots.size()); be32(bytes, 16, 0);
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
// A costume file for one slot: "PlyFox5KGr" is Fox's green costume (PlFxGr.dat).
std::vector<uint8_t> costume_dat(const std::string& root, uint8_t salt = 0) {
  return rooted_dat({root + "_Share_joint", root + "_Share_matanim_joint"}, salt);
}
// A stage file: a "map_head" root and one image with its palette (as cosmetic_mods_test's visual_dat).
std::vector<uint8_t> stage_dat(uint8_t salt = 0) {
  constexpr uint32_t data_size = 0x400;
  constexpr uint32_t image_pointer = 0x50, palette_pointer = 0x54, image_descriptor = 0x100, palette_descriptor = 0x340;
  const std::string root = "map_head";
  const std::vector<uint32_t> relocations{image_pointer, palette_pointer, image_descriptor, palette_descriptor};
  const size_t root_table = 0x20 + data_size + relocations.size() * 4, strings = root_table + 8;
  std::vector<uint8_t> bytes(strings + root.size() + 1, 0);
  be32(bytes, 0, (uint32_t)bytes.size()); be32(bytes, 4, data_size);
  be32(bytes, 8, (uint32_t)relocations.size()); be32(bytes, 12, 1);
  be32(bytes, 0x20 + image_pointer, image_descriptor);
  be32(bytes, 0x20 + palette_pointer, palette_descriptor);
  be32(bytes, 0x20 + image_descriptor, 0x200);
  bytes[0x20 + image_descriptor + 5] = 8; bytes[0x20 + image_descriptor + 7] = 8;
  be32(bytes, 0x20 + image_descriptor + 8, 6);   // RGBA8, 8x8
  be32(bytes, 0x20 + palette_descriptor, 0x380);
  be32(bytes, 0x20 + palette_descriptor + 4, 1);
  bytes[0x20 + palette_descriptor + 13] = 16;
  bytes[0x20 + 0x200] = salt;   // a pixel
  for (size_t i = 0; i < relocations.size(); ++i) be32(bytes, 0x20 + data_size + i * 4, relocations[i]);
  std::memcpy(bytes.data() + strings, root.c_str(), root.size() + 1);
  return bytes;
}
host::mod_browser::CardKind costume_card(const std::string& fighter) {
  host::mod_browser::CardKind kind;
  kind.kind = host::mod_browser::CardKind::kCostume;
  kind.fighter = fighter;
  return kind;
}
host::mod_browser::CardKind stage_card(const std::string& stage_file = "", const std::string& stage = "") {
  host::mod_browser::CardKind kind;
  kind.kind = host::mod_browser::CardKind::kStageSkin;
  kind.stage_file = stage_file;
  kind.stage = stage;
  return kind;
}
size_t installed_count() { return host::cosmetics::assets().size(); }
bool installed_as(const std::string& asset_id, const std::string& kind, const std::string& target) {
  for (const auto& a : host::cosmetics::assets())
    if (a.id == asset_id) return a.kind == kind && a.target_path == target;
  return false;
}

// A skin whose wearer announces a voice (the SHA-256 of its sound bank): the bank comes in the site's
// export of the card, beside the costume file, and is taken only when its bytes have that hash.
void voice_cases(StandIn& server, const std::string& base, const fs::path& cache) {
  const auto export_route = [](int mod) { return "/api/posts/" + std::to_string(mod) + "/export-nucleus/1"; };
  const auto listed = [&](int mod, const std::vector<uint8_t>& dat, const std::vector<uint8_t>& export_zip) {
    server.route("/api/public/v1/mods/" + std::to_string(mod), {200, "", post_json(mod, 1, sha(dat), base + "/dl/" + std::to_string(mod) + "-1")});
    server.route("/dl/" + std::to_string(mod) + "-1?view=1", {200, "", dat});
    if (!export_zip.empty()) server.route(export_route(mod) + "?view=1", {200, "", export_zip});
  };
  const auto kept = [&](const std::string& hash, const char* ext) { return fs::is_regular_file(cache / fs::u8path(hash + ext)); };
  const auto bank = sound_bank(50, 516, {30, 31}, 0xC1), other_bank = sound_bank(50, 516, {30, 31}, 0xC2);
  const auto fox_voice = [](const std::vector<uint8_t>& voice, const std::string& hash) {
    return host::cosmetics::peer_costume_voice(voice, "PlFxNr.dat", hash, false).bytes != nullptr;
  };

  // A skin kept before its wearer announced a voice, from a post whose export the site does not offer.
  const auto skin = random_bytes(300 * 1024, 1);
  server.route("/api/public/v1/mods/7", {200, "", post_json(7, 3, sha(skin), base + "/dl/7-3")});
  server.route("/dl/7-3?view=1", {200, "", skin});
  auto r = host::skins::fetch_skin(7, 3, sha(skin));
  CHECK(r.ok && !r.from_cache && r.voice.empty(), "a skin with no voice announced is kept without one");
  int before = server.hits();
  const auto companion = random_bytes(96, 701);
  const std::string missing_voice = sha(companion);
  // (a skin kept without the bank its wearer names: the site's export of the card is asked for it
  // once, as a view; this post has none, which is remembered, and the next pick asks nothing)
  for (int pick = 0; pick < 2; ++pick) {
    before = server.hits();
    r = host::skins::fetch_skin(7, 3, sha(skin), false, missing_voice);
    CHECK(r.ok && r.from_cache && r.bytes == skin && r.voice.empty() && server.hits() - before == (pick == 0 ? 1 : 0),
          "a missing advertised voice serves the cached skin; the site's export is asked for it once, not on the next pick");
  }
  CHECK(server.saw("/api/posts/7/export-nucleus/3?view=1"), "the export was asked for as a view");
  CHECK(fs::is_regular_file(cache / fs::u8path(missing_voice + ".novoice")),
        "the missing voice is remembered under its own hash");
  {
    const auto other_skin = random_bytes(1024, 702);
    server.route("/api/public/v1/mods/70", {200, "", post_json(70, 1, sha(other_skin), base + "/dl/70-1")});
    server.route("/dl/70-1?view=1", {200, "", stored_zip({{"PlFxNr.dat", other_skin}, {"fox.ssm", companion}})});
    r = host::skins::fetch_skin(70, 1, sha(other_skin), false, missing_voice);
    CHECK(r.ok && r.bytes == other_skin && r.voice == companion,
          "a verified archive can supply a voice previously missing from the cache");
    before = server.hits();
    r = host::skins::fetch_skin(70, 1, sha(other_skin), false, missing_voice);
    CHECK(r.ok && r.from_cache && r.voice == companion && server.hits() == before,
          "the verified voice is served with the cached skin");
  }

  // The wearer's bank is in the export: fetched through it (the post, the export), used as Fox's voice.
  const auto dat80 = random_bytes(9000, 801);
  listed(80, dat80, stored_zip({{"csp.png", random_bytes(300, 802)}, {"PlFxNrMod.dat", dat80}, {"Any name.ssm", bank}}));
  before = server.hits();
  r = host::skins::fetch_skin(80, 1, sha(dat80), false, sha(bank));
  std::printf("     reason: %s\n", r.reason.c_str());
  CHECK(r.ok && r.bytes == dat80 && r.voice == bank && server.hits() - before == 2 && !server.saw("/dl/80-1?view=1") &&
            r.reason.find("export") != std::string::npos,
        "voice: a skin with an announced voice is fetched through the site's export, which holds the bank of that hash");
  CHECK(fox_voice(r.voice, sha(bank)) && kept(sha(bank), ".ssm"), "voice: the fetched bank is one the game takes as Fox's voice, and is kept");
  CHECK(!host::cosmetics::peer_costume_voice(r.voice, "PlFcNr.dat", sha(bank), false).bytes,
        "voice: the same bank is no voice for a costume of another fighter");
  before = server.hits();
  r = host::skins::fetch_skin(80, 1, sha(dat80), false, sha(bank));
  CHECK(r.ok && r.from_cache && r.voice == bank && server.hits() == before, "voice: then both from the cache, no request");

  // The export holds another bank than the one announced: the skin is used, with the game's own voice.
  const auto dat81 = random_bytes(9000, 811);
  listed(81, dat81, stored_zip({{"PlFxNrMod.dat", dat81}, {"fox.ssm", other_bank}}));
  r = host::skins::fetch_skin(81, 1, sha(dat81), false, sha(bank).substr(0, 63) + (sha(bank)[63] == '0' ? "1" : "0"));
  CHECK(r.ok && r.bytes == dat81 && r.voice.empty(), "voice: a bank whose hash is not the announced one is not used; the skin is");
  const auto dat82 = random_bytes(9000, 821);
  const std::string announced82 = sha(random_bytes(64, 822));
  listed(82, dat82, stored_zip({{"PlFxNrMod.dat", dat82}, {"fox.ssm", other_bank}}));
  r = host::skins::fetch_skin(82, 1, sha(dat82), false, announced82);
  CHECK(r.ok && r.voice.empty() && kept(announced82, ".novoice") && !kept(announced82, ".ssm"),
        "voice: the export read without the announced bank is remembered, and nothing is kept as that bank");

  // No voice announced: the card's own download as before, and the export's bank is not read.
  const auto dat83 = random_bytes(9000, 831);
  listed(83, dat83, stored_zip({{"PlFxNrMod.dat", dat83}, {"fox.ssm", bank}}));
  before = server.hits();
  r = host::skins::fetch_skin(83, 1, sha(dat83));
  CHECK(r.ok && r.voice.empty() && server.hits() - before == 2 && server.saw("/dl/83-1?view=1") && !server.saw(export_route(83) + "?view=1"),
        "voice: with no voice announced the skin is its own download, as before");
  // ... and the skin kept that way gets its voice from the export when a wearer announces one.
  const auto bank83 = sound_bank(50, 516, {30, 31}, 0xC3);
  server.route(export_route(83) + "?view=1", {200, "", stored_zip({{"PlFxNrMod.dat", dat83}, {"fox.ssm", bank83}})});
  before = server.hits();
  r = host::skins::fetch_skin(83, 1, sha(dat83), false, sha(bank83));
  CHECK(r.ok && r.from_cache && r.voice == bank83 && server.hits() - before == 1 && kept(sha(bank83), ".ssm"),
        "voice: a skin kept without its voice gets it from the export, one request");
  // A bank beside another costume file than the one named is not this skin's.
  const auto dat84 = random_bytes(9000, 841), bank84 = sound_bank(50, 516, {30, 31}, 0xC4);
  listed(84, dat84, stored_zip({{"PlFxNrMod.dat", random_bytes(9000, 842)}, {"fox.ssm", bank84}}));
  before = server.hits();
  r = host::skins::fetch_skin(84, 1, sha(dat84), false, sha(bank84));
  CHECK(r.ok && r.bytes == dat84 && r.voice.empty() && server.hits() - before == 3,
        "voice: an export without the named costume file gives no voice; the skin is its own download");

  // The export cannot be asked (the site's error): the skin is its own download, with the game's
  // voice, and nothing is remembered, so the bank is asked for again next time.
  const auto dat85 = random_bytes(9000, 851), bank85 = sound_bank(50, 516, {30, 31}, 0xC5);
  listed(85, dat85, {});
  server.route(export_route(85) + "?view=1", {500, "", {}});
  r = host::skins::fetch_skin(85, 1, sha(dat85), false, sha(bank85));
  CHECK(r.ok && r.bytes == dat85 && r.voice.empty() && !kept(sha(bank85), ".novoice"),
        "voice: the export answers an error: the skin from its own download, the miss not remembered");
  server.route(export_route(85) + "?view=1", {200, "", stored_zip({{"PlFxNrMod.dat", dat85}, {"fox.ssm", bank85}})});
  r = host::skins::fetch_skin(85, 1, sha(dat85), false, sha(bank85));
  CHECK(r.ok && r.from_cache && r.voice == bank85, "voice: ... and the next time the export answers, the bank is taken");

  // Size: a bank file past 656 KiB (a voice slot and its tables) is not read as a voice.
  const auto dat86 = random_bytes(9000, 861);
  auto big = sound_bank(50, 516, {30, 31}, 0xC6);
  big.resize((size_t)host::cosmetics::kMaxVoiceFileBytes + 1, 0);
  listed(86, dat86, stored_zip({{"PlFxNrMod.dat", dat86}, {"fox.ssm", big}}));
  r = host::skins::fetch_skin(86, 1, sha(dat86), false, sha(big));
  CHECK(r.ok && r.voice.empty(), "voice: a bank file one byte past 656 KiB is not taken, whatever its hash");
}

// A skin's voice at install: the site's export may hold one fighter sound bank beside the costume, of
// any name (docs/voice-mods.md). It is checked as a local import's and attached to the skin; a bank
// that fails does not refuse the skin, which is installed without it, and the result says why in a few
// words.
void voice_install_cases(StandIn& server, const fs::path& work) {
  namespace mb = host::mod_browser;
  mb::set_require_site_hash_for_test(true);
  const fs::path origins = work / "CosmeticMods" / "nucleus-origins.json";
  host::cosmetics::configure((work / "settings.ini").u8string());
  const mb::CardKind fox_card = costume_card("PlFx");
  int next_file = 100;
  const auto export_of = [&](const std::vector<std::pair<std::string, std::vector<uint8_t>>>& files, const std::string& name,
                             const std::vector<uint8_t>& listed, mb::CardKind kind) {
    const int file = next_file++;
    server.route("/api/posts/51/export-nucleus/" + std::to_string(file), {200, "", stored_zip(files)});
    return mb::install_export(51, file, "", name, "t", sha(listed), kind);
  };
  const auto portrait = png(136, 188), bank = random_bytes(4096, 61);
  const auto fox_bank = sound_bank(50, 516, {30, 31}, 0xB1);   // Fox's English bank shape
  slippi::skin_wire::FileRef ref;
  mb::Installed r;
  const auto voice_of = [](const std::string& asset_id) {
    for (const auto& a : host::cosmetics::assets())
      if (a.id == asset_id) return a.voice;
    return std::string("no such skin");
  };
  const auto stored_voice = [&](const std::string& asset_id) {
    std::ifstream in(origins.parent_path() / L"assets" / fs::u8path(asset_id) / L"companions" / L"voice.ssm", std::ios::binary);
    return std::vector<uint8_t>(std::istreambuf_iterator<char>(in), {});
  };
  const auto voiced = costume_dat("PlyFox5KLa", 40);
  const int voiced_file = next_file;
  r = export_of({{"csp.png", portrait}, {"PlFxLaMod.dat", voiced}, {"Wolf voice (v2).SSM", fox_bank}}, "PlFxLa.dat", voiced, fox_card);
  std::printf("     voice: %s\n", r.message.c_str());
  CHECK(r.ok && r.voice && r.voice_note.empty() && installed_as(r.asset_id, "character_costume", "PlFxLa.dat") &&
            voice_of(r.asset_id) == "fox.ssm",
        "voice: an export with a costume and its fighter's bank installs the skin with the voice");
  CHECK(stored_voice(r.asset_id) == fox_bank, "voice: the bank is kept byte for byte, so its hash is the one the site lists");
  CHECK(host::skins::origin_of(r.asset_id, &ref) && ref.mod_id == 51 && ref.file_id == (uint32_t)voiced_file &&
            slippi::skin_wire::hex(ref.sha256) == sha(voiced),
        "voice: the skin keeps the origin an opponent fetches it by");
  const auto unvoiced = [&](const std::vector<uint8_t>& bad, uint8_t salt, const std::string& note, const char* what) {
    const auto costume = costume_dat("PlyFox5KLa", salt);
    const auto got = export_of({{"PlFxLaMod.dat", costume}, {"fox.ssm", bad}}, "PlFxLa.dat", costume, fox_card);
    std::printf("     %s: %s\n", what, got.voice_note.c_str());
    CHECK(got.ok && !got.voice && got.voice_note == note && installed_as(got.asset_id, "character_costume", "PlFxLa.dat") &&
              voice_of(got.asset_id).empty() && stored_voice(got.asset_id).empty(),
          what);
  };
  unvoiced(bank, 41, "sound bank damaged", "voice: bytes that are no sound bank: the skin installs without a voice");
  unvoiced(sound_bank(53, 463, {2, 33, 34}, 0xB3), 42, "another fighter's bank",
           "voice: Falco's bank in a Fox skin's export: the skin installs without a voice");
  unvoiced(sound_bank(49, 516, {30, 31}, 0xB4), 43, "not a fighter's bank",
           "voice: a bank with one sound fewer than Fox's: the skin installs without a voice");
  unvoiced(sound_bank(50, 516, {30, 31}, 0xB5, 12640), 44, "sound bank too large",
           "voice: a bank with more samples than a voice slot (640 KiB): the skin installs without a voice");
  auto padded = fox_bank;
  padded.resize((size_t)host::cosmetics::kMaxVoiceFileBytes + 1, 0);
  unvoiced(padded, 45, "sound bank too large", "voice: a bank file past 656 KiB: the skin installs without a voice");
  CHECK(host::cosmetics::kMaxVoiceFileBytes == (640u << 10) + (16u << 10), "a skin's bank file is at most a voice slot and 16 KiB of tables");
  mb::set_require_site_hash_for_test(mb::kRequireSiteHash);
}

// --install: what the Mods menu's installs accept (mod_browser::install_file, install_export).
void install_cases(StandIn& server, const std::string& base, const fs::path& work) {
  namespace mb = host::mod_browser;
  // Sections 1 to 6 with the site's hash required (mod_browser.h kRequireSiteHash on); section 7 with
  // it not required. The kind rules (4 to 6) do not depend on it.
  mb::set_require_site_hash_for_test(true);
  fs::path profile = work;
  // Reproduce a deeper player profile even when the test runner uses a short temp directory.
  if (profile.native().size() < 248) profile /= std::string(248 - profile.native().size() - 1, 'p');
  const std::string settings = (profile / "settings.ini").u8string();
#ifdef _WIN32
  profile = L"\\\\?\\" + profile.native();
#endif
  const fs::path origins = profile / "CosmeticMods" / "nucleus-origins.json";
  host::cosmetics::configure(settings);
  const auto export_route = [](int mod, int file) {
    return "/api/posts/" + std::to_string(mod) + "/export-nucleus/" + std::to_string(file);
  };

  // 1. The site's hash is required. A card with none (or one that is not 64 hex digits) is refused
  // before anything is asked of the site, on both routes.
  const auto fox = costume_dat("PlyFox5KGr");
  server.route("/dl/50-1", {200, "", fox});
  server.route(export_route(50, 2), {200, "", stored_zip({{"PlFxGrMod.dat", fox}})});
  const mb::CardKind fox_card = costume_card("PlFx");
  int before = server.hits();
  auto r = mb::install_file(50, 1, base + "/dl/50-1", "PlFxGr.dat", "Fox one", "", -1, fox_card);
  CHECK(!r.ok && r.unlisted && server.hits() == before && installed_count() == 0,
        "install, no site hash: refused, nothing downloaded (download route)");
  std::printf("     message: %s\n", r.message.c_str());
  r = mb::install_export(50, 2, "", "PlFxGr.dat", "Fox one", "", fox_card);
  CHECK(!r.ok && r.unlisted && server.hits() == before && installed_count() == 0,
        "install, no site hash: refused, nothing downloaded (export route)");
  r = mb::install_file(50, 1, base + "/dl/50-1", "PlFxGr.dat", "Fox one", sha(fox).substr(0, 63) + "g", -1, fox_card);
  CHECK(!r.ok && r.unlisted && server.hits() == before, "install, a site hash that is not 64 hex digits: refused");

  // 2. A download that is not the file the site lists is not installed.
  const std::string other = sha(random_bytes(64, 501));
  r = mb::install_file(50, 1, base + "/dl/50-1", "PlFxGr.dat", "Fox one", other, -1, fox_card);
  CHECK(!r.ok && r.mismatch && !r.unlisted && installed_count() == 0, "install, the download's hash differs from the site's: refused");
  r = mb::install_file(50, 1, base + "/dl/50-1", "PlFxGr.dat", "Fox one", sha(fox), (int64_t)fox.size() + 1, fox_card);
  CHECK(!r.ok && r.mismatch && installed_count() == 0, "install, the download's size differs from the site's: refused");
  r = mb::install_export(50, 2, "", "PlFxGr.dat", "Fox one", other, fox_card);
  CHECK(!r.ok && r.mismatch && installed_count() == 0, "install, the export's file differs from the site's hash: refused");

  // 3. The listed file is installed, by either route.
  const std::string long_name = "PlFxGr-" + std::string(235, 'x') + ".dat";
  r = mb::install_file(50, 1, base + "/dl/50-1", long_name, "Fox one", sha(fox), (int64_t)fox.size(), fox_card);
  std::printf("     message: %s\n", r.message.c_str());
  CHECK(r.ok && installed_as(r.asset_id, "character_costume", "PlFxGr.dat"),
        "install, a listed costume with a long name: installed (download route)");
  slippi::skin_wire::FileRef ref;
  CHECK(host::skins::origin_of(r.asset_id, &ref) && ref.mod_id == 50 && ref.file_id == 1 &&
            slippi::skin_wire::hex(ref.sha256) == sha(fox),
        "install, the origin needed for announcements is readable in a deep profile");
  const auto fox2 = costume_dat("PlyFox5KOr", 2);
  server.route(export_route(50, 3), {200, "", stored_zip({{"PlFxOrMod.dat", fox2}})});
  r = mb::install_export(50, 3, "", "PlFxOr.dat", "Fox two", sha(fox2), fox_card);
  CHECK(r.ok && installed_as(r.asset_id, "character_costume", "PlFxOr.dat"), "install, the listed file: installed (export route)");

  // 4. Characters installs a costume file of the card's fighter and nothing else. Each case below is a
  // download the site lists the hash of (so the hash rule passes) that is not that; `count` must not move.
  int next_file = 100;
  const auto characters_file = [&](const std::vector<uint8_t>& body, const std::string& name, const mb::CardKind& kind) {
    const int file = next_file++;
    server.route("/dl/51-" + std::to_string(file), {200, "", body});
    return mb::install_file(51, file, base + "/dl/51-" + std::to_string(file), name, "t", sha(body), (int64_t)body.size(), kind);
  };
  // (an export's own file is found by what it is; `listed` is the hash the site lists for the card)
  const auto export_of = [&](const std::vector<std::pair<std::string, std::vector<uint8_t>>>& files, const std::string& name,
                             const std::vector<uint8_t>& listed, mb::CardKind kind, bool* bundled = nullptr) {
    const int file = next_file++;
    server.route(export_route(51, file), {200, "", stored_zip(files)});
    return mb::install_export(51, file, "", name, "t", sha(listed), kind, bundled);
  };
  const size_t count = installed_count();
  const auto refused_kind = [&](const mb::Installed& got, const char* what) {
    std::printf("     %s: %s\n", what, got.message.c_str());
    CHECK(!got.ok && got.wrong_kind && !got.mismatch && installed_count() == count, what);
  };
  const auto stage = stage_dat(1), marth = costume_dat("PlyMars5K", 3), fox_red = costume_dat("PlyFox5KOr", 4);
  const auto fox_gr = costume_dat("PlyFox5KGr", 5), bank = random_bytes(4096, 61);
  // Fox's English bank shape (50 sounds from id 516, sounds 30 and 31 in stereo), as a skin's voice.
  const auto fox_bank = sound_bank(50, 516, {30, 31}, 0xB1);
  const std::string vault_text = "{\"schema\":1,\"variants\":[]}";
  const std::vector<uint8_t> vault(vault_text.begin(), vault_text.end());
  refused_kind(characters_file(stage, "PlFxGr.dat", fox_card), "wrong kind in Characters: a stage file");
  refused_kind(characters_file(marth, "PlFxGr.dat", fox_card), "wrong kind in Characters: a costume of another fighter");
  refused_kind(characters_file(stored_zip({{"PlFxGr.dat", fox_gr}}), "PlFxGr.dat", fox_card), "wrong kind in Characters: the card's own file is an archive");
  refused_kind(characters_file(stored_zip({{"PlFxGr.dat", fox_gr}}), "PlFxGr.zip", fox_card), "wrong kind in Characters: a card file named .zip");
  refused_kind(characters_file(random_bytes(2048, 62), "PlFxGr.dat", fox_card), "wrong kind in Characters: bytes that are no game file");
  refused_kind(characters_file(bank, "fox.ssm", fox_card), "wrong kind in Characters: a sound bank");
  refused_kind(characters_file(fox_gr, "PlFxGr.dat", costume_card("")), "a Characters card that names no fighter");
  refused_kind(export_of({{"PlFxGrMod.dat", fox_gr}, {"fox.ssm", fox_bank}, {"sounds/other.ssm", sound_bank(50, 516, {30, 31}, 0xB2)}},
                         "PlFxGr.dat", fox_gr, fox_card),
               "wrong kind in Characters: an archive with a costume and two sound banks");
  refused_kind(export_of({{"PlFxGrMod.dat", fox_gr}, {"mod.json", vault}}, "PlFxGr.dat", fox_gr, fox_card),
               "wrong kind in Characters: an archive with a costume and a manifest");
  refused_kind(export_of({{"metadata.json", vault}, {"PlFxGrMod.dat", fox_gr}}, "PlFxGr.dat", fox_gr, fox_card),
               "wrong kind in Characters: a vault archive");
  refused_kind(export_of({{"PlFxGrMod.dat", fox_gr}, {"GrNBa.dat", stage}}, "PlFxGr.dat", fox_gr, fox_card),
               "wrong kind in Characters: an archive with a costume and a stage");
  refused_kind(export_of({{"PlFxGrMod.dat", fox_gr}, {"PlMsNrMod.dat", marth}}, "PlFxGr.dat", fox_gr, fox_card),
               "wrong kind in Characters: an archive with another fighter's costume too");
  refused_kind(export_of({{"PlFxGrMod.dat", fox_gr}, {"PlFxOrMod.dat", fox_red}}, "PlFxGr.dat", fox_gr, fox_card),
               "wrong kind in Characters: an archive with a second costume of the fighter");
  refused_kind(export_of({{"PlFxGrMod.dat", fox_gr}, {"MnSlChr.usd", random_bytes(512, 63)}}, "PlFxGr.dat", fox_gr, fox_card),
               "wrong kind in Characters: an archive with a costume and a menu file");
  refused_kind(export_of({{"PlFxGrMod.dat", fox_gr}, {"fox.mufighter", random_bytes(512, 64)}}, "PlFxGr.dat", fox_gr, fox_card),
               "wrong kind in Characters: an archive with a costume and a fighter plugin");
  refused_kind(export_of({{"GrNBa.dat", stage}}, "PlFxGr.dat", stage, fox_card), "wrong kind in Characters: an export that is a stage");
  // ... while the color is the file's own word, whatever color the card's file name gives (one file is
  // often published under several colors' names): installed as the costume its root symbols say.
  r = characters_file(fox_red, "PlFxGr.dat", fox_card);
  CHECK(r.ok && !r.wrong_kind && installed_as(r.asset_id, "character_costume", "PlFxOr.dat"),
        "Characters: a costume of the card's fighter under another color's name installs as the color it is");
  r = characters_file(costume_dat("PlyFox5KLa", 15), "Fox.dat", fox_card);
  CHECK(r.ok && installed_as(r.asset_id, "character_costume", "PlFxLa.dat"), "Characters: a file named without a costume code installs as what it is");
  // ... and an export with a long costume name and both pictures survives a catalog reload.
  const auto portrait = png(136, 188), stock = png(24, 24);
  const auto staged_origin = fs::path(origins).concat(L".tmp");
  const std::string fox_gr_id = "costume-" + sha(fox_gr);
  const size_t before_failed_write = installed_count();
  CHECK(fs::create_directory(staged_origin), "block the origin write without blocking the asset or catalog");
  // Use the raw download route here so this failure does not spend another API request.
  server.route("/dl/51-origin-failure", {200, "", fox_gr});
  r = mb::install_file(51, next_file, base + "/dl/51-origin-failure", long_name, "t", sha(fox_gr), -1, fox_card);
  CHECK(!r.ok && r.message.find("origin file") != std::string::npos && installed_count() == before_failed_write,
        "Characters: an origin write failure fails the install");
  host::cosmetics::configure(settings);
  CHECK(installed_count() == before_failed_write && !fs::exists(origins.parent_path() / L"assets" / fs::u8path(fox_gr_id)) &&
            !host::skins::origin_of(fox_gr_id, &ref),
        "Characters: the failed install leaves no catalog entry, skin file, or origin");
  fs::remove(staged_origin);
  const int export_id = next_file;
  r = export_of({{"csp.png", portrait}, {long_name, fox_gr}, {"stc.png", stock}}, long_name, fox_gr, fox_card);
  std::printf("     message: %s\n", r.message.c_str());
  CHECK(r.ok && installed_as(r.asset_id, "character_costume", "PlFxGr.dat"),
        "Characters: a long-named costume export with both pictures installs in a deep profile");
  host::cosmetics::configure(settings);
  CHECK(host::skins::origin_of(r.asset_id, &ref) && ref.mod_id == 51 && ref.file_id == export_id &&
            slippi::skin_wire::hex(ref.sha256) == sha(fox_gr),
        "Characters: retry keeps the export's origin and installed DAT hash");
  const auto picture_bytes = [](const std::string& path) {
    std::ifstream in(fs::u8path(path), std::ios::binary);
    return std::vector<uint8_t>(std::istreambuf_iterator<char>(in), {});
  };
  bool pictures_kept = false;
  for (const auto& asset : host::cosmetics::assets()) {
    if (asset.id != r.asset_id) continue;
    pictures_kept = picture_bytes(asset.csp_path) == portrait && picture_bytes(asset.stock_path) == stock;
    // Remove the long paths through the catalog before the ordinary temp-folder cleanup.
    CHECK(host::cosmetics::remove_asset(asset.id) && !fs::exists(fs::u8path(asset.csp_path)) &&
              !fs::exists(fs::u8path(asset.stock_path)),
          "Characters: removing the costume cleans up both long picture paths");
    break;
  }
  CHECK(pictures_kept, "Characters: both installed pictures are readable after reloading the deep profile");

  // 5. A two-file fighter: the costume and its partner file for the same color, nothing else.
  const auto popo = costume_dat("PlyPopo5KGr", 6), nana = costume_dat("PlyNana5KYe", 7), nana_other = costume_dat("PlyNana5KAq", 8);
  const mb::CardKind popo_card = costume_card("PlPp");
  size_t now = installed_count();
  r = export_of({{"PlPpGrMod.dat", popo}, {"PlNnYeMod.dat", nana}, {"PlMsNrMod.dat", marth}}, "PlPpGr.dat", popo, popo_card);
  CHECK(!r.ok && r.wrong_kind && installed_count() == now, "wrong kind in Characters: Popo, Nana and a third costume");
  r = export_of({{"PlPpGrMod.dat", popo}, {"PlNnYeMod.dat", nana}, {"PlNnAqMod.dat", nana_other}, {"PlNnNrMod.dat", costume_dat("PlyNana5K", 14)}},
                "PlPpGr.dat", popo, popo_card);
  CHECK(!r.ok && r.wrong_kind && installed_count() == now, "wrong kind in Characters: Popo with three of Nana's files");
  // (Nana's file for another color is not this costume's partner: left out, Popo's file alone installed)
  bool bundled = true;
  r = export_of({{"PlPpGrMod.dat", popo}, {"PlNnAqMod.dat", nana_other}}, "PlPpGr.dat", popo, popo_card, &bundled);
  std::printf("     partner: %s\n", r.partner_note.c_str());
  CHECK(r.ok && !bundled && r.partner_asset_id.empty() && !r.partner_note.empty() && installed_count() == now + 1,
        "Characters: Popo with Nana's file of another color installs Popo's file only");
  now = installed_count();
  r = export_of({{"PlPpGrMod.dat", popo}, {"PlNnYeMod.dat", nana}}, "PlPpGr.dat", popo, popo_card, &bundled);
  std::printf("     message: %s\n", r.message.c_str());
  CHECK(r.ok && bundled && installed_as(r.asset_id, "character_costume", "PlPpGr.dat") &&
            installed_as(r.partner_asset_id, "character_costume", "PlNnYe.dat") && installed_count() == now + 1,
        "Characters: Popo's card with Nana's file for the same color installs both");
  now = installed_count() - 2;
  // (the partner file has a card of its own: its hash must be that card's, else only Popo's file is taken)
  const auto popo2 = costume_dat("PlyPopo5K", 9), nana2 = costume_dat("PlyNana5K", 10);
  mb::CardKind listed_partner = popo_card;
  listed_partner.partner_file_id = 7;
  listed_partner.partner_sha256 = sha(random_bytes(32, 65));
  now = installed_count();
  r = export_of({{"PlPpNrMod.dat", popo2}, {"PlNnNrMod.dat", nana2}}, "PlPpNr.dat", popo2, listed_partner, &bundled);
  std::printf("     partner: %s\n", r.partner_note.c_str());
  CHECK(r.ok && !bundled && r.partner_asset_id.empty() && !r.partner_note.empty() && installed_count() == now + 1,
        "Characters: a partner file whose hash is not the one the site lists for it is left out");
  const auto zelda = costume_dat("PlyZelda5KRe", 11), sheik = costume_dat("PlySeak5KRe", 12), sheik_blue = costume_dat("PlySeak5KBu", 13);
  now = installed_count();
  r = export_of({{"PlZdReMod.dat", zelda}, {"PlSkBuMod.dat", sheik_blue}}, "PlZdRe.dat", zelda, costume_card("PlZd"), &bundled);
  CHECK(r.ok && !bundled && r.partner_asset_id.empty() && installed_count() == now + 1,
        "Characters: Zelda with Sheik's file of another color installs Zelda's file only");
  r = export_of({{"PlZdReMod.dat", zelda}, {"PlSkReMod.dat", sheik}}, "PlZdRe.dat", zelda, costume_card("PlZd"), &bundled);
  CHECK(r.ok && bundled && installed_as(r.partner_asset_id, "character_costume", "PlSkRe.dat"),
        "Characters: Zelda's card with Sheik's file for the same color installs both");

  // 5b. Size: a costume's or a stage skin's download is at most 16 MiB, on both routes. One byte
  // past it is refused while it downloads (nothing is kept or read); the site listing its hash
  // changes nothing.
  {
    const auto big = random_bytes((size_t)host::cosmetics::kMaxCardFileBytes + 1, 67);
    now = installed_count();
    r = characters_file(big, "PlFxGr.dat", fox_card);
    std::printf("     oversize: %s\n", r.message.c_str());
    CHECK(!r.ok && r.too_large && installed_count() == now, "oversize: a costume file past 16 MiB refused");
    r = characters_file(big, "GrNBa.dat", stage_card("GrNBa.dat"));
    CHECK(!r.ok && r.too_large && installed_count() == now, "oversize: a stage file past 16 MiB refused");
    r = export_of({{"PlFxGrMod.dat", fox_gr}, {"csp.png", big}}, "PlFxGr.dat", fox_gr, fox_card);
    CHECK(!r.ok && r.too_large && installed_count() == now, "oversize: an export past 16 MiB refused");
    CHECK(host::cosmetics::kMaxCardFileBytes == 16ull << 20, "the cap for a card's costume or stage file is 16 MiB");
  }

  // 6. Stages installs a stage skin for one of the six legal stages and nothing else.
  const mb::CardKind any_stage = stage_card();
  const size_t stages_before = installed_count();
  const auto refused_stage = [&](const mb::Installed& got, const char* what) {
    std::printf("     %s: %s\n", what, got.message.c_str());
    CHECK(!got.ok && got.wrong_kind && !got.mismatch && installed_count() == stages_before, what);
  };
  const auto bf = stage_dat(20);
  refused_stage(characters_file(fox_gr, "GrNBa.dat", any_stage), "wrong kind in Stages: a costume file");
  refused_stage(characters_file(fox_gr, "GrNBa.dat", stage_card("GrNBa.dat")), "wrong kind in Stages: a costume file on a card that names a stage");
  refused_stage(characters_file(bf, "GrKg.dat", any_stage), "wrong kind in Stages: a stage that is not legal (by its name)");
  refused_stage(characters_file(bf, "Jungle.dat", stage_card("GrKg.dat")), "wrong kind in Stages: a stage that is not legal (by its card)");
  refused_stage(characters_file(bf, "Mystery.dat", any_stage), "wrong kind in Stages: a file that names no stage");
  refused_stage(characters_file(random_bytes(2048, 66), "GrNBa.dat", any_stage), "wrong kind in Stages: bytes that are no game file");
  refused_stage(characters_file(stored_zip({{"GrNBa.dat", bf}}), "GrNBa.dat", any_stage), "wrong kind in Stages: the card's own file is an archive");
  refused_stage(export_of({{"GrNBa.dat", bf}, {"fox.ssm", bank}}, "GrNBa.dat", bf, any_stage), "wrong kind in Stages: an archive with a stage and a sound bank");
  refused_stage(export_of({{"GrNBa.dat", bf}, {"PlFxGrMod.dat", fox_gr}}, "GrNBa.dat", bf, any_stage), "wrong kind in Stages: an archive with a stage and a costume");
  refused_stage(export_of({{"GrNBa.dat", bf}, {"GrNLa.dat", stage_dat(21)}}, "GrNBa.dat", bf, any_stage), "wrong kind in Stages: an archive with two stages");
  refused_stage(export_of({{"GrNBa.dat", bf}, {"GrPs1.dat", stage_dat(22)}}, "GrNBa.dat", bf, any_stage),
                "wrong kind in Stages: a Pokemon Stadium form with another stage's skin");
  refused_stage(export_of({{"GrNBa.dat", bf}, {"GrKg.dat", stage_dat(23)}}, "GrNBa.dat", bf, any_stage), "wrong kind in Stages: an archive with a stage that is not legal");
  refused_stage(export_of({{"GrNBa.dat", bf}, {"metadata.json", vault}}, "GrNBa.dat", bf, any_stage), "wrong kind in Stages: a vault archive");
  r = characters_file(bf, "GrNBa.dat", any_stage);
  std::printf("     message: %s\n", r.message.c_str());
  CHECK(r.ok && installed_as(r.asset_id, "stage_visual", "GrNBa.dat"), "Stages: a skin for Battlefield installs");
  const auto fd = stage_dat(24);
  r = characters_file(fd, "GrNLaWaffle.dat", stage_card("", "Final Destination"));
  CHECK(r.ok && installed_as(r.asset_id, "stage_visual", "GrNLa.dat"), "Stages: a skin named for its post installs for the stage its name starts with");
  const auto ps = stage_dat(25);
  r = export_of({{"GrPs.dat", ps}, {"GrPs1.dat", stage_dat(26)}, {"GrPs2.dat", stage_dat(27)}, {"GrPs3.dat", stage_dat(28)},
                 {"GrPs4.dat", stage_dat(29)}}, "GrPs.dat", ps, stage_card("GrPs.dat"));
  std::printf("     message: %s\n", r.message.c_str());
  CHECK(r.ok && installed_as(r.asset_id, "stage_visual", "GrPs.dat") && installed_count() == stages_before + 2 + 5,
        "Stages: a Pokemon Stadium skin with its four forms installs all five");

  // 7. The site's hash not required (the rollout default while most files have none): a card with no
  // site hash installs as it did in 0.1.1, by either route; a hash the card does have is still
  // enforced, and so are the kind rules and the size cap.
  mb::set_require_site_hash_for_test(false);
  {
    const auto falco = costume_dat("PlyFalco5K", 80), falco2 = costume_dat("PlyFalco5KRe", 81);
    const mb::CardKind falco_card = costume_card("PlFc");
    server.route("/dl/52-1", {200, "", falco});
    r = mb::install_file(52, 1, base + "/dl/52-1", "PlFcNr.dat", "Falco", "", -1, falco_card);
    CHECK(r.ok && !r.unlisted && installed_as(r.asset_id, "character_costume", "PlFcNr.dat"),
          "hash not required: a card with no site hash installs (download route)");
    server.route(export_route(52, 2), {200, "", stored_zip({{"PlFcReMod.dat", falco2}})});
    r = mb::install_export(52, 2, "", "PlFcRe.dat", "Falco red", "", falco_card);
    CHECK(r.ok && !r.unlisted && installed_as(r.asset_id, "character_costume", "PlFcRe.dat"),
          "hash not required: a card with no site hash installs (export route)");
    const auto bf2 = stage_dat(82);
    server.route("/dl/52-3", {200, "", bf2});
    r = mb::install_file(52, 3, base + "/dl/52-3", "GrNBa.dat", "Stage", "", -1, stage_card("GrNBa.dat"));
    CHECK(r.ok && installed_as(r.asset_id, "stage_visual", "GrNBa.dat"), "hash not required: a stage card with no site hash installs");
    now = installed_count();
    const auto falco3 = costume_dat("PlyFalco5KBu", 83);
    server.route("/dl/52-4", {200, "", falco3});
    r = mb::install_file(52, 4, base + "/dl/52-4", "PlFcBu.dat", "Falco", sha(random_bytes(40, 84)), -1, falco_card);
    CHECK(!r.ok && r.mismatch && installed_count() == now, "hash not required: a hash the card does list is enforced (download route)");
    server.route(export_route(52, 5), {200, "", stored_zip({{"PlFcBuMod.dat", falco3}})});
    r = mb::install_export(52, 5, "", "PlFcBu.dat", "Falco", sha(random_bytes(40, 85)), falco_card);
    CHECK(!r.ok && r.mismatch && installed_count() == now, "hash not required: a hash the card does list is enforced (export route)");
    server.route("/dl/52-6", {200, "", stage_dat(86)});
    r = mb::install_file(52, 6, base + "/dl/52-6", "PlFcBu.dat", "Falco", "", -1, falco_card);
    CHECK(!r.ok && r.wrong_kind && installed_count() == now, "hash not required: a stage file from Characters is refused all the same");
    server.route(export_route(52, 7), {200, "", stored_zip({{"PlFcBuMod.dat", falco3}, {"falco.ssm", random_bytes(900, 87)}})});
    r = mb::install_export(52, 7, "", "PlFcBu.dat", "Falco", "", falco_card);
    CHECK(r.ok && !r.voice && r.voice_note == "sound bank damaged" && installed_as(r.asset_id, "character_costume", "PlFcBu.dat"),
          "hash not required: an archive with a bank that is none installs the skin without a voice all the same");
  }
  CHECK(mb::kRequireSiteHash == false && !mb::require_site_hash(), "the rollout default: the site's hash is not required yet");
  mb::set_require_site_hash_for_test(mb::kRequireSiteHash);
  std::error_code cleanup_error;
  fs::remove_all(profile, cleanup_error);
}

// --listing: the validation rule for an opponent's skin. The opponent names a file by (mod, file,
// SHA-256); it is taken only when the site lists that same SHA-256 for that mod and file.
void listing_cases(StandIn& server, const std::string& base, const fs::path& cache) {
  // Cases a to f: with the site's hash required (mod_browser.h kRequireSiteHash on). Case g: with it
  // not required, what changes and what does not.
  host::mod_browser::set_require_site_hash_for_test(true);
  const auto plant = [&](const std::vector<uint8_t>& bytes) {   // the file as an earlier run would have kept it
    std::error_code ec;
    fs::create_directories(cache, ec);
    std::ofstream out(cache / fs::u8path(sha(bytes) + ".skin"), std::ios::binary | std::ios::trunc);
    out.write((const char*)bytes.data(), (std::streamsize)bytes.size());
  };

  // a. The site lists no SHA-256 for the file: refused after the one read of the post; the file's
  // download is never asked for, and nothing is kept.
  const auto dat30 = random_bytes(30 * 1024, 301);
  server.route("/api/public/v1/mods/30", {200, "", post_json(30, 1, "", base + "/dl/30-1")});
  server.route("/dl/30-1?view=1", {200, "", dat30});
  int before = server.hits();
  auto r = host::skins::fetch_skin(30, 1, sha(dat30));
  std::printf("     reason: %s\n", r.reason.c_str());
  CHECK(!r.ok && r.reason.find("lists no SHA-256") != std::string::npos && server.hits() - before == 1 &&
            !server.saw("/dl/30-1?view=1") && !fs::exists(cache / fs::u8path(sha(dat30) + ".skin")),
        "no site hash: refused, the file is not downloaded");
  // ... also when an earlier run kept those very bytes: the cache does not stand in for the site's listing.
  plant(dat30);
  r = host::skins::fetch_skin(30, 1, sha(dat30));
  CHECK(!r.ok && !r.from_cache && r.reason.find("lists no SHA-256") != std::string::npos,
        "no site hash: a cached copy is refused too");
  // ... and taken once the site lists the hash (a file with no hash is asked about again).
  server.route("/api/public/v1/mods/30", {200, "", post_json(30, 1, sha(dat30), base + "/dl/30-1")});
  r = host::skins::fetch_skin(30, 1, sha(dat30));
  CHECK(r.ok && r.bytes == dat30, "the site lists the hash now: taken");

  // b. The site lists another SHA-256 than the one the opponent sent: refused after the one read of
  // the post, with no download, although the site would serve the opponent's bytes.
  const auto site31 = random_bytes(20 * 1024, 311), peer31 = random_bytes(20 * 1024, 312);
  server.route("/api/public/v1/mods/31", {200, "", post_json(31, 1, sha(site31), base + "/dl/31-1")});
  server.route("/dl/31-1?view=1", {200, "", peer31});
  before = server.hits();
  r = host::skins::fetch_skin(31, 1, sha(peer31));
  std::printf("     reason: %s\n", r.reason.c_str());
  CHECK(!r.ok && r.reason.find("not the one SSBM Nucleus lists") != std::string::npos && server.hits() - before == 1 &&
            !server.saw("/dl/31-1?view=1") && !fs::exists(cache / fs::u8path(sha(peer31) + ".skin")),
        "site hash differs from the opponent's: refused, nothing downloaded");
  // ... the answer is kept for the run: asked again, the same refusal with no request at all.
  plant(peer31);
  before = server.hits();
  r = host::skins::fetch_skin(31, 1, sha(peer31));
  CHECK(!r.ok && !r.from_cache && server.hits() == before, "site hash differs: refused again without a request, cached copy or not");
  // ... while the file the site does list is taken from the same post.
  server.route("/dl/31-1?view=1", {200, "", site31});
  before = server.hits();
  r = host::skins::fetch_skin(31, 1, sha(site31));
  CHECK(r.ok && r.bytes == site31 && server.hits() - before == 1, "the listed hash: taken, the post not read a second time");

  // c. The listing cannot be read: an error status, an answer that is no post, a post without the
  // file. Each refused, cached copy or not.
  const auto dat32 = random_bytes(10 * 1024, 321);
  plant(dat32);
  server.route("/api/public/v1/mods/32", {500, "", {}});
  r = host::skins::fetch_skin(32, 1, sha(dat32));
  std::printf("     reason: %s\n", r.reason.c_str());
  CHECK(!r.ok && !r.from_cache && r.reason.find("could not be read") != std::string::npos, "lookup fails (HTTP 500): refused");
  const std::string not_a_post = "{\"error\":\"busy\"}";
  server.route("/api/public/v1/mods/33", {200, "", std::vector<uint8_t>(not_a_post.begin(), not_a_post.end())});
  r = host::skins::fetch_skin(33, 1, sha(dat32));
  CHECK(!r.ok && !r.from_cache && r.reason.find("could not be read") != std::string::npos, "lookup fails (not a post): refused");
  server.route("/api/public/v1/mods/34", {200, "", post_json(34, 2, sha(dat32), base + "/dl/34-2")});
  r = host::skins::fetch_skin(34, 1, sha(dat32));
  CHECK(!r.ok && !r.from_cache && r.reason.find("has no file 1") != std::string::npos, "the post has no such file: refused");
  // The other file of post_json's post has a download and no hash: refused as (a), by its own id.
  r = host::skins::fetch_skin(34, 102, sha(dat32));
  CHECK(!r.ok && r.reason.find("lists no SHA-256") != std::string::npos, "a sibling file with no site hash: refused");

  // d. A listed hash that is not 64 hex digits (here cut short) is no listing.
  std::string upper = sha(dat32);
  for (auto& c : upper) c = (char)toupper((unsigned char)c);
  server.route("/api/public/v1/mods/35", {200, "", post_json(35, 1, upper.substr(0, 60), base + "/dl/35-1")});
  r = host::skins::fetch_skin(35, 1, sha(dat32));
  CHECK(!r.ok && r.reason.find("lists no SHA-256") != std::string::npos, "a malformed site hash: no listing, refused");

  // e. A new run (nothing remembered): a kept file is used only after the site is asked, one request.
  const auto dat36 = random_bytes(15 * 1024, 361);
  server.route("/api/public/v1/mods/36", {200, "", post_json(36, 1, sha(dat36), base + "/dl/36-1")});
  server.route("/dl/36-1?view=1", {200, "", dat36});
  r = host::skins::fetch_skin(36, 1, sha(dat36));
  host::skins::forget_site_listings();
  before = server.hits();
  r = host::skins::fetch_skin(36, 1, sha(dat36));
  CHECK(r.ok && r.from_cache && server.hits() - before == 1 && server.last() == "/api/public/v1/mods/36",
        "a new run: the site asked once (the post, no download), then the kept file");
  before = server.hits();
  r = host::skins::fetch_skin(36, 1, sha(dat36));
  CHECK(r.ok && r.from_cache && server.hits() == before, "...: after that, no request for the rest of the run");
  // ... and with the site gone in a new run, the kept file is refused: no listing, no skin.
  host::skins::forget_site_listings();
  server.route("/api/public/v1/mods/36", {0, "", {}});
  r = host::skins::fetch_skin(36, 1, sha(dat36));
  server.route("/api/public/v1/mods/36", {200, "", post_json(36, 1, sha(dat36), base + "/dl/36-1")});
  CHECK(!r.ok && !r.from_cache && r.reason.find("could not be read") != std::string::npos,
        "a new run with the site unreachable: the kept file is refused");

  // f. site_listing itself: the three answers.
  host::skins::SiteListing listing;
  std::string why;
  CHECK(host::skins::site_listing(36, 1, &listing, &why) == host::skins::Listed::kHash && listing.sha256 == sha(dat36) &&
            listing.download_url == base + "/dl/36-1",
        "site_listing: the hash and the download address the post gives");
  CHECK(host::skins::site_listing(34, 102, &listing, &why) == host::skins::Listed::kNoHash && listing.sha256.empty(),
        "site_listing: a file with no hash");
  CHECK(host::skins::site_listing(34, 9, &listing, &why) == host::skins::Listed::kNoFile, "site_listing: no such file");
  CHECK(host::skins::site_listing(32, 1, &listing, &why) == host::skins::Listed::kFailed, "site_listing: the post cannot be read");

  // g. The site's hash not required (the rollout default while most files have none): a file the
  // site lists no hash for is taken on the opponent's hash alone, as 0.1.1 took it; a hash the site
  // does list is enforced all the same.
  host::mod_browser::set_require_site_hash_for_test(false);
  host::skins::forget_site_listings();
  const auto dat37 = random_bytes(12 * 1024, 371);
  server.route("/api/public/v1/mods/37", {200, "", post_json(37, 1, "", base + "/dl/37-1")});
  server.route("/dl/37-1?view=1", {200, "", dat37});
  before = server.hits();
  r = host::skins::fetch_skin(37, 1, sha(dat37));
  std::printf("     reason: %s\n", r.reason.c_str());
  CHECK(r.ok && r.bytes == dat37 && server.hits() - before == 2, "hash not required, none listed: taken on the opponent's hash (the post, the file)");
  r = host::skins::fetch_skin(37, 1, sha(random_bytes(99, 372)));
  CHECK(!r.ok && r.reason.find("SHA-256 differs") != std::string::npos, "hash not required, none listed: the download must still be the file the opponent named");
  server.route("/api/public/v1/mods/38", {200, "", post_json(38, 1, sha(site31), base + "/dl/38-1")});
  server.route("/dl/38-1?view=1", {200, "", peer31});
  before = server.hits();
  r = host::skins::fetch_skin(38, 1, sha(peer31));   // (peer31 is in the cache from case b)
  CHECK(!r.ok && !r.from_cache && r.reason.find("not the one SSBM Nucleus lists") != std::string::npos && server.hits() - before == 1,
        "hash not required, another hash listed: refused all the same, cached copy or not");
  // The listing cannot be read: a kept copy is still used, as 0.1.1 used it; with none kept, nothing can be fetched.
  r = host::skins::fetch_skin(32, 1, sha(dat32));   // (the post answers 500; dat32 was planted in case c)
  CHECK(r.ok && r.from_cache, "hash not required, the listing cannot be read: a kept copy is used");
  r = host::skins::fetch_skin(32, 1, sha(random_bytes(50, 373)));
  CHECK(!r.ok && r.reason.find("could not be read") != std::string::npos, "hash not required, the listing cannot be read, nothing kept: refused");
  host::mod_browser::set_require_site_hash_for_test(true);
  r = host::skins::fetch_skin(37, 1, sha(dat37));
  CHECK(!r.ok && r.reason.find("lists no SHA-256") != std::string::npos, "hash required again: the same file with no listed hash is refused, kept copy or not");
  host::mod_browser::set_require_site_hash_for_test(host::mod_browser::kRequireSiteHash);
}
}  // namespace

int main(int argc, char** argv) {
  const bool view_only = argc > 1 && std::string(argv[1]) == "--view";
  const bool listing_only = argc > 1 && std::string(argv[1]) == "--listing";
  const bool install_only = argc > 1 && std::string(argv[1]) == "--install";
  const bool voice_only = argc > 1 && std::string(argv[1]) == "--voice";
  // A public build never reads the stand-in's address (public_build.h): every fetch here would ask the
  // real site, so the test is skipped (77) there.
  if (host::public_build::kOn) { std::printf("SKIP public build: no stand-in for the site\n"); return 77; }
  host::test_env::automated = true;   // the stand-in API is honoured only in automated runs
  StandIn server;
  if (!server.start()) { std::printf("FAIL no loopback port in 42050-42069\n"); return 1; }
  const int port = server.port();
  set_api(port);
  const std::string base = "http://127.0.0.1:" + std::to_string(port);
  std::printf("stand-in on %s\n", base.c_str());

  const fs::path cache = fs::temp_directory_path() / ("mu_skin_fetch_test_" + std::to_string(GetCurrentProcessId()));
  std::error_code ec;
  fs::remove_all(cache, ec);
  // Other stand-in processes can reuse the same card IDs. Give each its own download staging area.
  fs::create_directories(cache, ec);
#ifdef _WIN32
  const bool cache_set = SetEnvironmentVariableW(L"TMP", cache.c_str());
#else
  const bool cache_set = setenv("TMPDIR", cache.c_str(), 1) == 0;
#endif
  if (ec || !cache_set) {
    std::printf("FAIL could not create isolated download staging\n");
    return 1;
  }
  host::skins::set_cache_folder(cache.u8string());

  if (view_only || listing_only || install_only || voice_only) {
    if (view_only) view_cases(server, base, cache);
    else if (listing_only) listing_cases(server, base, cache);
    else if (voice_only) { voice_cases(server, base, cache); voice_install_cases(server, cache / "profile"); }
    else install_cases(server, base, cache);
    server.stop();
    fs::remove_all(cache, ec);
    std::printf("%s (%d failures)\n", g_failures ? "FAILED" : "PASSED", g_failures);
    return g_failures ? 1 : 0;
  }

  const auto skin = random_bytes(300 * 1024, 1);
  // The post names the file's own download, which redirects once to the media host, as the site does.
  // An opponent's skin asks for it with the view marker (download_view_address): the route answers
  // only "<download_url>?view=1" (this one has no query), so every fetch below that passes sent it.
  server.route("/api/public/v1/mods/7", {200, "", post_json(7, 3, sha(skin), base + "/dl/7-3")});
  server.route("/dl/7-3?view=1", {302, base + "/media/7-3.dat", {}});
  server.route("/media/7-3.dat", {200, "", skin});

  CHECK(host::skins::post_url(7) == base + "/api/public/v1/mods/7", "the post's address is the API's own");

  // 1. A good fetch.
  int before = server.hits();
  auto r = host::skins::fetch_skin(7, 3, sha(skin));
  CHECK(r.ok && !r.from_cache && r.bytes == skin, "good fetch: ok, the bytes as served");
  CHECK(server.hits() - before == 3 && server.saw("/dl/7-3?view=1") && !server.saw("/dl/7-3"),
        "good fetch: the post, then its download_url with ?view=1 and the one redirect");
  CHECK(r.ok && fs::path(fs::u8path(r.path)).filename() == fs::u8path(sha(skin) + ".skin"), "kept under its hash");
  CHECK(files_in(cache, ".part") == 0, "no partial file left");

  // 2. The cache.
  before = server.hits();
  r = host::skins::fetch_skin(7, 3, sha(skin));
  CHECK(r.ok && r.from_cache && r.bytes == skin && server.hits() == before, "second fetch: from the cache, no request");
  {
    std::ofstream damage(cache / fs::u8path(sha(skin) + ".skin"), std::ios::binary | std::ios::trunc);
    damage << "not the skin";
  }
  r = host::skins::fetch_skin(7, 3, sha(skin));
  CHECK(r.ok && !r.from_cache && r.bytes == skin && server.hits() > before, "damaged cached file: fetched again");

  // 3. A hash that differs.
  const auto other = random_bytes(1000, 2);
  server.route("/api/public/v1/mods/8", {200, "", post_json(8, 1, sha(other), base + "/media/8-1.dat")});
  server.route("/media/8-1.dat?view=1", {200, "", random_bytes(5000, 3)});
  r = host::skins::fetch_skin(8, 1, sha(other));
  CHECK(!r.ok && r.reason.find("SHA-256 differs") != std::string::npos, "hash mismatch refused");
  CHECK(!fs::exists(cache / fs::u8path(sha(other) + ".skin")) && files_in(cache, ".part") == 0, "hash mismatch: nothing kept");
  std::printf("     reason: %s\n", r.reason.c_str());

  // 4. The size cap: one byte past 8 MB refused, exactly 8 MB taken.
  const auto big = random_bytes((size_t)host::skins::kMaxSkinBytes + 1, 4);
  server.route("/api/public/v1/mods/9", {200, "", post_json(9, 1, sha(big), base + "/media/9-1.dat")});
  server.route("/media/9-1.dat?view=1", {200, "", big});
  r = host::skins::fetch_skin(9, 1, sha(big));
  CHECK(!r.ok && r.reason.find("larger than 8 MB") != std::string::npos, "8 MB + 1 byte refused");
  CHECK(!fs::exists(cache / fs::u8path(sha(big) + ".skin")) && files_in(cache, ".part") == 0, "oversize: nothing kept");
  std::printf("     reason: %s\n", r.reason.c_str());
  const std::vector<uint8_t> exact(big.begin(), big.end() - 1);
  server.route("/api/public/v1/mods/19", {200, "", post_json(19, 2, sha(exact), base + "/media/9-2.dat")});
  server.route("/media/9-2.dat?view=1", {200, "", exact});
  r = host::skins::fetch_skin(19, 2, sha(exact));
  CHECK(r.ok && r.bytes.size() == host::skins::kMaxSkinBytes, "exactly 8 MB taken");

  // 5. Not on the server: the post is gone, or it has no such file.
  r = host::skins::fetch_skin(10, 1, sha(random_bytes(10, 5)));
  CHECK(!r.ok && r.reason.find("no longer offers") != std::string::npos, "missing post refused");
  std::printf("     reason: %s\n", r.reason.c_str());
  r = host::skins::fetch_skin(7, 4, sha(random_bytes(10, 5)));
  CHECK(!r.ok && r.reason.find("has no file 4") != std::string::npos, "a file the post does not have refused");
  std::printf("     reason: %s\n", r.reason.c_str());

  // 5b. A file with no download of its own: the site's export of exactly that file, a zip holding the
  // DAT (named by its hash) and its pictures; the DAT is what is taken and kept.
  {
    const auto dat = random_bytes(40 * 1024, 21), csp = random_bytes(900, 22);
    const auto zip = stored_zip({{"csp.png", csp}, {"PlMrNrSkin.dat", dat}, {"stc.png", random_bytes(100, 23)}});
    server.route("/api/public/v1/mods/13", {200, "", post_json(13, 1, sha(dat), "")});
    server.route("/api/posts/13/export-nucleus/1?view=1", {200, "", zip});   // a view, not a download
    before = server.hits();
    r = host::skins::fetch_skin(13, 1, sha(dat));
    std::printf("     reason: %s (%d requests)\n", r.reason.c_str(), server.hits() - before);
    CHECK(r.ok && r.bytes == dat && server.hits() - before == 2, "export route: the DAT of that hash taken out of the export");
    CHECK(fs::exists(cache / fs::u8path(sha(dat) + ".skin")) && files_in(cache, ".part") == 0 && files_in(cache, ".zip") == 0,
          "export route: the DAT kept, the zip gone");
    r = host::skins::fetch_skin(13, 1, sha(dat));
    CHECK(r.ok && r.from_cache && r.bytes == dat, "export route: then from the cache");
    // The same export with no DAT of the hash sent: refused, nothing kept.
    const auto wanted = random_bytes(500, 24);
    server.route("/api/public/v1/mods/14", {200, "", post_json(14, 1, sha(wanted), "")});
    server.route("/api/posts/14/export-nucleus/1?view=1", {200, "", zip});   // a view, not a download
    r = host::skins::fetch_skin(14, 1, sha(wanted));
    CHECK(!r.ok && r.reason.find("no file of that hash") != std::string::npos && files_in(cache, ".part") == 0 &&
              !fs::exists(cache / fs::u8path(sha(wanted) + ".skin")),
          "export route: no DAT of that hash refused");
    std::printf("     reason: %s\n", r.reason.c_str());
    // An export_url that is not this card's export on the site: refused without a download.
    server.route("/api/public/v1/mods/15", {200, "", post_json(15, 1, sha(random_bytes(77, 25)), "", base + "/api/posts/99/export-nucleus/1")});
    before = server.hits();
    r = host::skins::fetch_skin(15, 1, sha(random_bytes(77, 25)));
    CHECK(!r.ok && r.reason.find("refused export address") != std::string::npos && server.hits() - before == 1,
          "an export address of another card refused");
    // The export is asked for as a view (kViewQuery: the site serves it without counting a download of
    // the post); the routes above answer only "<route>?view=1", so the fetches above sent it. An install
    // from the Mods menu asks for the bare route, and is refused an address with the view parameter.
    {
      std::string why;
      const std::string install = host::mod_browser::export_url(13, 1);
      const std::string opponent = host::skins::export_view_address(13, 1, "", &why);
      std::printf("     opponent's skin from %s; an install from %s\n", opponent.c_str(), install.c_str());
      CHECK(opponent == install + "?view=1", "an opponent's skin: the export address with ?view=1");
      CHECK(install.find("view=") == std::string::npos, "an install: the export address without the view parameter");
      const std::string site = "https://ssbmnucleus.net/api/posts/13/export-nucleus/1";
      CHECK(host::skins::export_view_address(13, 1, site, &why) == site + "?view=1" &&
                host::skins::export_view_address(13, 1, site + "?view=1", &why) == site + "?view=1" &&
                host::skins::export_view_address(13, 1, install + "?view=1", &why) == opponent,
            "the card's own export_url, bare or with ?view=1: taken once, with ?view=1");
      CHECK(host::skins::export_view_address(13, 1, site + "?view=1&x=2", &why).empty() &&
                host::skins::export_view_address(13, 1, site + "?download=1", &why).empty() &&
                host::skins::export_view_address(13, 1, site + "?view=1?view=1", &why).empty() &&
                host::skins::export_view_address(13, 1, "https://ssbmnucleus.net/api/posts/13/export-nucleus/2?view=1", &why).empty() &&
                host::skins::export_view_address(13, 1, "https://elsewhere.example/api/posts/13/export-nucleus/1?view=1", &why).empty(),
            "any other address or parameter refused");
      before = server.hits();
      host::mod_browser::CardKind mario;
      mario.fighter = "PlMr";
      const auto refused = host::mod_browser::install_export(13, 1, opponent, "PlMrNrSkin.dat", "t", sha(dat), mario);
      CHECK(!refused.ok && refused.message == "Not an SSBM Nucleus link." && server.hits() == before, "an install is refused the view address, nothing asked");
    }
  }

  // 5c. An export whose files are named in a legacy code page (CP437 0x82, not UTF-8), as old zip tools
  // write them: the DAT of the hash is still found, and nothing throws (a UTF-8 path conversion of such
  // a name threw on the fetch worker, which ended the game; the review of 2026-11-24).
  {
    const auto dat = random_bytes(30 * 1024, 31);
    const auto zip = stored_zip({{"Caf\x82 skin/csp \x82t\x82.png", random_bytes(700, 32)}, {"Caf\x82 skin/PlMrNr \x82.dat", dat}});
    server.route("/api/public/v1/mods/16", {200, "", post_json(16, 1, sha(dat), "")});
    server.route("/api/posts/16/export-nucleus/1?view=1", {200, "", zip});   // a view, not a download
    bool threw = false;
    try {
      r = host::skins::fetch_skin(16, 1, sha(dat));
    } catch (...) {
      threw = true;
    }
    CHECK(!threw && r.ok && r.bytes == dat, "legacy-encoded names in the export: the DAT of that hash taken, nothing thrown");
    threw = false;
    try {
      server.route("/api/public/v1/mods/26", {200, "", post_json(26, 1, sha(random_bytes(10, 33)), "")});
      server.route("/api/posts/26/export-nucleus/1?view=1", {200, "", zip});
      r = host::skins::fetch_skin(26, 1, sha(random_bytes(10, 33)));
    } catch (...) {
      threw = true;
    }
    CHECK(!threw && !r.ok, "legacy-encoded names, no DAT of that hash: refused, nothing thrown");
  }

  // 5d. The view marker on a card's own download_url (download_view_address; no request): after the
  // route's query, or as the query; once; before a fragment; any other view refused.
  {
    std::string why;
    const std::string api = "https://ssbmnucleus.net/api/public/v1/mods/13/download?file=1";
    const std::string media = "https://cdn.ssbmnucleus.net/files/13-1.dat";
    CHECK(host::skins::download_view_address(api, &why) == api + "&view=1", "the API's download route: &view=1 after its query");
    CHECK(host::skins::download_view_address(media, &why) == media + "?view=1", "an address with no query: ?view=1");
    CHECK(host::skins::download_view_address(api + "&view=1", &why) == api + "&view=1" &&
              host::skins::download_view_address(media + "?view=1", &why) == media + "?view=1",
          "an address with the marker already: taken as it is, not twice");
    CHECK(host::skins::download_view_address(media + "#top", &why) == media + "?view=1#top", "the marker goes before a fragment");
    CHECK(host::skins::download_view_address(api + "&view=0", &why).empty() && host::skins::download_view_address(api + "&view", &why).empty() &&
              host::skins::download_view_address(media + "?view=2", &why).empty() && host::skins::download_view_address("", &why).empty(),
          "another view parameter (or no address) refused");
  }

  // 6. A redirect off the allowed host: to a second stand-in on another loopback address (127.0.0.2),
  // which answers, so the refusal is the host rule's and nothing leaves this computer.
  const auto elsewhere = random_bytes(2000, 6);
  StandIn other_host;
  if (other_host.start("127.0.0.2", 42060, 42070)) {
    other_host.route("/media/x", {200, "", elsewhere});
    server.route("/api/public/v1/mods/11", {200, "", post_json(11, 1, sha(elsewhere), base + "/dl/11-1")});
    server.route("/dl/11-1?view=1", {302, "http://127.0.0.2:" + std::to_string(other_host.port()) + "/media/x", {}});
    r = host::skins::fetch_skin(11, 1, sha(elsewhere));
    CHECK(!r.ok && r.reason.find("left SSBM Nucleus") != std::string::npos && files_in(cache, ".part") == 0 &&
              !fs::exists(cache / fs::u8path(sha(elsewhere) + ".skin")),
          "redirect off the allowed host refused (the other host answered)");
    std::printf("     reason: %s (other host hits %d)\n", r.reason.c_str(), other_host.hits());
    other_host.stop();
  } else {
    std::printf("FAIL could not bind 127.0.0.2 for the redirect case\n");
    ++g_failures;
  }

  // 7. Bad ids or hash: refused before any request.
  before = server.hits();
  CHECK(!host::skins::fetch_skin(0, 1, sha(skin)).ok, "mod id 0 refused");
  CHECK(!host::skins::fetch_skin(7, 0, sha(skin)).ok, "file id 0 refused");
  std::string upper = sha(random_bytes(10, 7));
  for (auto& c : upper) c = (char)toupper((unsigned char)c);
  CHECK(!host::skins::fetch_skin(7, 3, upper).ok, "upper-case hash refused");
  CHECK(!host::skins::fetch_skin(7, 3, "abc").ok, "short hash refused");
  CHECK(server.hits() == before, "no request for a bad id or hash");

  // 7b. The skin's own stock icon: the card's stock_url on the same post, kept beside the skin under
  // the skin's hash.
  const auto skin_sha = [](uint32_t seed) { return sha(random_bytes(64, 1000 + seed)); };
  {
    const auto icon = png(24, 24);
    // A skin fetched now: its post, read for the download, already gave its stock icon's address, so
    // the icon costs one request (the picture), not a second read of the post.
    const auto dat = random_bytes(20 * 1024, 39);
    server.route("/api/public/v1/mods/39", {200, "", post_with_stock(39, {{3901, "PlMrNr.dat", base + "/media/39.png", sha(dat),
                                                                           base + "/media/39.dat"}})});
    server.route("/media/39.dat?view=1", {200, "", dat});
    server.route("/media/39.png", {200, "", png(32, 32, 120)});
    r = host::skins::fetch_skin(39, 3901, sha(dat));
    before = server.hits();
    auto s = host::skins::fetch_stock_icon(39, 3901, sha(dat));
    CHECK(r.ok && s.ok && server.hits() - before == 1, "skin then its stock icon: the post read once, then only the picture");
    server.route("/api/public/v1/mods/40", {200, "", post_with_stock(40, {{4001, "PlCaNrMod.dat", base + "/media/40-stock.png"}})});
    server.route("/media/40-stock.png", {200, "", icon});
    before = server.hits();
    s = host::skins::fetch_stock_icon(40, 4001, skin_sha(1));
    std::printf("     reason: %s\n", s.reason.c_str());
    CHECK(s.ok && !s.none && !s.from_cache && server.hits() - before == 2, "good stock icon: the post, then the picture");
    CHECK(s.ok && fs::path(fs::u8path(s.path)).filename() == fs::u8path(skin_sha(1) + ".stock.png") &&
              files_in(cache, ".part") == 0,
          "good stock icon: kept beside the skin under the skin's hash");
    const auto texture = host::roster::console_picture(s.path, 24, 24);
    CHECK(texture.size() == 24 * 24 * 4, "good stock icon: the HUD's 24x24 console texture");
    before = server.hits();
    s = host::skins::fetch_stock_icon(40, 4001, skin_sha(1));
    CHECK(s.ok && s.from_cache && server.hits() == before, "good stock icon: then from the cache, no request");
    // A damaged cached icon is asked for again.
    {
      std::ofstream damage(cache / fs::u8path(skin_sha(1) + ".stock.png"), std::ios::binary | std::ios::trunc);
      damage << "not a picture";
    }
    before = server.hits();
    s = host::skins::fetch_stock_icon(40, 4001, skin_sha(1));
    CHECK(s.ok && !s.from_cache && server.hits() - before == 1, "damaged cached stock icon: fetched again (the post known)");

    // A larger icon (the site's are often 32 or 64 a side) is taken and resampled for the HUD.
    server.route("/api/public/v1/mods/41", {200, "", post_with_stock(41, {{4101, "PlMrNr.dat", base + "/media/41.png?v=2"}})});
    server.route("/media/41.png?v=2", {200, "", png(64, 64, 30)});
    s = host::skins::fetch_stock_icon(41, 4101, skin_sha(2));
    CHECK(s.ok && host::roster::console_picture(s.path, 24, 24).size() == 24 * 24 * 4, "64x64 stock icon taken, made 24x24");

    // No icon of its own: none, kept, and the post is not read again.
    server.route("/api/public/v1/mods/42", {200, "", post_with_stock(42, {{4201, "PlFxNr.dat", ""}})});
    before = server.hits();
    s = host::skins::fetch_stock_icon(42, 4201, skin_sha(3));
    std::printf("     reason: %s\n", s.reason.c_str());
    CHECK(!s.ok && s.none && server.hits() - before == 1 && fs::exists(cache / fs::u8path(skin_sha(3) + ".nostock")),
          "missing stock icon: none (the retail icon), kept as such");
    before = server.hits();
    s = host::skins::fetch_stock_icon(42, 4201, skin_sha(3));
    CHECK(!s.ok && s.none && s.from_cache && server.hits() == before, "missing stock icon: then from the cache, no request");

    // A WebP address: not a picture the reader takes, no request for it.
    server.route("/api/public/v1/mods/43", {200, "", post_with_stock(43, {{4301, "PlFxNr.dat", base + "/media/43.webp"}})});
    before = server.hits();
    s = host::skins::fetch_stock_icon(43, 4301, skin_sha(4));
    CHECK(!s.ok && s.none && server.hits() - before == 1, "a WebP stock icon address: none, not fetched");

    // The same icon address as another file of the post (a pack sharing one picture): not this file's
    // for sure, so none, as the mod browser installs it. Nana's file (Popo's partner) is no sibling.
    // (One post for both: read once.)
    server.route("/api/public/v1/mods/44", {200, "", post_with_stock(44, {{4401, "Pack/PlFxNr.dat", base + "/media/44.png"},
                                                                          {4402, "Pack/PlFxGr.dat", base + "/media/44.png"},
                                                                          {4501, "PlPpNr.dat", base + "/media/45.png"},
                                                                          {4502, "PlNnNr.dat", base + "/media/45.png"}})});
    server.route("/media/44.png", {200, "", png(24, 24, 90)});
    server.route("/media/45.png", {200, "", png(24, 24, 60)});
    s = host::skins::fetch_stock_icon(44, 4401, skin_sha(5));
    std::printf("     reason: %s\n", s.reason.c_str());
    CHECK(!s.ok && s.none && s.reason.find("another file") != std::string::npos, "a stock icon another file shares: none");
    s = host::skins::fetch_stock_icon(44, 4501, skin_sha(6));
    CHECK(s.ok, "Popo's stock icon shared with Nana's file: taken");

    // Refused pictures: kept as none (the same bytes would be refused again), nothing else kept. One
    // post, a file each.
    const struct { int file; std::vector<uint8_t> body; const char* what; const char* reason; } refused[] = {
        {4601, random_bytes((size_t)host::skins::kMaxStockBytes + 1, 41), "past 4 MB", "larger than 4 MB"},
        {4602, png(2048, 1), "2048 pixels wide", "more than 1024 a side"},
        {4603, random_bytes(3000, 42), "not a PNG", "not a PNG"},
        {4604, std::vector<uint8_t>(icon.begin(), icon.begin() + (std::ptrdiff_t)(icon.size() * 2 / 3)), "a cut PNG", "does not decode"},
        {4605, {0xFF, 0xD8, 0xFF, 0xE0, 0, 0x10, 'J', 'F', 'I', 'F', 0}, "a JPEG", "not a PNG"},
    };
    std::vector<PostFile> refused_files;
    for (const auto& c : refused) {
      const std::string media = "/media/" + std::to_string(c.file) + ".png";
      refused_files.push_back({c.file, "PlFx" + std::to_string(c.file) + ".dat", base + media});
      server.route(media, {200, "", c.body});
    }
    server.route("/api/public/v1/mods/46", {200, "", post_with_stock(46, refused_files)});
    for (const auto& c : refused) {
      s = host::skins::fetch_stock_icon(46, (uint32_t)c.file, skin_sha((uint32_t)c.file));
      std::printf("     %s: %s\n", c.what, s.reason.c_str());
      CHECK(!s.ok && s.none && s.reason.find(c.reason) != std::string::npos &&
                !fs::exists(cache / fs::u8path(skin_sha((uint32_t)c.file) + ".stock.png")) && files_in(cache, ".part") == 0,
            (std::string("stock icon refused: ") + c.what).c_str());
    }

    // A post without that file: nothing kept (the request is tried again next time).
    s = host::skins::fetch_stock_icon(40, 4999, skin_sha(7));
    CHECK(!s.ok && !s.none && !fs::exists(cache / fs::u8path(skin_sha(7) + ".nostock")), "a file the post does not have: nothing kept");
    // Bad ids or hash: refused before any request.
    before = server.hits();
    CHECK(!host::skins::fetch_stock_icon(0, 4001, skin_sha(1)).ok && !host::skins::fetch_stock_icon(40, 4001, "abc").ok &&
              server.hits() == before,
          "stock icon: bad id or hash refused without a request");
  }

  // 8. The server down: a port in the range with nothing listening.
  server.route("/api/public/v1/mods/12", {0, "", {}});
  server.route("/api/public/v1/mods/60", {0, "", {}});
  // Two independent failed requests wait out their retry delay concurrently.
  auto missing_icon = std::async(std::launch::async, [&] {
    return host::skins::fetch_stock_icon(60, 6001, skin_sha(60));
  });
  const auto start = GetTickCount64();
  r = host::skins::fetch_skin(12, 1, sha(random_bytes(10, 8)));
  CHECK(!r.ok && r.reason.find("could not be reached") != std::string::npos, "server down refused");
  std::printf("     reason: %s (%llu ms)\n", r.reason.c_str(), (unsigned long long)(GetTickCount64() - start));
  // The cache still answers with the server down.
  r = host::skins::fetch_skin(7, 3, sha(skin));
  CHECK(r.ok && r.from_cache, "cached skin still served with the server down");
  {
    // A stock icon with the server down: nothing kept (asked for again next time); a cached one still served.
    const auto s = missing_icon.get();
    CHECK(!s.ok && !s.none && !fs::exists(cache / fs::u8path(skin_sha(60) + ".nostock")) &&
              !fs::exists(cache / fs::u8path(skin_sha(60) + ".stock.png")),
          "stock icon with the server down: refused, nothing kept");
    std::printf("     reason: %s\n", s.reason.c_str());
    CHECK(host::skins::fetch_stock_icon(40, 4001, skin_sha(1)).from_cache, "cached stock icon still served with the server down");
  }

  // 9. Outside an automated run the stand-in is not honoured (the real site would be asked, so this
  // only checks the address, it does not fetch).
  host::test_env::automated = false;
  CHECK(host::skins::post_url(7) == "https://ssbmnucleus.net/api/public/v1/mods/7", "not automated: the real API address");
  host::test_env::automated = true;

  server.stop();
  fs::remove_all(cache, ec);
  std::printf("%s (%d failures)\n", g_failures ? "FAILED" : "PASSED", g_failures);
  return g_failures ? 1 : 0;
}
