// The Mods menu's installs and removals: the three job queues and their workers, the install and
// remove of a card, its pictures and details kept with it, Manage's installed list.
// SPDX-License-Identifier: GPL-3.0-or-later
#include "mods_menu_internal.h"
#include "mods_menu_stb.h"

namespace host::mods_menu {
namespace menu_internal {

static void attach_picture(const std::string& asset_id, const std::string& url, const char* kind, int file_id);

// <settings dir>/CosmeticMods/nucleus-details.json (beside nucleus-origins.json): per installed
// asset, what its card said when it was installed (title, who made it, description, download count),
// so Manage shows it with no connection. Text only, each field length-limited when it is written and
// again when it is read; drawable() maps it to the font's characters on the way to the game.
fs::path details_path() {
  const fs::path cache = fs::u8path(host::skins::cache_folder());
  return cache.empty() ? fs::path() : cache.parent_path() / L"CosmeticMods" / L"nucleus-details.json";
}
json read_details_locked() {
  const fs::path path = details_path();
  std::error_code ec;
  if (path.empty() || fs::file_size(path, ec) > (4u << 20) || ec) return json::object();
  std::ifstream in(path, std::ios::binary);
  const std::string body((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
  json doc = json::parse(body, nullptr, false);
  return doc.is_object() ? doc : json::object();
}
void save_details(const std::vector<std::string>& assets, const Card& card, const std::string& title) {
  if (assets.empty()) return;
  std::lock_guard<std::mutex> lock(g_details_mutex);
  const fs::path path = details_path();
  if (path.empty()) return;
  json doc = read_details_locked();
  for (const auto& id : assets)
    doc[id] = {{"title", title.substr(0, 200)}, {"creator", card.creator.substr(0, 100)}, {"author", card.author.substr(0, 100)},
               {"description", card.description.substr(0, 500)}, {"downloads", card.downloads}};
  std::error_code ec;
  fs::create_directories(path.parent_path(), ec);
  const fs::path staged = fs::path(path).concat(L".tmp");
  {
    std::ofstream out(staged, std::ios::binary | std::ios::trunc);
    out << doc.dump(2) << "\n";
    if (!out) { fs::remove(staged, ec); return; }
  }
  fs::rename(staged, path, ec);
  if (ec) fs::remove(staged, ec);
}


// Site file id -> asset, and Manage's rows (including local costume imports).
std::vector<Card> scan_installed(int category, InstalledFiles* by_file) {
  std::vector<Card> rows;
  json details;
  {
    std::lock_guard<std::mutex> lock(g_details_mutex);
    details = read_details_locked();
  }
  const auto all = host::cosmetics::assets();
  for (const auto& asset : all) {
    slippi::skin_wire::FileRef ref;
    const bool from_site = host::skins::origin_of(asset.id, &ref) && ref.file_id;
    if (from_site && by_file) (*by_file)[{asset.kind, (int)ref.file_id}] = asset.id;
    if (!from_site) {
      if (asset.kind != "character_costume" && asset.effect_part.empty()) continue;
      // A partner with a site card already carries this file in its Manage row.
      slippi::skin_wire::FileRef partner;
      if (!asset.partner_id.empty() && host::skins::origin_of(asset.partner_id, &partner) && partner.file_id) continue;
    }
    const bool stage = asset.kind == "stage_visual";
    if (asset.kind != asset_kind(category)) continue;
    Card c;
    c.asset_id = asset.id;
    c.kind = asset.kind;
    c.mod_id = (int)ref.mod_id;
    c.file_id = (int)ref.file_id;
    c.title = asset.name;
    if (!asset.effect_part.empty()) {
      c.title = asset.effect_part + " - " + c.title;
      if (!asset.available) c.title = "Broken - " + c.title;
    }
    c.character = asset.character;
    c.color = asset.costume;
    c.stage = stage ? asset.target_path : std::string();
    c.file_name = stage ? std::string() : asset.target_path;   // "PlPpNr.dat": tells Popo and Nana apart
    c.local_picture = asset.preview_path;
    c.retaken_portrait = asset.retaken_portrait;
    // A player's assigned portrait takes precedence over the package's preview.
    if (!stage && fs::u8path(asset.csp_path).filename().u8string().rfind("csp-", 0) == 0)
      c.local_picture = asset.csp_path;
    if (!stage) c.local_stock = asset.stock_path;   // beside the portrait (fetch_picture)
    if (const auto d = details.find(asset.id); d != details.end() && d->is_object()) {
      c.saved = true;
      c.creator = text_of(*d, "creator", 100);
      c.author = text_of(*d, "author", 100);
      c.description = text_of(*d, "description", 500);
      c.downloads = number_of(*d, "downloads");
      // (the title is the skin's name, which the install gave it: a name the player gave it since stays)
    }
    rows.push_back(std::move(c));
  }
  if (const auto* adapter = extra_category()) adapter->installed(category == adapter->id, rows, by_file);
  if (const auto* adapter = category_adapter(category); adapter && adapter->individual_cards)
    adapter->installed(true, rows, by_file);
  std::sort(rows.begin(), rows.end(), [](const Card& a, const Card& b) { return a.title < b.title; });
  // An Ice Climbers costume is one row here too (Popo's, with Nana's file under it): removing it
  // removes both. Nana's file is the one the catalog records as Popo's partner (installed together),
  // else the one of the same post and color.
  const auto partner_id = [&](const std::string& id) {
    for (const auto& a : all)
      if (a.id == id) return a.partner_id;
    return std::string();
  };
  for (size_t i = 0; i < rows.size();) {
    if (climber_of(rows[i]) == 2) {
      const auto free_popo = [&](const Card& c) { return climber_of(c) == 1 && c.partners.empty(); };
      auto popo = std::find_if(rows.begin(), rows.end(), [&](const Card& c) {
        return free_popo(c) && !c.asset_id.empty() && partner_id(c.asset_id) == rows[i].asset_id;
      });
      if (popo == rows.end() && rows[i].mod_id > 0 && partner_id(rows[i].asset_id).empty())
        popo = std::find_if(rows.begin(), rows.end(), [&](const Card& c) {
          return free_popo(c) && partner_id(c.asset_id).empty() && climbers_pair(c, rows[i]);
        });
      if (popo != rows.end()) {
        popo->partners.push_back(rows[i]);
        rows.erase(rows.begin() + (std::ptrdiff_t)i);
        continue;
      }
    }
    ++i;
  }
  // A recorded partner file that is no row of its own (its post lists no file for it, so it has no
  // SSBM Nucleus ids): under its costume's row all the same, so it is removed with it.
  for (auto& row : rows) {
    const std::string other = row.kind == "character_costume" ? partner_id(row.asset_id) : std::string();
    if (other.empty() || std::any_of(row.partners.begin(), row.partners.end(), [&](const Card& c) { return c.asset_id == other; }) ||
        std::any_of(rows.begin(), rows.end(), [&](const Card& c) { return c.asset_id == other; }))
      continue;
    for (const auto& a : all) {
      if (a.id != other || a.kind != "character_costume") continue;
      Card c;
      c.asset_id = a.id;
      c.kind = a.kind;
      c.mod_id = row.mod_id;
      c.title = a.name;
      c.character = a.character;
      c.color = a.costume;
      c.file_name = a.target_path;
      row.partners.push_back(std::move(c));
    }
  }
  return rows;
}

// Skins installed before without the site's portrait or stock icon (an older rule withheld every
// picture the site marked portrait_shared): each picture of its own address is fetched and kept now,
// when the skin's post is seen again (its pack opened, or its row's screen read). A few per visit.
void repicture_installed(const std::vector<Card>& cards, const InstalledFiles& by_file) {
  struct Want { std::string asset, url; const char* kind; int file_id; };
  std::vector<Want> wants;
  const auto assets = host::cosmetics::assets();
  for (const auto& c : cards) {
    const auto it = by_file.find(file_key(c));
    if (it == by_file.end()) continue;
    for (const auto& a : assets) {
      if (a.id != it->second) continue;
      if (a.csp_path.empty() && !c.withhold_csp && !c.csp_url.empty()) wants.push_back({a.id, c.csp_url, "csp", c.file_id});
      if (a.stock_path.empty() && !c.withhold_stock && !c.stock_url.empty())
        wants.push_back({a.id, c.stock_url, "stock", c.file_id});
    }
  }
  if (wants.size() > 8) wants.resize(8);
  for (const auto& w : wants) {
    if (g_blocked.load()) break;
    host::log("mods menu: card %d was installed without the site's %s, which is its own: kept now", w.file_id,
              std::string(w.kind) == "csp" ? "portrait" : "stock icon");
    attach_picture(w.asset, w.url, w.kind, w.file_id);
  }
}

// One card's file: through its own download_url when it has one, else through the site's per-file
// export (what "Add to Nucleus" has the desktop app fetch), which brings an Ice Climbers costume's
// other half too (`bundled`).
host::mod_browser::Installed install_one(const Card& c, const std::string& name, const Card* partner, bool* bundled,
                                         const std::vector<std::string>& stadium_forms = {}, bool stadium_companion = false) {
  if (bundled) *bundled = false;
  // The kind the card's category installs, and nothing else (mod_browser.h CardKind).
  host::mod_browser::CardKind kind;
  kind.kind = c.kind == "stage_visual" ? host::mod_browser::CardKind::kStageSkin
                                         : host::mod_browser::CardKind::kCostume;
  kind.fighter = fighter_file_code(c);
  kind.stage = c.stage;
  kind.stage_file = c.stage_file;
  kind.stadium_forms = stadium_forms;
  kind.stadium_companion = stadium_companion;
  // The partner file's own card of the same post, when it has one: its id, and the hash its file must have.
  kind.partner_file_id = partner ? partner->file_id : 0;
  kind.partner_sha256 = partner ? partner->sha256 : std::string();
  // An Ice Climbers card goes through the site's export first, even without a listed SHA-256. The
  // export is one download that brings both climbers' files (the other climber's from its own
  // card, or from the post's folder when the post lists a card for one climber only), where the card's
  // own download is that one climber's file alone. When the export gives nothing usable (the site cannot
  // pack it, or what it packed is refused), the card's own download is still that climber's file.
  const bool climber = kind.kind == host::mod_browser::CardKind::kCostume && climber_of(c) != 0;
  kind.require_partner = climber && partner && !c.download_url.empty() && !partner->download_url.empty();
  if (climber && !c.download_url.empty()) {
    auto packed = host::mod_browser::install_export(c.mod_id, c.file_id, c.export_url, c.file_name, name, c.sha256, kind, bundled);
    if (packed.ok || packed.skin_limit) return packed;
    if (bundled) *bundled = false;
    host::log("mods menu: card %d of mod %d: the site's export of both climbers gave nothing (%s); its own download instead",
              c.file_id, c.mod_id, packed.message.c_str());
  }
  // A skin the site lists a voice for: its sound bank comes in the export only (the card's own download
  // is the costume file alone). When the export gives nothing usable, the skin is still its own download.
  if (!climber && c.voice && kind.kind == host::mod_browser::CardKind::kCostume && !c.download_url.empty()) {
    auto packed = host::mod_browser::install_export(c.mod_id, c.file_id, c.export_url, c.file_name, name, c.sha256, kind, bundled);
    if (packed.ok || packed.skin_limit) return packed;
    if (bundled) *bundled = false;
    host::log("mods menu: card %d of mod %d: the site's export with its voice gave nothing (%s); its own download instead",
              c.file_id, c.mod_id, packed.message.c_str());
  }
  if (kind.require_partner) {
    const host::mod_browser::CostumeDownload other{partner->file_id, partner->download_url, partner->file_name,
                                                   partner->sha256, partner->size};
    auto result = host::mod_browser::install_file(c.mod_id, c.file_id, c.download_url, c.file_name, name,
                                                   c.sha256, c.size, kind, &other);
    if (bundled) *bundled = !result.partner_asset_id.empty();
    return result;
  }
  if (!c.download_url.empty())
    return host::mod_browser::install_file(c.mod_id, c.file_id, c.download_url, c.file_name, name, c.sha256, c.size, kind);
  return host::mod_browser::install_export(c.mod_id, c.file_id, c.export_url, c.file_name, name, c.sha256, kind, bundled);
}

// A skin installed through its own download_url (a DAT, no pictures in it): the card's portrait and
// stock icon from the site, each fetched once (at most 4 MB), a PNG whose size the header gives and
// that the hardened reader decodes in full before it is kept (as the importer keeps an export's
// csp.png and stc.png). Only where the skin has no picture of that kind yet.
static void attach_picture(const std::string& asset_id, const std::string& url, const char* kind, int file_id) {
  if (url.empty() || g_blocked.load()) return;
  std::string body, error;
  int status = 0;
  host::mod_browser::NetResult net;
  if (!host::mod_browser::get_text(url, &body, kMaxPictureBytes, &error, &status, host::mod_browser::kWaitPicture, &net)) {
    host::log("mods menu: card %d: its %s was not fetched (%s)", file_id, kind, error.c_str());
    return;
  }
  const auto* data = reinterpret_cast<const stbi_uc*>(body.data());
  int w = 0, h = 0, n = 0;
  bool ok = body.size() >= 8 && std::memcmp(data, "\x89PNG\r\n\x1a\n", 8) == 0 &&
            stbi_info_from_memory(data, (int)body.size(), &w, &h, &n) && w > 0 && h > 0 && w <= 1024 && h <= 1024;
  if (ok) {
    stbi_uc* px = stbi_load_from_memory(data, (int)body.size(), &w, &h, &n, 4);
    ok = px != nullptr;
    stbi_image_free(px);
  }
  if (!ok) {
    host::log("mods menu: card %d: its %s is not a PNG this reader takes (%zu bytes); not kept", file_id, kind, body.size());
    return;
  }
  std::error_code ec;
  const fs::path folder = fs::temp_directory_path(ec) / L"MeleeUnlockedNucleus" / (L"pic_" + std::to_wstring(file_id));
  fs::create_directories(folder, ec);
  const fs::path file = folder / (std::string(kind) == "csp" ? L"csp.png" : L"stc.png");
  {
    std::ofstream out(file, std::ios::binary | std::ios::trunc);
    out.write(body.data(), (std::streamsize)body.size());
  }
  const auto result = host::cosmetics::set_skin_portrait(asset_id, file.u8string(), kind);
  host::log("mods menu: card %d: its %s (%dx%d) %s%s", file_id, kind, w, h, result.ok ? "kept with " : "not kept: ",
            result.ok ? asset_id.c_str() : result.message.c_str());
  fs::remove_all(folder, ec);
}

// The name an installed skin gets: its post's title, and in a pack what tells it from the others.
// (the fighter left out of a pack's label: the select screen shows the skin under its fighter, and the
// colour comes first where its name is cut short: "DBZ Pack Goku - Red - HALO")
std::string install_name(const Card& card) {
  std::string name = card.title;
  if (!card.label.empty()) {
    std::string label = card.label;
    const std::string who = (climber_of(card) ? std::string("Ice Climbers") : fighter_label(card.character)) + " - ";
    if (card.kind == "character_costume" && label.size() > who.size() && label.compare(0, who.size(), who) == 0)
      label = label.substr(who.size());
    name += " - " + label;
  } else if (card.multiple && !card.color.empty()) {
    name += " " + card.color;
  }
  return drawable(name, 60);
}

void run_install(const Card& card, int batch, const Post& post) {
  if (fighters_run_install(card, post)) return;   // a fighter's package (mods_menu_fighters.cpp)
  if (const auto* adapter = card_adapter(card)) { adapter->install(card, batch, post); return; }
  host::log("mods menu: install card %d of mod %d (%s) through %s", card.file_id, card.mod_id, card.file_name.c_str(),
            card.download_url.empty() ? "the site's export" : card.voice ? "the site's export, which holds its voice" : "its download_url");
  std::vector<Card> partners = card.partners.empty() ? climbers_partners(card) : card.partners;
  const std::string name = install_name(card);
  std::vector<std::pair<int, std::string>> done;   // file id -> asset
  // A partner file installed with the card's that has no card of its own (no file id): kept with it.
  std::vector<std::string> unlisted;
  const int climber = card.kind == "character_costume" ? climber_of(card) : 0;
  bool bundled = false;
  host::mod_browser::Installed result;
  // Resolve the four form IDs first, so the base is installed directly under its full look ID.
  if (card.kind == "stage_visual" && partners.size() == 4) {
    std::vector<std::string> forms;
    for (const auto& form : partners) {
      result = install_one(form, name, nullptr, nullptr, {}, true);
      if (!result.ok) break;
      if (result.asset_id.empty()) {
        result.ok = false;
        result.message = "A Stadium transformation could not be installed.";
        break;
      }
      forms.push_back(result.asset_id);
      done.emplace_back(form.file_id, result.asset_id);
    }
    if (result.ok) {
      result = install_one(card, name, nullptr, nullptr, forms);
      if (result.ok) done.insert(done.begin(), {card.file_id, result.asset_id});
    }
    partners.clear();
  } else {
    result = install_one(card, name, partners.empty() ? nullptr : &partners[0], &bundled);
    if (result.ok && !result.asset_id.empty()) done.emplace_back(card.file_id, result.asset_id);
  }
  if (result.ok && bundled) {
    if (!partners.empty() && !result.partner_asset_id.empty()) done.emplace_back(partners[0].file_id, result.partner_asset_id);
    else if (!result.partner_asset_id.empty()) unlisted.push_back(result.partner_asset_id);
    partners.clear();
  }
  for (const auto& c : partners) {
    if (!result.ok) break;
    if (climber) {
      // The other climber's own card (the card's download brought one file): installed by itself and
      // recorded as the same costume. When it cannot be installed, the one climber stays installed.
      const auto other = install_one(c, name, nullptr, nullptr);
      if (other.ok && !other.asset_id.empty() && !done.empty()) {
        done.emplace_back(c.file_id, other.asset_id);
        std::string pair_error;
        if (!host::cosmetics::pair_costumes(done.front().second, other.asset_id, &pair_error))
          host::log("mods menu: card %d: its two climbers were not recorded as one costume: %s", card.file_id, pair_error.c_str());
      } else {
        if (other.skin_limit) {
          result.ok = false;
          result.skin_limit = true;
          result.message = other.message;
        }
        host::log("mods menu: card %d: the other climber's card %d was not installed: %s", card.file_id, c.file_id,
                  other.message.c_str());
      }
      continue;
    }
    result = install_one(c, name, nullptr, nullptr);
    if (result.ok && !result.asset_id.empty()) done.emplace_back(c.file_id, result.asset_id);
  }
  // An Ice Climbers costume is two files. With one climber's only (the post has no file for the other,
  // or it was refused), that one is installed and the result line says so.
  std::string one_climber;
  if (result.ok && climber && done.size() + unlisted.size() < 2) {
    one_climber = climber == 1 ? "Installed. Popo only: no Nana file."
                               : "Installed. Nana only: no Popo file.";
    host::log("mods menu: card %d of mod %d: one climber's file only (%s)%s%s", card.file_id, card.mod_id,
              climber == 1 ? "Popo's" : "Nana's", result.partner_note.empty() ? "" : ": ", result.partner_note.c_str());
  }
  host::log("mods menu: install card %d of mod %d: %s%s", card.file_id, card.mod_id,
            result.ok ? (result.already ? "already installed" : "installed") : "failed: ",
            result.ok ? "" : result.message.c_str());
  std::vector<Card> previews;
  std::string unavailable;
  if (result.ok && !done.empty()) {
    // What Manage shows offline, and (the download_url route) the card's own pictures.
    std::vector<std::string> assets;
    for (const auto& item : done) assets.push_back(item.second);
    for (const auto& id : unlisted) assets.push_back(id);
    save_details(assets, card, name);
    // A portrait (stock icon) whose address another file of its post has too (judge_pictures) is not
    // this file's for sure: not kept as this skin's own (the export's csp.png or stc.png is taken off
    // again), so the select screen and the match show its slot's own instead. A picture of its own
    // address is kept: the export's, else fetched from the site (the download_url route brings none).
    if ((card.withhold_csp || card.withhold_stock) && !result.already)
      for (const auto& asset : assets) {
        std::string ignored;
        if (card.withhold_csp) host::cosmetics::clear_skin_portrait(asset, "csp", &ignored, true);
        if (card.withhold_stock) host::cosmetics::clear_skin_portrait(asset, "stock", &ignored, true);
      }
    if (card.withhold_csp || card.withhold_stock)
      host::log("mods menu: card %d: its %s the same picture as another file's of its post: installed without it%s",
                card.file_id,
                card.withhold_csp && card.withhold_stock ? "portrait and stock icon are"
                : card.withhold_csp                     ? "portrait is"
                                                        : "stock icon is",
                result.already ? " (installed before: left as it was)" : "");
    const auto catalog = host::cosmetics::assets();
    for (const auto& [file, asset] : done) {
      const auto a = std::find_if(catalog.begin(), catalog.end(), [&](const auto& a) { return a.id == asset; });
      if (a == catalog.end()) continue;
      Card preview = card;
      preview.asset_id = asset;
      preview.file_id = file;
      preview.local_picture = a->preview_path;
      preview.local_stock = a->stock_path;
      if (card.kind == "character_costume" && file == card.file_id) {
        const auto check = host::costume_slots::playability(asset, a->target_path);
        if (check.status == host::costume_slots::Playability::Unavailable && !check.reason.empty())
          unavailable = "Unusable. " + check.reason;
        if (a->csp_path.empty() && !card.withhold_csp) attach_picture(asset, card.csp_url, "csp", file);
        if (a->stock_path.empty() && !card.withhold_stock) attach_picture(asset, card.stock_url, "stock", file);
      }
      previews.push_back(std::move(preview));
      if (!climber) break;   // a Stadium look's transformations share its Manage row
    }
    if (card.shares_portrait && !card.withhold_csp)
      host::log("mods menu: card %d: the site marks its portrait shared, but its address is its own file's: kept",
                card.file_id);
  }
  std::lock_guard<std::mutex> lock(g_mutex);
  for (auto& preview : previews) queue_installed_picture_locked(std::move(preview), post);
  Progress& p = g_progress[file_key(card)];
  if (result.ok) {
    p.state = kInstalled;
    // (47 characters at most are drawn: the reasons are check_voice's few words)
    p.message = !unavailable.empty() ? unavailable
                : !result.voice_note.empty() ? "Installed. No voice: " + result.voice_note + "."
                : result.already ? "Already installed."
                : !one_climber.empty() ? one_climber
                : result.voice ? "Installed with its voice." : "Installed.";
  } else {
    // (a card the site lists no hash for, result.unlisted, fails here too: its line says why)
    p.state = kFailed;
    p.message = result.message;
    p.slow = result.slow;
    // A file that is not the one the card names: the list is read again when it is next opened.
    if (result.mismatch)
      for (auto it = g_pages.begin(); it != g_pages.end();)
        it = it->first.rfind("0/", 0) == 0 && it->first != page_key(g_mode, g_category, g_filter, g_page) ? g_pages.erase(it)
                                                                                                       : std::next(it);
  }
  for (const auto& [file, asset] : done) g_installed[{card.kind, file}] = asset;
  if (batch != 0 && batch == g_batch.id) {
    g_batch.skin_limit |= result.skin_limit;
    ++(result.ok ? g_batch.done : g_batch.failed);
    if (g_batch.done + g_batch.failed >= g_batch.total) {
      g_batch.running = false;
      host::log("mods menu: install all of mod %d: %d installed, %d failed, %d were installed already", g_batch.mod_id,
                g_batch.done, g_batch.failed, g_batch.skipped);
    }
  }
  forget_pages_locked();
}

void run_remove(const Card& card) {
  if (fighters_run_remove(card)) return;   // an installed fighter (mods_menu_fighters.cpp)
  if (const auto* adapter = card_adapter(card)) { adapter->remove(card); return; }
  // The row's skin, and Nana's file with Popo's.
  std::vector<Card> all{card};
  if (card.kind != "stage_visual")
    for (const auto& p : card.partners) all.push_back(p);
  bool ok = true;
  std::string error;
  std::vector<std::pair<std::string, FileKind>> freed_slots;
  std::vector<int> removed_files;
  for (const auto& c : all) {
    std::string one_error, freed;
    const bool one = host::cosmetics::remove_asset(c.asset_id, &one_error, &freed);
    host::log("mods menu: remove %s (%s): %s", c.asset_id.c_str(), c.title.c_str(), one ? "done" : one_error.c_str());
    if (!one) { ok = false; if (error.empty()) error = one_error; continue; }
    removed_files.push_back(c.file_id);
    if (!freed.empty())
      freed_slots.emplace_back(freed, c.kind == "stage_visual"    ? FileKind::Stage
                                      : c.kind == "effect_visual" ? FileKind::Effect
                                                                  : FileKind::Costume);
  }
  if (ok && card.kind == "stage_visual" && !card.partners.empty()) {
    // The catalog removes a Stadium look in one operation and retains any shared transformations.
    const auto assets = host::cosmetics::assets();
    for (const auto& part : card.partners)
      if (std::none_of(assets.begin(), assets.end(), [&](const auto& asset) { return asset.id == part.asset_id; }))
        removed_files.push_back(part.file_id);
  }
  std::lock_guard<std::mutex> lock(g_mutex);
  Progress& p = g_removals[card.asset_id];
  p.state = ok ? kRemoved : kFailed;
  p.message = !ok ? error : "Removed.";
  for (const int file : removed_files) {
    g_installed.erase({card.kind, file});
    g_progress.erase({card.kind, file});
  }
  for (const auto& c : all) {
    if (std::find(removed_files.begin(), removed_files.end(), c.file_id) != removed_files.end())
      erase_installed_picture_locked(c);
  }
  for (auto& slot : freed_slots) g_republish.push_back(std::move(slot));
  // Manage keeps showing the row (as removed) until it is opened again.
}

void worker(Queue* queue) {
  for (;;) {
    Job job;
    {
      std::unique_lock<std::mutex> lock(g_mutex);
      queue->wake.wait(lock, [&] { return !queue->jobs.empty(); });
      job = std::move(queue->jobs.front());
      queue->jobs.pop_front();
      if (job.kind == Job::kPicture)
        if (const auto it = g_pictures.find(job.key.empty() ? card_key(job.card) : job.key); it != g_pictures.end())
          it->second.fetching = true;
    }
    switch (job.kind) {
    case Job::kPage: fetch_page(job.key); break;
    case Job::kPack: fetch_pack(job.key); break;
    case Job::kPicture:
      if (job.of_post) fetch_post_picture(job);
      else fetch_picture(job);
      break;
    case Job::kInstall: run_install(job.card, job.batch, job.post); break;
    case Job::kRemove: run_remove(job.card); break;
    case Job::kCardInfo: fetch_card_info(job.card, job.batch); break;
    case Job::kCounts: fetch_counts(job.batch); break;
    case Job::kEffectSet: run_effect_job(job); break;   // mods_menu_effect_slots.cpp
    case Job::kMenuParts: job.menu_parts(); break;
    }
  }
}


void start_locked(Queue& queue) {
  if (!queue.started && !g_offline.load()) {
    queue.started = true;
    // Pictures: a few at once (kPictureWorkers); the other queues one at a time.
    const int workers = &queue == &g_picture_queue ? kPictureWorkers : 1;
    for (int i = 0; i < workers; ++i) std::thread(worker, &queue).detach();
  }
}

void queue_page_locked(const std::string& key) {
  if (std::any_of(g_page_queue.jobs.begin(), g_page_queue.jobs.end(), [&](const Job& j) { return j.key == key; })) return;
  Job job;
  job.kind = Job::kPage;
  job.key = key;
  start_locked(g_page_queue);
  g_page_queue.jobs.push_back(std::move(job));
  g_page_queue.wake.notify_one();
}

void queue_pack_locked(const std::string& key) {
  if (std::any_of(g_page_queue.jobs.begin(), g_page_queue.jobs.end(),
                  [&](const Job& j) { return j.kind == Job::kPack && j.key == key; }))
    return;
  g_pack_lists[key] = PackList{};
  Job job;
  job.kind = Job::kPack;
  job.key = key;
  start_locked(g_page_queue);
  g_page_queue.jobs.push_back(std::move(job));
  g_page_queue.wake.notify_one();
}

// /cards/{id} for a post of /mods whose one card is viewed (fetch_card_info), once per card.
void queue_card_info_locked(const Card& card, int category) {
  if (g_offline.load() || g_card_info.count(file_key(card)) || g_cards_api.load() == kCardsNo) return;
  if (const auto* adapter = category_adapter(category); adapter && !adapter->individual_cards) return;
  g_card_info[file_key(card)] = kLoading;
  Job job;
  job.kind = Job::kCardInfo;
  job.card = card;
  job.batch = category;
  start_locked(g_page_queue);
  g_page_queue.jobs.push_back(std::move(job));
  g_page_queue.wake.notify_one();
}

// The fighters' counts of `category` (g_counts), asked for once for the session, first in line (the
// fighters' list makes no other request); after a failure the site may get over, again a minute
// later. Not while the hidden duplicates are listed: the counts leave them out.
void want_counts_locked(int category) {
  if (g_offline.load() || kListHiddenDuplicates || !by_fighter(category)) return;
  const auto now = std::chrono::steady_clock::now();
  const auto it = g_counts.find(category);
  if (it != g_counts.end() &&
      (it->second.status != kError || !it->second.retry || now - it->second.when < std::chrono::seconds(60)))
    return;
  Counts& c = g_counts[category];
  c = Counts{};
  c.when = now;
  Job job;
  job.kind = Job::kCounts;
  job.batch = category;
  start_locked(g_page_queue);
  g_page_queue.jobs.push_front(std::move(job));
  g_page_queue.wake.notify_one();
}

void queue_install_locked(Job job) {
  start_locked(g_install_queue);
  g_install_queue.jobs.push_back(std::move(job));
  g_install_queue.wake.notify_one();
}

}  // namespace menu_internal
}  // namespace host::mods_menu
