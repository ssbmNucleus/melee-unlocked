// The in-game Mods menu's host half: the session's state and the entry points (mods_menu.h). The
// parts are in mods_menu_*.cpp; mods_menu_internal.h lists what they share.
// SPDX-License-Identifier: GPL-3.0-or-later
#include "mods_menu_internal.h"
#include "mu_menu_parts_wire.h"
#include "http_client.h"
#include "../abi/mu_commands.h"

#include <cstdlib>
#include <windows.h>
#include <bcrypt.h>
#if defined(__APPLE__)
#include <CommonCrypto/CommonHMAC.h>
#elif !defined(_WIN32)
#include <openssl/hmac.h>
#endif

namespace host::mods_menu {
namespace menu_internal {
// The session's state, every variable the files share (mods_menu_internal.h declares them), defined
// here in the order the one file defined them, so they are built and torn down in that order.

std::mutex g_mutex;
// The queues are never torn down (as host_log.cpp's writer's condition variable). Their workers are
// detached and wait on them for the rest of the process, and a plain exit() (a test's main returning,
// or Xlib's error handler) runs static destructors: glibc's pthread_cond_destroy then waits forever for
// those waiters, so the process hung after its last line (Windows does not wait). Joining the workers at
// exit instead would make quitting wait for a request still in flight. The game itself ends through
// end_process, which runs no destructors.
Queue& g_page_queue = *new Queue;
Queue& g_picture_queue = *new Queue;
Queue& g_install_queue = *new Queue;
std::atomic<bool> g_blocked{false};
int g_mode = 0, g_category = 0, g_filter = 0, g_page = 0;
int g_pack = 0;                           // Browse: the pack (mod id) whose cards are listed, 0 none
int g_pack_page = 0;
// Browse is one continuous list: g_page is its last batch read (page key g_page holds every post up to
// it); g_more the next batch being read for it while the player scrolls toward its end, -1 none.
int g_more = -1;
// Browse Characters starts with the list of fighters (g_picking): "All fighters" and each fighter in
// the game's roster order; A on one is its posts, B there back to the fighters. The last one chosen
// is where the fighters' list opens next, for the session.
bool g_picking = false;
int g_last_fighter = 0;
std::map<std::string, Page> g_pages;      // by page key, for the session
std::map<std::string, Stream> g_streams;  // Browse: by list key and source ("/m" /mods, "/c" /cards)
std::map<FileKey, int> g_card_info;           // /cards/{id} asked for a post of /mods's one card: typed file ID -> status
std::string g_last_opened;                // the viewer's card last logged (its key)
std::map<std::string, Picture> g_pictures;  // by card key, for the session (the oldest go past kPicturesKept)
std::map<FileKey, Progress> g_progress;   // installs, by typed file ID
std::set<int> g_refresh_categories;
void refresh_category_on_open_locked(int category) { g_refresh_categories.insert(category); }
std::map<std::string, Progress> g_removals;   // removals, by asset id
std::vector<std::pair<std::string, FileKind>> g_republish;   // disc files to publish again (take_republish)
InstalledFiles g_installed;              // typed file ID -> asset ID, from the installed skins' origins
bool g_installed_known = false;
uint32_t g_picture_generation = 0;
Batch g_batch;
std::atomic<int> g_cards_api{kCardsUnknown};
// Browse's search (the game's name entry): "" none. Each search has its own id in the page keys.
std::string g_query;
int g_query_id = 0;
std::map<int, int> g_category_query_bases;
std::map<int, std::string> g_queries;
std::map<std::string, PackList> g_pack_lists;
std::map<int, Counts> g_counts;   // by category
// The installed cards' details file (mods_menu_install.cpp).
std::mutex g_details_mutex;
// The pictures' copies on disk (mods_menu_pictures.cpp).
std::mutex g_disk_mutex;
uint64_t g_disk_bytes = 0;
bool g_disk_counted = false;
std::atomic<bool> g_offline{false};   // tests: nothing is fetched, installed or removed
// Fighters (mods_menu_fighters.cpp).
std::string g_fighters_folder;                     // set_fighters_folder; empty: none this run
std::map<int, std::string> g_fighter_installed;    // post id -> folder, from the fighters' nucleus.json

}  // namespace menu_internal

void set_blocked(bool blocked) { g_blocked.store(blocked); }

namespace {
constexpr char kNonceHeader[] = "X-Nucleus-Portrait-Nonce";
constexpr char kProofHeader[] = "X-Nucleus-Portrait-Proof";

struct PortraitLink {
  std::string base, token;

  PortraitLink() {
    const char* port_env = std::getenv("NUCLEUS_PORTRAIT_PORT");
    const char* token_env = std::getenv("NUCLEUS_PORTRAIT_TOKEN");
    const std::string port = port_env ? port_env : "";
    token = token_env ? token_env : "";
#ifdef _WIN32
    _putenv_s("NUCLEUS_PORTRAIT_TOKEN", "");
    SetEnvironmentVariableW(L"NUCLEUS_PORTRAIT_TOKEN", nullptr);
#else
    unsetenv("NUCLEUS_PORTRAIT_TOKEN");
#endif
    if (!port.empty() && port.size() <= 5 && port.find_first_not_of("0123456789") == std::string::npos &&
        std::stoi(port) >= 1 && std::stoi(port) <= 65535 && token.size() == 64 &&
        token.find_first_not_of("0123456789abcdef") == std::string::npos) {
      base = "http://127.0.0.1:" + port;
    } else {
      token.clear();
    }
  }
};

const PortraitLink& portrait_link() {
  static const PortraitLink link;
  return link;
}

std::string hex_digest(const unsigned char (&bytes)[32]) {
  constexpr char digits[] = "0123456789abcdef";
  std::string hex;
  hex.reserve(64);
  for (unsigned char byte : bytes) {
    hex += digits[byte >> 4];
    hex += digits[byte & 15];
  }
  return hex;
}

std::string portrait_proof(const std::string& key, const char* direction,
                           const std::string& nonce, const std::string& route) {
  // Distinct messages let both sides prove possession without sending the launch token.
  const std::string message = std::string(direction) + '\n' + nonce + '\n' + route;
  unsigned char digest[32];
#ifdef _WIN32
  BCRYPT_ALG_HANDLE algorithm = nullptr;
  if (BCryptOpenAlgorithmProvider(&algorithm, BCRYPT_SHA256_ALGORITHM, nullptr, BCRYPT_ALG_HANDLE_HMAC_FLAG) < 0)
    return {};
  const bool ok = BCryptHash(algorithm, (PUCHAR)key.data(), (ULONG)key.size(),
                             (PUCHAR)message.data(), (ULONG)message.size(), digest, sizeof digest) >= 0;
  BCryptCloseAlgorithmProvider(algorithm, 0);
  if (!ok) return {};
#elif defined(__APPLE__)
  CCHmac(kCCHmacAlgSHA256, key.data(), key.size(), message.data(), message.size(), digest);
#else
  if (!HMAC(EVP_sha256(), key.data(), (int)key.size(),
            (const unsigned char*)message.data(), message.size(), digest, nullptr)) return {};
#endif
  return hex_digest(digest);
}

struct Retake {
  std::string asset, model_hash;
  std::vector<std::string> poses;
  std::chrono::steady_clock::time_point next_check{};
  MuPortraitState state = MU_PORTRAIT_OFFLINE;
  bool busy = false;
};
Retake g_retake;  // guarded by the menu mutex, including worker results
uint64_t g_portrait_request = 0;

void cancel_portrait_locked() {
  ++g_portrait_request;
  g_retake = {};
}

void portrait_request(uint64_t serial, std::string asset, std::string hash, std::string pose,
                      cosmetics::PortraitInstall install) {
  const bool render = install.first != 0;
  auto state = MU_PORTRAIT_OFFLINE;
  std::string model_hash;
  std::vector<std::string> poses;
  std::vector<uint8_t> png;
  try {
    const auto& link = portrait_link();
    const std::string route = (render ? "/retake/" : "/poses/") + asset;
    unsigned char random[32];
    if (BCryptGenRandom(nullptr, random, sizeof random, BCRYPT_USE_SYSTEM_PREFERRED_RNG) == 0) {
      const std::string nonce = hex_digest(random);
      const auto auth = portrait_proof(link.token, "request", nonce, route);
      const auto proof = portrait_proof(link.token, "response", nonce, route);
      if (!auth.empty() && !proof.empty()) {
        http::Request request;
        request.url = link.base + route;
        request.headers = {std::string(kNonceHeader) + ": " + nonce, "X-Nucleus-Portrait-Token: " + auth};
        request.required_header = {kProofHeader, proof};
        request.allow_loopback_http = true;
        request.max_redirects = 0;
        request.resolve_ms = request.connect_ms = request.send_ms = 700;
        request.receive_ms = render ? 90000 : 1500;
        request.max_bytes = render ? 1024 * 1024 : 256 * 1024;
        request.log = render;
        if (render) {
          request.method = "POST";
          request.headers.emplace_back("Content-Type: application/json");
          request.body = json{{"pose", pose.empty() ? json(nullptr) : json(pose)}, {"modelHash", hash}}.dump();
        }
        const auto response = http::fetch(request);
        if (!response.status || response.error == http::Error::HeaderMismatch) {
          host::log("portrait link: no authenticated response");
        } else {
          state = MU_PORTRAIT_FAILED;
          if (response.ok() && render && response.content_type == "image/png") {
            png.assign(response.body.begin(), response.body.end());
          } else if (response.ok() && !render) {
            const auto data = json::parse(response.body);
            model_hash = data.at("modelHash").get<std::string>();
            const auto& names = data.at("poses");
            if (model_hash.size() == 64 && names.is_array() && !names.empty() && names.size() <= 65535 &&
                names.front().is_null()) {
              poses.emplace_back();
              for (size_t i = 1; i < names.size(); ++i) {
                auto name = names[i].get<std::string>();
                if (name.empty() || name.size() >= MU_PORTRAIT_KEY || name.find('\0') != std::string::npos)
                  throw std::runtime_error("invalid saved pose name");
                poses.push_back(std::move(name));
              }
              state = MU_PORTRAIT_READY;
            }
          }
        }
      }
    }
  } catch (const std::exception& error) {
    host::log("portrait retake: %s", error.what());
  }

  std::lock_guard<std::mutex> lock(g_mutex);
  if (serial != g_portrait_request) return;
  if (!png.empty()) {
    const auto picture = cosmetics::retake_skin_portrait(asset, hash, install, png, pose);
    if (!picture.empty()) {
      state = MU_PORTRAIT_SAVED;
      for (auto& [key, page] : g_pages)
        for (auto& card : page.cards)
          if (card.asset_id == asset) {
            card.local_picture = picture;
            card.retaken_portrait = true;
            g_pictures.erase(card_key(card));
            drop_installed_picture(card);
          }
      host::log("portrait retake: saved %s", asset.c_str());
    }
  }
  g_retake.busy = false;
  g_retake.state = state;
  g_retake.next_check = std::chrono::steady_clock::now() + std::chrono::seconds(2);
  if (state == MU_PORTRAIT_READY) {
    g_retake.model_hash = std::move(model_hash);
    g_retake.poses = std::move(poses);
  }
}
}  // namespace

void init_portrait_link() { portrait_link(); }

void cancel_portrait_retake() {
  std::lock_guard<std::mutex> lock(g_mutex);
  cancel_portrait_locked();
}

void portrait_retake(int row, int op, int index, const std::string& pose, std::vector<uint8_t>& reply) {
  std::lock_guard<std::mutex> lock(g_mutex);
  if (g_mode != 1 || g_category != kCharacters || row < 0) return;
  const auto rows = rows_locked(current_locked());
  if (row >= (int)rows.size() || !rows[row].card) return;
  const auto& card = *rows[row].card;
  if (card.asset_id.empty() || state_locked(card) != kInstalled) return;
  if (portrait_link().base.empty()) { reply = {MU_PORTRAIT_OFFLINE}; return; }
  if (g_retake.asset != card.asset_id) {
    cancel_portrait_locked();
    g_retake.asset = card.asset_id;
  }
  cosmetics::PortraitInstall install{};
  if (op == MU_PORTRAIT_PICK && !g_retake.busy && g_retake.state == MU_PORTRAIT_READY) {
    if (std::find(g_retake.poses.begin(), g_retake.poses.end(), pose) != g_retake.poses.end())
      install = cosmetics::portrait_install(card.asset_id, g_retake.model_hash);
    g_retake.state = install.first ? MU_PORTRAIT_RENDERING : MU_PORTRAIT_FAILED;
  }
  const bool check = op == MU_PORTRAIT_OPEN ||
                     (op == MU_PORTRAIT_STATUS && std::chrono::steady_clock::now() >= g_retake.next_check);
  if (op == MU_PORTRAIT_OPEN || (check && g_retake.next_check.time_since_epoch().count() == 0))
    g_retake.state = MU_PORTRAIT_CHECKING;
  if (!g_retake.busy && (install.first || check)) {
    g_retake.busy = true;
    std::thread(portrait_request, ++g_portrait_request, g_retake.asset, g_retake.model_hash, pose, install).detach();
  }
  reply = {(uint8_t)g_retake.state};
  if (op != MU_PORTRAIT_LIST || g_retake.state != MU_PORTRAIT_READY) return;
  put_u16(reply, (int)g_retake.poses.size());
  for (int i = index; i < (int)g_retake.poses.size() && i < index + MU_PORTRAIT_ROWS; ++i) {
    const auto& name = g_retake.poses[i];
    put(reply, i == 0 ? "Default pose" : drawable(name, MU_PORTRAIT_NAME - 1), MU_PORTRAIT_NAME);
    put(reply, name, MU_PORTRAIT_KEY);
  }
}

void set_fighters_folder(const std::string& folder_utf8) {
  std::lock_guard<std::mutex> lock(g_mutex);
  g_fighters_folder = folder_utf8;
}

void open(int mode, int category, bool again) {
  std::lock_guard<std::mutex> lock(g_mutex);
  const int m = mode == 1 ? 1 : 0, c = category_of(category);
  // Back from the search's name entry to the same list: its fighter, page and search stay (the search
  // sent from the name entry has already set them).
  if (again && m == g_mode && c == g_category) {
    host::log("mods menu: %s, %s again%s%s%s", g_mode ? "Manage" : "Browse", category_name(g_category),
              g_query.empty() ? "" : ", search \"", g_query.c_str(), g_query.empty() ? "" : "\"");
    return;
  }
  g_mode = m;
  g_category = c;
  reset_parts_locked();
  // Browse Characters and Effects: the fighters first, on the one chosen last.
  g_picking = m == 0 && by_fighter(c);
  g_filter = g_picking ? g_last_fighter : 0;
  g_page = 0;
  g_more = -1;
  g_pack = 0;
  g_pack_page = 0;
  g_query.clear();   // a search lasts while its list is open
  g_query_id = 0;
  if (m == 0 && individual_cards(c)) {
    int& query_base = g_category_query_bases[c];
    if (g_refresh_categories.erase(c)) {
      // Give the next browse a fresh cache key while any old list requests finish.
      query_base = g_queries.empty() ? 1 : g_queries.rbegin()->first + 1;
      g_queries[query_base] = "";
      for (auto it = g_progress.begin(); it != g_progress.end();) {
        const bool failed_stage = it->first.first == asset_kind(c) && it->second.state == kFailed;
        it = failed_stage ? g_progress.erase(it) : std::next(it);
      }
    }
    g_query_id = query_base;
  }
  if (g_mode == 1) forget_pages_locked();   // Manage: what is installed now
  if (stages_open_locked()) return;         // Stages: the six first (mods_menu_stages.cpp)
  if (effects_open_locked()) return;        // Manage Effects: the fighters with effects (mods_menu_effect_slots.cpp)
  host::log("mods menu: %s, %s%s", g_mode ? "Manage" : "Browse", category_name(g_category),
            g_picking ? ", the fighters" : "");
}

bool change(int op, int row) {
  std::lock_guard<std::mutex> lock(g_mutex);
  if (op >= MU_MENU_PARTS_OPEN && op <= MU_MENU_PARTS_BACK) {
    const auto* adapter = category_adapter(g_category);
    if (g_mode != 0) return false;
    if (op != MU_MENU_PARTS_OPEN) return parts_change_locked(op, row);
    if (g_blocked.load()) return false;
    const auto rows = rows_locked(current_locked());
    if (row < 0 || row >= (int)rows.size()) return false;
    const auto& source = rows[(size_t)row];
    if (g_category == kEffects && source.post) return open_effect_parts_locked(*source.post);
    return adapter && adapter->open_parts && source.card && adapter->open_parts(*source.card);
  }
  if (op == 11 && g_mode == 1 && g_category == kFighters) return toggle_fighter_locked(row);
  // Stages: the six, a stage's posts or pool (mods_menu_stages.cpp); the rest as for Characters' posts.
  if (const int staged = stages_change_locked(op, row); staged >= 0) return staged != 0;
  // Effects: a fighter's moves, a move's effects (mods_menu_effect_slots.cpp); the posts as Characters'.
  if (const int moved = effects_change_locked(op, row); moved >= 0) return moved != 0;
  // The fighters' list (Browse Characters' first): A on a row is that fighter's posts; nothing else
  // changes it. B in a fighter's posts (not in a pack) is back to it, the search ended.
  if (g_picking) {
    const auto& order = roster_filters();
    if (op != 9 || g_mode != 0 || !by_fighter(g_category) || row < 0 || row >= (int)order.size()) return false;
    g_filter = g_last_fighter = order[(size_t)row];
    g_picking = false;
    g_page = 0;
    g_more = -1;
    g_pack = 0;
    g_pack_page = 0;
    host::log("mods menu: fighter %s", g_filter > 0 ? characters()[(size_t)g_filter].c_str() : "all");
    return true;
  }
  if (op == 10) {
    if (g_mode != 0 || !by_fighter(g_category) || g_pack != 0) return false;
    g_picking = true;
    g_last_fighter = g_filter;
    g_page = 0;
    g_more = -1;
    g_query.clear();
    g_query_id = 0;
    host::log("mods menu: back to the fighters");
    return true;
  }
  Page& page = current_locked();
  const Post* pack = pack_locked(page);
  switch (op) {
  case 0:     // (a continuous list has no page before)
    if (pack) { if (g_pack_page == 0) return false; --g_pack_page; return true; }
    return false;
  case 1:
    if (pack) {
      if ((size_t)(g_pack_page + 1) * kPackPerPage >= pack->cards.size()) return false;
      ++g_pack_page;
      return true;
    }
    // More posts at the list's end, read in the background while the rows read so far stay: the
    // next batch only, one at a time ("Loading..." at the end meanwhile; the list grows when it is in).
    if (g_mode != 0 || page.status != kReady || !page.has_next) return false;
    if (g_more >= 0) {
      const std::string key = page_key(g_mode, g_category, g_filter, g_more);
      const auto it = g_pages.find(key);
      if (it == g_pages.end() || it->second.status != kError) return false;   // on its way
      g_pages.erase(it);   // it failed: ask again
      g_pages.emplace(key, Page{});
      queue_page_locked(key);
      return true;
    }
    g_more = g_page + 1;
    {
      const std::string key = page_key(g_mode, g_category, g_filter, g_more);
      g_pages.erase(key);
      g_pages.emplace(key, Page{});
      queue_page_locked(key);
    }
    return true;
  case 2: case 3: {   // L and R: the fighter before or after in the roster ("All fighters" first)
    if (g_mode != 0 || !by_fighter(g_category) || pack) return false;
    const auto& order = roster_filters();
    const int n = (int)order.size();
    g_filter = g_last_fighter = order[(size_t)((roster_row(g_filter) + (op == 3 ? 1 : n - 1)) % n)];
    g_page = 0;
    g_more = -1;
    return true;
  }
  case 4: {
    if (page.status != kError) return false;
    g_pages.erase(page_key(g_mode, g_category, g_filter, g_page));
    g_more = -1;
    current_locked();
    return true;
  }
  case 5: {   // A on a pack's row: its cards
    const auto rows = rows_locked(page);
    if (pack || row < 0 || row >= (int)rows.size() || rows[(size_t)row].kind != kRowPack) return false;
    g_pack = rows[(size_t)row].post->mod_id;
    g_pack_page = 0;
    host::log("mods menu: pack %d \"%s\" (%zu cards on its row)", g_pack, rows[(size_t)row].post->title.c_str(),
              rows[(size_t)row].post->cards.size());
    // The pack's own list from /cards (its cards the site shows), read now, once;
    // until then (or on a site without it) the cards its row read.
    if (g_cards_api.load() != kCardsNo) {
      const std::string key = pack_key(g_category, g_filter, g_pack);
      const auto it = g_pack_lists.find(key);
      if (it == g_pack_lists.end() || it->second.status == kError) queue_pack_locked(key);
    }
    return true;
  }
  case 6:     // B in a pack's list: back to the posts
    if (g_pack == 0) return false;
    g_pack = 0;
    g_pack_page = 0;
    return true;
  case 7: {   // "Install all": the pack's cards not installed yet, one after another
    if (!kInstallAll || !pack || g_category == kEffects || g_blocked.load() || g_batch.running) return false;
    g_batch = Batch{g_batch.id + 1, pack->mod_id, 0, 0, 0, 0, true};
    for (const auto& c : pack->cards) {
      const int state = state_locked(c);
      if (state == kInstalled || state == kDownloading || c.mod_id <= 0 || c.file_id <= 0) {
        ++g_batch.skipped;
        continue;
      }
      g_progress[file_key(c)] = {kDownloading, "", false};
      Job job;
      job.kind = Job::kInstall;
      job.card = c;
      copy_picture_post(job, pack);
      job.batch = g_batch.id;
      queue_install_locked(std::move(job));
      ++g_batch.total;
    }
    if (g_batch.total == 0) g_batch.running = false;
    host::log("mods menu: install all of pack %d: %d to install, %d installed already", pack->mod_id, g_batch.total,
              g_batch.skipped);
    return true;
  }
  }
  return false;
}

bool search(const std::string& words) {
  std::string q;
  for (const unsigned char c : words) q += c < 0x20 || c >= 0x7F ? ' ' : (char)c;
  q = drawable(q, 24);
  while (!q.empty() && q.front() == ' ') q.erase(q.begin());
  std::lock_guard<std::mutex> lock(g_mutex);
  if (q == g_query) return false;
  g_query = q;
  const int oldest_query = individual_cards(g_category) ? g_category_query_bases[g_category] : 0;
  g_query_id = oldest_query;
  if (!q.empty()) {
    for (const auto& [id, text] : g_queries)
      if (id >= oldest_query && text == q) g_query_id = id;
    if (g_query_id == oldest_query) {
      g_query_id = g_queries.empty() ? 1 : g_queries.rbegin()->first + 1;
      g_queries[g_query_id] = q;
    }
  }
  g_mode = 0;
  g_page = 0;
  g_more = -1;
  g_pack = 0;
  g_pack_page = 0;
  g_picking = false;
  host::log("mods menu: search %s%s%s", q.empty() ? "ended" : "\"", q.c_str(), q.empty() ? "" : "\"");
  return true;
}


bool action(int row, int file_id) {
  if (g_blocked.load()) return false;
  std::lock_guard<std::mutex> lock(g_mutex);
  if (g_picking) return false;
  if (g_mode == 0 && g_category == kEffects) return false;  // Particles always installs through the checklist.
  const Page& page = current_locked();
  const auto rows = rows_locked(page);
  if (row < 0 || row >= (int)rows.size() || rows[(size_t)row].kind != kRowCard) return false;
  const Card* c = rows[(size_t)row].card;
  if (file_id != 0 && c->file_id != file_id) {
    // The list changed under the viewer (a pack's own list came, a post turned out to be a pack): the
    // row is another card now, not the one the player saw.
    host::log("mods menu: A on row %d refused: the viewer showed card %d, the row is card %d now", row, file_id, c->file_id);
    return false;
  }
  host::log("mods menu: A on row %d \"%s\": card %d (%s)", row, drawable(c->label.empty() ? c->title : c->label, 60).c_str(),
            c->file_id, c->file_name.c_str());
  const int state = state_locked(*c);
  Job job;
  job.card = *c;
  if (g_mode == 1) {
    if (state == kRemoving || state == kRemoved || c->asset_id.empty()) return false;
    g_removals[c->asset_id] = {kRemoving, "", false};
    job.kind = Job::kRemove;
  } else {
    if (state == kDownloading || state == kInstalled || c->mod_id <= 0 || c->file_id <= 0) return false;
    g_progress[file_key(*c)] = {kDownloading, "", false};
    job.kind = Job::kInstall;
    copy_picture_post(job, rows[(size_t)row].post);
  }
  queue_install_locked(std::move(job));
  return true;
}

std::vector<std::pair<std::string, FileKind>> take_republish() {
  std::lock_guard<std::mutex> lock(g_mutex);
  return std::exchange(g_republish, {});
}

void set_offline_for_test(bool offline) { g_offline.store(offline); }

bool load_browse_page_for_test(int category, int filter, const std::string& body) {
  const json j = json::parse(body, nullptr, false);
  const int n = (int)characters().size();
  filter = filter > 0 && filter < n ? filter : 0;
  const std::string character = filter > 0 ? characters()[filter] : std::string();
  Page page;
  int cards = 0, packs = 0;
  // A /cards reply (its items have mod_id) or a /mods one.
  const bool cards_body = !j.is_discarded() && j.is_object() && j.contains("data") && j["data"].is_array() &&
                          !j["data"].empty() && j["data"][0].is_object() && j["data"][0].contains("mod_id");
  Stream stream;
  stream.from_cards = cards_body;
  const bool ok = !j.is_discarded() && stream_add(j, category, cards_body ? std::string() : character, stream);
  if (ok) {
    page = screen_of(stream, category, 0, &cards, &packs);
  } else {
    page.status = kError;
    page.message = "SSBM Nucleus sent no list.";
  }
  std::lock_guard<std::mutex> lock(g_mutex);
  g_mode = 0;
  g_category = category_of(category);
  g_filter = filter;
  g_page = 0;
  g_more = -1;
  g_picking = false;
  g_pack = 0;
  g_pack_page = 0;
  g_pack_lists.clear();
  g_streams[list_key(g_mode, g_category, g_filter) + (cards_body ? "/c" : "/m")] = std::move(stream);
  g_pages[page_key(g_mode, g_category, g_filter, g_page)] = std::move(page);
  g_installed_known = true;
  return ok;
}

bool load_more_for_test(const std::string& body) {
  const json j = json::parse(body, nullptr, false);
  std::lock_guard<std::mutex> lock(g_mutex);
  if (j.is_discarded() || g_mode != 0) return false;
  const int page = g_more >= 0 ? g_more : g_page + 1;
  const std::string lkey = list_key(g_mode, g_category, g_filter);
  auto stream = g_streams.find(lkey + "/m");
  if (stream == g_streams.end()) stream = g_streams.find(lkey + "/c");
  if (stream == g_streams.end()) return false;
  const std::string character = g_filter > 0 ? characters()[g_filter] : std::string();
  if (!stream_add(j, g_category, stream->second.from_cards ? std::string() : character, stream->second)) return false;
  const auto before = g_pages.find(page_key(g_mode, g_category, g_filter, page - 1));
  int cards = 0, packs = 0;
  g_pages[page_key(g_mode, g_category, g_filter, page)] =
      screen_of(stream->second, g_category, page, &cards, &packs, before != g_pages.end() ? &before->second : nullptr);
  g_more = page;
  return true;
}

bool load_pack_for_test(int mod_id, const std::string& body) {
  const json j = json::parse(body, nullptr, false);
  if (j.is_discarded() || !j.is_object() || !j.contains("data") || !j["data"].is_array()) return false;
  std::lock_guard<std::mutex> lock(g_mutex);
  Post post;
  post.mod_id = mod_id;
  for (const auto& item : j["data"]) {
    Card c;
    if (!card_of(item, g_category, c) || c.mod_id != mod_id) continue;
    if (post.title.empty()) post.title = c.title;
    post.cards.push_back(std::move(c));
  }
  finish_post(post, g_category);
  PackList& list = g_pack_lists[pack_key(g_category, g_filter, mod_id)];
  list.status = post.cards.empty() ? kError : kReady;
  list.post = std::move(post);
  return list.status == kReady;
}

bool load_counts_for_test(int category, int status, const std::string& body) {
  const json j = json::parse(body, nullptr, false);
  Counts c = counts_of(j, status == 200 && !j.is_discarded(), status);
  std::lock_guard<std::mutex> lock(g_mutex);
  const bool ok = c.status == kReady;
  g_counts[category_of(category)] = std::move(c);
  return ok;
}

std::string install_for_test(int category, const std::string& post_json, int file_id) {
  const json j = json::parse(post_json, nullptr, false);
  if (!j.is_object()) return "not a post";
  const auto& item = j.contains("data") && j["data"].is_object() ? j["data"] : j;
  Post post;
  post.mod_id = number_of(item, "id");
  post_words_of(item, post);
  std::vector<Card> cards;
  if (individual_cards(category)) {
    Card card;
    if (card_of(item, category, card)) cards.push_back(std::move(card));
  } else {
    cards_of_post(item, category, "", cards);
  }
  if (category == kCharacters) pair_climbers(cards);
  for (const auto& card : cards) {
    const bool holds = card.file_id == file_id ||
                       std::any_of(card.partners.begin(), card.partners.end(), [&](const Card& p) { return p.file_id == file_id; });
    if (!holds) continue;
    run_install(card, 0, post);
    std::lock_guard<std::mutex> lock(g_mutex);
    return g_progress[file_key(card)].message;
  }
  return "no such card";
}

std::vector<std::string> manage_rows_for_test(int category) {
  std::vector<std::string> out;
  for (const auto& row : scan_installed(category, nullptr)) {
    std::string line = row.asset_id;
    for (const auto& p : row.partners) line += "+" + p.asset_id;
    out.push_back(std::move(line));
  }
  return out;
}

std::string remove_for_test(int category, const std::string& asset_id) {
  for (const auto& row : scan_installed(category, nullptr)) {
    if (row.asset_id != asset_id) continue;
    run_remove(row);
    std::lock_guard<std::mutex> lock(g_mutex);
    return g_removals[asset_id].message;
  }
  return "no such row";
}

std::string install_name_for_test(int row) {
  std::lock_guard<std::mutex> lock(g_mutex);
  const Page& page = current_locked();
  const auto rows = rows_locked(page);
  if (row < 0 || row >= (int)rows.size() || rows[(size_t)row].kind != kRowCard) return {};
  return install_name(*rows[(size_t)row].card);
}

int withheld_for_test(int row) {
  std::lock_guard<std::mutex> lock(g_mutex);
  const Page& page = current_locked();
  const auto rows = rows_locked(page);
  if (row < 0 || row >= (int)rows.size() || rows[(size_t)row].kind != kRowCard) return -1;
  const Card& c = *rows[(size_t)row].card;
  return (c.withhold_csp ? 1 : 0) | (c.withhold_stock ? 2 : 0);
}

}  // namespace host::mods_menu
