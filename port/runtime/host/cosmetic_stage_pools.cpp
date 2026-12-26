// Stage pools: the six stages' random stage skins, see cosmetic_mods.h (shared pieces: cosmetic_mods_internal.h).
// SPDX-License-Identifier: GPL-2.0-or-later
//
// The six legal stages each have a pool: the standard stage (unless switched off) and every stage skin
// the player installed for it. plan_stage_skin hands a stage whose pool has skins to plan_pool_locked,
// which picks one member at random for that match with the host's own random source and publishes it
// (one log line per pick). The checks are the random pick's, which keep the game from stopping: the skin's
// tables read, and its collision keeps what the stage's own code finds by number. Online, skins are
// served as installed. Under kStrictOnlineStages only members with a matching gameplay form are
// picked online. Other stages use a pool when Vanilla is turned off.
// Pokemon Stadium: a skin with a recorded set of four transformations
// (Profile::stadium_sets) brings them, published with it to GrPs1-4; otherwise those are the standard ones.
#include "cosmetic_mods_internal.h"

#include <array>
#include <set>

namespace host::cosmetics {

namespace cosmetic_internal {

const PoolStage* pool_stage_of(const std::string& key) {
  for (const auto& stage : kPoolStages) if (lower(key) == lower(stage.target)) return &stage;
  return nullptr;
}
static bool installed_stage_skin(const AssetRecord& asset) {
  return asset.info.kind == "stage_visual";
}

static const StageSlot* stage_slot(const std::string& target) {
  static const auto slots = stage_slots();
  std::string key = lower(target);
  if (key.size() > 4 && key.compare(key.size() - 4, 4, ".usd") == 0)
    key.replace(key.size() - 4, 4, ".dat");
  for (const auto& slot : slots)
    if (lower(slot.target_path) == key) return &slot;
  return nullptr;
}

bool stage_skin_enabled_locked(const AssetRecord& asset) {
  return !g_profile.stage_skins_off.count(asset.info.id);
}

bool pool_has_skins_locked(const std::string& target) {
  return std::any_of(g_assets.begin(), g_assets.end(), [&](const AssetRecord& asset) {
    return installed_stage_skin(asset) && lower(selection_key(asset)) == lower(target);
  });
}

bool stage_pool_active_locked(const std::string& target) {
  return (pool_stage_of(target) || g_profile.pool_vanilla_off.count(target)) && pool_has_skins_locked(target);
}

std::vector<std::string> active_stage_pool_targets_locked() {
  std::vector<std::string> targets;
  for (const auto& stage : kPoolStages)
    if (pool_has_skins_locked(stage.target)) targets.emplace_back(stage.target);
  for (const auto& [target, off] : g_profile.pool_vanilla_off)
    if (!pool_stage_of(target) && pool_has_skins_locked(target)) targets.push_back(target);
  return targets;
}

bool any_pool_locked() {
  return !active_stage_pool_targets_locked().empty();
}
bool stadium_form_bundled_locked(const std::string& asset_id) {
  return std::any_of(g_profile.stadium_sets.begin(), g_profile.stadium_sets.end(), [&](const auto& set) {
    return std::find(set.second.begin(), set.second.end(), asset_id) != set.second.end();
  });
}
}  // namespace cosmetic_internal

bool random_stage_skins() {
  std::lock_guard<std::mutex> lock(g_mutex);
  return g_profile.random_stage_skins;
}

bool set_random_stage_skins(bool enabled, std::string* error) {
  std::string local;
  if (!error) error = &local;
  std::lock_guard<std::mutex> lock(g_mutex);
  if (!mutable_profile_locked(error)) return false;
  if (g_profile.random_stage_skins == enabled) return true;
  const bool previous = g_profile.random_stage_skins;
  g_profile.random_stage_skins = enabled;
  if (!save_profile_locked(error)) { g_profile.random_stage_skins = previous; return false; }
  g_message = enabled ? "Random installed stage skins enabled for the next match." :
                        "Fixed stage skins restored at the next match.";
  return true;
}

namespace cosmetic_internal {

// The unmodified FST from startup. Menu requests and match planning judge the same disc files.
static std::vector<FstFile> pool_files;
using StageOriginals = std::vector<std::vector<uint8_t>>;
static constexpr char kStageBufferRefusal[] = "File exceeds the Stadium transformation buffer (2 MiB).";
// The game polls the same gallery rows several times a second. Match planning always checks afresh.
static std::vector<StagePool> menu_pools;
static bool menu_online;
static std::chrono::steady_clock::time_point menu_checked;

void invalidate_stage_pool_menu_locked() { menu_checked = {}; }

// The disc's own file(s) of a stage slot ("GrPs.dat" and its English "GrPs.usd"), at the disc's lengths.
static bool pool_originals_locked(const std::string& slot, StageOriginals* out) {
  const std::string wanted = lower(slot);
  if (wanted.size() < 5) return false;
  const std::string english = wanted.substr(0, wanted.size() - 4) + ".usd";
  for (const auto& file : pool_files) {
    const std::string basename = lower(fs::path(file.path).filename().string());
    if (basename != wanted && basename != english) continue;
    const uint32_t size = file.size;
    if (!size || size > kMaxAssetBytes || !stage_fits_load_buffer(slot, size)) return false;
    std::vector<uint8_t> bytes(size);
    if (!host::disc_read(file.start, bytes.data(), size)) return false;
    out->push_back(std::move(bytes));
  }
  return !out->empty() && out->size() <= 2;
}

// Why a pool's skin cannot be served for this match, "" when it can. `longest` grows to the longest
// form it would be served in (the skin, or its online form).
static std::string pool_refusal_locked(const AssetRecord& asset, const std::vector<std::vector<uint8_t>>& originals,
                                       const std::string& slot, bool online, size_t* longest) {
  if (!asset.info.available) return "Its file is missing or could not be read.";
  std::string error;
  const std::vector<uint8_t> bytes = load_runtime_asset_locked(asset, &error);
  if (bytes.empty()) return error.empty() ? "its file cannot be read" : error;
  if (!stage_fits_load_buffer(slot, bytes.size())) return kStageBufferRefusal;
  // Only judged against an original this reader knows (every retail stage file is one).
  bool original_reads = true;
  for (const auto& original : originals) {
    stage_safety::Archive archive{original};
    if (!archive.parse()) original_reads = false;
  }
  if (original_reads) {
    stage_safety::Archive readable{bytes};
    if (!readable.parse()) return "its stage tables are malformed";
    // Fewer collision lines or groups than the original: the stage's own code finds them by number and
    // stops the game when one is not there (publish_locked refuses it the same way).
    stage_safety::Archive o{originals.front()}, k{bytes};
    const bool both = o.parse() && k.parse();
    if (both && o.roots.count("coll_data") && k.roots.count("coll_data")) {
      const uint32_t co = o.roots.at("coll_data"), ck = k.roots.at("coll_data");
      if (o.bounds(co, 0x30) && k.bounds(ck, 0x30) &&
          (k.get(ck + 0x0C) < o.get(co + 0x0C) || k.get(ck + 0x28) < o.get(co + 0x28)))
        return "its collision is missing parts the stage needs";
    }
  }
  size_t served = bytes.size();
  for (const auto& original : originals) {
    std::vector<uint8_t> form;
    // A piece with no model is served with the original's, not drawn (publish_locked), under
    // either online rule; the Stadium limit applies to that form.
    if (!stage_skin_missing_models(original, bytes, &form, &error)) return error;
    if (!stage_fits_load_buffer(slot, form.size())) return kStageBufferRefusal;
    served = std::max(served, form.size());
    // Under kStrictOnlineStages check the online form against both languages of the disc file and
    // reserve enough space for any form that can be served.
    if (!kStrictOnlineStages) continue;
    if (!stage_online_form(original, bytes, &form, &error, slot)) {
      if (online) return "no online form (" + online_reason_short(error) + ")";
      continue;
    }
    if (!stage_fits_load_buffer(slot, form.size())) {
      if (online) return "Online form exceeds the Stadium transformation buffer (2 MiB).";
      continue;
    }
    served = std::max(served, form.size());
  }
  *longest = std::max(*longest, served);
  return {};
}

struct StagePoolPlan {
  StagePool pool;
  std::array<size_t, 5> extent{};
};

static StagePoolPlan evaluate_pool_locked(const StageSlot& stage, bool online, bool stadium_owns_forms = false) {
  StagePoolPlan plan;
  const std::string& target = stage.target_path;
  plan.pool = {target, stage.name, true, {}};
  if (!pool_has_skins_locked(target)) return plan;
  const bool stadium = target == "GrPs.dat";
  const int form_slot = stadium_form_index(target);
  const bool standalone_suppressed = form_slot >= 0 && stadium_owns_forms;
  std::array<StageOriginals, 5> originals;
  const bool disc_readable = pool_originals_locked(target, &originals[0]);
  if (stadium)
    for (size_t i = 0; i < 4; ++i)
      if (!pool_originals_locked(kStadiumForms[i], &originals[i + 1])) originals[i + 1].clear();
  for (size_t i = 0; i < originals.size(); ++i)
    for (const auto& original : originals[i]) plan.extent[i] = std::max(plan.extent[i], original.size());

  bool any_enabled = false;
  for (const auto& asset : g_assets) {
    if (!installed_stage_skin(asset) || lower(selection_key(asset)) != lower(target)) continue;
    if (form_slot >= 0 && stadium_form_bundled_locked(asset.info.id)) continue;
    const auto set = g_profile.stadium_sets.find(asset.info.id);
    const bool has_forms = stadium && set != g_profile.stadium_sets.end();
    StagePoolMember member{asset.info.id, asset.info.name, false, has_forms ? set->second : std::vector<std::string>{}, {}};
    std::array<size_t, 5> extent{};
    if (standalone_suppressed) {
      member.refusal = "Install with a Stadium base look to use this transformation in its pool.";
    } else if (!disc_readable) {
      member.refusal = "This disc's original stage could not be read.";
    } else {
      member.refusal = pool_refusal_locked(asset, originals[0], target, online, &extent[0]);
    }
    for (size_t i = 0; i < member.forms.size() && member.refusal.empty(); ++i) {
      const auto form = std::find_if(g_assets.begin(), g_assets.end(), [&](const AssetRecord& item) {
        return item.info.id == member.forms[i] && installed_stage_skin(item) && stadium_form_index(selection_key(item)) == (int)i;
      });
      std::string why;
      if (form == g_assets.end()) why = "Its installed file is missing.";
      else if (originals[i + 1].empty()) why = "This disc's original file could not be read.";
      else why = pool_refusal_locked(*form, originals[i + 1], kStadiumForms[i], online, &extent[i + 1]);
      if (!why.empty()) member.refusal = std::string(kStadiumForms[i]) + " - " + why;
    }
    member.enabled = member.refusal.empty() && stage_skin_enabled_locked(asset);
    if (member.enabled) {
      any_enabled = true;
      for (size_t i = 0; i < extent.size(); ++i) plan.extent[i] = std::max(plan.extent[i], extent[i]);
    }
    plan.pool.skins.push_back(std::move(member));
  }
  plan.pool.vanilla_on = !g_profile.pool_vanilla_off.count(target) || !any_enabled;
  return plan;
}

static bool has_usable_look(const StagePool& pool) {
  return std::any_of(pool.skins.begin(), pool.skins.end(), [](const auto& member) { return member.refusal.empty(); });
}

static bool stadium_pool_owns_forms_locked(bool online) {
  return has_usable_look(evaluate_pool_locked(*stage_slot("GrPs.dat"), online).pool);
}

// An unusable Stadium pool leaves independent transformations available.
bool pool_owned_key_locked(const std::string& key) {
  return stage_pool_active_locked(key) ||
         (stadium_form_index(key) >= 0 && stadium_pool_owns_forms_locked(online_active()));
}

void prune_stage_pools_locked(Profile* profile) {
  const bool online = online_active();
  for (auto it = profile->pool_vanilla_off.begin(); it != profile->pool_vanilla_off.end();) {
    const auto* slot = stage_slot(it->first);
    // Before the FST is loaded, catalog availability is all we can check. Startup then checks the disc.
    const bool needs_vanilla = !slot || (pool_files.empty() ?
        std::none_of(g_assets.begin(), g_assets.end(), [&](const AssetRecord& asset) {
          return installed_stage_skin(asset) && asset.info.available && stage_skin_enabled_locked(asset) &&
                 lower(selection_key(asset)) == lower(it->first);
        }) : evaluate_pool_locked(*slot, online).pool.vanilla_on);
    it = needs_vanilla ? profile->pool_vanilla_off.erase(it) : std::next(it);
  }
}

static void restore_pool_vanilla_locked(const StagePool& pool) {
  if (!pool.vanilla_on || !g_profile.pool_vanilla_off.erase(pool.target_path)) return;
  std::string error;
  if (!save_profile_locked(&error))
    host::log("cosmetics: could not save Vanilla on for %s (%s)", pool.name.c_str(), error.c_str());
}

static void extend_pool_locked(const StagePoolPlan& plan) {
  const auto extend = [](const std::string& target, size_t extent) {
    if (extent && stage_fits_load_buffer(target, extent))
      g_stage_extent[target] = std::max(g_stage_extent[target], extent);
  };
  extend(plan.pool.target_path, plan.extent[0]);
  if (plan.pool.target_path == "GrPs.dat")
    for (size_t i = 0; i < 4; ++i) extend(kStadiumForms[i], plan.extent[i + 1]);
}

void prepare_stage_pools_locked(const std::vector<FstFile>& files) {
  invalidate_stage_pool_menu_locked();
  pool_files = files;
  const size_t exclusions = g_profile.pool_vanilla_off.size();
  prune_stage_pools_locked(&g_profile);
  if (g_profile.pool_vanilla_off.size() != exclusions) {
    std::string error;
    if (!save_profile_locked(&error)) host::log("cosmetics: could not save stage pools (%s)", error.c_str());
  }
  // Reserve matching file lengths before the stage preload caches any of them. Under the strict
  // rule include any online form that fits, since a later match can use the same cached length.
  for (const auto& target : active_stage_pool_targets_locked())
    extend_pool_locked(evaluate_pool_locked(*stage_slot(target), false));
}

}  // namespace cosmetic_internal

// A Stadium transformation file is served by a skin now (in the running snapshot).
static bool form_served_locked(const std::string& form) {
  const auto runtime = std::atomic_load(&g_runtime);
  return std::any_of(runtime->by_start.begin(), runtime->by_start.end(), [&](const auto& entry) {
    return lower(entry.second.target_path) == lower(form);
  });
}

static void restore_independent_forms_locked(uint8_t* fst, uint32_t fst_size, RepublishResult* result) {
  const auto current = std::atomic_load(&g_runtime);
  for (const std::string form : kStadiumForms) {
    const auto fixed = g_profile.selections.find(form);
    const bool has_pick = fixed != g_profile.selections.end() && fixed->second != kVanillaSelection &&
                          !g_profile.stage_skins_off.count(fixed->second);
    const auto served = std::find_if(current->by_start.begin(), current->by_start.end(), [&](const auto& entry) {
      return entry.second.target_path == form;
    });
    if (served == current->by_start.end() ? !has_pick : has_pick && served->second.id == fixed->second) continue;
    RepublishResult restored;
    publish_locked(fst, fst_size, &form, &restored);
    if (restored.ok) result->files.insert(result->files.end(), restored.files.begin(), restored.files.end());
  }
}

static RepublishResult plan_pool_locked(uint8_t* fst, uint32_t fst_size, const std::string& target, uint64_t match_token,
                                        const StageSlot& stage) {
  RepublishResult result;
  const auto started = std::chrono::steady_clock::now();
  const bool online = online_active();
  const bool stadium = target == "GrPs.dat";
  const auto plan = evaluate_pool_locked(stage, online);
  restore_pool_vanilla_locked(plan.pool);
  std::vector<const StagePoolMember*> eligible;
  static std::set<std::string> told;   // each refusal is logged once
  for (const auto& member : plan.pool.skins) {
    if (member.enabled) eligible.push_back(&member);
    else if (!member.refusal.empty() && told.insert(member.asset_id + "/" + member.refusal).second)
      host::log("cosmetics: stage pool %s: %s stays out of the pick%s: %s", stage.name.c_str(), member.name.c_str(),
                online ? " online" : "", member.refusal.c_str());
  }
  const bool vanilla_on = plan.pool.vanilla_on;
  const uint32_t count = (uint32_t)eligible.size() + (vanilla_on ? 1u : 0u);
  int picked = -1;   // an eligible skin, or -1 the standard stage
  if (count > 1) {
    // Independent host entropy, unbiased; never the game's RNG or its seed.
    uint32_t random = 0;
    const uint32_t threshold = (0u - count) % count;
    do {
      if (BCryptGenRandom(nullptr, reinterpret_cast<PUCHAR>(&random), sizeof random, BCRYPT_USE_SYSTEM_PREFERRED_RNG) < 0) {
        host::log("cosmetics: stage pool %s: random generator unavailable; using the first enabled look", stage.name.c_str());
        random = count;
      }
    } while (random < threshold);
    const uint32_t at = random % count;
    picked = at < eligible.size() ? (int)at : -1;
  } else if (count == 1 && !eligible.empty()) {
    picked = 0;
  }
  const auto* member = picked >= 0 ? eligible[(size_t)picked] : nullptr;
  std::string chosen = member ? member->asset_id : std::string();
  extend_pool_locked(plan);
  publish_locked(fst, fst_size, &target, &result, &chosen);
  if (!result.ok) {
    host::log("cosmetics: stage pool %s: the pick was not published (%s); the stage stays as it was", stage.name.c_str(),
              result.message.c_str());
    return result;
  }
  size_t forms_served = 0;
  const auto served_as = [&](const RepublishResult& published, const std::string& id) {
    return published.ok && !published.files.empty() &&
           std::all_of(published.files.begin(), published.files.end(), [&](const auto& file) {
             return file.asset_id == id && (!online || file.online_allowed);
           });
  };
  bool changed_on_disk = member && !served_as(result, chosen);
  if (stadium && !has_usable_look(plan.pool)) {
    restore_independent_forms_locked(fst, fst_size, &result);
  } else if (stadium) {
    // Its transformations with it, else the standard ones (published only when a skin's were served).
    for (size_t i = 0; i < 4; ++i) {
      const std::string form = kStadiumForms[i];
      const std::string form_pick = member && member->forms.size() == 4 ? member->forms[i] : std::string();
      if (form_pick.empty() && !form_served_locked(form)) continue;
      RepublishResult form_result;
      publish_locked(fst, fst_size, &form, &form_result, &form_pick);
      if (!form_pick.empty()) {
        if (served_as(form_result, form_pick)) ++forms_served;
        else changed_on_disk = true;
      }
      if (!form_result.ok) {
        host::log("cosmetics: stage pool %s: %s was not published (%s)", stage.name.c_str(), form.c_str(), form_result.message.c_str());
        continue;
      }
      result.files.insert(result.files.end(), form_result.files.begin(), form_result.files.end());
    }
  }
  if (changed_on_disk) {
    // An install can change on disk between eligibility and publication. Never retain half a look.
    host::log("cosmetics: stage pool %s: %s could not be published; using Vanilla", stage.name.c_str(), member->name.c_str());
    chosen.clear();
    member = nullptr;
    forms_served = 0;
    result = {};
    publish_locked(fst, fst_size, &target, &result, &chosen);
    if (!result.ok) return result;
    if (stadium)
      for (const std::string form : kStadiumForms) {
        if (!form_served_locked(form)) continue;
        RepublishResult restored;
        publish_locked(fst, fst_size, &form, &restored, &chosen);
        result.files.insert(result.files.end(), restored.files.begin(), restored.files.end());
      }
  }
  auto next = std::make_shared<RuntimeState>(*std::atomic_load(&g_runtime));
  next->stage_matches[target] = {match_token, chosen};
  std::atomic_store(&g_runtime, std::shared_ptr<const RuntimeState>(next));
  host::log("cosmetics: match %llu stage pool %s: %s%s (pool: %s%zu of %zu skins%s, %lld ms)",
            (unsigned long long)match_token, stage.name.c_str(), member ? member->name.c_str() : "Vanilla",
            forms_served == 4 ? " with its transformations" : "", vanilla_on ? "Vanilla and " : "",
            eligible.size(), plan.pool.skins.size(), !online ? "" : kStrictOnlineStages ? ", online forms" : ", online as installed",
            (long long)std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - started).count());
  return result;
}

// A pool whose last skin was removed while that skin was served: the standard stage again from this match
// (with no skin of the stage left, plan_stage_skin has no target and would leave the removed one served).
static const StageSlot* match_stage_slot(const std::string& stage_file) {
  std::string name = lower(stage_file);
  if (const size_t slash = name.find_last_of("/\\"); slash != std::string::npos) name = name.substr(slash + 1);
  if (name.find('.') == std::string::npos) name += ".dat";
  return stage_slot(name);
}

static RepublishResult plan_emptied_pool_locked(uint8_t* fst, uint32_t fst_size, const StageSlot* stage,
                                                uint64_t match_token, const RuntimeState& current) {
  RepublishResult result;
  if (!stage || pool_has_skins_locked(stage->target_path)) return result;
  const std::string& target = stage->target_path;
  const auto served = current.stage_matches.find(target);
  if (served == current.stage_matches.end() && !g_stage_extent.count(target)) return result;
  if (served == current.stage_matches.end() || served->second.second.empty()) {
    if (target == "GrPs.dat") restore_independent_forms_locked(fst, fst_size, &result);
    result.ok = !result.files.empty();
    return result;
  }
  const std::string none;
  publish_locked(fst, fst_size, &target, &result, &none);
  if (!result.ok) {
    host::log("cosmetics: stage pool %s: the standard stage was not published (%s)", stage->name.c_str(), result.message.c_str());
    return result;
  }
  if (lower(target) == "grps.dat") restore_independent_forms_locked(fst, fst_size, &result);
  auto next = std::make_shared<RuntimeState>(*std::atomic_load(&g_runtime));
  next->stage_matches[target] = {match_token, std::string()};
  std::atomic_store(&g_runtime, std::shared_ptr<const RuntimeState>(next));
  host::log("cosmetics: match %llu stage pool %s: Vanilla (its last skin was removed)", (unsigned long long)match_token,
            stage->name.c_str());
  return result;
}

std::vector<StagePool> stage_pools(bool menu_poll) {
  std::lock_guard<std::mutex> lock(g_mutex);
  const bool online = online_active();
  const auto now = std::chrono::steady_clock::now();
  if (menu_poll && menu_online == online && now - menu_checked < std::chrono::seconds(1)) return menu_pools;
  std::vector<StagePool> out;
  bool stadium_owns_forms = false;
  const auto append = [&](const StageSlot& slot) {
    auto pool = evaluate_pool_locked(slot, online, stadium_owns_forms).pool;
    if (slot.target_path == "GrPs.dat") stadium_owns_forms = has_usable_look(pool);
    restore_pool_vanilla_locked(pool);
    if (pool_stage_of(slot.target_path) || !pool.skins.empty()) out.push_back(std::move(pool));
  };
  for (const auto& stage : kPoolStages) append(*stage_slot(stage.target));
  for (const auto& slot : stage_slots()) {
    if (!pool_stage_of(slot.target_path)) append(slot);
  }
  menu_pools = out;
  menu_online = online;
  menu_checked = std::chrono::steady_clock::now();
  return out;
}

std::string stage_pool_refusal(const std::string& asset_id) {
  for (const auto& pool : stage_pools(true))
    for (const auto& member : pool.skins)
      if (member.asset_id == asset_id) return member.refusal;
  return {};
}

bool is_pool_stage(const std::string& stage_file) {
  std::string name = stage_file.substr(stage_file.find_last_of("/\\") == std::string::npos ? 0 : stage_file.find_last_of("/\\") + 1);
  if (name.find('.') == std::string::npos) name += ".dat";
  return pool_stage_of(name) != nullptr;
}

bool set_pool_vanilla(const std::string& target_path, bool on, std::string* error) {
  std::string local;
  if (!error) error = &local;
  std::lock_guard<std::mutex> lock(g_mutex);
  const StageSlot* stage = stage_slot(target_path);
  if (!stage || stadium_form_index(target_path) >= 0) { *error = "Choose a stage."; return false; }
  if (!mutable_profile_locked(error)) return false;
  const auto& target = stage->target_path;
  const auto pool = evaluate_pool_locked(*stage, online_active()).pool;
  restore_pool_vanilla_locked(pool);
  if (!on && std::none_of(pool.skins.begin(), pool.skins.end(), [](const auto& member) { return member.enabled; })) {
    *error = "Keep at least one look on."; return false;
  }
  if (on == !g_profile.pool_vanilla_off.count(target)) return true;
  const auto previous = g_profile.pool_vanilla_off;
  if (on) g_profile.pool_vanilla_off.erase(target);
  else g_profile.pool_vanilla_off[target] = true;
  if (!save_profile_locked(error)) { g_profile.pool_vanilla_off = previous; return false; }
  g_message = stage->name + (on ? ": Vanilla on." : ": Vanilla off.");
  host::log("cosmetics: stage pool %s: Vanilla %s", stage->name.c_str(), on ? "on" : "off");
  return true;
}

bool set_stage_skin_enabled(const std::string& asset_id, bool enabled, std::string* error) {
  std::string local;
  if (!error) error = &local;
  std::lock_guard<std::mutex> lock(g_mutex);
  if (!mutable_profile_locked(error)) return false;
  const auto skin = std::find_if(g_assets.begin(), g_assets.end(), [&](const AssetRecord& asset) {
    return asset.info.id == asset_id && installed_stage_skin(asset);
  });
  if (skin == g_assets.end()) { *error = "That stage skin is no longer installed."; return false; }
  if (enabled == stage_skin_enabled_locked(*skin)) return true;
  const auto* stage = stage_slot(selection_key(*skin));
  if (!stage) { *error = "Choose a stage."; return false; }
  const bool online = online_active();
  const bool stadium_owns_forms = stadium_form_index(stage->target_path) >= 0 && stadium_pool_owns_forms_locked(online);
  const auto pool = evaluate_pool_locked(*stage, online, stadium_owns_forms).pool;
  restore_pool_vanilla_locked(pool);
  const auto member = std::find_if(pool.skins.begin(), pool.skins.end(),
                                   [&](const auto& item) { return item.asset_id == asset_id; });
  if (enabled && member != pool.skins.end() && !member->refusal.empty()) { *error = member->refusal; return false; }
  if (!enabled && !pool.vanilla_on && std::none_of(pool.skins.begin(), pool.skins.end(), [&](const auto& item) {
        return item.enabled && item.asset_id != asset_id;
      })) {
    *error = "Keep at least one look on.";
    return false;
  }
  if (enabled) g_profile.stage_skins_off.erase(asset_id);
  else g_profile.stage_skins_off.insert(asset_id);
  if (!save_profile_locked(error)) {
    if (enabled) g_profile.stage_skins_off.insert(asset_id);
    else g_profile.stage_skins_off.erase(asset_id);
    return false;
  }
  g_message = skin->info.name + (enabled ? ": On." : ": Off.");
  host::log("cosmetics: stage skin %s: %s", skin->info.name.c_str(), enabled ? "on" : "off");
  return true;
}

void cosmetic_internal::record_stadium_set(Profile* profile, const std::string& base,
                                          const std::vector<std::string>& forms) {
  profile->stadium_sets[base] = forms;
  // The transformations inherit the base look's switch and are never selected independently.
  for (size_t i = 0; i < forms.size(); ++i) {
    profile->stage_skins_off.erase(forms[i]);
    const auto picked = profile->selections.find(kStadiumForms[i]);
    if (picked != profile->selections.end() && picked->second == forms[i]) {
      picked->second = kVanillaSelection;
      ++profile->generation;
    }
  }
}

RepublishResult plan_stage_skin(uint8_t* fst, uint32_t fst_size, const std::string& stage_file,
                               uint64_t match_token) {
  RepublishResult result;
  std::lock_guard<std::mutex> lock(g_mutex);
  const auto current = std::atomic_load(&g_runtime);
  const auto* stage = match_stage_slot(stage_file);
  const bool pool_active = stage && stage_pool_active_locked(stage->target_path);
  const std::string target = pool_active ? stage->target_path : stage_target_locked(stage_file);
  // One of the six whose last skin was removed while it was served (cosmetic_stage_pools.cpp).
  if (target.empty() && current->initialized && fst && g_profile.enabled && !(g_lockstep && g_lockstep()))
    return plan_emptied_pool_locked(fst, fst_size, stage, match_token, *current);
  if (!current->initialized || !fst || target.empty() || !g_profile.enabled) return result;
  const auto previous = current->stage_matches.find(target);
  if (previous != current->stage_matches.end() && previous->second.first == match_token) return result;
  // In a lockstep session (Friends) the two games must load the same stage file, and each game's own
  // pick (a saved stage skin, a random draw, the disc's alternates by held button) can differ: every
  // stage is the game's own there, published even for a first match, as a saved skin may be applied.
  const bool lockstep = g_lockstep && g_lockstep();
  // One of the six legal stages with skins: its pool (cosmetic_stage_pools.cpp).
  if (!lockstep && pool_active)
    return plan_pool_locked(fst, fst_size, target, match_token, *stage);
  const bool pick_any = !lockstep && g_profile.random_stage_skins;
  if (!lockstep && !pick_any && previous == current->stage_matches.end()) return result;

  std::vector<std::string> eligible;
  size_t extent = 0;
  const auto started = std::chrono::steady_clock::now();
  if (pick_any) {
    std::vector<FstFile> files;
    if (!parse_fst(fst, fst_size, &files, &result.message)) return result;
    const std::string wanted = lower(target);
    const std::string english = wanted.substr(0, wanted.size() - 4) + ".usd";
    const bool strict_online = kStrictOnlineStages && online_active();
    std::vector<std::vector<uint8_t>> originals;
    for (const auto& file : files) {
      const std::string basename = lower(fs::path(file.path).filename().string());
      if (basename != wanted && basename != english) continue;
      const auto applied = current->by_start.find(file.start);
      const uint32_t size = applied == current->by_start.end() ? file.size : applied->second.vanilla_size;
      if (size > kMaxAssetBytes || !stage_fits_load_buffer(target, size)) return result;
      std::vector<uint8_t> bytes(size);
      if (!host::disc_read(file.start, bytes.data(), size)) return result;
      originals.push_back(std::move(bytes));
    }
    if (originals.empty() || originals.size() > 2) return result;
    for (const auto& original : originals) extent = std::max(extent, original.size());
    bool original_reads = true;   // every retail stage file does (all 76 of melee 1.02)
    for (const auto& original : originals) {
      stage_safety::Archive archive{original};
      if (!archive.parse()) original_reads = false;
    }
    for (const auto& asset : g_assets) {
      if (!asset.info.available || asset.info.kind != "stage_visual" || selection_key(asset) != target ||
          !stage_skin_enabled_locked(asset)) continue;
      if (stadium_form_bundled_locked(asset.info.id)) continue;
      std::string error;
      const auto bytes = load_runtime_asset_locked(asset, &error);
      if (bytes.empty() || !stage_fits_load_buffer(target, bytes.size())) continue;
      // A file whose stage tables do not even read (relocations past its data, pointers into
      // nothing) is never a random pick, offline either: one such Yoshi's Story file on a player's
      // disc stopped the game at its Shy Guys and at the stage's load (0.9.97 reports).
      // Only when the original reads: a file this reader does not know at all is not judged.
      if (original_reads) {
        stage_safety::Archive readable{bytes};
        if (!readable.parse()) {
          static std::set<std::string> told;
          if (told.insert(asset.info.id).second)
            host::log("cosmetics: %s stays out of the random pick for %s: its stage tables are malformed",
                      asset.info.id.c_str(), target.c_str());
          continue;
        }
      }
      bool allowed = true;
      size_t longest = bytes.size();
      for (const auto& original : originals) {
        std::vector<uint8_t> form;
        // A piece with no model is served with the original's, not drawn (publish_locked), under
        // either online rule.
        if (!stage_skin_missing_models(original, bytes, &form, &error) || !stage_fits_load_buffer(target, form.size())) {
          allowed = false; break;
        }
        longest = std::max(longest, form.size());
        // Only the strict rule needs an online form. Reserve room for any form that fits.
        if (!kStrictOnlineStages) continue;
        if (!stage_online_form(original, bytes, &form, &error, target) || !stage_fits_load_buffer(target, form.size())) {
          if (strict_online) { allowed = false; break; }
          continue;
        }
        longest = std::max(longest, form.size());
      }
      if (allowed) {
        eligible.push_back(asset.info.id);
        extent = std::max(extent, longest);
      }
    }
  }
  std::string chosen;
  if (!lockstep && !pick_any) {
    const auto fixed = g_profile.selections.find(target);
    if (fixed != g_profile.selections.end() && fixed->second != kVanillaSelection) chosen = fixed->second;
  } else if (!lockstep && !eligible.empty()) {
    // Independent host entropy; never calls the game's RNG or changes its seed.
    uint32_t random = 0;
    const uint32_t count = (uint32_t)eligible.size(), threshold = (0u - count) % count;
    do {
      if (BCryptGenRandom(nullptr, reinterpret_cast<PUCHAR>(&random), sizeof random,
                          BCRYPT_USE_SYSTEM_PREFERRED_RNG) < 0) {
        result.message = "Stage skin random generator unavailable; fixed choice retained."; return result;
      }
    } while (random < threshold);
    chosen = eligible[random % count];
  }
  if (pick_any && extent) g_stage_extent[target] = std::max(g_stage_extent[target], extent);
  publish_locked(fst, fst_size, &target, &result, &chosen);
  if (!result.ok) return result;
  auto next = std::make_shared<RuntimeState>(*std::atomic_load(&g_runtime));
  next->stage_matches[target] = {match_token, chosen};
  std::atomic_store(&g_runtime, std::shared_ptr<const RuntimeState>(next));
  host::log("cosmetics: match %llu %s skin for %s: %s (%zu eligible, %lld ms)",
            (unsigned long long)match_token, pick_any ? "random" : "fixed",
            target.c_str(), chosen.empty() ? "Standard" : chosen.c_str(), eligible.size(),
            (long long)std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - started).count());
  return result;
}

}  // namespace host::cosmetics
