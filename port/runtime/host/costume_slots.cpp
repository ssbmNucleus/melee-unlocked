// Installed skins as costume slots of their own (costume_slots.h).
// SPDX-License-Identifier: GPL-2.0-or-later
#include "costume_slots.h"
#include "cosmetic_mods.h"
#include "costume_served_form.h"
#include "host_events.h"
#include "host_log.h"
#include "host_memory.h"
#include <exception>
#include <string>
#include <vector>
#include "opponent_skins.h"
#include "roster.h"
#include "test_env.h"

#include <algorithm>
#include <array>
#include <atomic>
#include <condition_variable>
#include <thread>
#include <cctype>
#include <filesystem>
#include <fstream>
#include <list>
#include <map>
#include <mutex>
#include <optional>
#include <set>
#include "nlohmann/json.hpp"

namespace host::costume_slots {
namespace {

using Bytes = std::shared_ptr<const std::vector<uint8_t>>;
constexpr int kPorts = 4;
constexpr int kCharacters = 26;

std::string lower(std::string s) {
  for (char& c : s) c = (char)std::tolower((unsigned char)c);
  return s;
}

// A fighter's Default costume file ("PlFxNr.dat", Nana's "PlNnNr.dat" too).
bool default_slot(const std::string& slot) {
  const std::string low = lower(slot);
  return low.size() == 10 && low.compare(0, 2, "pl") == 0 && low.compare(4, 2, "nr") == 0;
}

// The bytes stay with a selected skin through splash and match loading, even if the LRU evicts it.
struct Built {
  Bytes bytes;
  bool strict = false;
  std::string reason;
  bool read_failed = false;
  std::string extra_colour;   // the skin is an extra color ("Yx"): it plays in its Default slot only
};
struct Pick {
  int character = -1, costume = -1;
  uint32_t generation = 0;
  uint64_t serial = 0;
  std::string asset_id, target, partner_asset, partner_target;
  std::optional<Built> main, partner;
  std::map<std::string, std::optional<Built>> other_colors;
};

// Keep the working set, so opening Manage or cycling an entire ring can't pin every DAT and portrait.
template <typename T, size_t Capacity>
struct Recent {
  std::list<std::pair<std::string, T>> entries;

  T* get(const std::string& key) {
    const auto it = std::find_if(entries.begin(), entries.end(), [&](const auto& e) { return e.first == key; });
    if (it == entries.end()) return nullptr;
    entries.splice(entries.begin(), entries, it);
    return &it->second;
  }

  const T& put(const std::string& key, T value) {
    if (auto* old = get(key)) {
      *old = std::move(value);
      return *old;
    }
    entries.emplace_front(key, std::move(value));
    if (entries.size() > Capacity) entries.pop_back();
    return entries.front().second;
  }
};

std::mutex g_mutex, g_cache_mutex;
std::map<std::string, uint8_t> g_removed;
std::map<std::string, std::string> g_replacements;
Pick g_picks[kPorts];
Pick g_online;                                   // the online select screen's own door
struct Worn { std::string asset, slot; };
Worn g_worn[kPorts];                             // the skin last served to each port's fighter
Recent<Built, 16> g_built;                           // four ports and their partners, offline and online
Recent<Bytes, 16> g_pictures;         // eight portraits and four worn stock icons, with room to spare
std::map<std::string, Built> g_project_refusals;
uint32_t g_project_refusal_generation = 0;


uint32_t g_list_generation = 0;
std::array<std::vector<Slot>, kCharacters> g_lists;
std::vector<host::cosmetics::AssetInfo> g_costumes;
std::string g_picture_transfer_key;
Bytes g_picture_transfer;

std::string project_key(const std::string& file, int costume) {
  return lower(file) + ":" + std::to_string(costume);
}

bool current(uint32_t generation) {
  return generation == host::cosmetics::catalog_generation() && host::cosmetics::imports_as_costume_slots();
}

void update_lists_locked() {
  if (current(g_list_generation)) return;
  for (auto& list : g_lists) list.clear();
  g_costumes = host::cosmetics::css_costumes(&g_list_generation);
  g_pictures.entries.clear();
  if (!host::cosmetics::imports_as_costume_slots()) {
    g_list_generation = 0;
    return;
  }
  for (const auto& asset : g_costumes) {
    if (host::cosmetics::is_project_costume(asset.id)) continue;
    const auto address = host::cosmetics::costume_slot_address(asset.target_path);
    if (!asset.available || address.fighter < 0 || address.fighter >= kCharacters) continue;
    auto& list = g_lists[address.fighter];
    if (list.size() < kMaxPerFighter)
      list.push_back({asset.id, asset.name, asset.target_path, address.costume,
                      !asset.csp_path.empty(), !asset.stock_path.empty()});
  }
  if (g_replacements.empty()) return;
  for (int fighter = 0; fighter < kCharacters; ++fighter) {
    auto& list = g_lists[fighter];
    const auto neutral = host::cosmetics::costume_slot_file(fighter, 0);
    for (int color = 0; color < 8; ++color) {
      const auto file = host::cosmetics::costume_slot_file(fighter, color);
      const auto found = g_replacements.find(project_key(file.empty() ? neutral : file, color));
      if (found == g_replacements.end()) continue;
      const auto asset = std::find_if(g_costumes.begin(), g_costumes.end(), [&](const auto& a) {
        return a.id == found->second && a.available;
      });
      if (asset == g_costumes.end()) continue;
      if (list.size() == kMaxPerFighter) list.pop_back();
      list.insert(list.begin(), {asset->id, asset->name, file.empty() ? neutral : file, color,
                                 !asset->csp_path.empty(), !asset->stock_path.empty(), true});
    }
  }
}

// Both requests resolve the index from the published snapshot, never from a different catalog.
const Slot* resolve_locked(int character, int index, uint32_t generation, bool* stale) {
  *stale = generation != g_list_generation || !current(generation);
  if (*stale || character < 0 || character >= kCharacters || index < 1) return nullptr;
  const auto& list = g_lists[character];
  return (size_t)index <= list.size() ? &list[index - 1] : nullptr;
}

const host::cosmetics::AssetInfo* find_asset(const std::vector<host::cosmetics::AssetInfo>& all, const std::string& id) {
  for (const auto& a : all)
    if (a.id == id) return &a;
  return nullptr;
}

// Keep the game thread off the build path and hold the cache lock only for lookup and publication.
Built build(const std::string& asset, const std::string& slot, bool online, uint32_t generation, bool project = false) {
  const std::string key = std::to_string(generation) + "|" + asset + "|" + lower(slot) +
                          (online ? "|online" : "|offline") + (project ? "|project" : "");
  {
    std::lock_guard<std::mutex> lock(g_cache_mutex);
    if (const auto* have = g_built.get(key)) return *have;
    if (project && g_project_refusal_generation == generation) {
      const auto refused = g_project_refusals.find(key);
      if (refused != g_project_refusals.end()) return refused->second;
    }
  }
  Built b;
  std::vector<uint8_t> retail, dat;
  std::string thumbnail, why;
  if (!host::cosmetics::costume_file(asset, &dat, &thumbnail, &b.read_failed, &b.extra_colour, &why) || dat.empty()) {
    b.reason = why.empty() ? "its file cannot be read" : why;
  } else if (!project && !b.extra_colour.empty() && !default_slot(slot)) {
    // An extra color plays in its Default slot only (owner, 2026-11-30): any other color played (a
    // Teams color) is the retail costume, as on an opponent's machine (costume_served_form).
    b.reason = "an extra color (" + b.extra_colour + ") plays in its Default slot only";
  } else if (!host::skins::retail_reference(slot, &retail, &why, &b.read_failed)) {
    b.reason = "no retail reference: " + why;
  } else {
    // Online the peer rule itself (own_skin_policy is peer_skin_policy): what an opponent's machine
    // builds from the same file, so this machine never plays a skin the opponent's would refuse; one it
    // refuses is the retail costume here too. Offline costume_offline_form.
    // A replay records the retail slot even when the match was offline.
    host::skins::ServedForm form = host::skins::wearer_form(retail, dat, slot, online || project);
    b.strict = form.ok && (online || form.reason.rfind("as installed", 0) != 0);   // the retail bones
    if (form.ok) b.bytes = std::make_shared<const std::vector<uint8_t>>(std::move(form.bytes));
    b.reason = form.reason;
  }
  if (b.read_failed && !project) {
    host::log("costume slots: %s for %s: %s; will retry on load", asset.c_str(), slot.c_str(), b.reason.c_str());
    return b;
  }
  if (!b.bytes && !b.extra_colour.empty() && !default_slot(slot))
    host::log("costume slots: %s for %s: the retail costume (%s)", asset.c_str(), slot.c_str(), b.reason.c_str());
  else if (project && !b.bytes)
    host::log("project costumes: %s for %s refused: %s", asset.c_str(), slot.c_str(), b.reason.c_str());
  else if (online && !b.bytes)
    host::log("costume slots: %s for %s: online the slot plays the retail costume for both players (%s)",
              asset.c_str(), slot.c_str(), b.reason.c_str());
  else
    host::log("costume slots: %s for %s (%s): %s%s", asset.c_str(), slot.c_str(), online ? "online" : "offline",
              b.bytes ? "ready, " : "refused: ", b.reason.c_str());
  std::lock_guard<std::mutex> lock(g_cache_mutex);
  if (project && !b.bytes && generation == host::cosmetics::catalog_generation()) {
    if (g_project_refusal_generation != generation) {
      g_project_refusals.clear();
      g_project_refusal_generation = generation;
    }
    return g_project_refusals.emplace(key, std::move(b)).first->second;
  }
  return g_built.put(key, std::move(b));
}

std::optional<Built> confirmed(Built built) {
  if (built.read_failed) return std::nullopt;
  return built;
}

// The other file of a two-file pick and the installed skin for it: Nana's with Popo's, Sheik's with
// Zelda's and the other way round. The catalog's own pairing (cosmetic_mods partner_skin: the package's
// pair, the Vault's dependency), else the one skin for that slot installed from the same SSBM Nucleus
// post. Not that guess for an extra color, on either side (`extra`: the pick is one): every variant of
// a post plays over the Default pair, so the post's only Nana there may be another variant's.
void partner_of(const Slot& s, int character, bool extra, Pick* p) {
  p->partner_target = host::skins::partner_slot((uint8_t)character, (uint8_t)s.costume);
  if (p->partner_target.empty()) return;
  p->partner_asset = host::cosmetics::partner_skin(s.asset_id, p->partner_target);
  if (host::cosmetics::is_project_costume(p->partner_asset)) p->partner_asset.clear();
  if (!p->partner_asset.empty() || extra) return;
  slippi::skin_wire::FileRef own;
  if (!host::skins::origin_of(s.asset_id, &own)) return;
  std::string only;
  int found = 0;
  uint32_t generation;
  for (const auto& a : host::cosmetics::css_costumes(&generation)) {
    slippi::skin_wire::FileRef ref;
    if (a.kind != "character_costume" || host::cosmetics::is_project_costume(a.id) ||
        lower(a.target_path) != lower(p->partner_target) || !host::skins::origin_of(a.id, &ref) ||
        ref.mod_id != own.mod_id)
      continue;
    if (!host::cosmetics::costume_extra_colour(a).empty()) return;
    only = a.id;
    ++found;
  }
  if (found == 1) p->partner_asset = only;
}

Pick prepare(const Slot& s, int character, bool online, uint32_t generation, bool teams) {
  Pick next;
  const Built offline = build(s.asset_id, s.target, false, generation);
  if (!offline.bytes || !current(generation)) return next;
  next.character = character;
  next.costume = s.costume;
  next.generation = generation;
  next.asset_id = s.asset_id;
  next.target = s.target;
  next.main = online ? confirmed(build(s.asset_id, s.target, true, generation)) : offline;
  // Teams: the other colors the game may play the pick in. None for an extra color, which plays in its
  // Default slot only: any other color played is the retail costume (served_for finds no form).
  if (teams && offline.extra_colour.empty()) {
    for (const auto& slot : host::cosmetics::costume_slots()) {
      const auto address = host::cosmetics::costume_slot_address(slot.target_path);
      if (address.fighter == character && address.costume != s.costume)
        next.other_colors.emplace(lower(slot.target_path), confirmed(build(s.asset_id, slot.target_path, true, generation)));
    }
  }
  partner_of(s, character, !offline.extra_colour.empty(), &next);
  if (!next.partner_asset.empty())
    next.partner = confirmed(build(next.partner_asset, next.partner_target, online, generation));
  return next;
}

std::string picture_key(uint32_t generation, const std::string& asset, int what) {
  return std::to_string(generation) + "|" + asset + "|" + std::to_string(what);
}

struct ProjectPicture {
  uint32_t generation;
  std::string key, asset, target, path;
  int what;
};
std::list<ProjectPicture> g_project_pictures;

void commit_pick(int port, bool online, Pick next) {
  static uint64_t serial = 0;
  Pick& slot = online ? g_online : g_picks[port];
  if (slot.asset_id != next.asset_id || slot.character != next.character) {
    const std::string door = online ? "online pick" : "port " + std::to_string(port + 1);
    if (next.asset_id.empty())
      host::log("costume slots: %s: the retail color", door.c_str());
    else
      host::log("costume slots: %s: %s for %s (costume %d)%s%s", door.c_str(),
                next.asset_id.c_str(), next.target.c_str(), next.costume, next.partner_asset.empty() ? "" : ", with ",
                next.partner_asset.c_str());
  }
  next.serial = ++serial;
  slot = std::move(next);
}

struct Cycle {
  uint32_t generation;
  int character, team_color;
  bool online;
  std::vector<uint8_t> indices;
  std::vector<Slot> candidates;
  std::atomic<bool> canceled{false};
  bool started = false, done = false;
  int selected = 0;
  Pick pick;
};

std::array<std::shared_ptr<Cycle>, kPorts + 1> g_cycles;

struct CycleWorker {
  bool stopping = false;
  std::condition_variable wake;
  std::string active_picture;
  std::thread thread;

  CycleWorker() : thread([this] { run(); }) {}
  ~CycleWorker() {
    {
      std::lock_guard<std::mutex> lock(g_mutex);
      stopping = true;
      for (const auto& cycle : g_cycles)
        if (cycle) cycle->canceled = true;
    }
    wake.notify_one();
    thread.join();
  }

  void run() {
    for (;;) {
      std::shared_ptr<Cycle> cycle;
      std::optional<ProjectPicture> picture;
      {
        std::unique_lock<std::mutex> lock(g_mutex);
        wake.wait(lock, [&] {
          if (stopping) return true;
          for (const auto& next : g_cycles)
            if (next && !next->started) { cycle = next; return true; }
          return !g_project_pictures.empty();
        });
        if (stopping) return;
        if (cycle) cycle->started = true;
        else {
          picture = std::move(g_project_pictures.front());
          g_project_pictures.pop_front();
          active_picture = picture->key;
        }
      }
      if (picture) {
        const auto& job = *picture;
        std::vector<uint8_t> pixels;
        try {
          if (current(job.generation) && build(job.asset, job.target, true, job.generation, true).bytes)
            pixels = host::roster::console_picture(job.path, job.what == 1 ? 136 : 24, job.what == 1 ? 188 : 24);
        } catch (const std::exception& e) {
          host::log("project costumes: picture for %s could not be prepared: %s", job.asset.c_str(), e.what());
        }
        std::lock_guard<std::mutex> lock(g_mutex);
        if (current(job.generation)) g_pictures.put(job.key, std::make_shared<const std::vector<uint8_t>>(std::move(pixels)));
        active_picture.clear();
        continue;
      }
      Pick pick;
      int selected = 0;
      try {
        for (size_t i = 0; i < cycle->candidates.size(); ++i) {
          if (cycle->canceled || !current(cycle->generation)) break;
          const auto& candidate = cycle->candidates[i];
          pick = prepare(candidate, cycle->character, cycle->online, cycle->generation, cycle->team_color >= 0);
          if (pick.asset_id.empty()) continue;
          selected = cycle->indices[i];
          if (candidate.has_csp) {
            // Decode on the worker along with the DAT. The game's chunk requests only copy bytes.
            std::string path;
            const auto key = picture_key(cycle->generation, pick.asset_id, 1);
            {
              std::lock_guard<std::mutex> lock(g_mutex);
              if (!g_pictures.get(key))
                if (const auto* a = find_asset(g_costumes, pick.asset_id)) path = a->csp_path;
            }
            if (!path.empty()) {
              auto pixels = host::roster::console_picture(path, 136, 188);
              std::lock_guard<std::mutex> lock(g_mutex);
              if (current(cycle->generation)) g_pictures.put(key, std::make_shared<const std::vector<uint8_t>>(std::move(pixels)));
            }
          }
          break;
        }
      } catch (const std::exception& e) {
        host::log("costume slots: skin preparation failed: %s", e.what());
        selected = 0;
      }
      std::lock_guard<std::mutex> lock(g_mutex);
      cycle->pick = std::move(pick);
      cycle->selected = selected;
      cycle->done = true;
    }
  }
};

CycleWorker& worker() {
  static CycleWorker instance;
  return instance;
}

void cancel_cycle_locked(int port, bool online) {
  auto& cycle = g_cycles[online ? kPorts : port];
  if (cycle) cycle->canceled = true;
  cycle.reset();
}

bool trace_cycle() {
  const char* flag = host::test_env::automated_getenv("MELEE_TEST_CSS_CYCLE_TIMING");
  return flag && *flag == '1';
}

bool test_retail() {
  const char* hook = host::test_env::automated_getenv("MELEE_TEST_SLOTS_RETAIL");
  return hook && *hook && *hook != '0';
}

}  // namespace

void configure_project(const std::string& settings_path) {
  std::lock_guard<std::mutex> lock(g_mutex);
  g_removed.clear();
  g_replacements.clear();
  host::cosmetics::set_project_costumes({});
  g_list_generation = 0;
  const auto path = std::filesystem::u8path(settings_path).parent_path() / "CosmeticMods" / "project-costumes.json";
  std::ifstream input(path, std::ios::binary | std::ios::ate);
  if (!input || input.tellg() > 65536) return;
  input.seekg(0);
  const auto doc = nlohmann::json::parse(input, nullptr, false);
  if (!doc.is_object() || !doc.contains("version") || doc["version"] != 1) return;
  if (doc.contains("removed") && doc["removed"].is_object()) {
    for (const auto& [key, mask] : doc["removed"].items())
      if (mask.is_number_unsigned() && mask <= 255) g_removed.emplace(lower(key), mask.get<uint8_t>());
  }
  if (doc.contains("replacements") && doc["replacements"].is_object()) {
    std::set<std::string> assets;
    for (const auto& [key, id] : doc["replacements"].items()) {
      if (!id.is_string() || id.get_ref<const std::string&>().empty()) continue;
      g_replacements.emplace(lower(key), id.get<std::string>());
      assets.insert(id.get<std::string>());
    }
    host::cosmetics::set_project_costumes(std::move(assets));
  }
}

uint8_t removed_colors(int character) {
  std::lock_guard<std::mutex> lock(g_mutex);
  if (g_removed.empty()) return 0;
  const auto mask = [](const std::string& slot) -> uint8_t {
    const auto found = g_removed.find(lower(slot));
    return found == g_removed.end() ? 0 : found->second;
  };
  const auto slot = host::cosmetics::costume_slot_file(character, 0);
  return mask(slot) | mask(host::cosmetics::costume_partner_slot(slot));
}

std::map<std::string, std::string> refused_project_replacements() {
  std::map<std::string, std::string> replacements;
  {
    std::lock_guard<std::mutex> lock(g_mutex);
    replacements = g_replacements;
  }
  std::map<std::string, std::string> refused;
  const auto generation = host::cosmetics::catalog_generation();
  for (const auto& [key, asset] : replacements) {
    const auto built = build(asset, key.substr(0, key.find(':')), true, generation, true);
    if (!built.bytes) refused.emplace(key, built.reason);
  }
  return refused;
}

std::vector<Slot> list(int character, uint32_t* generation) {
  std::lock_guard<std::mutex> lock(g_mutex);
  update_lists_locked();
  if (generation) *generation = g_list_generation;
  return character >= 0 && character < kCharacters ? g_lists[character] : std::vector<Slot>{};
}

int pick(int port, int character, int index, bool local_online, uint32_t generation, int* costume, bool teams) {
  *costume = -1;
  if (port < 0 || port >= kPorts || character < 0 || character >= kCharacters) return 0;
  std::unique_lock<std::mutex> lock(g_mutex);
  cancel_cycle_locked(port, local_online);
  Pick next;
  if (index > 0) {
    bool stale;
    const Slot* entry = resolve_locked(character, index, generation, &stale);
    if (!entry || entry->replacement) return stale ? 2 : 0;
    const auto slot = *entry;
    lock.unlock();
    next = prepare(slot, character, local_online, generation, teams);
    lock.lock();
    if (!current(generation)) return 2;
    if (next.asset_id.empty()) return 0;
  }
  *costume = next.costume;
  commit_pick(port, local_online, std::move(next));
  return 1;
}

int cycle(int port, int character, int team_color, bool online, uint32_t generation,
          const uint8_t* indices, size_t count, int* selected) {
  *selected = 0;
  if (port < 0 || port >= kPorts || count == 0 || count > kMaxPerFighter) return 0;
  std::lock_guard<std::mutex> lock(g_mutex);
  bool stale;
  if (!resolve_locked(character, indices[0], generation, &stale)) return stale ? 2 : 0;
  auto& active = g_cycles[online ? kPorts : port];
  if (active && active->generation == generation && active->character == character && active->team_color == team_color &&
      count == active->indices.size() && std::equal(indices, indices + count, active->indices.begin())) {
    if (!active->done) return 3;
    *selected = active->selected;
    if (trace_cycle())
      host::log("costume slots: cycle settled at retrace %u, selected %d of %zu candidates",
                host::retrace_count(), *selected, count);
    if (*selected) commit_pick(port, online, std::move(active->pick));
    active.reset();
    return *selected ? 1 : 0;
  }
  auto job = std::make_shared<Cycle>();
  job->generation = generation;
  job->character = character;
  job->team_color = team_color;
  job->online = online;
  job->indices.assign(indices, indices + count);
  job->candidates.reserve(count);
  for (size_t i = 0; i < count; ++i) {
    const auto* entry = resolve_locked(character, indices[i], generation, &stale);
    if (!entry || entry->replacement) return stale ? 2 : 0;
    job->candidates.push_back(*entry);
  }
  cancel_cycle_locked(port, online);
  active = std::move(job);
  if (trace_cycle())
    host::log("costume slots: cycle queued at retrace %u, %zu candidates", host::retrace_count(), count);
  worker().wake.notify_one();
  return 3;
}

void cancel_cycle(int port, bool online) {
  if (port < 0 || port >= kPorts) return;
  std::lock_guard<std::mutex> lock(g_mutex);
  cancel_cycle_locked(port, online);
}

void clear() {
  std::lock_guard<std::mutex> lock(g_mutex);
  for (int port = 0; port < kPorts; ++port) cancel_cycle_locked(port, false);
  cancel_cycle_locked(0, true);
  for (auto& p : g_picks) p = Pick{};
  g_online = Pick{};
  // A picture that was missing may have come since (the Mods menu fetches a skin's companions).
  g_pictures.entries.remove_if([](const auto& item) { return item.second->empty(); });
  g_picture_transfer.reset();
}

std::shared_ptr<const std::vector<uint8_t>> served_for(int port, const std::string& slot, bool online, int local_port,
                                                       std::string* asset_id, int costume) {
  asset_id->clear();
  if (port < 0 || port >= kPorts || slot.empty()) return nullptr;
  std::unique_lock<std::mutex> lock(g_mutex);
  Pick* p = online ? (port == local_port ? &g_online : nullptr) : &g_picks[port];
  const std::string low = lower(slot);
  bool main = p && !p->asset_id.empty() && lower(p->target) == low;
  const bool partner = p && !p->partner_asset.empty() && lower(p->partner_target) == low;
  // Online the player's own pick follows them into the color actually played (their team's, say):
  // the skin is built for that slot, its symbols renamed to it and its skeleton made that slot's
  // retail one, as for any color (a Captain Falcon skin made for his default color and played in
  // green ends with the green costume's own skeleton; port_skin_corpus checks every pairing). Not an
  // extra color, which plays in its Default slot only: prepare built no other color for it, so the
  // color played is the retail costume, as on the opponent's machine.
  if (!main && !partner && online && p && !p->asset_id.empty()) {
    if (host::cosmetics::costume_slot_address(low).fighter == p->character) {
      main = true;
      static std::set<std::string> told;
      if (p->other_colors.count(low) && told.insert(p->asset_id + "|" + low).second)
        host::log("costume slots: online pick %s for %s is worn in %s, the color played", p->asset_id.c_str(),
                  p->target.c_str(), slot.c_str());
    }
  }
  if (!main && !partner) {
    const bool main_file = host::cosmetics::costume_slot_address(slot).fighter >= 0;
    const auto companion = lower(host::cosmetics::costume_partner_slot(slot));
    auto& worn = g_worn[port];
    const bool keep = (p && !p->partner_target.empty() && lower(p->partner_target) == low) ||
                      (!companion.empty() && companion == worn.slot && host::cosmetics::is_project_costume(worn.asset));
    if (!keep) worn = {};
    if (!g_replacements.empty() && (!online || port == local_port) && costume >= 0 &&
        host::cosmetics::imports_as_costume_slots() && !test_retail()) {
      const auto found = g_replacements.find(project_key(slot, costume));
      if (found != g_replacements.end()) {
        const auto asset = found->second;
        lock.unlock();
        const auto built = build(asset, slot, true, host::cosmetics::catalog_generation(), true);
        lock.lock();
        if (built.bytes) {
          if (main_file || worn.asset.empty()) worn = {asset, low};
          *asset_id = asset;
        }
        return built.bytes;
      }
    }
    return nullptr;
  }
  if (test_retail()) {
    static bool said = false;
    if (!said) { said = true; host::log("costume slots: MELEE_TEST_SLOTS_RETAIL: the picks keep their slots, the retail files are loaded"); }
    if (main) g_worn[port] = {};
    return nullptr;
  }
  const std::string asset = main ? p->asset_id : p->partner_asset;
  const auto form = [&]() -> std::optional<Built>* {
    if (partner) return &p->partner;
    if (lower(p->target) == low) return &p->main;
    const auto variant = p->other_colors.find(low);
    return variant == p->other_colors.end() ? nullptr : &variant->second;
  };
  auto* kept = form();
  if (kept && !*kept) {
    const auto serial = p->serial;
    const auto generation = p->generation;
    lock.unlock();
    auto retry = confirmed(build(asset, slot, online, generation));
    lock.lock();
    if (p->serial != serial) return nullptr;
    kept = form();
    if (!*kept) *kept = std::move(retry);
  }
  const Bytes bytes = kept && *kept ? (*kept)->bytes : nullptr;
  if (main) g_worn[port] = bytes ? Worn{asset, low} : Worn{};
  if (bytes) *asset_id = asset;
  return bytes;
}

std::string online_announce(int character, int costume, std::string* partner_asset) {
  partner_asset->clear();
  std::lock_guard<std::mutex> lock(g_mutex);
  if (g_online.asset_id.empty() || g_online.character != character || g_online.costume != costume ||
      !g_online.main || !g_online.main->strict) return {};
  if (g_online.partner && g_online.partner->strict)
    *partner_asset = g_online.partner_asset;
  return g_online.asset_id;
}

// A skin problem must fit the install line as well as the Manage description.
// A missing retail reference says nothing about the download itself.
static std::string skin_problem(const std::string& why) {
  if (why.rfind("no retail reference:", 0) == 0) return {};
  if (why.find("GX draws up to 1024") != std::string::npos) return "Texture exceeds 1024 pixels.";
  if (why.find("image's data runs past") != std::string::npos) return "Incomplete texture.";
  if (why.find("joints, fewer") != std::string::npos) return "Missing bones.";
  if (why.find("meshes; a fighter") != std::string::npos) return "Too many model parts.";
  if (why.find("hash no longer matches") != std::string::npos) return "File changed. Reinstall it.";
  return "Invalid costume file.";
}

Playability playability(const std::string& asset_id, const std::string& slot) {
  if (host::cosmetics::is_project_costume(asset_id)) return {Playability::Project, {}};
  // Keep just the verdict across visits. A repair changes the generation even for the same id.
  static std::map<std::pair<std::string, std::string>, Playability> verdicts;
  static uint32_t verdict_generation = 0;
  const uint32_t generation = host::cosmetics::catalog_generation();
  const auto key = std::make_pair(asset_id, lower(slot));
  {
    std::lock_guard<std::mutex> lock(g_cache_mutex);
    if (verdict_generation != generation) {
      verdicts.clear();
      verdict_generation = generation;
    }
    if (const auto found = verdicts.find(key); found != verdicts.end()) return found->second;
  }
  const Built online = build(asset_id, slot, true, generation);
  if (online.read_failed) return {Playability::ReadFailed, online.reason};
  Playability result{Playability::Online, {}};
  if (!online.bytes) {
    const Built offline = build(asset_id, slot, false, generation);
    if (offline.read_failed) return {Playability::ReadFailed, offline.reason};
    result = offline.bytes ? Playability{Playability::OfflineOnly, online.reason}
                           : Playability{Playability::Unavailable, skin_problem(offline.reason)};
  }
  std::lock_guard<std::mutex> lock(g_cache_mutex);
  if (verdict_generation == generation) verdicts.emplace(key, result);
  return result;
}

Bytes picture(int character, int index, int what, uint32_t generation, size_t offset, bool* stale, bool* pending) {
  std::lock_guard<std::mutex> lock(g_mutex);
  *pending = false;
  const Slot* s = resolve_locked(character, index, generation, stale);
  if (!s || (what != 1 && what != 2)) return nullptr;
  const std::string& id = s->asset_id;
  const auto key = picture_key(generation, id, what) + (s->replacement ? "|" + s->target : "");
  if (offset != 0) return key == g_picture_transfer_key ? g_picture_transfer : nullptr;
  g_picture_transfer_key = key;
  if (const auto* have = g_pictures.get(key)) return g_picture_transfer = *have;
  g_picture_transfer.reset();
  const auto* a = find_asset(g_costumes, id);
  const std::string path = !a ? std::string() : what == 1 ? a->csp_path : a->stock_path;
  if (s->replacement) {
    if (path.empty()) return nullptr;
    auto& service = worker();
    if (service.active_picture != key && std::none_of(g_project_pictures.begin(), g_project_pictures.end(),
          [&](const auto& job) { return job.key == key; })) {
      g_project_pictures.push_back({generation, key, id, s->target, path, what});
      service.wake.notify_one();
    }
    *pending = true;
    return nullptr;
  }
  std::vector<uint8_t> px = host::roster::console_picture(path, what == 1 ? 136 : 24, what == 1 ? 188 : 24);
  if (!current(generation)) { *stale = true; return nullptr; }
  if (!path.empty() && px.empty()) host::log("costume slots: %s: its %s could not be read", id.c_str(), what == 1 ? "portrait" : "stock icon");
  return g_picture_transfer = g_pictures.put(key, std::make_shared<const std::vector<uint8_t>>(std::move(px)));
}

Bytes worn_stock(int port) {
  if (port < 0 || port >= kPorts) return nullptr;
  std::string id;
  {
    std::lock_guard<std::mutex> lock(g_mutex);
    id = g_worn[port].asset;
  }
  if (id.empty()) return nullptr;
  const std::string key = std::to_string(host::cosmetics::catalog_generation()) + "|" + id + "|2";
  {
    std::lock_guard<std::mutex> lock(g_mutex);
    if (const auto* have = g_pictures.get(key)) return (*have)->empty() ? nullptr : *have;
  }
  const auto all = host::cosmetics::assets();
  const auto* a = find_asset(all, id);
  std::vector<uint8_t> px = a ? host::roster::console_picture(a->stock_path, 24, 24) : std::vector<uint8_t>();
  std::lock_guard<std::mutex> lock(g_mutex);
  const auto& kept = g_pictures.put(key, std::make_shared<const std::vector<uint8_t>>(std::move(px)));
  return kept->empty() ? nullptr : kept;
}

}  // namespace host::costume_slots
