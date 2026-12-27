// SPDX-License-Identifier: GPL-2.0-or-later
#include "host.h"
#include "../mods/menu_archives.h"
#include "mods_menu.h"
#include "mod_browser.h"
#include "mu_menu_parts_wire.h"
#include "mu_wire.gen.h"
#include "skin_fetch.h"
#include "test_env.h"

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <functional>
#include <string>
#include <thread>
#include <vector>

namespace fs = std::filesystem;
namespace mm = host::mods_menu;
namespace store = host::menu_mods;
using Reply = std::vector<uint8_t>;

namespace {
constexpr int kMenus = 5;
constexpr size_t kListHeader = 152, kRow = 53, kAction = 198, kDescription = 246, kFileId = 646;

void require(bool ok, const char* what) {
  if (ok) return;
  std::fprintf(stderr, "FAIL: %s\n", what);
  std::exit(1);
}

void wait_for(const char* what, const std::function<bool()>& ready) {
  const auto end = std::chrono::steady_clock::now() + std::chrono::seconds(8);
  while (std::chrono::steady_clock::now() < end) {
    if (ready()) return;
    std::this_thread::sleep_for(std::chrono::milliseconds(15));
  }
  require(false, what);
}

uint32_t be32(const Reply& reply, size_t at) {
  return (uint32_t(reply[at]) << 24) | (uint32_t(reply[at + 1]) << 16) |
         (uint32_t(reply[at + 2]) << 8) | reply[at + 3];
}

Reply list(int state = mm::kReady) {
  Reply reply;
  wait_for("list reaches the expected status", [&] {
    mm::list(0, 60, reply);
    return reply.size() >= kListHeader && reply[0] == state;
  });
  return reply;
}

std::pair<int, Reply> card(int id) {
  const auto rows = list();
  for (int row = 0; row < (rows[1] << 8 | rows[2]); ++row) {
    Reply detail;
    mm::detail(row, detail);
    if (detail.size() == kFileId + 5 && be32(detail, kFileId) == id)
      return {row, std::move(detail)};
  }
  require(false, "listed card can be found by its displayed file ID");
  return {-1, {}};
}

void expect_failure(int id, const char* message) {
  const auto row = card(id).first;
  require(mm::action(row, id), "queue the invalid download");
  wait_for(message, [&] {
    Reply detail;
    mm::detail(row, detail);
    return detail.size() == kFileId + 5 && detail[0] == mm::kFailed &&
           std::string(reinterpret_cast<const char*>(&detail[kDescription])).find(message) != std::string::npos;
  });
}

// The store changes before the worker publishes the result and refreshes the cards.
void wait_for_parts() {
  wait_for("parts picker reports installation complete", [] {
    const auto rows = list();
    constexpr size_t status = kListHeader + kRow + 40;
    return rows.size() >= status + 10 && std::string(reinterpret_cast<const char*>(&rows[status]), 9) == "Installed";
  });
}

void installed(int id) {
  wait_for("installed row committed", [id] {
    const auto mods = store::list();
    return mods.size() == 1 && mods.front().file_id == id;
  });
  require(store::generation() > 0 && mm::take_republish().empty(),
          "the store marks content ready without enqueuing a cosmetic update");
}
}  // namespace

int main(int argc, char** argv) {
  require(argc == 2, "supply the scratch directory");
  const fs::path dir = fs::u8path(argv[1]);
  host::test_env::automated = true;
  require(host::disc_open((dir / "fixture.iso").u8string()), "mount synthetic archive reference");
  const MuContentServices services{nullptr,
      [](void*, const char* file, uint8_t* out, uint32_t capacity, uint32_t* size) -> int32_t {
        uint32_t offset = 0;
        switch (host::disc_find_file(file, &offset, size)) {
          case host::DiscFileResult::Missing: return MU_CONTENT_MISSING;
          case host::DiscFileResult::ReadFailed: return MU_CONTENT_IO_ERROR;
          case host::DiscFileResult::Found: break;
        }
        if (!out) return MU_CONTENT_OK;
        if (capacity < *size) return MU_CONTENT_BUFFER_TOO_SMALL;
        return host::disc_read(offset, out, *size) ? MU_CONTENT_OK : MU_CONTENT_IO_ERROR;
      }, nullptr, nullptr, [](void*, const char* line) { host::log("%s", line); }};
  store::configure((dir / "settings.ini").u8string(), &services);
  host::skins::set_cache_folder((dir / "SkinCache").u8string());
  std::string body, error;
  require(!host::mod_browser::get_text(host::mod_browser::api_address() + "/interrupted", &body, 1 << 20, &error) &&
          error == "Download interrupted.", "a dropped transfer fits the gallery message bar");
  mm::open(0, kMenus);
  const auto rows = list();
  require(rows[1] == 0 && rows[2] == 6 && (rows[kListHeader + 6 * kRow - 1] & 0x40),
          "the post with stage-select and main-menu files is a pack of supported screens");
  const auto [first, detail] = card(101);
  require(detail.back() == 0, "first install requires no confirmation");
  require(!mm::action(first, 102) && store::list().empty(), "stale file ID is refused");
  mm::set_blocked(true);
  require(!mm::action(first, 101), "online action guard refuses installs");
  mm::set_blocked(false);
  require(mm::action(first, 101), "queue first install");
  installed(101);
  wait_for("preview persisted beside installed DAT", [&] {
    return fs::is_regular_file(dir / "MenuMods/m101-preview.png");
  });
  expect_failure(103, "This file has no download");
  expect_failure(104, "The file is not the one the site lists");
  expect_failure(105, "The file is not the one the site lists");
  require(store::list().front().file_id == 101, "failed installs keep current CSS");

  const auto [second, replacement] = card(102);
  require(replacement.back() == 1 &&
          std::string(reinterpret_cast<const char*>(&replacement[kAction])) == "A: Replace",
          "replacement requests the viewer's first-A confirmation");
  require(mm::action(second, 102), "queue confirmed replacement");
  installed(102);
  wait_for("new preview replaces old preview", [&] {
    return fs::is_regular_file(dir / "MenuMods/m102-preview.png") && !fs::exists(dir / "MenuMods/m101-preview.png");
  });

  // Search is a game-side row. A post with two CSS files shows a pack and no Install all row.
  require(mm::search("pack"), "search for multi-file post");
  const auto packs = list();
  require(packs[2] == 1 && (packs[kListHeader + kRow - 1] & 0x40), "post groups both archives in a pack");
  require(mm::change(5, 0), "open the pack");
  const auto cards = list();
  require(cards[2] == 2 && !(cards[kListHeader + kRow - 1] & 0x80) &&
          !(cards[kListHeader + 2 * kRow - 1] & 0x80), "Menus has no Install all row");
  require(mm::change(6), "return from the pack");
  require(mm::search("outage"), "request a later 502");
  list(mm::kError);

  mm::open(1, kMenus);
  require(list()[2] == 1, "Manage shows one replacement");
  auto [row, installed_detail] = card(102);
  require(std::string(reinterpret_cast<const char*>(&installed_detail[kAction])) == "A: Remove", "Manage offers removal");
  wait_for("installed preview can be served from disk", [row] {
    Reply pic;
    mm::picture(row, pic);
    constexpr char joint[] = "mu_mods_picture_joint";
    return pic.size() > 9 && pic[0] == 1 &&
           std::search(pic.begin(), pic.end(), joint, joint + sizeof(joint)) != pic.end();
  });
  require(!mm::action(row, 101) && mm::action(row, 102), "only the currently displayed card can be removed");
  wait_for("removal restores an empty MenuMods store", [&] {
    return store::list().empty() && !fs::exists(dir / "MenuMods/m102-preview.png") &&
           !fs::exists(dir / "MenuMods/m102.dat");
  });
  mm::open(0, kMenus);
  require(mm::change(MU_MENU_PARTS_OPEN, card(102).first), "open a post that kept its retail doors");
  const auto icon_choices = list();
  require(icon_choices[2] == 2 && std::string(reinterpret_cast<const char*>(&icon_choices[kListHeader])) == "Icons",
          "the partial icon pack is offered and retail-identical doors are absent");
  require(mm::change(MU_MENU_PARTS_BACK), "return to the posts");
  require(mm::change(MU_MENU_PARTS_OPEN, card(101).first), "inspect a CSS with changed door pixels");
  const auto choices = list();
  require(choices[2] == 2 && std::string(reinterpret_cast<const char*>(&choices[kListHeader])) == "Doors" &&
          std::string(reinterpret_cast<const char*>(&choices[kListHeader + kRow])) == "Install",
          "only Doors and Install are shown");
  require(!mm::change(MU_MENU_PARTS_PICK, 1) && store::list().empty(), "Install requires a checked part");
  const auto empty = list();
  require(std::string(reinterpret_cast<const char*>(muw_mod_browser_gallery_list_rx_message(empty.data()))) ==
              "Check a part before installing.", "empty Install explains how to proceed");
  require(mm::change(MU_MENU_PARTS_PICK, 0) && list()[kListHeader + 40] == 'X', "check Doors");
  require(mm::change(MU_MENU_PARTS_PICK, 0) && list()[kListHeader + 40] == '-', "uncheck Doors");
  require(mm::change(MU_MENU_PARTS_PICK, 0) && mm::change(MU_MENU_PARTS_PICK, 1), "install the checked part");
  wait_for_parts();
  installed(101);
  const auto parts = store::installed_parts("MnSlChr.usd");
  require(parts.size() == 1 && parts.front().part.kind == store::PartKind::Doors, "the stored extract is a Doors part");
  std::vector<uint8_t> retail;
  require(store::read_reference("MnSlChr.usd", &retail) == MU_CONTENT_OK, "read the retail reference");
  std::ifstream alignment_file(dir / "door-alignment.dat", std::ios::binary);
  const Reply alignment{std::istreambuf_iterator<char>(alignment_file), std::istreambuf_iterator<char>()};
  const auto aligned = store::extract_parts("MnSlChr.usd", alignment, retail, nullptr);
  require(aligned.size() == 1 && aligned.front().kind == store::PartKind::Doors,
          "a translation-only change is offered as Doors");
  auto moved = retail;
  require(store::apply_part(aligned.front(), &moved) && moved == alignment,
          "the Doors part preserves the four closed panels' positions without changing other data");
  auto composite = retail;
  require(store::apply_part(parts.front().part, &composite) && composite[32] == retail[32] &&
          store::check("MnSlChr.usd", composite, retail, nullptr), "Door art overlays a valid retail archive");
  const auto composed = store::extract_parts("MnSlChr.usd", composite, retail, nullptr);
  require(composed.size() == 1 && composed.front().bytes == parts.front().part.bytes,
          "composed doors contain the selected pixels");
  require(mm::change(MU_MENU_PARTS_BACK) && mm::change(MU_MENU_PARTS_OPEN, card(102).first),
          "open an icon post with doors from another post already in use");
  list();
  require(mm::change(MU_MENU_PARTS_PICK, 0) && mm::change(MU_MENU_PARTS_PICK, 1), "install the partial icon pack");
  wait_for_parts();
  wait_for("both parts are installed", [] { return store::list().size() == 2; });
  const auto mixed = store::installed_parts("MnSlChr.usd");
  composite = retail;
  for (const auto& entry : mixed) require(store::apply_part(entry.part, &composite), "apply each installed part");
  const auto changes = store::extract_parts("MnSlChr.usd", composite, retail, nullptr);
  require(changes.size() == 2 && changes[0].bytes == mixed[0].part.bytes && changes[1].bytes == mixed[1].part.bytes,
          "both posts appear in the same character select");
  mm::open(1, kMenus);
  const auto [doors_row, doors_detail] = card(101);
  require(std::string(reinterpret_cast<const char*>(&doors_detail[kAction])) == "A: Default", "Manage offers Default");
  require(mm::action(doors_row, 101), "restore default Doors");
  wait_for("Default clears only the selected kind", [] {
    const auto remaining = store::installed_parts("MnSlChr.usd");
    return remaining.size() == 1 && remaining.front().part.kind == store::PartKind::Icons;
  });
  const auto icon = store::list().front();
  std::ofstream(dir / "MenuMods" / (icon.id + "-" + icon.sha256 + ".part"), std::ios::binary | std::ios::trunc).put('x');
  auto load_services = services;
  load_services.read_presentation_base = [](void* ctx, const char* path, uint8_t* out, uint32_t capacity, uint32_t* size) {
    if (std::string(path) != "/mnslchr.usd") return int32_t(MU_CONTENT_MISSING);
    const auto& bytes = *static_cast<const std::vector<uint8_t>*>(ctx);
    *size = uint32_t(bytes.size());
    if (!out) return int32_t(MU_CONTENT_OK);
    if (capacity < *size) return int32_t(MU_CONTENT_BUFFER_TOO_SMALL);
    std::copy(bytes.begin(), bytes.end(), out);
    return int32_t(MU_CONTENT_OK);
  };
  load_services.set_override = [](void*, const char*, const uint8_t*, uint32_t size) {
    require(!size, "the damaged pack cannot be served to the game");
    return int32_t(MU_CONTENT_OK);
  };
  load_services.ctx = &retail;
  store::configure((dir / "settings.ini").u8string(), &load_services);
  const auto provider = store::provider(&load_services, [] { return true; });
  provider.refresh(provider.ctx, MU_CONTENT_BOOT, 0, nullptr);
  mm::open(1, kMenus);
  const auto damaged = list();
  require(std::string(reinterpret_cast<const char*>(&damaged[kListHeader])).find("Broken") == 0,
          "Manage labels the unreadable saved part as Broken");
  const auto [broken_row, broken_detail] = card(102);
  require(std::string(reinterpret_cast<const char*>(&broken_detail[kAction])) == "A: Default" &&
          mm::action(broken_row, 102), "Manage still offers Default for an unreadable part");
  wait_for("Default removes the broken part", [] { return store::list().empty(); });
  std::puts("menu archive browser baseline passed");
  std::fflush(stdout);
  // Match the client's exit path while its detached menu workers are alive.
  std::_Exit(0);
}
