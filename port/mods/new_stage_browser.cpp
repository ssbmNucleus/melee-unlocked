// The Mods menu's New Stages (the category menu's fifth row): stages of their own from SSBM Nucleus,
// kept by new_stages.h and played from the stage select's next pages. Shared pieces in
// mods_menu_internal.h.
//
// Browse lists approved files from /cards?type=custom_stage. A rechecks the card, downloads its file_url, verifies
// its size and SHA-256, and checks it against the card's stage_file on the disc (new_stages::check).
// The card's picture is kept for Manage and the stage-select icon.
// SPDX-License-Identifier: GPL-3.0-or-later
#include "mods_menu_internal.h"
#include "new_stages.h"

namespace host::mods_menu {
namespace menu_internal {
namespace {
constexpr int kCategory = 4;
constexpr char kNewStageChanged[] = "This stage changed on the site; refresh the list.";

bool read_stage_card(const json& j, Card& c) {
  c.download_url = text_of(j, "file_url", 1024);
  c.stage_file = text_of(j, "stage_file", 64);
  c.stage = text_of(j, "stage", 64);
  c.mod_cards = number_of(j, "mod_card_count");
  if (c.title.empty()) c.title = stem_of(c);
  if (c.mod_cards > 1) {
    std::string stem = drawable(stem_of(c), 200);
    const std::string prefix = lower(drawable(c.title, 200)) + " ";
    if (lower(stem).rfind(prefix, 0) == 0) stem.erase(0, prefix.size());
    c.title += " - " + (stem.empty() ? std::to_string(c.file_id) : stem);
  }
  card_pictures(j, c);
  return true;
}

// Recover a New Stages preview only from an approved card for the installed bytes.
host::mod_browser::PictureListing recover_new_stage_picture(const Card& installed, Card& listing) {
  using host::mod_browser::PictureListing;
  if (installed.sha256.empty()) return PictureListing::Missing;
  const std::string path = "/cards?type=custom_stage&mod_id=" + std::to_string(installed.mod_id) +
                           "&limit=" + std::to_string(kCardsPerPage);
  std::string cursor;
  Card fallback;
  std::set<int> matches;
  for (int page = 0; page < 4; ++page) {
    std::string body;
    const auto status = host::mod_browser::get_picture_listing(
        path + (cursor.empty() ? "" : "&cursor=" + encode(cursor)), &body, kMaxPageBytes);
    if (status != PictureListing::Ready) return status;
    const json j = json::parse(body, nullptr, false);
    const auto data = j.find("data");
    if (data == j.end() || !data->is_array()) return PictureListing::Failed;
    for (const auto& item : *data) {
      Card card;
      if (!card_of(item, kCategory, card) || card.mod_id != installed.mod_id || card.sha256 != installed.sha256)
        continue;
      if (card.file_id == installed.file_id) {
        listing = std::move(card);
        return PictureListing::Ready;
      }
      if (matches.insert(card.file_id).second && matches.size() == 1) fallback = std::move(card);
    }
    cursor = text_of(j, "next_cursor", 512);
    if (cursor.empty()) {
      if (matches.size() != 1) return PictureListing::Missing;
      listing = std::move(fallback);
      return PictureListing::Ready;
    }
  }
  return PictureListing::Failed;
}


void new_stages_installed(bool show, std::vector<Card>& rows, InstalledFiles*) {
  if (!show) return;
  for (const auto& m : host::new_stages::list()) {
    Card c;
    c.asset_id = "newstage:" + m.id;
    c.kind = "new_stage";
    c.mod_id = m.mod_id;
    c.file_id = m.file_id;
    c.title = m.name;
    c.creator = m.creator;
    c.author = m.author;
    c.description = m.description;
    c.downloads = m.downloads;
    c.file_name = m.file_name;
    c.stage_file = m.base;
    c.sha256 = m.source_sha256.empty() ? m.sha256 : m.source_sha256;
    c.local_picture = m.picture;
    c.saved = true;
    rows.push_back(std::move(c));
  }
}

// The viewer's second line: the stage it is played over.
std::string new_stage_what(const Card& c, bool) {
  const std::string name = host::new_stages::base_name(c.stage_file);
  return name.empty() ? "New stage" : "Built on " + name;
}

static bool recheck_card(const Card& picked, Card& current) {
  const std::string url = host::mod_browser::api_address() + "/cards/" + std::to_string(picked.file_id) +
                          "?type=" + site_type(kCategory);
  json j;
  int status = 0;
  std::string error;
  return get_json(url, &j, &status, &error) && j.is_object() && j.contains("data") &&
         card_of(j["data"], kCategory, current) && current.file_id == picked.file_id &&
         current.stage_file == picked.stage_file && current.size == picked.size && current.sha256 == picked.sha256;
}

void run_new_stage_install(const Card& card, int batch, const Post& post) {
  const std::string base = card.stage_file;
  host::log("mods menu: install new stage card %d of mod %d (%s) over %s", card.file_id, card.mod_id,
            card.file_name.c_str(), base.c_str());
  std::string error, body, added_id;
  Card current;
  bool ok = false, slow = false, changed = false;
  if (host::new_stages::base_name(base).empty()) {
    error = "The card does not list a supported replacement stage.";
  } else if (card.download_url.empty()) {
    error = "This file has no download of its own.";
  } else if (card.size < 0 || card.sha256.size() != 64) {
    error = "The card is missing a valid file size or checksum.";
  } else if (static_cast<uint64_t>(card.size) > host::new_stages::kMaxBytes) {
    error = "The file is larger than this game takes.";
  } else if (host::new_stages::matches_card(card.file_id, base, card.sha256)) {
    ok = true;
  } else if (!recheck_card(card, current)) {
    changed = true;
    error = kNewStageChanged;
  } else if (current.download_url.empty()) {
    error = "This file has no download of its own.";
  } else {
    host::mod_browser::NetResult net;
    if (!host::mod_browser::get_text(current.download_url, &body, static_cast<uint64_t>(card.size), &error, nullptr,
                                     host::mod_browser::kWaitFile, &net)) {
      slow = net.timed_out;
      if (net.too_large) error = "The download size does not match the card.";
      else if (error.empty()) error = "The file could not be downloaded.";
    } else if (static_cast<int64_t>(body.size()) != card.size) {
      error = "The download size does not match the card.";
    } else if (host::http::sha256_hex(body.data(), body.size()) != card.sha256) {
      error = "The download checksum does not match the card.";
    } else {
      std::vector<uint8_t> retail;
      uint32_t length = 0;
      const auto* services = host::new_stages::mounted_services();
      const int found = services ? services->read_mounted(services->ctx, base.c_str(), nullptr, 0, &length)
                                 : MU_CONTENT_MISSING;
      if (found == MU_CONTENT_IO_ERROR) error = "The game disc could not be read. Try again.";
      if (found == MU_CONTENT_OK && length && length <= 64u * 1024 * 1024) {
        retail.resize(length);
        if (services->read_mounted(services->ctx, base.c_str(), retail.data(), length, &length) != MU_CONTENT_OK)
          error = "The game disc could not be read. Try again.";
      }
      const std::vector<uint8_t> bytes(body.begin(), body.end());
      host::new_stages::Installed info;
      info.base = base;
      info.name = install_name(card);
      info.creator = card.creator;
      info.author = card.author;
      info.description = card.description;
      info.file_name = card.file_name;
      info.mod_id = card.mod_id;
      info.file_id = card.file_id;
      info.downloads = card.downloads;
      info.source_sha256 = card.sha256;
      if (error.empty()) ok = host::new_stages::install(info, bytes, retail, {}, &error, &added_id);
    }
  }
  host::log("mods menu: install new stage card %d: %s%s", card.file_id, ok ? "installed" : "failed: ", ok ? "" : error.c_str());
  std::lock_guard<std::mutex> lock(g_mutex);
  if (changed) refresh_category_on_open_locked(kCategory);
  Progress& p = g_progress[file_key(card)];
  p.refresh_required = changed;
  if (ok) {
    p.state = kInstalled;
    p.message = added_id.empty() ? "Already installed." : "Installed: on the stage select's next page.";
    if (!added_id.empty()) {
      current.asset_id = "newstage:" + added_id;
      queue_installed_picture_locked(std::move(current), post);
    }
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

void run_new_stage_remove(const Card& card) {
  const std::string id = card.asset_id.rfind("newstage:", 0) == 0 ? card.asset_id.substr(9) : std::string();
  std::string error;
  const bool ok = !id.empty() && host::new_stages::remove(id, &error);
  if (id.empty()) error = "It is not a new stage.";
  host::log("mods menu: remove %s (%s): %s", card.asset_id.c_str(), card.title.c_str(), ok ? "done" : error.c_str());
  std::lock_guard<std::mutex> lock(g_mutex);
  Progress& p = g_removals[card.asset_id];
  p.state = ok ? kRemoved : kFailed;
  p.message = ok ? "Removed." : error;
  if (!ok) return;
  erase_installed_picture_locked(card);
  g_progress.erase(file_key(card));
}

std::filesystem::path preview(const std::filesystem::path& settings_dir, const Card& card) {
  if (card.asset_id.rfind("newstage:", 0) != 0) return {};
  return settings_dir / host::new_stages::kDataDirectory / std::filesystem::u8path(card.asset_id.substr(9) + "-preview.png");
}
}  // namespace

const CategoryAdapter* optional_stage_category() {
  static const CategoryAdapter adapter{kCategory, "New Stages", "custom_stage", "new_stage", " new stage",
      "No new stages installed yet.", nullptr, nullptr, nullptr, new_stages_installed, new_stage_what,
      nullptr, run_new_stage_install, run_new_stage_remove, preview,
      true, read_stage_card, [](const Card& card) {
        return host::new_stages::matches_card(card.file_id, card.stage_file, card.sha256);
      }, recover_new_stage_picture};
  return &adapter;
}

}  // namespace menu_internal
}  // namespace host::mods_menu
