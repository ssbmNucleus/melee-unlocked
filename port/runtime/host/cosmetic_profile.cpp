// The cosmetic catalog and profile on disk: the state file read and written, the runtime
// copies of installed files, configure().
// SPDX-License-Identifier: GPL-2.0-or-later
#include "cosmetic_mods_internal.h"
#include "opponent_skins.h"

namespace host::cosmetics {
namespace cosmetic_internal {

void load_companions(const json& item, AssetRecord* asset) {
  auto found = item.find("companions");
  if (found == item.end()) return;
  if (!found->is_array()) throw std::runtime_error("companions");
  for (const auto& value : *found) {
    AssetRecord::Companion companion;
    companion.kind = value.at("kind").get<std::string>();
    companion.stored_path = value.at("stored_path").get<std::string>();
    companion.sha256 = value.at("sha256").get<std::string>();
    companion.source_member = value.value("source_member", std::string());
    if ((companion.kind != "csp" && companion.kind != "stock" && companion.kind != "preview") ||
        !safe_relative_path(companion.stored_path) || companion.sha256.size() != 64)
      throw std::runtime_error("companion");
    asset->companions.push_back(std::move(companion));
  }
  // Separate optional field: older builds ignore it instead of rejecting every catalog entry
  // because their known companion kinds predate pause-screen imports.
  const auto label = item.find("pause_text");
  if (label != item.end() && label->is_object() && asset->info.kind == "pause_screen") {
    AssetRecord::Companion companion;
    companion.kind = "pause_text";
    companion.stored_path = label->value("stored_path", std::string());
    companion.sha256 = label->value("sha256", std::string());
    companion.source_member = label->value("source_member", std::string());
    if (!safe_relative_path(companion.stored_path) || companion.sha256.size() != 64)
      throw std::runtime_error("pause text");
    asset->companions.push_back(std::move(companion));
  }
}

// A skin's sound bank is its own "voice" object, not one of "companions": a build that predates
// voice mods refuses a catalog with a companion kind it does not know, and ignores a key it does not
// know. A malformed entry is dropped (the skin stays); it never invalidates the catalog.
void load_voice(const json& item, AssetRecord* asset) {
  const auto found = item.find("voice");
  if (found == item.end() || !found->is_object()) return;
  AssetRecord::Voice voice;
  voice.stored_path = found->value("stored_path", std::string());
  voice.sha256 = found->value("sha256", std::string());
  voice.source_member = found->value("source_member", std::string());
  voice.bank = found->value("bank", std::string());
  if (!safe_relative_path(voice.stored_path) || voice.sha256.size() != 64 || voice.bank.empty() ||
      voice.bank.find('/') != std::string::npos || voice.bank.find('\\') != std::string::npos) return;
  asset->voice = std::move(voice);
  asset->info.voice = asset->voice.bank;
  asset->info.voice_source = asset->voice.source_member;
}

// An imported costume can have a second file for its partner.
void load_partner(const json& item, AssetRecord* asset) {
  if (const auto partner = item.find("partner");
      partner != item.end() && partner->is_string() && partner->get_ref<const std::string&>().size() <= 128)
    asset->info.partner_id = partner->get<std::string>();
}

static void load_effect_origin(const json& source, AssetRecord* asset) {
  const auto origin = source.find("effect_origin");
  if (origin != source.end() && origin->is_object())
    asset->effect_origin = {origin->value("mod", 0u), origin->value("file", 0u),
                            origin->value("sha256", std::string())};
}

json catalog_json_locked() {
  json root;
  root["schema_version"] = kCatalogSchema;
  root["assets"] = json::array();
  for (const auto& asset : g_assets) {
    json item;
    item["id"] = asset.info.id;
    item["name"] = asset.info.name;
    item["kind"] = asset.info.kind;
    item["target_path"] = asset.info.target_path;
    item["character"] = asset.info.character;
    item["costume"] = asset.info.costume;
    item["sha256"] = asset.info.sha256;
    item["stored_path"] = asset.stored_path;
    item["roots"] = string_array(asset.info.roots);
    item["dependencies"] = string_array(asset.info.dependencies);
    item["unsupported_companions"] = string_array(asset.info.unsupported_companions);
    item["source"] = {{"kind", asset.source_kind}, {"name", asset.source_name},
                       {"member", asset.source_member}, {"id", asset.source_id}};
    const auto& origin = asset.effect_origin;
    if (origin.mod)
      item["source"]["effect_origin"] = {{"mod", origin.mod}, {"file", origin.file}, {"sha256", origin.sha256}};
    if (!asset.info.partner_id.empty()) item["partner"] = asset.info.partner_id;   // a two-file costume's other file
    item["companions"] = json::array();
    for (const auto& companion : asset.companions) {
      if (companion.kind == "pause_text") {
        item["pause_text"] = {{"stored_path", companion.stored_path}, {"sha256", companion.sha256},
                              {"source_member", companion.source_member}};
        continue;
      }
      item["companions"].push_back({{"kind", companion.kind},
                                      {"stored_path", companion.stored_path},
                                      {"sha256", companion.sha256},
                                      {"source_member", companion.source_member},
                                      {"status", "native_texture_override"}});
    }
    if (!asset.voice.stored_path.empty())
      item["voice"] = {{"stored_path", asset.voice.stored_path}, {"sha256", asset.voice.sha256},
                       {"source_member", asset.voice.source_member}, {"bank", asset.voice.bank}};
    root["assets"].push_back(std::move(item));
  }
  return root;
}

// Optional in the file too: the stage pools' switched-off standard stages and Stadium skins' sets of
// transformations (cosmetic_stage_pools.cpp). A malformed entry is left out, never the profile.
void load_stage_pools(const json& profile, Profile* out) {
  const auto off = profile.find("stage_pool_vanilla_off");
  if (off != profile.end() && off->is_array())
    for (const auto& stage : *off) {
      if (!stage.is_string() || stage.get_ref<const std::string&>().size() >= 64) continue;
      const std::string target = canonical_pool_target(stage.get_ref<const std::string&>());
      if (!target.empty() && stadium_form_index(target) < 0) out->pool_vanilla_off[target] = true;
    }
  const auto skins = profile.find("stage_skins_off");
  if (skins != profile.end() && skins->is_array())
    for (const auto& id : *skins)
      if (id.is_string() && id.get_ref<const std::string&>().size() <= 128)
        out->stage_skins_off.insert(id.get<std::string>());
  const auto sets = profile.find("stadium_sets");
  if (sets == profile.end() || !sets->is_object()) return;
  for (auto it = sets->begin(); it != sets->end(); ++it) {
    if (!it.value().is_array() || it.value().size() != 4) continue;
    std::vector<std::string> forms;
    for (const auto& form : it.value()) if (form.is_string()) forms.push_back(form.get<std::string>());
    if (forms.size() == 4) out->stadium_sets[it.key()] = std::move(forms);
  }
}

json profile_json_locked() {
  json root;
  root["schema_version"] = kProfileSchema;
  root["name"] = "Default";
  root["enabled"] = g_profile.enabled;
  root["random_stage_skins"] = g_profile.random_stage_skins;
  if (!g_profile.pool_vanilla_off.empty()) {
    root["stage_pool_vanilla_off"] = json::array();
    for (const auto& stage : g_profile.pool_vanilla_off) root["stage_pool_vanilla_off"].push_back(stage.first);
  }
  if (!g_profile.stage_skins_off.empty()) root["stage_skins_off"] = g_profile.stage_skins_off;
  if (!g_profile.stadium_sets.empty()) {
    root["stadium_sets"] = json::object();
    for (const auto& set : g_profile.stadium_sets) root["stadium_sets"][set.first] = set.second;
  }
  root["generation"] = g_profile.generation;
  root["selections"] = json::object();
  for (const auto& pick : g_profile.selections) root["selections"][pick.first] = pick.second;
  if (!g_profile.effect_slots.empty()) root["effect_slots"] = effect_slots_json(g_profile);
  if (!g_profile.effect_picks.empty()) root["effect_picks"] = effect_picks_json(g_profile);
  return root;
}

bool save_state_locked(std::string* error) {
  json state;
  state["schema_version"] = kStateSchema;
  state["catalog"] = catalog_json_locked();
  state["profile"] = profile_json_locked();
  const std::string serialized = state.dump(2) + "\n";
  if (serialized.size() > kMaxMetadataBytes) {
    *error = "Mods storage is full. Remove a mod.";
    return false;
  }
  if (!write_atomic(g_root / L"state.json", serialized, error)) return false;
  ++g_catalog_generation;
  invalidate_stage_pool_menu_locked();
  // These readable mirrors preserve compatibility with older builds and diagnostics. state.json is
  // authoritative because it publishes catalog and profile together in one atomic replacement.
  std::string ignored;
  write_atomic(g_root / L"catalog.json", catalog_json_locked().dump(2) + "\n", &ignored);
  write_atomic(g_root / L"profile.json", profile_json_locked().dump(2) + "\n", &ignored);
  return true;
}
bool save_catalog_locked(std::string* error) { return save_state_locked(error); }
bool save_profile_locked(std::string* error) { return save_state_locked(error); }

std::string desired_fingerprint_locked() {
  std::string source = g_profile.enabled ? "enabled\n" : "disabled\n";
  for (const auto& pick : g_profile.selections) {
    if (pick.second == kVanillaSelection) {
      source += pick.first + "=" + kVanillaSelection + "\n";
      continue;
    }
    auto found = std::find_if(g_assets.begin(), g_assets.end(), [&](const AssetRecord& a) {
      return a.info.id == pick.second && selection_key(a) == pick.first;
    });
    if (found != g_assets.end()) {
      source += pick.first + "=" + pick.second + "=" + found->info.sha256;
      for (const auto& companion : found->companions) source += "+" + companion.kind + ":" + companion.sha256;
      if (!found->voice.stored_path.empty()) source += "+voice:" + found->voice.sha256;
      source += "\n";
    }
  }
  if (!g_profile.effect_picks.empty()) source += effect_picks_json(g_profile).dump();
  return sha256_text(source);
}

bool load_json_file(const fs::path& path, json* out, bool* exists, std::string* error) {
  std::error_code ec;
  *exists = fs::exists(path, ec);
  if (ec || !*exists) return !ec;
  uint64_t size = fs::file_size(path, ec);
  if (ec || size > kMaxMetadataBytes) {
    *error = path_filename_utf8(path) + " exceeds the 16 MB metadata safety limit."; return false;
  }
  std::ifstream file(path);
  if (!file) { *error = "Cannot open " + path_filename_utf8(path) + "."; return false; }
  try { file >> *out; }
  catch (...) { *error = path_filename_utf8(path) + " is not valid JSON."; return false; }
  return true;
}

bool record_origins_locked(const std::vector<Origin>& origins, std::string* error, bool publish_catalog) {
  const fs::path path = g_root / L"nucleus-origins.json";
  nlohmann::json previous = nlohmann::json::object();
  bool existed = false;
  std::string detail;
  if (g_root.empty() || !load_json_file(path, &previous, &existed, &detail) || !previous.is_object()) {
    *error = "Cannot read the SSBM Nucleus origin file.";
    host::log("opponent skins: %s %s", error->c_str(), detail.c_str());
    return false;
  }
  auto doc = previous;
  for (const auto& origin : origins) {
    auto& entry = doc[origin.asset_id];
    entry = {{"mod", origin.mod_id}, {"file", origin.file_id}, {"sha256", origin.sha256}};
    if (origin.archive_sha256.size() == 64) entry["archive_sha256"] = origin.archive_sha256;
  }
  const std::string serialized = doc.dump(2) + "\n";
  if (serialized.size() > kMaxMetadataBytes || !write_atomic(path, serialized, &detail)) {
    *error = "Cannot save the SSBM Nucleus origin file.";
    host::log("opponent skins: %s %s", error->c_str(), detail.c_str());
    return false;
  }
  if (publish_catalog && !save_catalog_locked(error)) {
    // The staged catalog stayed unpublished. Restore any prior origins, including those of repairs.
    std::error_code ec;
    const bool restored = existed ? write_atomic(path, previous.dump(2) + "\n", &detail) : fs::remove(path, ec);
    if (!restored) host::log("opponent skins: could not restore the previous origin file");
    return false;
  }
  for (const auto& origin : origins)
    host::log("opponent skins: %s is SSBM Nucleus mod %u file %u (sha256 %.12s...)", origin.asset_id.c_str(),
              origin.mod_id, origin.file_id, origin.sha256.c_str());
  return true;
}

void load_catalog_locked() {
  g_assets.clear(); g_catalog_valid = true;
  json root; bool exists = false; std::string error;
  if (!load_json_file(g_root / L"catalog.json", &root, &exists, &error)) {
    g_catalog_valid = false; g_message = error; return;
  }
  if (!exists) return;
  if (!root.is_object() || root.value("schema_version", 0u) != kCatalogSchema ||
      !root["assets"].is_array()) {
    g_catalog_valid = false; g_message = "catalog.json has an unsupported or malformed schema."; return;
  }
  try {
    for (const auto& item : root["assets"]) {
      AssetRecord asset;
      asset.info.id = item.at("id").get<std::string>();
      asset.info.name = item.at("name").get<std::string>();
      asset.info.kind = item.at("kind").get<std::string>();
      asset.info.target_path = item.at("target_path").get<std::string>();
      asset.info.character = item.value("character", std::string());
      asset.info.costume = item.value("costume", std::string());
      asset.info.sha256 = item.at("sha256").get<std::string>();
      asset.stored_path = item.at("stored_path").get<std::string>();
      asset.info.roots = get_string_array(item, "roots");
      asset.info.dependencies = get_string_array(item, "dependencies");
      asset.info.unsupported_companions = get_string_array(item, "unsupported_companions");
      load_companions(item, &asset);
      load_voice(item, &asset);
      if (item.find("source") != item.end() && item["source"].is_object()) {
        asset.source_kind = item["source"].value("kind", std::string());
        asset.source_name = item["source"].value("name", std::string());
        asset.source_member = item["source"].value("member", std::string());
        asset.source_id = item["source"].value("id", std::string());
        load_effect_origin(item["source"], &asset);
      }
      // Only catalog-owned assets have a stored payload. Other rows do not
      // prevent the rest of the catalog from loading.
      if (asset.stored_path.empty()) continue;
      load_partner(item, &asset);
      if (asset.info.id.empty() || asset.info.name.empty() || asset.info.sha256.size() != 64 ||
          !safe_relative_path(asset.stored_path) || asset.info.target_path.find('/') != std::string::npos ||
          asset.info.target_path.find('\\') != std::string::npos)
        throw std::runtime_error("invalid asset");
      g_assets.push_back(std::move(asset));
    }
  } catch (...) {
    g_assets.clear(); g_catalog_valid = false;
    g_message = "catalog.json contains an invalid asset record; it was not modified.";
  }
}

void load_profile_locked() {
  g_profile = Profile{}; g_profile_valid = true;
  json root; bool exists = false; std::string error;
  if (!load_json_file(g_root / L"profile.json", &root, &exists, &error)) {
    g_profile_valid = false; g_message = error; return;
  }
  if (!exists) return;
  try {
    if (!root.is_object() || root.value("schema_version", 0u) != kProfileSchema ||
        !root["selections"].is_object()) throw std::runtime_error("schema");
    g_profile.enabled = root.value("enabled", true);
    g_profile.random_stage_skins = root.value("random_stage_skins", false);
    load_stage_pools(root, &g_profile);
    load_effect_slots(root, &g_profile);
    g_profile.generation = std::max<uint64_t>(1, root.value("generation", 1ull));
    for (auto it = root["selections"].begin(); it != root["selections"].end(); ++it) {
      if (!it.value().is_string() || it.key().find('/') != std::string::npos ||
          it.key().find('\\') != std::string::npos) throw std::runtime_error("selection");
      g_profile.selections[it.key()] = it.value().get<std::string>();
    }
  } catch (...) {
    g_profile = Profile{}; g_profile_valid = false;
    g_message = "profile.json has an unsupported or malformed schema; it was not modified.";
  }
}

bool ready_locked(std::string* error) {
  if (!g_configured) { *error = "The cosmetic catalog has not been configured."; return false; }
  if (!g_catalog_valid || !g_profile_valid) { *error = g_message; return false; }
  return true;
}

bool load_state_locked(bool* exists) {
  g_assets.clear(); g_profile = Profile{}; g_catalog_valid = g_profile_valid = true;
  json state; std::string error;
  if (!load_json_file(g_root / L"state.json", &state, exists, &error)) {
    g_assets.clear(); g_profile = Profile{}; g_catalog_valid = g_profile_valid = false;
    g_message = error; return false;
  }
  if (!*exists) return true;
  try {
    if (!state.is_object() || state.value("schema_version", 0u) != kStateSchema ||
        !state.at("catalog").is_object() || !state.at("profile").is_object())
      throw std::runtime_error("schema");
    const json& catalog = state.at("catalog");
    const json& profile = state.at("profile");
    if (catalog.value("schema_version", 0u) != kCatalogSchema ||
        !catalog.at("assets").is_array() ||
        profile.value("schema_version", 0u) != kProfileSchema ||
        !profile.at("selections").is_object())
      throw std::runtime_error("nested schema");
    std::vector<AssetRecord> assets;
    for (const auto& item : catalog.at("assets")) {
      AssetRecord asset;
      asset.info.id = item.at("id").get<std::string>();
      asset.info.name = item.at("name").get<std::string>();
      asset.info.kind = item.at("kind").get<std::string>();
      asset.info.target_path = item.at("target_path").get<std::string>();
      asset.info.character = item.value("character", std::string());
      asset.info.costume = item.value("costume", std::string());
      asset.info.sha256 = item.at("sha256").get<std::string>();
      asset.stored_path = item.at("stored_path").get<std::string>();
      asset.info.roots = get_string_array(item, "roots");
      asset.info.dependencies = get_string_array(item, "dependencies");
      asset.info.unsupported_companions = get_string_array(item, "unsupported_companions");
      load_companions(item, &asset);
      load_voice(item, &asset);
      if (item.find("source") != item.end() && item["source"].is_object()) {
        asset.source_kind = item["source"].value("kind", std::string());
        asset.source_name = item["source"].value("name", std::string());
        asset.source_member = item["source"].value("member", std::string());
        asset.source_id = item["source"].value("id", std::string());
        load_effect_origin(item["source"], &asset);
      }
      // Only catalog-owned assets have a stored payload. Other rows do not
      // prevent the rest of the catalog from loading.
      if (asset.stored_path.empty()) continue;
      load_partner(item, &asset);
      if (asset.info.id.empty() || asset.info.name.empty() || asset.info.sha256.size() != 64 ||
          !safe_relative_path(asset.stored_path) || asset.info.target_path.find('/') != std::string::npos ||
          asset.info.target_path.find('\\') != std::string::npos)
        throw std::runtime_error("asset");
      assets.push_back(std::move(asset));
    }
    Profile next;
    next.enabled = profile.value("enabled", true);
    next.random_stage_skins = profile.value("random_stage_skins", false);
    load_stage_pools(profile, &next);
    load_effect_slots(profile, &next);
    next.generation = std::max<uint64_t>(1, profile.value("generation", 1ull));
    for (auto it = profile.at("selections").begin(); it != profile.at("selections").end(); ++it) {
      if (!it.value().is_string() || it.key().find('/') != std::string::npos ||
          it.key().find('\\') != std::string::npos) throw std::runtime_error("selection");
      next.selections[it.key()] = it.value().get<std::string>();
    }
    g_assets = std::move(assets); g_profile = std::move(next);
    g_catalog_valid = g_profile_valid = true;
    return true;
  } catch (...) {
    g_assets.clear(); g_profile = Profile{}; g_catalog_valid = g_profile_valid = false;
    g_message = "state.json has an unsupported or malformed schema; it was not modified.";
    return false;
  }
}

bool mutable_profile_locked(std::string* error) {
  if (!ready_locked(error)) return false;
  if (g_online_freezes.load(std::memory_order_relaxed)) {
    *error = "The cosmetic profile is frozen while an online session is queued or active.";
    return false;
  }
  return true;
}

std::string selection_key(const AssetRecord& asset) {
  return asset.info.target_path + (asset.info.kind == "effect_visual" ? "#" + effect_scope(asset) :
                                   asset.info.kind == "fighter_sound" ? "#sounds" : "");
}

std::vector<uint8_t> load_runtime_asset_locked(const AssetRecord& asset, std::string* error, bool* read_failed,
                                               std::string* extra_colour) {
  if (extra_colour) extra_colour->clear();
  std::vector<uint8_t> bytes;
  uint32_t limit = kMaxAssetBytes, offset;
  // Installed parts are already normalized. Bound the read before allocating.
  if (is_effect_part(asset) && (host::disc_find_file(asset.info.target_path, &offset, &limit) != DiscFileResult::Found ||
                                !limit || limit > kMaxAssetBytes)) {
    *error = "Missing stock effect.";
    return {};
  }
  if (is_effect_part(asset)) limit = std::max(limit, 1024u * 1024);
  if (!safe_relative_path(asset.stored_path) ||
      !read_bounded(stored_asset_path(asset.stored_path), limit, &bytes, error, read_failed)) return {};
  if (sha256(bytes) != asset.info.sha256) {
    *error = asset.info.name + ": stored DAT hash no longer matches the catalog."; return {};
  }
  if (asset.info.kind == "character_costume") {
    // A costume of a color its fighter does not have (m-ex's extra colors) is installed as the
    // Default costume and kept as published: it reaches the game with its roots renamed to that slot's
    // (inspect_costume), the rename an opponent's machine gives the same file (costume_served_form).
    std::vector<uint8_t> as_default;
    auto dat = inspect_costume_impl(bytes, &as_default);
    if (dat.ok && !dat.extra_colour.empty()) bytes = std::move(as_default);
    if (!dat.ok || dat.target_path != asset.info.target_path) {
      *error = asset.info.name + ": stored DAT identity no longer matches its catalog target."; return {};
    }
    // Every way a costume reaches the game passes here, so one that the game cannot draw is
    // refused offline too and the slot keeps the standard costume.
    std::string defect;
    if (!costume_draw_safe(bytes, &defect)) { *error = asset.info.name + ": " + defect; return {}; }
    std::vector<uint8_t> standard;
    bool disc_read_failed = false;
    const auto* retail = standard_costume(asset.info.target_path, &standard, &disc_read_failed);
    if (disc_read_failed) {
      if (read_failed) *read_failed = true;
      *error = asset.info.name + ": the active disc could not be read.";
      return {};
    }
    if (!costume_structure_safe(bytes, retail, &defect)) {
      // Only the working copy changes. Recheck its draw safety and joint count too.
      auto fitted = model_check::fit_costume_textures(bytes, defect);
      if (fitted.empty() || !costume_draw_safe(fitted, &defect) || !costume_structure_safe(fitted, retail, &defect)) {
        *error = asset.info.name + ": " + defect + "."; return {};
      }
      bytes = std::move(fitted);
    }
    if (extra_colour) *extra_colour = dat.extra_colour;
  } else if (asset.info.kind == "fighter_sound") {
    size_t kind = 0; const char* character = nullptr;
    uint32_t offset = 0, size = 0;
    std::vector<uint8_t> clean;
    if (!fighter_sound_identity(asset.info.target_path, &kind, &character) ||
        lower(character) != lower(asset.info.character)) {
      *error = asset.info.name + ": the matching fighter archive is not on the active disc."; return {};
    }
    const auto found = host::disc_find_file(asset.info.target_path, &offset, &size);
    if (found == DiscFileResult::ReadFailed) {
      if (read_failed) *read_failed = true;
      *error = asset.info.name + ": the active disc could not be read.";
      return {};
    }
    if (found != DiscFileResult::Found || !size || size > kMaxAssetBytes) {
      *error = asset.info.name + ": the matching fighter archive is not on the active disc."; return {};
    }
    clean.resize(size);
    std::vector<uint8_t> safe;
    if (!host::disc_read(offset, clean.data(), size)) {
      if (read_failed) *read_failed = true;
      *error = asset.info.name + ": the active disc could not be read.";
      return {};
    }
    if (!fighter_sound_overlay(clean, bytes, kind, &safe, error)) {
      if (error->empty()) *error = asset.info.name + ": sound-only validation failed.";
      return {};
    }
    bytes = std::move(safe);
  } else if (asset.info.kind == "pause_screen") {
    if (asset.info.target_path != "GmPause.usd" || !pause_screen_valid(bytes, error)) return {};
  } else if (asset.info.kind == "stage_visual" || asset.info.kind == "effect_visual") {
    // Parts have their own strict format check, including fixed-size draw images.
    if (is_effect_part(asset)) {
      if (!validate_effect_part(asset, bytes, error)) return {};
    } else {
      VisualLayout layout;
      if (!parse_visual_layout(bytes, &layout, error)) {
        *error = asset.info.name + ": " + *error; return {};
      }
    }
    // A stage the game cannot draw is refused like a costume is: the stage keeps the disc's own file.
    std::string defect;
    if (asset.info.kind == "stage_visual" && !stage_draw_safe(bytes, &defect)) { *error = asset.info.name + ": " + defect; return {}; }
    if (asset.info.kind == "stage_visual" && !stage_structure_safe(bytes, &defect)) {
      *error = asset.info.name + ": " + defect + "."; return {};
    }
  } else if (asset.info.kind == kPortraitKind) {
    if (!png_companion(bytes, error)) { *error = asset.info.name + ": " + *error; return {}; }
  } else {
    *error = asset.info.name + ": unsupported catalog resource kind."; return {};
  }
  return bytes;
}

bool refresh_assets_locked(bool prune_invalid_selections, std::string* error) {
  std::vector<std::string> invalid_selected;
  for (auto& asset : g_assets) {
    std::string validation_error;
    bool read_failed = false;
    asset.info.available = !load_runtime_asset_locked(asset, &validation_error, &read_failed).empty();
    asset.read_unavailable = read_failed;
    asset.info.availability_message = asset.info.available ?
        (asset.info.kind == "character_costume" || asset.info.kind == kPortraitKind || asset.info.kind == "fighter_sound" ||
         asset.info.kind == "pause_screen" ? std::string() :
         asset.info.kind == "stage_visual" ?
             "Stage replacement is offline unless exact-ISO validation proves texture-only changes." :
             "Exact clean-ISO effect validation and safe materialization are required when selected and repeated at every launch.") :
        validation_error;
    auto selected = g_profile.selections.find(selection_key(asset));
    if (!read_failed && !asset.info.available && selected != g_profile.selections.end() &&
        selected->second == asset.info.id)
      invalid_selected.push_back(selection_key(asset));
  }
  for (const auto& selected : g_profile.selections) {
    if (selected.second == kVanillaSelection) continue;
    auto asset = std::find_if(g_assets.begin(), g_assets.end(), [&](const AssetRecord& item) {
      return item.info.id == selected.second && selection_key(item) == selected.first;
    });
    if (asset == g_assets.end()) invalid_selected.push_back(selected.first);
  }
  ++g_catalog_generation;
  if (!prune_invalid_selections) return true;
  Profile previous = g_profile;
  std::sort(invalid_selected.begin(), invalid_selected.end());
  invalid_selected.erase(std::unique(invalid_selected.begin(), invalid_selected.end()),
                         invalid_selected.end());
  for (const auto& target : invalid_selected) g_profile.selections[target] = kVanillaSelection;
  // Effect slots of effects gone or unreadable: the disc's own; each file's selection follows.
  prune_effect_slots_locked(&g_profile);
  prune_stage_pools_locked(&g_profile);
  for (auto it = g_profile.stage_skins_off.begin(); it != g_profile.stage_skins_off.end();) {
    const bool exists = std::any_of(g_assets.begin(), g_assets.end(), [&](const AssetRecord& asset) {
      return asset.info.kind == "stage_visual" && asset.info.id == *it;
    });
    it = exists ? std::next(it) : g_profile.stage_skins_off.erase(it);
  }
  if (g_profile.selections == previous.selections && g_profile.effect_slots == previous.effect_slots &&
      g_profile.pool_vanilla_off == previous.pool_vanilla_off && g_profile.stage_skins_off == previous.stage_skins_off) return true;
  ++g_profile.generation;
  if (!save_profile_locked(error)) { g_profile = std::move(previous); return false; }
  g_message = std::to_string(invalid_selected.size()) +
              " invalid selection(s) fell back to Vanilla.";
  return true;
}

}  // namespace cosmetic_internal

static fs::path catalog_root(const std::string& settings_path) {
  fs::path root = fs::absolute(fs::u8path(settings_path).parent_path() / "CosmeticMods");
  root = root.lexically_normal().make_preferred();
#ifdef _WIN32
  // Assets, pictures and site origins share this root. Use the extended path for reads and
  // writes, including the atomic writer's temporary files.
  const std::wstring& native = root.native();
  if (native.compare(0, 4, L"\\\\?\\") != 0 && native.compare(0, 4, L"\\\\.\\") != 0) {
    if (native.compare(0, 2, L"\\\\") == 0) root = L"\\\\?\\UNC\\" + native.substr(2);
    else root = L"\\\\?\\" + native;
  }
#endif
  return root;
}


void configure(const std::string& settings_path) {
  std::lock_guard<std::mutex> lock(g_mutex);
  invalidate_stage_pool_menu_locked();
  g_root = catalog_root(settings_path); g_configured = true; g_message.clear();
  ++g_catalog_generation;
  bool state_exists = false;
  load_state_locked(&state_exists);
  if (!state_exists && g_catalog_valid && g_profile_valid) {
    load_catalog_locked(); load_profile_locked();
    if (g_catalog_valid && g_profile_valid) {
      std::string migration_error;
      if (!save_state_locked(&migration_error)) {
        g_catalog_valid = g_profile_valid = false; g_message = migration_error;
      }
    }
  }
  if (g_catalog_valid && g_profile_valid) {
    // Older profiles keyed all effects by their DAT. Preserve the selected move
    // when moving to independent scope keys; other moves stay vanilla.
    bool migrated_effects = false;
    for (const auto& asset : g_assets) {
      if (asset.info.kind != "effect_visual") continue;
      auto old = g_profile.selections.find(asset.info.target_path);
      if (old == g_profile.selections.end() || old->second != asset.info.id) continue;
      g_profile.selections[selection_key(asset)] = old->second;
      g_profile.selections.erase(old);
      migrated_effects = true;
    }
    if (migrated_effects) {
      ++g_profile.generation;
      std::string migration_error;
      if (!save_state_locked(&migration_error)) {
        g_catalog_valid = g_profile_valid = false;
        g_message = migration_error;
      }
    }
  }
  if (g_catalog_valid && g_profile_valid) {
    std::string error;
    if (refresh_assets_locked(true, &error)) {
      if (g_message.empty())
        g_message = g_assets.empty() ? "No cosmetic mods imported." : "Cosmetic catalog loaded.";
    } else g_message = error;
  }
}

}  // namespace host::cosmetics

namespace host::skins {
using namespace cosmetics::cosmetic_internal;
namespace wire = slippi::skin_wire;

void record_origin(const std::string& asset_id, uint32_t mod_id, uint32_t file_id, const std::string& sha,
                   const std::string& archive_sha256) {
  wire::FileRef ref;
  if (asset_id.empty() || !mod_id || !file_id || !wire::from_hex(sha, &ref.sha256)) return;
  std::lock_guard<std::mutex> lock(g_mutex);
  std::string error;
  record_origins_locked({{asset_id, mod_id, file_id, sha, archive_sha256}}, &error, false);
}

bool origin_of(const std::string& asset_id, wire::FileRef* out) {
  std::lock_guard<std::mutex> lock(g_mutex);
  const fs::path path = g_root / L"nucleus-origins.json";
  nlohmann::json doc;
  bool exists;
  std::string error;
  if (g_root.empty() || !load_json_file(path, &doc, &exists, &error) ||
      !exists || !doc.is_object()) return false;
  const auto it = doc.find(asset_id);
  if (it == doc.end() || !it->is_object()) return false;
  const auto& o = *it;
  if (!o.contains("mod") || !o["mod"].is_number_unsigned() || !o.contains("file") || !o["file"].is_number_unsigned() ||
      !o.contains("sha256") || !o["sha256"].is_string())
    return false;
  const uint64_t mod = o["mod"].get<uint64_t>(), file = o["file"].get<uint64_t>();
  if (!mod || !file || mod > UINT32_MAX || file > UINT32_MAX || !wire::from_hex(o["sha256"].get<std::string>(), &out->sha256))
    return false;
  out->mod_id = (uint32_t)mod;
  out->file_id = (uint32_t)file;
  return true;
}

}  // namespace host::skins
