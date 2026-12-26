// Gallery adapter for installed menu archives.
// SPDX-License-Identifier: GPL-3.0-or-later
#include "menu_archives.h"
#include "mods_menu_internal.h"
#include "mod_browser.h"
#include "http_client.h"
#include "mu_menu_parts_wire.h"

#include <iterator>

namespace host::mods_menu::menu_internal {
namespace {

constexpr char kKind[] = "menu_visual";

namespace menus = host::menu_mods;

bool menu_card_file(const std::string& file_name) {
  return !menus::part_screen_of(file_name).empty();
}

// Manage's rows (Menus) and, in every category, the installed menu mods' file ids (Browse's state).
void menus_installed(bool show_rows, std::vector<Card>& rows, InstalledFiles* by_file) {
  for (const auto& m : host::menu_mods::list()) {
    if (by_file && m.file_id && (m.part == menus::PartKind{} || !by_file->count({kKind, m.file_id})))
      (*by_file)[{kKind, m.file_id}] = "menu:" + m.id;
    if (!show_rows) continue;
    Card c;
    c.asset_id = "menu:" + m.id;
    c.kind = kKind;
    c.mod_id = m.mod_id;
    c.file_id = m.file_id;
    c.default_action = m.part != menus::PartKind{};
    c.title = c.default_action ? std::string(menus::part_name(m.part)) + " - " + m.name : m.name;
    if (m.broken) c.title = "Broken - " + c.title;
    c.creator = m.creator;
    c.author = m.author;
    c.description = m.broken ? "This saved menu part could not be loaded. Default is in use." : m.description;
    c.downloads = m.downloads;
    c.file_name = m.file_name;
    c.local_picture = m.picture;
    c.saved = true;
    rows.push_back(std::move(c));
  }
}

void refresh_menu_flags_locked() {
  InstalledFiles now;
  std::vector<Card> unused;
  menus_installed(false, unused, &now);
  for (auto it = g_installed.begin(); it != g_installed.end();)
    it = it->first.first == kKind ? g_installed.erase(it) : std::next(it);
  g_installed.insert(now.begin(), now.end());
}

std::string menu_what(const Card& c, bool in_pack) {
  if (in_pack) return c.title;
  const std::string kind = host::menu_mods::kind_of(c.file_name);
  return kind.empty() ? "Menu screen" : kind;
}

// The name of the menu mod installed for this card's screen, when it is another card's.
std::string menu_replaces(const Card& c) {
  host::menu_mods::Installed m;
  const std::string target = host::menu_mods::target_of(c.file_name);
  if (target.empty() || !host::menu_mods::installed_for(target, &m) || m.file_id == c.file_id) return {};
  return m.name;
}

bool download_menu(const Card& card, std::vector<uint8_t>* bytes, std::string* error, bool* slow) {
  if (card.download_url.empty()) {
    *error = "This file has no download of its own.";
    return false;
  }
  std::string body;
  int status = 0;
  host::mod_browser::NetResult net;
  if (!host::mod_browser::get_text(card.download_url, &body, menus::kMaxBytes + 1, error, &status,
                                   host::mod_browser::kWaitFile, &net)) {
    *slow = net.timed_out;
    if (error->empty()) *error = "The file could not be downloaded.";
    return false;
  }
  if (body.size() > menus::kMaxBytes) {
    *error = "The file is larger than a menu screen's.";
    return false;
  }
  if ((card.size >= 0 && (int64_t)body.size() != card.size) ||
      (card.sha256.size() == 64 && host::http::sha256_hex(body.data(), body.size()) != lower(card.sha256))) {
    *error = "The file is not the one the site lists.";
    return false;
  }
  bytes->assign(body.begin(), body.end());
  return true;
}

menus::Installed menu_info(const Card& card) {
  menus::Installed info;
  info.target = menus::target_of(card.file_name);
  info.name = install_name(card);
  info.creator = card.creator;
  info.author = card.author;
  info.description = card.description;
  info.file_name = card.file_name;
  info.mod_id = card.mod_id;
  info.file_id = card.file_id;
  info.downloads = card.downloads;
  return info;
}

bool open_parts(const Card& card) {
  if (card.file_id <= 0 || card.mod_id <= 0) return false;
  return open_parts_locked(card.title, "Menu parts installed.", [card] {
    PartOffer offer;
    auto info = menu_info(card);
    info.target = menus::part_screen_of(card.file_name);
    std::vector<uint8_t> bytes, retail;
    std::vector<menus::Part> parts;
    bool slow = false;
    if (download_menu(card, &bytes, &offer.error, &slow)) {
      if (menus::read_reference(info.target, &retail) == MU_CONTENT_OK)
        parts = menus::extract_parts(info.target, std::move(bytes), retail, &offer.error);
      else
        offer.error = "The game disc could not be read.";
    }
    menus::log("mods menu: card %d offers %zu menu parts%s%s", card.file_id, parts.size(),
               offer.error.empty() ? "" : ": ", offer.error.c_str());
    for (const auto& part : parts) offer.rows.push_back({menus::part_name(part.kind)});
    if (!parts.empty())
      offer.install = [info = std::move(info), parts = std::move(parts)](const auto& indices, std::string* error) {
        std::vector<menus::Part> chosen;
        for (const auto index : indices) chosen.push_back(parts[index]);
        const bool ok = menus::install_parts(info, chosen, error);
        if (ok) {
          std::lock_guard<std::mutex> lock(g_mutex);
          refresh_menu_flags_locked();
        }
        menus::log("mods menu: card %d %s %zu menu parts%s", info.file_id, ok ? "installed" : "could not install",
                   chosen.size(), error->c_str());
        return ok;
      };
    return offer;
  });
}

void run_menu_install(const Card& card, int batch, const Post& post) {
  const std::string target = host::menu_mods::target_of(card.file_name);
  host::menu_mods::log("mods menu: install menu card %d of mod %d (%s) for %s", card.file_id, card.mod_id, card.file_name.c_str(),
            target.c_str());
  host::menu_mods::Installed prior;
  host::menu_mods::installed_for(target, &prior);
  std::string error, replaced;
  bool ok = false, slow = false;
  std::vector<uint8_t> bytes;
  if (target.empty()) {
    error = host::menu_mods::unsupported_reason(card.file_name);
  } else if (download_menu(card, &bytes, &error, &slow)) {
    std::vector<uint8_t> retail;
    if (menus::read_reference(target, &retail) == MU_CONTENT_IO_ERROR)
      error = "The game disc could not be read. Try again.";
    else
      ok = menus::install(menu_info(card), bytes, retail, {}, &error, &replaced);
  }
  host::menu_mods::log("mods menu: install menu card %d: %s%s", card.file_id, ok ? "installed" : "failed: ", ok ? "" : error.c_str());
  InstalledFiles now;   // the menu mods installed now, by file id
  std::vector<Card> unused;
  menus_installed(false, unused, &now);
  std::lock_guard<std::mutex> lock(g_mutex);
  Progress& p = g_progress[file_key(card)];
  if (ok) {
    p.state = kInstalled;
    p.message = replaced.empty() ? "Installed." : "Replaced " + replaced + ".";
    // The one it replaced is no longer installed (Browse shows its card as not installed again).
    for (auto it = g_installed.begin(); it != g_installed.end();)
      it = it->second.rfind("menu:", 0) == 0 && !now.count(it->first) ? g_installed.erase(it) : std::next(it);
    if (prior.file_id && prior.file_id != card.file_id) {
      Card gone;
      gone.kind = card.kind;
      gone.asset_id = "menu:" + prior.id;
      gone.mod_id = prior.mod_id;
      gone.file_id = prior.file_id;
      erase_installed_picture_locked(gone);
    }
    Card installed = card;
    installed.asset_id = g_installed[file_key(card)] = "menu:m" + std::to_string(card.file_id);
    queue_installed_picture_locked(std::move(installed), post);
  } else {
    p.state = kFailed;
    p.message = error;
    p.slow = slow;
  }
  if (batch != 0 && batch == g_batch.id) {
    ++(ok ? g_batch.done : g_batch.failed);
    if (g_batch.done + g_batch.failed >= g_batch.total) g_batch.running = false;
  }
  forget_pages_locked();
}

void run_menu_remove(const Card& card) {
  const std::string id = card.asset_id.rfind("menu:", 0) == 0 ? card.asset_id.substr(5) : std::string();
  std::string error;
  const bool ok = !id.empty() && host::menu_mods::remove(id, &error);
  if (id.empty()) error = "It is not a menu mod.";
  host::menu_mods::log("mods menu: remove %s (%s): %s", card.asset_id.c_str(), card.title.c_str(), ok ? "done" : error.c_str());
  std::lock_guard<std::mutex> lock(g_mutex);
  Progress& p = g_removals[card.asset_id];
  p.state = ok ? kRemoved : kFailed;
  p.message = ok ? (card.default_action ? "Default restored." : "Removed.") : error;
  if (!ok) return;
  if (!card.default_action) erase_installed_picture_locked(card);
  refresh_menu_flags_locked();
  g_progress.erase(file_key(card));
}


std::filesystem::path menu_preview(const std::filesystem::path& settings_dir, const Card& card) {
  return settings_dir / host::menu_mods::kDataDirectory / ("m" + std::to_string(card.file_id) + "-preview.png");
}

}  // namespace

const CategoryAdapter* extra_category() {
  // The public menu filter omits MnMaAll and some posts have no screen tag.
  static constexpr CategoryAdapter adapter{MU_MENU_PARTS_CATEGORY, "Menus", "other", kKind, " menu mod", "No menu mods installed yet.",
      menu_card_file, nullptr, nullptr, menus_installed, menu_what, menu_replaces,
      run_menu_install, run_menu_remove, menu_preview, false, nullptr, nullptr, nullptr,
      open_parts};
  return &adapter;
}

}  // namespace host::mods_menu::menu_internal
