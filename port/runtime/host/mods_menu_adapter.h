// Shared Gallery records and callbacks used by a category adapter.
// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include "mods_menu.h"

#include <filesystem>
#include <map>
#include <mutex>
#include "nlohmann/json.hpp"

namespace host::mod_browser { enum class PictureListing; }

namespace host::mods_menu::menu_internal {

struct Card {
  int mod_id = 0, file_id = 0, downloads = 0;   // file_id: the card's `id` (the file's id in its mod)
  int64_t size = -1;                             // the file's size and SHA-256 when the site has read it
  std::string sha256;
  std::string title, description, author, creator, character, color, stage, file_name, download_url, asset_id, kind;
  std::string export_url;              // the site's per-file export, when the API gives it (else built from the ids)
  bool voice = false;                  // the site says its export carries a sound bank (the file's "voice" object)
  std::vector<std::string> pictures;   // addresses to try, best first
  std::string csp_url, stock_url;      // the file's own portrait and stock icon on the site, when it has them
  bool retaken_portrait = false;
  std::string local_picture;           // Manage: the installed skin's own validated PNG
  std::string local_stock;             // Manage: the installed skin's own stock icon (a validated PNG), shown beside it
  std::filesystem::path fighter_folder;  // Manage: the package folder that holds nucleus.json
  bool fighter_enabled = true;
  bool saved = false;                 // Manage: the details below were kept at install (works offline)
  bool default_action = false;        // Manage: this appearance slot can be restored to Default
  bool shares_portrait = false;        // its picture is also another file's of the post: it may not show this one
  // The site's portrait (stock icon) is the same address as another file's of its post, a file that is
  // not this one: it is not kept with the skin, and the viewer says the picture may differ. A picture
  // of its own address is kept, whatever portrait_shared says (judge_pictures).
  bool withhold_csp = false, withhold_stock = false;
  bool same_colour = false;            // its pack has another card of this fighter and colour (its row says the variant)
  bool hidden_duplicate = false;       // hidden on the site as a duplicate portrait (kListHiddenDuplicates)
  std::string stage_file;              // /cards: the disc file a stage card replaces, as the site's export names it
  int mod_cards = 0;                   // /cards: its mod's cards, as the site counts them (0 unknown)
  bool multiple = false;               // its post has other cards in this list
  std::string variant;                 // its file's folder, when its post has another card of the same slot
  std::string label;                   // its row in its pack's list: what tells it from the pack's other cards
  std::vector<Card> partners;          // Ice Climbers: Nana's file, installed with Popo's
};

using FileKey = std::pair<std::string, int>;  // catalog kind and site file ID
using InstalledFiles = std::map<FileKey, std::string>;
inline FileKey file_key(const Card& card) { return {card.kind, card.file_id}; }

// Browse: one post of the site, one row; a post with several cards in this list is a pack.
struct Post {
  int mod_id = 0, downloads = 0;
  std::string title, author, creator;
  std::vector<Card> cards;             // in the game's roster order, then colour
  int count = 0;                       // its skins as its row says them ("5 skins"): more than 1 is a pack
  int hidden_more = 0;                 // a post of /mods: its cards the site hides as duplicate portraits
                                       // (learnt from /cards/{id} when its one card is viewed)
  // A pack's own page in the viewer: the post's words and its picture, its first screenshot (from
  // /mods; a post of /cards learns them from /mods/{id} when its page is opened), else its first card's.
  std::string description;
  std::vector<std::string> shots;
  bool shots_known = false;
};

struct Progress {
  int state = kNotInstalled;
  std::string message;
  bool slow = false;
  bool refresh_required = false;
};

// "Install all" in a pack: its cards one after another, with the same checks as one.
struct Batch {
  int id = 0, mod_id = 0, total = 0, done = 0, failed = 0, skipped = 0;
  bool running = false;
  bool skin_limit = false;
};

struct Post;

struct CategoryAdapter {
  int id;
  const char* name;
  const char* site_type;
  const char* kind;
  const char* item_label;
  const char* empty_message;
  bool (*accepts_file)(const std::string& filename);
  std::string (*filter)();
  bool (*retry_listing)(int status);
  void (*installed)(bool show_rows, std::vector<Card>& rows, InstalledFiles* by_file);
  std::string (*describe)(const Card& card, bool in_pack);
  std::string (*replaces)(const Card& card);
  void (*install)(const Card& card, int batch, const Post& post);
  void (*remove)(const Card& card);
  std::filesystem::path (*preview)(const std::filesystem::path& settings_dir, const Card& card);
  bool individual_cards = false;
  bool (*read_card)(const nlohmann::json& item, Card& card) = nullptr;
  bool (*matches_installed)(const Card& card) = nullptr;
  host::mod_browser::PictureListing (*recover_picture)(const Card& installed, Card& listing) = nullptr;
  bool (*open_parts)(const Card& card) = nullptr;
};

const CategoryAdapter* extra_category();
bool individual_cards(int category);
bool individual_card(const Card& card);
const CategoryAdapter* category_adapter(int id);
const CategoryAdapter* card_adapter(const Card& card);

extern std::mutex g_mutex;
extern std::map<FileKey, Progress> g_progress;
extern std::map<std::string, Progress> g_removals;
extern InstalledFiles g_installed;
extern Batch g_batch;

std::string encode(const std::string& s);
std::string lower(std::string s);
std::string install_name(const Card& card);
void forget_pages_locked();
void queue_installed_picture_locked(Card card, const Post& post);
void erase_installed_picture_locked(const Card& card);

}  // namespace host::mods_menu::menu_internal
