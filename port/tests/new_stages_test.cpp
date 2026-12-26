// New stages (host/new_stages.h): which retail stage a site file plays over (from its name), the checks a
// stage file passes before it is installed and served (a stage the game reads, the collision groups and
// lines its base's code needs, four starting points, the camera's limits, the blast zones), and the
// store's install, serve, icon, random setting and remove. Offline, no disc: the stage files are built here.
// SPDX-License-Identifier: GPL-3.0-or-later
#include <algorithm>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <initializer_list>
#include <iterator>
#include <string>
#include <vector>

#include "http_client.h"
#include "mods_menu.h"
#include "nlohmann/json.hpp"
#include "new_stages.h"

#if defined(_WIN32) && !defined(NUCLEUS_PUBLIC_BUILD)
#include "skin_fetch.h"
#include "site_standin.h"
#include "test_env.h"
#endif
#ifdef _WIN32
#include <windows.h>
#endif

namespace fs = std::filesystem;
namespace ns = host::new_stages;
namespace mm = host::mods_menu;
using nlohmann::json;

static int g_failures = 0;
static void check(bool ok, const char* what) {
  if (!ok) {
    std::printf("FAIL: %s\n", what);
    ++g_failures;
  }
}

static void put32(std::vector<uint8_t>& b, size_t at, uint32_t v) {
  b[at] = (uint8_t)(v >> 24); b[at + 1] = (uint8_t)(v >> 16); b[at + 2] = (uint8_t)(v >> 8); b[at + 3] = (uint8_t)v;
}

// A stage archive as the game reads one: coll_data with `lines` lines (two vertices) and `groups`
// collision groups, map_head with one point list holding `ids`, an empty model list, grGroundParam.
// `fill` marks the ground parameters so two files with the same shape differ.
static std::vector<uint8_t> stage(uint32_t lines, uint32_t groups, std::initializer_list<int> ids, uint8_t fill = 0) {
  const uint32_t coll = 0, verts = 0x30, line_at = verts + 16, joint_at = line_at + lines * 16;
  const uint32_t head = joint_at + groups * 0x28, list = head + 48, pairs = list + 12;
  const uint32_t param = pairs + (uint32_t)ids.size() * 4, data = param + 0x40;
  std::vector<uint32_t> relocs = {coll + 0, coll + 8, coll + 0x24, head + 0, head + 8, list + 4};
  const char* const names[] = {"coll_data", "grGroundParam", "map_head"};
  const uint32_t root_at[] = {coll, param, head};
  std::string strings;
  std::vector<uint32_t> name_at;
  for (const char* n : names) {
    name_at.push_back((uint32_t)strings.size());
    strings += n;
    strings += '\0';
  }
  const uint32_t size = 0x20 + data + (uint32_t)relocs.size() * 4 + 3 * 8 + (uint32_t)strings.size();
  std::vector<uint8_t> b(size, 0);
  put32(b, 0, size);
  put32(b, 4, data);
  put32(b, 8, (uint32_t)relocs.size());
  put32(b, 12, 3);
  auto d = [&](uint32_t at, uint32_t v) { put32(b, 0x20 + at, v); };
  d(coll + 0, verts);
  d(coll + 4, 2);
  d(coll + 8, line_at);
  d(coll + 0x0C, lines);
  d(coll + 0x24, joint_at);
  d(coll + 0x28, groups);
  for (uint32_t i = 0; i < lines; ++i) {
    d(line_at + i * 16, 0x00000001);   // vertex 0 to vertex 1
    d(line_at + i * 16 + 4, 0xFFFFFFFF);
    d(line_at + i * 16 + 8, 0xFFFFFFFF);
  }
  for (uint32_t g = 0; g < groups; ++g) d(joint_at + g * 0x28 + 0x24, 0x00000002);   // vertices 0..1
  d(head + 0, list);
  d(head + 4, 1);
  d(head + 8, list);   // the model list: none (count 0)
  d(list + 4, pairs);
  d(list + 8, (uint32_t)ids.size());
  uint32_t k = 0;
  for (const int id : ids) d(pairs + 4 * k++, (uint32_t)(uint16_t)id);
  for (uint32_t i = 0; i < 0x40; ++i) b[0x20 + param + i] = fill;
  const uint32_t table = 0x20 + data;
  for (size_t i = 0; i < relocs.size(); ++i) put32(b, table + i * 4, relocs[i]);
  const uint32_t roots = table + (uint32_t)relocs.size() * 4;
  for (int i = 0; i < 3; ++i) {
    put32(b, roots + i * 8, root_at[i]);
    put32(b, roots + i * 8 + 4, name_at[i]);
  }
  std::memcpy(&b[roots + 24], strings.data(), strings.size());
  return b;
}

static const std::initializer_list<int> kVersus = {0, 1, 2, 3, 148, 149, 150, 151};

// An 8x7 red PNG (the icon's picture).
static const uint8_t kRedPng[] = {
    0x89, 0x50, 0x4E, 0x47, 0x0D, 0x0A, 0x1A, 0x0A, 0x00, 0x00, 0x00, 0x0D, 0x49, 0x48, 0x44, 0x52, 0x00, 0x00, 0x00,
    0x08, 0x00, 0x00, 0x00, 0x07, 0x08, 0x02, 0x00, 0x00, 0x00, 0xBA, 0x3B, 0x9B, 0x09, 0x00, 0x00, 0x00, 0x12, 0x49,
    0x44, 0x41, 0x54, 0x78, 0x9C, 0x63, 0xFC, 0xCF, 0x80, 0x1D, 0x30, 0xE1, 0x10, 0x1F, 0x58, 0x09, 0x00, 0xB2, 0xCA,
    0x01, 0x0D, 0x12, 0xBC, 0x65, 0x1D, 0x00, 0x00, 0x00, 0x00, 0x49, 0x45, 0x4E, 0x44, 0xAE, 0x42, 0x60, 0x82};

static std::string read_file(const fs::path& path) {
  std::ifstream in(path, std::ios::binary);
  return {std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>()};
}

static std::string read_fixture(const fs::path& fixtures, const char* name) {
  return read_file(fixtures / (std::string("nucleus_custom_stages_") + name + ".json"));
}

static void test_card_rows(const std::string& first, const std::string& second) {
  constexpr size_t kHead = 152, kRow = 53;
  constexpr int kNewStages = 4;
  mm::set_offline_for_test(true);
  json without_previews = json::parse(first);
  for (auto& row : without_previews["data"]) {
    row["preview_url"] = nullptr;
    row["thumbnail_url"] = nullptr;
  }
  std::vector<uint8_t> reply;
  check(mm::load_browse_page_for_test(kNewStages, 0, without_previews.dump()), "parse recorded New Stages cards");
  mm::list(0, 60, reply);
  check(reply.size() == kHead + 10 * kRow && (reply[7] & 2) && std::string((const char*)&reply[56]) == "11 new stages",
        "first ten rows, with eleven in the catalog and a next page");
  if (reply.size() == kHead + 10 * kRow) {
    check(std::string((const char*)&reply[kHead + 5 * kRow]) == "Smashville - GrTCa" &&
          std::string((const char*)&reply[kHead + 6 * kRow]) == "Smashville - LightFog GrTCa" &&
          !mm::change(5, 5) && !mm::change(5, 6), "each file of the same post has a distinct card row");
  }
  mm::detail(1, reply);
  check(reply.size() > 149 && std::string((const char*)&reply[6]) == "Tower of Heaven" &&
        std::string((const char*)&reply[54]) == "Built on Sheik's Target Test" &&
        std::string((const char*)&reply[102]) == "by Cjag", "card title, explicit replacement and creator");
  check(mm::change(1) && mm::load_more_for_test(second), "read the recorded next cursor page");
  mm::list(0, 60, reply);
  check(reply.size() == kHead + 11 * kRow && !(reply[7] & 2) &&
        std::string((const char*)&reply[kHead + 10 * kRow]) == "Asgard - Rumble Arena", "append the eleventh row");
}

#if defined(_WIN32) && !defined(NUCLEUS_PUBLIC_BUILD)
static void test_card_downloads(const fs::path& dir, const fs::path& fixtures, const std::string& first) {
  using namespace std::chrono_literals;
  constexpr int kNewStages = 4;
  test_site::StandIn server;
  const bool started = server.start("127.0.0.1", 43980, 43990);
  check(started, "start the stage card stand-in");
  if (!started) return;
  const std::string base = "http://127.0.0.1:" + std::to_string(server.port());
  host::test_env::automated = true;
  _putenv_s("MELEE_TEST_MOD_BROWSER_API", (base + "/api/public/v1").c_str());

  const fs::path settings = dir / "card-test" / "settings.ini";
  ns::configure(settings.u8string());
  host::skins::configure_cache(settings.u8string());
  json card = json::parse(first).at("data").at(1);
  const int id = card.at("id");
  card["file_url"] = base + "/stale.dat";
  card["download_url"] = base + "/wrong-download.dat";
  card["preview_url"] = base + "/new-stage-picture.png";
  card["thumbnail_url"] = nullptr;
  const std::string detail_path = "/cards/" + std::to_string(id) + "?type=custom_stage";
  const auto add_response = [&](const std::string& path, const json& j) {
    const std::string body = j.dump();
    server.route("/api/public/v1" + path, {200, "", {body.begin(), body.end()}});
  };
  const auto add_detail = [&](json current) {
    current["file_url"] = base + "/stage.dat";
    add_response(detail_path, {{"data", current}});
  };
  const std::string changed = "This stage changed on the site; refresh the list.";
  const auto refused_before_download = [&] {
    const int hits = server.hits();
    return mm::install_for_test(kNewStages, card.dump(), id) == changed &&
           server.hits() == hits + 1 && server.last() == "/api/public/v1" + detail_path;
  };
  check(refused_before_download(), "a withdrawn card is refused before media is requested");
  std::vector<uint8_t> reply;
  const json withdrawn_page = {{"data", json::array({card})}};
  check(mm::load_browse_page_for_test(kNewStages, 0, withdrawn_page.dump()), "open the withdrawn card's viewer");
  mm::detail(0, reply);
  const size_t description_at = 6 + 5 * 48;
  check(reply.size() > description_at && reply[0] == mm::kFailed &&
        std::string(reinterpret_cast<const char*>(&reply[description_at])) == changed,
        "the viewer receives the exact refresh instruction");
  for (const auto& [field, value] : std::initializer_list<std::pair<const char*, json>>{
           {"id", id + 1}, {"stage_file", "GrTCa.dat"}, {"size", 1}, {"sha256", std::string(64, 'a')}}) {
    auto changed_card = card;
    changed_card[field] = value;
    add_detail(changed_card);
    check(refused_before_download(), field);
  }
  add_detail(card);
  const std::vector<uint8_t> same_size(card.at("size").get<size_t>(), 0);
  server.route("/stage.dat", {200, "", {1, 2, 3}});
  check(mm::install_for_test(kNewStages, card.dump(), id) == "The download size does not match the card.",
        "wrong byte count is refused");
  server.route("/stage.dat", {200, "", same_size});
  check(mm::install_for_test(kNewStages, card.dump(), id) == "The download checksum does not match the card.",
        "right byte count with wrong SHA-256 is refused");
  card["sha256"] = nullptr;
  const int hits = server.hits();
  check(mm::install_for_test(kNewStages, card.dump(), id) == "The card is missing a valid file size or checksum." &&
        server.hits() == hits, "missing integrity metadata is refused before any GET");
  server.route("/stage.dat", {200, "", {1, 2, 3}});
  card["size"] = 3;
  const uint8_t malformed[] = {1, 2, 3};
  card["sha256"] = host::http::sha256_hex(malformed, sizeof malformed);
  add_detail(card);
  server.route("/stage.dat", {200, "", {1, 2, 3, 4}});
  check(mm::install_for_test(kNewStages, card.dump(), id) == "The download size does not match the card.",
        "an oversized Content-Length is refused");
  const std::string too_long_chunk = "4\r\nABCD\r\n";  // no terminating chunk: stop at the size cap
  server.route("/stage.dat", {200, "", {too_long_chunk.begin(), too_long_chunk.end()}, true});
  check(mm::install_for_test(kNewStages, card.dump(), id) == "The download size does not match the card.",
        "a streaming response is stopped as soon as it exceeds the card's size");
  server.route("/stage.dat", {200, "", {1, 2, 3}});
  check(mm::install_for_test(kNewStages, card.dump(), id) == "It is not a stage file the game reads.",
        "a download with matching integrity still has to pass the stage checks");
  check(server.saw("/stage.dat") && !server.saw("/stale.dat") && !server.saw("/wrong-download.dat"),
        "install uses the rechecked card's file_url");
  check(ns::list().empty() && !fs::exists(settings.parent_path() / "NewStages"), "refusals write no stage files");

  const auto wait_for = [](const auto& ready) {
    const auto until = std::chrono::steady_clock::now() + 4s;
    do {
      if (ready()) return true;
      std::this_thread::sleep_for(10ms);
    } while (std::chrono::steady_clock::now() < until);
    return false;
  };
  constexpr int kStages = 1;
  json skin = card;
  skin["type"] = "stage_skin";
  skin["preview_url"] = base + "/stage-skin-picture.png";
  server.route("/new-stage-picture.png", {200, "", {std::begin(kRedPng), std::end(kRedPng)}});
  server.route("/stage-skin-picture.png", {200, "", {std::begin(kRedPng), std::end(kRedPng)}});
  mm::set_offline_for_test(false);
  const auto show_card = [&](int category, const json& row, int state) {
    const json page = {{"data", json::array({row})}};
    return mm::load_browse_page_for_test(category, 0, page.dump()) && wait_for([&] {
      mm::detail(0, reply);
      return reply.size() > 6 && reply[0] == state && reply[1] == mm::kReady;
    });
  };
  check(show_card(kNewStages, card, mm::kFailed), "the custom stage keeps its own install result and preview");
  check(show_card(kStages, skin, mm::kNotInstalled) && server.saw("/new-stage-picture.png") &&
        server.saw("/stage-skin-picture.png"), "a stage skin sharing the ID gets its own preview and progress");
  const std::string browse_path = "/cards?type=custom_stage&sort=downloads&limit=10";
  add_response(browse_path, {{"data", json::array({card})}});
  mm::open(0, kNewStages);
  check(wait_for([&] {
    mm::detail(0, reply);
    return reply.size() > 6 && reply[0] == mm::kNotInstalled;
  }) && server.saw("/api/public/v1" + browse_path), "reopening Browse refreshes the stale list");
  json search = json::parse(read_fixture(fixtures, "search"));
  for (auto& row : search["data"]) {
    row["preview_url"] = nullptr;
    row["thumbnail_url"] = nullptr;
  }
  const std::string search_path = "/cards?type=custom_stage&sort=downloads&limit=10&q=Smashville";
  add_response(search_path, search);
  check(mm::search("Smashville") && wait_for([&] {
    mm::list(0, 60, reply);
    return reply.size() == 152 + 3 * 53 && reply[0] == mm::kReady;
  }) && server.saw("/api/public/v1" + search_path), "search sends q and shows the matching stage files");

  ns::Installed old;
  old.name = "My old Smashville";
  old.base = "GrTCa.dat";
  old.mod_id = 14046;
  old.file_id = 12345;
  const auto bytes = stage(7, 5, kVersus);
  std::string why;
  check(ns::install(old, bytes, stage(134, 5, kVersus), "", &why), "seed an install from before the card catalog");
  const std::string sha = host::http::sha256_hex(bytes.data(), bytes.size());
  check(ns::matches_card(42, old.base, sha) && !ns::matches_card(42, "GrNLa.dat", sha),
        "an older install matches by digest and replacement stage");
  json mod = json::parse(read_fixture(fixtures, "mod"));
  mod["data"][0]["preview_url"] = base + "/wrong-preview.png";
  mod["data"][1]["preview_url"] = base + "/right-preview.png";
  mod["data"][1]["sha256"] = sha;
  mod["data"][1]["size"] = bytes.size();
  server.route("/right-preview.png", {200, "", {std::begin(kRedPng), std::end(kRedPng)}});
  add_response("/cards?type=custom_stage&mod_id=14046&limit=100", mod);
  mm::open(1, kNewStages);
  const fs::path picture = settings.parent_path() / "NewStages" / "s12345-preview.png";
  check(wait_for([&] {
    mm::detail(0, reply);
    return fs::exists(picture);
  }) && server.saw("/right-preview.png") && !server.saw("/wrong-preview.png"),
        "Manage retrieves the matching card's preview with a different card ID");
  ns::Installed unchanged;
  std::vector<uint8_t> served;
  check(ns::served("s12345", stage(134, 5, kVersus), &served, &unchanged) &&
        served == bytes && unchanged.name == old.name && ns::list().size() == 1,
        "linking an old stage preserves its bytes and Manage entry");

  const auto preview_revision = [&](int file_id, int mod_id, uint8_t fill, bool exact) {
    auto revision = old;
    revision.mod_id = mod_id;
    revision.file_id = file_id;
    revision.name = exact ? "A current stage" : "A case with ambiguous previews";
    const auto dat = stage(7, 5, kVersus, fill);
    const std::string digest = host::http::sha256_hex(dat.data(), dat.size());
    check(ns::install(revision, dat, stage(134, 5, kVersus), "", &why), "seed another Manage entry");
    auto candidate = mod["data"][1];
    candidate["mod_id"] = mod_id;
    candidate["id"] = file_id + 1;
    candidate["sha256"] = digest;
    candidate["preview_url"] = base + "/wrong-preview.png";
    candidate["thumbnail_url"] = nullptr;
    const std::string path = "/cards?type=custom_stage&mod_id=" + std::to_string(mod_id) + "&limit=100";
    add_response(path, {{"data", json::array({candidate})}, {"next_cursor", "more"}});
    candidate["id"] = exact ? file_id : file_id + 2;
    candidate["preview_url"] = base + "/exact-preview.png";
    add_response(path + "&cursor=more", {{"data", json::array({candidate})}});
    server.route("/exact-preview.png", {200, "", {std::begin(kRedPng), std::end(kRedPng)}});
    mm::open(1, kNewStages);
    const fs::path outcome = picture.parent_path() / ("s" + std::to_string(file_id) +
                                                     (exact ? "-preview.png" : "-preview.missing"));
    check(wait_for([&] {
      mm::detail(0, reply);
      return fs::exists(outcome);
    }) && server.saw("/api/public/v1" + path + "&cursor=more") && !server.saw("/wrong-preview.png"),
          exact ? "file ID and digest take precedence over an earlier digest-only match" :
                  "multiple digest-only matches leave the Manage preview unset");
  };
  preview_revision(12346, 14047, 0x16, true);
  preview_revision(12347, 14048, 0x17, false);
  server.stop();
}
#endif

int test_new_stage_match_end(const std::vector<uint8_t>& retail, const std::vector<uint8_t>& custom);

int main(int argc, char** argv) {
  if (argc == 2 && std::strcmp(argv[1], "--match-end") == 0)
    return test_new_stage_match_end(stage(16, 1, kVersus), stage(16, 1, kVersus, 0x33));
  if (argc != 2) return 2;
  const fs::path fixtures = fs::u8path(argv[1]);
  const auto first = read_fixture(fixtures, "page1"), second = read_fixture(fixtures, "page2");
  if (first.empty() || second.empty()) return 2;
  std::string why;

  // Names: the survey's real file names (SSBM Nucleus custom stage posts, 2026-11-24).
  check(ns::base_of("Smashville_GrTCa.dat", "") == "GrTCa.dat", "a Target Test word in the name");
  check(ns::base_of("Castle DeDeDe/Castle DeDeDe(GrTYs).dat", "") == "GrTYs.dat", "a base in brackets");
  check(ns::base_of("GrTYs - Shifting Sand Land.dat", "") == "GrTYs.dat", "a base first");
  check(ns::base_of("inverted pyramid/GrTDr(Upside-down Pyramid).dat", "") == "GrTDr.dat", "a folder and a note");
  check(ns::base_of("Icicle Smashville/Replace Stage (DAT Texture Wizard)/GrNBa.dat", "Icicle Mountain") == "GrNBa.dat",
        "the file's name wins over the post's stage");
  check(ns::base_of("PS5 over Final Destination/GrNLaPs5.dat", "Final Destination") == "GrNLa.dat",
        "a word that begins with the stage the post names");
  check(ns::base_of("PS5 over Final Destination/GrNLaPs5.dat", "").empty(), "the same without the post's word");
  check(ns::base_of("Tartarus_Lobby/GrTrs.dat", "Final Destination").empty(), "an m-ex stage id is no base");
  check(ns::base_of("GrTLk.dat", "").empty(), "an untested Target Test");
  check(ns::base_of("GrNBa GrNLa.dat", "").empty(), "two bases");
  check(ns::base_of("GrTCa.zip", "").empty(), "a zip");
  check(ns::base_of("GrPs.dat", "Pokemon Stadium").empty(), "Pokemon Stadium");
  check(ns::base_of("grtca.DAT", "") == "GrTCa.dat", "any case");
  check(ns::unsupported_reason("Smashville_GrTCa.dat", "").empty(), "a taken file has no reason");
  check(ns::unsupported_reason("GrPs.dat", "").find("Pokemon") != std::string::npos, "Pokemon Stadium says so");
  check(ns::unsupported_reason("GrTLk.dat", "").find("Target Test") != std::string::npos, "an untested Target Test says so");
  check(ns::unsupported_reason("GrTCa.zip", "") == "Not a stage file.", "a zip says so");
  check(ns::base_name("GrNLa.dat") == "Final Destination" && ns::base_name("GrXx.dat").empty(), "base names");
  check(ns::target_test_base("GrTCa.dat") && !ns::target_test_base("GrNLa.dat"), "which bases are Target Tests");

  // The checks. Retail counts as the disc has them: Captain Falcon's Target Test 134 lines in 5 groups,
  // Final Destination 16 lines in 1 group.
  const auto tca = stage(134, 5, kVersus), fd = stage(16, 1, kVersus);
  check(ns::check("GrTCa.dat", stage(7, 5, kVersus), tca, &why), "a Target Test stage with few lines (Smashville)");
  check(ns::check("GrNLa.dat", stage(16, 1, kVersus, 0x22), fd, &why), "a Final Destination with its lines (PS5)");
  check(!ns::check("GrTCa.dat", stage(7, 4, kVersus), tca, &why) && why.find("groups") != std::string::npos,
        "fewer collision groups than the base");
  check(!ns::check("GrNLa.dat", stage(9, 1, kVersus), fd, &why) && why.find("lines") != std::string::npos,
        "a versus stage with fewer lines (Icicle Smashville over Battlefield)");
  check(!ns::check("GrTCa.dat", stage(5, 6, {0, 148, 149, 150, 151}), tca, &why) && why.find("1 starting point") != std::string::npos,
        "one start (a Target Test made for one player)");
  check(!ns::check("GrTCa.dat", stage(7, 5, {0, 1, 2, 3, 150, 151}), tca, &why) && why.find("camera") != std::string::npos,
        "no camera limits");
  check(!ns::check("GrTCa.dat", stage(7, 5, {0, 1, 2, 3, 148, 149}), tca, &why) && why.find("blast") != std::string::npos,
        "no blast zones");
  check(!ns::check("GrNLa.dat", fd, fd, &why), "the disc's own file");
  check(!ns::check("GrNLa.dat", stage(16, 1, kVersus, 0x22), {}, &why), "no disc file to compare");
  check(!ns::check("GrPs.dat", stage(16, 1, kVersus), fd, &why), "not a base");
  check(!ns::check("GrNLa.dat", std::vector<uint8_t>(64, 0x55), fd, &why), "junk");
  check(!ns::check("GrNLa.dat", std::vector<uint8_t>(ns::kMaxBytes + 1, 0), fd, &why), "an oversized file");
  {
    auto b = stage(7, 5, kVersus);
    put32(b, 0x20 + 0x0C, 4000);   // more lines than the file holds
    check(!ns::check("GrTCa.dat", b, tca, &why), "a collision that runs past the file");
  }

  // The store.
  std::error_code ec;
  const fs::path dir = fs::temp_directory_path() / L"new_stages_test";
  fs::remove_all(dir, ec);
  fs::create_directories(dir, ec);
  ns::Installed a;
  a.base = "GrTCa.dat";
  a.name = "Smashville";
  a.file_id = 17089;
  a.mod_id = 14046;
  const auto smashville = stage(7, 5, kVersus);
  check(!ns::install(a, smashville, tca, "", &why), "not set up: refused");
  ns::configure((dir / L"settings.ini").u8string());
  check(ns::list().empty() && !ns::random_included(), "nothing installed at first, random leaves them out");
  std::vector<uint8_t> out;
  check(!ns::served("s17089", tca, &out, nullptr), "nothing served at first");
  check(ns::install(a, smashville, tca, std::string((const char*)kRedPng, sizeof kRedPng), &why), "install");
  check(!ns::install(a, stage(7, 5, {0}), tca, "", &why), "a file that fails a check is refused");
  ns::Installed b = a;
  b.base = "GrNLa.dat";
  b.name = "PS5 over Final Destination";
  b.file_id = 16343;
  const auto ps5 = stage(16, 1, kVersus, 0x33);
  check(ns::install(b, ps5, fd, "", &why), "a second");
  const auto all = ns::list();
  check(all.size() == 2 && all[0].name == "PS5 over Final Destination" && all[1].id == "s17089", "listed by name");
  ns::Installed got;
  check(ns::served("s17089", tca, &out, &got) && out == smashville && got.base == "GrTCa.dat", "served");
  // The icon: the picture, cut and made 64x56, as RGBA8 4x4 blocks (alpha and red, then green and blue).
  const auto icon = ns::icon("s17089");
  check(icon.size() == (size_t)ns::kIconWidth * ns::kIconHeight * 4, "an icon's size");
  check(icon.size() > 33 && icon[0] == 0xFF && icon[1] == 0xFF && icon[32] == 0 && icon[33] == 0, "the picture's red");
  const auto plain = ns::icon("s16343");
  check(plain.size() == icon.size() && plain[1] != 0xFF, "no picture: a plain tile");
  const fs::path store = dir / L"NewStages";
  const fs::path catalog = store / L"installed.json";
  const fs::path revised_path = store / L"s17089_2.dat";
  const fs::path staged_dat = store / L"s17089_2.dat.new";
  const fs::path staged_catalog = store / L"installed.json.new";
  const std::string catalog_before = read_file(catalog);
  const auto revision = stage(7, 5, kVersus, 0x44);
  const auto files_unchanged = [&] {
    return read_file(catalog) == catalog_before && ns::list().size() == 2 && !fs::exists(revised_path) &&
           ns::served("s17089", tca, &out, &got) && out == smashville && got.sha256 == all[1].sha256 &&
           ns::served("s16343", fd, &out, &got) && out == ps5 &&
           ns::icon("s17089") == icon;
  };
  fs::create_directory(staged_dat);
  check(!ns::install(a, revision, tca, "", &why) && fs::is_directory(staged_dat) &&
        !fs::exists(staged_catalog) && files_unchanged(), "DAT staging failure preserves the files and catalog");
  fs::remove(staged_dat);
  fs::create_directory(staged_catalog);
  check(!ns::install(a, revision, tca, "", &why) && !fs::exists(staged_dat) &&
        fs::is_directory(staged_catalog) && files_unchanged(), "catalog staging failure discards the staged DAT");
  fs::remove(staged_catalog);
#ifdef _WIN32
  const HANDLE locked_index = CreateFileW(catalog.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE,
                                         nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
  check(locked_index != INVALID_HANDLE_VALUE, "lock the live catalog against replacement");
  if (locked_index != INVALID_HANDLE_VALUE) {
    check(!ns::install(a, revision, tca, "", &why) && why == "Could not save the installed stages list." &&
          files_unchanged() && !fs::exists(staged_dat) && !fs::exists(staged_catalog),
          "catalog commit failure rolls back the published DAT and leaves the old catalog byte-for-byte");
    CloseHandle(locked_index);
  }
#endif
  auto revised = a;
  revised.name = "Smashville Revised";
  std::string added_id;
  check(ns::install(revised, revision, tca, "", &why, &added_id) && added_id == "s17089_2",
        "a changed file with the same site ID and base is added beside the original");
  auto same_base = a;
  same_base.file_id = 17090;
  same_base.name = "Another Smashville";
  const auto other = stage(7, 5, kVersus, 0x55);
  check(ns::install(same_base, other, tca, "", &why), "another file for the same base installs beside both");
  const auto added_rows = mm::manage_rows_for_test(4);
  check(added_rows.size() == 4 && std::find(added_rows.begin(), added_rows.end(), "newstage:s17089") != added_rows.end() &&
        std::find(added_rows.begin(), added_rows.end(), "newstage:s17089_2") != added_rows.end(),
        "Manage has separate rows for both revisions");
  const auto saved_catalog = read_file(catalog);
  check(ns::install(a, smashville, tca, "ignored picture", &why, &added_id) && added_id.empty() &&
        read_file(catalog) == saved_catalog && ns::icon("s17089") == icon,
        "the original digest is already installed and a repeat changes nothing");
  check(ns::install(same_base, revision, tca, "", &why, &added_id) && added_id.empty() &&
        read_file(catalog) == saved_catalog, "the same digest and base under a different file ID is already installed");

  ns::Digest old_digest, new_digest;
  check(ns::installed_digest(all[1], &old_digest) &&
        ns::served("s17089", tca, &out, &got, a.base) && out == smashville && got.sha256 == all[1].sha256 &&
        ns::served("s17089_2", tca, &out, &got, a.base) && out == revision && got.sha256 != all[1].sha256 &&
        ns::installed_digest(got, &new_digest) && old_digest != new_digest,
        "both revisions still load by their own replay digests");
  check(ns::set_random_included(true, &why) && ns::random_included(), "random takes them");
  // Read again from disk.
  ns::configure((dir / L"settings.ini").u8string());
  check(ns::list().size() == 4 && ns::random_included() &&
        ns::served("s17089_2", tca, &out, nullptr) && out == revision, "both IDs are kept across runs");
  // A file changed on disk is not served.
  {
    std::fstream f(dir / L"NewStages" / L"s16343.dat", std::ios::binary | std::ios::in | std::ios::out);
    f.seekp(0x30);
    f.put((char)0x77);
  }
  check(!ns::served("s16343", fd, &out, nullptr), "a changed file: the base plays as it is");
  check(ns::remove("s16343", &why) && ns::list().size() == 3 && !fs::exists(dir / L"NewStages" / L"s16343.dat"),
        "remove");
  check(ns::remove("s17089", &why) && !fs::exists(dir / L"NewStages" / L"s17089.png"), "removed with its picture");
  check(ns::served("s17089_2", tca, &out, nullptr) && out == revision, "removing the original leaves the new revision");
  check(!ns::remove("s17089", &why), "removing twice");
  check(ns::remove("s17089_2", &why) && ns::remove("s17090", &why), "remove the other test installs");
  // Room for two pages of icons.
  for (int i = 0; i < (int)ns::kMaxInstalled; ++i) {
    ns::Installed m = a;
    m.file_id = 1000 + i;
    m.name = "Stage " + std::to_string(i);
    check(ns::install(m, stage(7, 5, kVersus, static_cast<uint8_t>(i)), tca, "", &why), "filling the pages");
  }
  ns::Installed extra = a;
  extra.file_id = 2000;
  check(!ns::install(extra, revision, tca, "", &why) && why.find("remove one") != std::string::npos, "no room past them");
  ns::Installed again = a;
  again.file_id = 1000;
  again.name = "Again";
  check(ns::install(again, smashville, tca, "", &why, &added_id) && added_id.empty() &&
        ns::list().size() == ns::kMaxInstalled, "the same digest succeeds without taking a catalog slot");
  // A store that cannot be read: nothing loaded.
  {
    std::ofstream f(dir / L"NewStages" / L"installed.json", std::ios::binary | std::ios::trunc);
    f << "{ not json";
  }
  ns::configure((dir / L"settings.ini").u8string());
  check(ns::list().empty(), "an unreadable store loads nothing");
  test_card_rows(first, second);
#if defined(_WIN32) && !defined(NUCLEUS_PUBLIC_BUILD)
  test_card_downloads(dir, fixtures, first);
#endif
  fs::remove_all(dir, ec);

  if (g_failures == 0) std::printf("new_stages_test: all passed\n");
  return g_failures == 0 ? 0 : 1;
}
