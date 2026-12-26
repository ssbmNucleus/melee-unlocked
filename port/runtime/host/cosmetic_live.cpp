// Cosmetic live picks: a costume slot's skin changed during play, Ice Climbers pairs, session
// packs, imports as costume slots, the character select cycles.
// SPDX-License-Identifier: GPL-2.0-or-later
#include "cosmetic_mods_internal.h"
#include "costume_slots.h"

namespace host::cosmetics {

// The character select's fighter numbers, in its own order, as the families' file codes.
std::string costume_slot_file(int css_character, int costume) {
  static constexpr const char* codes[] = {"Ca", "Dk", "Fx", "Gw", "Kb", "Kp", "Lk", "Lg", "Mr", "Ms", "Mt", "Ns", "Pe",
                                          "Pk", "Pp", "Pr", "Ss", "Ys", "Zd", "Sk", "Fc", "Cl", "Dr", "Fe", "Pc", "Gn"};
  if (css_character < 0 || css_character >= (int)std::size(codes) || costume < 0) return {};
  for (const auto& family : families) {
    if (std::string(family.file_code) != codes[css_character]) continue;
    const std::string colors = family.colors;   // "Nr Or La Gr": the game's costume order
    const size_t at = (size_t)costume * 3;
    if (at + 2 > colors.size()) return {};
    return std::string("Pl") + family.file_code + colors.substr(at, 2) + ".dat";
  }
  return {};
}

CostumeSlotAddress costume_slot_address(const std::string& target) {
  static const auto slots = [] {
    std::map<std::string, CostumeSlotAddress> out;
    for (int fighter = 0; fighter < 26; ++fighter) {
      for (int color = 0;; ++color) {
        const auto file = costume_slot_file(fighter, color);
        if (file.empty()) break;
        out.emplace(lower(file), CostumeSlotAddress{fighter, color});
      }
    }
    return out;
  }();
  const auto it = slots.find(lower(target));
  return it == slots.end() ? CostumeSlotAddress{} : it->second;
}

// Compare the installed skin with the standard costume, using the same check as at startup.
static bool live_online_ok_locked(const AssetRecord& asset, const std::vector<uint8_t>& candidate, bool* read_failed) {
  std::string detail;
  return costume_online_with_open_disc(asset, candidate, &detail, read_failed);
}

static bool select_live_locked(const std::string& slot, const std::string& asset_id, std::string* error,
                               bool* read_failed = nullptr) {
  if (!ready_locked(error)) return false;
  // Between the games of a set the player may pick another skin, as they may pick another color
  // (the select screen itself refuses any change once they are locked in).
  if (kFreezeSkinPicksOnline && g_online_freezes.load(std::memory_order_relaxed)) {
    *error = "Skins cannot change while an online match is queued or running."; return false;
  }
  SlotName known;
  if (!find_slot(slot, &known)) { *error = "That is not a costume slot."; return false; }
  const std::string target = slot_file(known);
  const bool standard = asset_id.empty() || asset_id == kVanillaSelection;
  std::string name = "the standard costume";
  if (!standard) {
    auto asset = std::find_if(g_assets.begin(), g_assets.end(), [&](const AssetRecord& item) {
      return item.info.id == asset_id && item.info.kind == "character_costume" && selection_key(item) == target;
    });
    if (asset == g_assets.end()) { *error = "The selected variant does not belong to that slot."; return false; }
    const bool online = online_active();
    std::string validation_error;
    bool failed = false;
    const auto candidate = load_runtime_asset_locked(*asset, &validation_error, &failed);
    asset->read_unavailable = failed;
    if (failed) {
      if (read_failed) *read_failed = true;
      *error = validation_error;
      return false;
    }
    asset->info.available = !candidate.empty();
    if (candidate.empty()) {
      asset->info.availability_message = validation_error;
      *error = "The selected variant is unavailable or invalid; the costume is unchanged."; return false;
    }
    if (online && !live_online_ok_locked(*asset, candidate, &failed)) {
      if (failed) {
        if (read_failed) *read_failed = true;
        *error = "The active disc could not be read.";
        return false;
      }
      *error = "That skin cannot be made safe to play online (its bones do not line up with the standard costume's)."; return false;
    }
    name = asset->info.name;
  }
  const auto current = g_profile.selections.find(target);
  const std::string now = current == g_profile.selections.end() ? std::string(kVanillaSelection) : current->second;
  if (standard ? now == kVanillaSelection : (now == asset_id && g_profile.enabled)) return true;
  if (!g_live_unpublished) {
    const auto runtime = std::atomic_load(&g_runtime);
    g_live_in_step = runtime->initialized && runtime->fingerprint == desired_fingerprint_locked();
  }
  Profile previous = g_profile;
  if (standard) g_profile.selections[target] = kVanillaSelection;
  else { g_profile.enabled = true; g_profile.selections[target] = asset_id; }
  ++g_profile.generation;
  if (!save_profile_locked(error)) { g_profile = std::move(previous); return false; }
  g_live_unpublished = true;
  g_message = name + " selected for " + target + ".";
  return true;
}

bool select_variant_live(const std::string& slot, const std::string& asset_id, std::string* error) {
  std::string local; if (!error) error = &local;
  std::lock_guard<std::mutex> lock(g_mutex);
  return select_live_locked(slot, asset_id, error);
}

// Nana's costume slot for one of Popo's (the same place in each one's costume order), or empty.
std::string climber_partner(const std::string& target) {
  static constexpr const char* popo[] = {"PlPpNr.dat", "PlPpGr.dat", "PlPpOr.dat", "PlPpRe.dat"};
  static constexpr const char* nana[] = {"PlNnNr.dat", "PlNnYe.dat", "PlNnAq.dat", "PlNnWh.dat"};
  for (size_t i = 0; i < std::size(popo); ++i) if (lower(target) == lower(popo[i])) return nana[i];
  return {};
}

// The skin for `partner_target` that belongs with `skin`: the same pack and the same set of it, or
// for a vault import the skin the vault itself names as the pair. Null when there is none.
static const AssetRecord* partner_skin_locked(const std::string& skin_id, const std::string& partner_target) {
  if (skin_id.empty()) return nullptr;
  const auto skin = std::find_if(g_assets.begin(), g_assets.end(), [&](const AssetRecord& item) {
    return item.info.id == skin_id && item.info.kind == "character_costume";
  });
  if (skin == g_assets.end()) return nullptr;
  // The pairing the catalog records (two files installed as one costume) comes first.
  if (!skin->info.partner_id.empty())
    for (const auto& other : g_assets)
      if (other.info.id == skin->info.partner_id && other.info.kind == "character_costume" &&
          (other.info.available || other.read_unavailable) &&
          lower(selection_key(other)) == lower(partner_target))
        return &other;
  for (const auto& other : g_assets) {
    if (other.info.kind != "character_costume" || (!other.info.available && !other.read_unavailable) ||
        selection_key(other) != partner_target ||
        other.source_kind != skin->source_kind) continue;
    if (other.source_name != skin->source_name || other.source_id.empty() || skin->source_id.empty()) continue;
    const auto names = [](const AssetRecord& a, const AssetRecord& b) {
      return std::find(a.info.dependencies.begin(), a.info.dependencies.end(), b.source_id) != a.info.dependencies.end();
    };
    if (names(*skin, other) || names(other, *skin)) return &other;
  }
  return nullptr;
}

// The other costume a fighter can use after a transformation or with Popo.
std::string costume_partner(const std::string& target) {
  const std::string name = lower(target);
  if (name.size() == 10 && name.compare(0, 4, "plzd") == 0) return "PlSk" + target.substr(4);
  if (name.size() == 10 && name.compare(0, 4, "plsk") == 0) return "PlZd" + target.substr(4);
  return climber_partner(target);
}

static void pair_costumes_locked(const std::string& target, LiveCycle* result) {
  const std::string partner = costume_partner(target);
  if (partner.empty()) return;
  const auto picked = g_profile.selections.find(partner);
  const std::string wears = picked == g_profile.selections.end() || picked->second == kVanillaSelection ?
      std::string() : picked->second;
  const AssetRecord* before = partner_skin_locked(result->previous_id, partner);
  const AssetRecord* after = partner_skin_locked(result->asset_id, partner);
  // Update only a partner still wearing the previous automatic pick or its standard costume.
  if (wears != (before ? before->info.id : std::string())) return;
  const std::string message = g_message;
  std::string wanted = after ? after->info.id : std::string(), error;
  bool read_failed = false;
  bool changed = wanted != wears && select_live_locked(partner, wanted, &error, &read_failed);
  // Her partner skin cannot be picked (online, or its file is gone): not left in the old pair's skin.
  if (!changed && !read_failed && !wanted.empty() && !wears.empty())
    changed = select_live_locked(partner, {}, &error);
  g_message = message;
  if (!changed) return;
  result->partner_slot = partner;
  result->partner_previous_id = wears;
}

// ---- installed costumes as costume slots (cosmetic_mods.h, host/costume_slots.h) ----
static std::atomic<bool> g_import_slots{false};
void set_imports_as_costume_slots(bool on) { g_import_slots.store(on); }
bool imports_as_costume_slots() { return g_import_slots.load(); }
static std::shared_ptr<const std::set<std::string>> g_project_costumes = std::make_shared<const std::set<std::string>>();
void set_project_costumes(std::set<std::string> assets) {
  std::atomic_store(&g_project_costumes, std::make_shared<const std::set<std::string>>(std::move(assets)));
}
bool is_project_costume(const std::string& asset) {
  return std::atomic_load(&g_project_costumes)->count(asset) != 0;
}
// An installed costume (an import) while those are costume slots: L / R leave it to the slots.
static bool costume_slot_record(const AssetRecord& asset) {
  return g_import_slots.load() && asset.info.kind == "character_costume";
}

uint32_t release_imported_selections(std::string* error) {
  std::string local; if (!error) error = &local;
  std::lock_guard<std::mutex> lock(g_mutex);
  if (!mutable_profile_locked(error)) return 0;
  const Profile previous = g_profile;
  uint32_t released = 0;
  for (auto& [target, id] : g_profile.selections) {
    if (id == kVanillaSelection) continue;
    const auto asset = std::find_if(g_assets.begin(), g_assets.end(), [&](const AssetRecord& item) {
      return item.info.id == id && item.info.kind == "character_costume";
    });
    if (asset == g_assets.end()) continue;
    host::log("cosmetics: %s (%s) is a costume slot of its own now; %s shows its standard costume again",
              asset->info.name.c_str(), id.c_str(), target.c_str());
    id = kVanillaSelection;
    ++released;
  }
  if (!released) return 0;
  ++g_profile.generation;
  if (!save_profile_locked(error)) { g_profile = previous; return 0; }
  return released;
}

std::string partner_skin(const std::string& skin_id, const std::string& partner_target) {
  std::lock_guard<std::mutex> lock(g_mutex);
  const AssetRecord* partner = partner_skin_locked(skin_id, partner_target);
  return partner ? partner->info.id : std::string();
}

void set_lockstep_probe(LockstepProbe probe) {
  std::lock_guard<std::mutex> lock(g_mutex);
  g_lockstep = probe;
}
LiveCycle cycle_slot_live(const std::string& slot, int direction) {
  LiveCycle result;
  std::lock_guard<std::mutex> lock(g_mutex);
  SlotName known;
  if (!ready_locked(&result.message)) return result;
  if (!find_slot(slot, &known)) { result.message = "That is not a costume slot."; return result; }
  const std::string target = slot_file(known);
  // The standard costume, then the slot's skins in catalog order.
  std::vector<std::string> ids{std::string()}, names{"Standard"};
  for (const auto& asset : g_assets) {
    if (asset.info.kind != "character_costume" || (!asset.info.available && !asset.read_unavailable) ||
        selection_key(asset) != target) continue;
    if (costume_slot_record(asset)) continue;   // a costume slot of its own on the character select
    ids.push_back(asset.info.id);
    names.push_back(asset.info.name);
  }
  size_t at = 0;
  const auto picked = g_profile.selections.find(target);
  if (g_profile.enabled && picked != g_profile.selections.end())
    for (size_t i = 1; i < ids.size(); ++i) if (ids[i] == picked->second) at = i;
  result.previous_id = ids[at];
  result.asset_id = ids[at]; result.name = names[at];
  result.ok = true;
  const size_t count = ids.size();
  bool read_failed = false;
  for (size_t step = 1; step < count; ++step) {
    const size_t next = direction > 0 ? (at + step) % count : (at + count - step) % count;
    if (read_failed && ids[next].empty()) continue;
    std::string error;
    if (!select_live_locked(target, ids[next], &error, &read_failed)) { result.message = error; continue; }
    result.changed = true; result.asset_id = ids[next]; result.name = names[next]; result.message.clear();
    break;
  }
  if (!result.changed && result.message.empty()) result.message = "No other skin is installed for this costume.";
  if (result.changed) pair_costumes_locked(target, &result);
  return result;
}

CharacterCycle cycle_character_live(int character, int costume, int direction, uint32_t allowed_costumes) {
  CharacterCycle result;
  std::lock_guard<std::mutex> lock(g_mutex);
  if (!ready_locked(&result.pick.message)) return result;
  if (online_active()) {
    result.pick.message = "Online skins cycle within the selected color.";
    return result;
  }
  if (costume < 0 || costume_slot_file(character, 0).empty()) return result;
  struct Choice { int costume; std::string target, id, name; };
  std::vector<Choice> choices;
  size_t current = 0;
  bool any_skin = false;
  for (int color = 0; color < 32; ++color) {
    const std::string slot = costume_slot_file(character, color);
    if (slot.empty()) break;
    if (!(allowed_costumes & (1u << color))) continue;
    SlotName known;
    find_slot(slot, &known);
    const auto selected = g_profile.selections.find(slot);
    const std::string selected_id = g_profile.enabled && selected != g_profile.selections.end() &&
        selected->second != kVanillaSelection ? selected->second : std::string();
    if (color == costume) current = choices.size();
    choices.push_back({color, slot, {}, std::string("Standard ") + known.color->label});
    for (const auto& asset : g_assets) {
      if (asset.info.kind != "character_costume" || (!asset.info.available && !asset.read_unavailable) ||
          selection_key(asset) != slot ||
          costume_slot_record(asset)) continue;
      if (color == costume && selected_id == asset.info.id) current = choices.size();
      choices.push_back({color, slot, asset.info.id, asset.info.name});
      any_skin = true;
    }
  }
  result.pick.ok = true;
  if (!any_skin || choices.empty()) {
    result.pick.message = "No other skin is installed for this fighter.";
    return result;
  }
  bool read_failed = false;
  for (size_t step = 1; step < choices.size(); ++step) {
    const auto& next = choices[direction > 0 ? (current + step) % choices.size() :
        (current + choices.size() - step) % choices.size()];
    if (read_failed && next.id.empty()) continue;
    std::string error;
    const auto before = g_profile.selections.find(next.target);
    const std::string previous = g_profile.enabled && before != g_profile.selections.end() &&
        before->second != kVanillaSelection ? before->second : std::string();
    if (!select_live_locked(next.target, next.id, &error, &read_failed)) { result.pick.message = error; continue; }
    result.target = next.target;
    result.costume = next.costume;
    result.pick.changed = true;
    result.pick.previous_id = previous;
    result.pick.asset_id = next.id;
    result.pick.name = next.name;
    result.pick.message.clear();
    pair_costumes_locked(next.target, &result.pick);
    break;
  }
  return result;
}

}  // namespace host::cosmetics
