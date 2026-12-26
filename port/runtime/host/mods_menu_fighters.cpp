// Mods menu Fighters category (Browse `GET /fighters?limit=100`, Manage `nucleus.json` installs);
// shared pieces in mods_menu_internal.h. Filters out packages needing a native plugin (`needs_plugin`)
// and installs data-only packages via `fighter_package::install` (docs/guide/areas/custom-fighters.md).
// SPDX-License-Identifier: GPL-3.0-or-later
#include "mods_menu_internal.h"
#include "roster.h"

namespace host::mods_menu {
namespace menu_internal {

std::string package_picture(const fs::path& folder) {
  for (const auto* name : {"screenshot_0.png", "csp_0.png", "icon.png"}) {
    const auto file = folder / name;
    std::error_code ec;
    if (fs::is_regular_file(file, ec)) return file.u8string();
  }
  return {};
}

// The fighters folder's fighters installed from the Mods menu: post id -> folder.
std::map<int, std::string> fighter_origins(const fs::path& folder) {
  std::map<int, std::string> out;
  std::error_code ec;
  if (folder.empty()) return out;
  for (fs::directory_iterator it(folder, ec), end; !ec && it != end; it.increment(ec)) {
    host::fighter_package::Origin origin;
    if (it->is_directory(ec) && host::fighter_package::read_origin(it->path(), &origin))
      out[origin.mod_id] = it->path().filename().u8string();
  }
  return out;
}

int fighter_state_locked(const Card& card) {
  const auto it = g_progress.find(file_key(card));
  if (it != g_progress.end() && (it->second.state == kDownloading || it->second.state == kFailed)) return it->second.state;
  return g_fighter_installed.count(card.mod_id) ? kInstalled : kNotInstalled;
}

constexpr char kPlay[] = "Play offline, or in Direct and Teams when everyone has the same fighter. ";

bool toggle_fighter_locked(int row) {
  auto& cards = current_locked().cards;
  if (g_blocked.load() || row < 0 || (size_t)row >= cards.size()) return false;
  Card& card = cards[row];
  host::fighter_package::Origin origin;
  if (state_locked(card) != kInstalled ||
      !host::fighter_package::read_origin(card.fighter_folder, &origin) || origin.mod_id != card.mod_id) return false;
  const auto marker = card.fighter_folder / roster::kDisabled;
  std::error_code ec;
  const bool enable = !roster::enabled(card.fighter_folder);
  if (enable ? !fs::remove(marker, ec) : !fs::create_directory(marker, ec)) return false;
  card.fighter_enabled = enable;
  host::log("mods menu: fighter %s %s", card.file_name.c_str(), enable ? "enabled" : "disabled");
  return true;
}

std::string fighter_what(const Card& c) {
  if (!c.fighter_enabled) return "Off - Press Z in the list to enable";
  return c.character.empty() ? "New fighter" : "New fighter - " + c.character + "'s moves";
}

bool fighters_fetch_page(const std::string& key, int mode, int category) {
  if (category != kFighters) return false;
  int query_id = 0;
  {
    int m = 0, c = 0, f = 0, p = 0;
    std::sscanf(key.c_str(), "%d/%d/%d/%d/%d", &m, &c, &f, &query_id, &p);
  }
  std::string folder_text, query;
  {
    std::lock_guard<std::mutex> lock(g_mutex);
    folder_text = g_fighters_folder;
    if (const auto it = g_queries.find(query_id); it != g_queries.end()) query = it->second;
  }
  const fs::path folder = fs::u8path(folder_text);
  Page result;
  result.status = kReady;
  result.has_next = false;
  const auto origins = fighter_origins(folder);
  if (mode == 1) {
    // Manage: the fighters installed from here, by their folder's name (the order of their ids).
    std::error_code ec;
    std::vector<fs::path> dirs;
    for (fs::directory_iterator it(folder, ec), end; !folder.empty() && !ec && it != end; it.increment(ec))
      if (it->is_directory(ec)) dirs.push_back(it->path());
    std::sort(dirs.begin(), dirs.end());
    for (const auto& dir : dirs) {
      // Only the ones installed from here: one that came another way (Wolf and Shulk come with the
      // game) is not this menu's to remove, so it is not listed.
      host::fighter_package::Origin origin;
      if (!host::fighter_package::read_origin(dir, &origin)) continue;
      Card c;
      c.kind = "fighter";
      c.file_name = dir.filename().u8string();
      try {
        const json j = json::parse(roster::manifest_text(dir));
        c.title = text_of(j, "name", 200);
      } catch (const std::exception&) {}
      if (c.title.empty()) c.title = c.file_name;
      c.local_picture = package_picture(dir);
      c.asset_id = "fighter:" + c.file_name;
      c.fighter_folder = dir;
      c.fighter_enabled = roster::enabled(dir);
      c.mod_id = origin.mod_id;
      c.file_id = origin.mod_id;
      c.character = origin.donor;
      // The post's title last: the menu's lettering drops its brackets ("Slippy (Fox Clone).").
      c.description = std::string(kPlay) + "From SSBM Nucleus: " + origin.title;
      result.cards.push_back(std::move(c));
    }
    result.total = (int)result.cards.size();
    result.per_page = std::max<int>(1, result.total);
    if (result.cards.empty()) result.message = folder.empty() ? "Fighters are off in this launch." : "No fighters yet. Install one in Browse.";
    std::lock_guard<std::mutex> lock(g_mutex);
    g_fighter_installed = origins;
    g_pages[key] = std::move(result);
    if (key == page_key(g_mode, g_category, g_filter, g_page)) prefetch_screen_locked(0, 0);
    return true;
  }
  // Browse: the site's fighters that play here as they are.
  json j;
  std::string error;
  int status = 0;
  host::mod_browser::NetResult net;
  const bool got = !g_blocked.load() &&
                   get_json(host::mod_browser::api_address() + "/fighters?limit=100", &j, &status, &error, &net);
  int hidden = 0, plugin = 0, matched = 0;
  if (!got && (status == 400 || status == 404)) {
    result.message = "SSBM Nucleus does not list fighters yet.";
  } else if (!got || !j.is_object() || !j.contains("data") || !j["data"].is_array()) {
    result.status = kError;
    result.slow = net.timed_out;
    result.message = got ? "SSBM Nucleus sent no list." : error.empty() ? "SSBM Nucleus did not answer." : one_line(error, 47);
  } else {
    const std::string words = lower(query);
    for (const auto& item : j["data"]) {
      if (!item.is_object() || !item.contains("fighter") || !item["fighter"].is_object()) continue;
      const json& f = item["fighter"];
      const auto flag = [&](const char* k) { return f.contains(k) && f[k].is_boolean() && f[k].get<bool>(); };
      const auto count = [&](const char* k) { return f.contains(k) && f[k].is_number_integer() ? f[k].get<int>() : 0; };
      host::fighter_package::Facts facts;
      facts.own_code_file = flag("own_code_file");
      facts.functions_outside = count("functions_outside");
      facts.moves_outside = count("moves_outside");
      facts.own_move_table = flag("own_move_table");
      facts.items = count("items");
      facts.code_folder = flag("code_folder");
      facts.donor_unknown = text_of(f, "donor", 64).empty();
      const std::string sha = lower(text_of(f, "zip_sha256", 80));
      const int id = item.contains("id") && item["id"].is_number_integer() ? item["id"].get<int>() : 0;
      std::string reason = host::fighter_package::needs_plugin(facts);
      if (!reason.empty()) ++plugin;
      if (reason.empty() && (count("checker") < 1 || sha.size() != 64)) reason = "the site has not checked its package";
      // A zip this game's archive reader refuses (an absolute or repeated name inside it): it would fail.
      if (reason.empty() && !text_of(f, "archive_problem", 200).empty()) reason = "its package: " + text_of(f, "archive_problem", 200);
      if (!reason.empty()) {
        // Not offered and never downloaded: it would not play here.
        ++hidden;
        host::log("mods menu: fighter post %d \"%s\" is not listed: %s", id, text_of(item, "title", 60).c_str(), reason.c_str());
        continue;
      }
      Card c;
      c.kind = "fighter";
      c.mod_id = id;
      c.file_id = id;
      c.title = text_of(item, "title", 200);
      c.description = kPlay + text_of(item, "description", 2000);
      c.author = text_of(item, "author", 100);
      c.creator = text_of(item, "creator", 100);
      c.downloads = item.contains("download_count") && item["download_count"].is_number_integer() ? item["download_count"].get<int>() : 0;
      c.character = text_of(f, "donor", 64);
      c.download_url = text_of(item, "download_url", 1024);
      if (c.download_url.empty()) c.download_url = text_of(item, "zip_url", 1024);
      c.sha256 = sha;
      c.size = f.contains("zip_size") && f["zip_size"].is_number_integer() ? f["zip_size"].get<int64_t>() : -1;
      c.variant = text_of(f, "root", 512);   // where the fighter is in the zip (fighter_package::install)
      c.file_name = text_of(f, "name", 100);
      Post p;
      p.mod_id = id;
      p.title = c.title;
      p.author = c.author;
      p.creator = c.creator;
      p.downloads = c.downloads;
      p.description = c.description;
      p.count = 1;
      p.shots_known = true;
      if (item.contains("screenshots") && item["screenshots"].is_array())
        for (const auto& s : item["screenshots"])
          if (s.is_string()) {
            if (p.shots.size() < 3) p.shots.push_back(s.get<std::string>());
            add_picture(c, s.get<std::string>());
          }
      add_picture(c, text_of(item, "thumbnail_url", 1024));
      if (id <= 0 || c.title.empty() || c.download_url.empty()) continue;
      if (!words.empty() && lower(c.title).find(words) == std::string::npos && lower(c.creator).find(words) == std::string::npos &&
          lower(c.author).find(words) == std::string::npos)
        continue;
      ++matched;
      p.cards.push_back(std::move(c));
      result.posts.push_back(std::move(p));
    }
    result.total = (int)result.posts.size();
    result.per_page = std::max<int>(1, result.total);
    // The ones that need a plugin are counted, not listed ("3 fighters, 1 more needs a plugin").
    const std::string need = plugin == 1 ? " needs a plugin" : " need a plugin";
    if (!result.posts.empty()) result.message = counted(matched, "fighter") + (plugin > 0 ? ", " + std::to_string(plugin) + " more" + need : "");
    else if (!query.empty()) result.message = "Nothing matches the search.";
    else result.message = plugin > 0 ? "Nothing here yet: " + std::to_string(plugin) + need : "Nothing here yet.";
    host::log("mods menu: Fighters: %d listed, %d not (they need a plugin or the site's check)", matched, hidden);
  }
  std::lock_guard<std::mutex> lock(g_mutex);
  g_fighter_installed = origins;
  g_pages[key] = std::move(result);
  if (key == page_key(g_mode, g_category, g_filter, g_page)) prefetch_screen_locked(0, 0);
  return true;
}

bool fighters_run_install(const Card& card, const Post& post) {
  if (card.kind != "fighter") return false;
  std::string folder_text;
  {
    std::lock_guard<std::mutex> lock(g_mutex);
    folder_text = g_fighters_folder;
  }
  host::log("mods menu: install fighter of mod %d \"%s\" (%lld bytes, from %s)", card.mod_id, card.title.c_str(),
            (long long)card.size, log_host(card.download_url).c_str());
  std::string message, installed_folder;
  bool ok = false;
  std::error_code ec;
  const fs::path zip = fs::temp_directory_path(ec) / L"NucleusFighters" / (L"download-" + std::to_wstring(card.mod_id) + L".zip");
  if (folder_text.empty()) {
    message = "Fighters are off in this launch.";
  } else if (g_blocked.load()) {
    message = "Not during an online session.";
  } else {
    fs::create_directories(zip.parent_path(), ec);
    std::string error;
    bool too_large = false;
    // Check the hash while streaming to disk. A size supplied by the catalog
    // must never decide how much memory the download takes.
    const uint64_t limit = card.size > 0 ? (uint64_t)card.size : 256ull << 20;
    if (!host::mod_browser::get_file(card.download_url, zip.u8string(), limit, &error, &too_large, nullptr, card.sha256)) {
      message = too_large ? "The package is larger than the site said." : error.empty() ? "The download failed." : error;
    } else if (card.size >= 0 && fs::file_size(zip, ec) != (uint64_t)card.size) {
      message = "The download is not the package the site checked.";
    } else {
      const auto done = host::fighter_package::install(zip, fs::u8path(folder_text), card.variant, card.mod_id, card.title, card.sha256);
      ok = done.ok;
      installed_folder = done.folder;
      message = ok ? "Installed. Choose it on character select." : done.message;
    }
  }
  fs::remove(zip, ec);
  host::log("mods menu: install fighter of mod %d: %s%s", card.mod_id, ok ? "installed" : "failed: ", ok ? "" : message.c_str());
  const auto origins = fighter_origins(fs::u8path(folder_text));
  std::lock_guard<std::mutex> lock(g_mutex);
  g_fighter_installed = origins;
  Progress& p = g_progress[file_key(card)];
  p.state = ok ? kInstalled : kFailed;
  p.message = message;
  if (ok) {
    Card installed = card;
    installed.asset_id = "fighter:" + installed_folder;
    g_removals.erase(installed.asset_id);
    installed.fighter_folder = fs::u8path(folder_text) / fs::u8path(installed_folder);
    installed.local_picture = package_picture(installed.fighter_folder);
    queue_installed_picture_locked(std::move(installed), post);
  }
  forget_pages_locked();
  return true;
}

bool fighters_run_remove(const Card& card) {
  if (card.kind != "fighter") return false;
  std::string folder_text;
  {
    std::lock_guard<std::mutex> lock(g_mutex);
    folder_text = g_fighters_folder;
  }
  std::string error;
  const std::string name = card.asset_id.rfind("fighter:", 0) == 0 ? card.asset_id.substr(8) : std::string();
  const bool ok = host::fighter_package::remove(fs::u8path(folder_text), name, &error);
  host::log("mods menu: remove fighter %s (%s): %s", name.c_str(), card.title.c_str(), ok ? "done" : error.c_str());
  const auto origins = fighter_origins(fs::u8path(folder_text));
  std::lock_guard<std::mutex> lock(g_mutex);
  g_fighter_installed = origins;
  Progress& p = g_removals[card.asset_id];
  p.state = ok ? kRemoved : kFailed;
  p.message = ok ? "Removed." : error;
  if (ok) {
    erase_installed_picture_locked(card);
    g_progress.erase(file_key(card));
  }
  return true;
}

}  // namespace menu_internal
}  // namespace host::mods_menu
