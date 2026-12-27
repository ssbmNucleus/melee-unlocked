// Effect files served slot by slot (effect_slots.h, cosmetic_mods.h "an effect file's slots"): each
// slot of a fighter's effect file (Falcon Punch, Falcon Kick, ...) has one source, an installed
// effect that changes it or the disc's own. Effects that keep the disc file's layout combine byte by
// byte along the slots' bytes; one laid out anew is served whole ("All effects"). The profile keeps the
// sources (Profile::effect_slots); the file's selection ("EfCaData.dat#effects") names one of them so
// the publish finds the file, and is vanilla when the disc's own file is served.
// SPDX-License-Identifier: GPL-2.0-or-later
#include "cosmetic_mods_internal.h"
#include "effect_slots.h"
#include "../gx/gx_texture.h"
#include "opponent_skins.h"
#include "../abi/mu_effect_draw.h"
#include "release_scope.h"

#include <list>

namespace host::cosmetics {
namespace cosmetic_internal {

// The disc's own file, read from the open disc.
bool clean_effect_file(const std::string& target, std::vector<uint8_t>* clean) {
  uint32_t offset = 0, size = 0;
  if (host::disc_find_file(target, &offset, &size) != host::DiscFileResult::Found || !size || size > kMaxAssetBytes) return false;
  clean->resize(size);
  return host::disc_read(offset, clean->data(), size);
}

namespace {

using effect_slots::kAllSlots;
using Sources = std::map<std::string, std::string>;   // slot -> effect id

// The slot maps of the disc's files, made once per file (and disc).
struct CachedLayout { std::string target; uint32_t crc = 0; size_t size = 0; bool ok = false; effect_slots::Layout layout; };
std::list<CachedLayout> g_layouts;
const effect_slots::Layout* layout_of(const std::string& target, const std::vector<uint8_t>& clean) {
  if (effect_slots::table_slots(target).empty()) return nullptr;
  const uint32_t crc = crc32(clean.data(), clean.size());
  for (const auto& c : g_layouts)
    if (lower(c.target) == lower(target) && c.crc == crc && c.size == clean.size()) return c.ok ? &c.layout : nullptr;
  CachedLayout made;
  made.target = target; made.crc = crc; made.size = clean.size();
  std::string error;
  made.ok = effect_slots::map_slots(target, clean, &made.layout, &error);
  if (!made.ok) host::log("cosmetics: the slots of %s could not be mapped (%s)", target.c_str(), error.c_str());
  g_layouts.push_back(std::move(made));
  return g_layouts.back().ok ? &g_layouts.back().layout : nullptr;
}

// What an installed effect changes against the disc's file, worked out once per file and disc.
std::map<std::string, std::pair<bool, effect_slots::Diff>> g_diffs;
bool diff_of(const AssetRecord& asset, const effect_slots::Layout& layout, const std::vector<uint8_t>& clean,
             effect_slots::Diff* out) {
  const std::string key = asset.info.sha256 + "|" + lower(layout.target) + "|" +
                          std::to_string(crc32(clean.data(), clean.size()));
  const auto hit = g_diffs.find(key);
  if (hit != g_diffs.end()) { *out = hit->second.second; return hit->second.first; }
  std::string error;
  const std::vector<uint8_t> bytes = load_runtime_asset_locked(asset, &error);
  if (bytes.empty()) {   // (not kept: the file may be readable again later)
    host::log("cosmetics: effect %s could not be read for its slots (%s)", asset.info.name.c_str(), error.c_str());
    return false;
  }
  const bool ok = effect_slots::diff(layout, clean, bytes, out, &error);
  if (!ok) host::log("cosmetics: effect %s: its slots could not be found (%s)", asset.info.name.c_str(), error.c_str());
  else
    host::log("cosmetics: effect %s changes %zu slot(s) of %s%s%s", asset.info.name.c_str(), out->changed.size(),
              layout.target.c_str(), out->keeps_layout ? " (the disc file's layout)" : " (laid out anew: ",
              out->keeps_layout ? "" : (out->relaid + ")").c_str());
  g_diffs[key] = {ok, *out};
  return ok;
}

AssetRecord* asset_by_id(const std::string& id) {
  const auto it = std::find_if(g_assets.begin(), g_assets.end(), [&](const AssetRecord& a) { return a.info.id == id; });
  return it == g_assets.end() ? nullptr : &*it;
}

// The installed effects of a file, newest first.
std::vector<const AssetRecord*> effects_of(const std::string& target) {
  std::vector<const AssetRecord*> out;
  for (auto it = g_assets.rbegin(); it != g_assets.rend(); ++it)
    if (standalone_effect(*it) && !is_effect_part(*it) && lower(it->info.target_path) == lower(target)) out.push_back(&*it);
  return out;
}

std::string selection_of(const std::string& target) { return target + "#effects"; }

unsigned first_player(const std::string& target) { return effect_is_shared(target) ? 0 : 1; }
unsigned last_player(const std::string& target) { return effect_is_shared(target) ? 0 : 4; }

bool valid_player(const std::string& target, unsigned p) {
  return effect_is_shared(target) ? p == 0 : p >= 1 && p <= kEffectOnline;
}

// Old profiles followed the seat assigned by matchmaking. Capture it once,
// before either the first announcement or local binding. Until then the
// gallery shows P1. An explicit edit commits the displayed choice instead.
void migrate_online(unsigned seat) {
  if (seat < 1 || seat > 4) return;
  bool changed = false;
  for (auto& [target, parts] : g_profile.effect_picks)
    for (auto& [part, picks] : parts)
      if (picks.needs_online_slot) {
        picks[0] = picks[seat];
        picks.needs_online_slot = false;
        changed = true;
      }
  std::string error;
  if (changed && !save_profile_locked(&error)) host::log("cosmetics: saving Online picks: %s", error.c_str());
}

EffectPick pick_of(const AssetRecord& asset) {
  const unsigned components = unsigned(asset.source_id[std::strlen(kEffectPartSource)] - '0');
  const auto& id = asset.info.id;
  return {components & EffectPart::Color ? id : "", components & EffectPart::Texture ? id : "",
          components & EffectPart::Model ? id : ""};
}

AssetRecord* picked_effect(const EffectPick& pick, const std::string& target, const std::string& part) {
  const auto& id = !pick.color.empty() ? pick.color : !pick.texture.empty() ? pick.texture : pick.model;
  auto* asset = asset_by_id(id);
  return asset && is_effect_part(*asset) && asset->info.target_path == target &&
         asset->info.costume == part && pick_of(*asset) == pick ? asset : nullptr;
}

bool website_ref(const AssetRecord& asset, slippi::skin_wire::Effect& ref) {
  const auto& origin = asset.effect_origin;
  ref = {{origin.mod, origin.file, {}}, {}};
  return origin.mod && origin.file && slippi::skin_wire::from_hex(origin.sha256, &ref.file.sha256) &&
         slippi::skin_wire::from_hex(asset.info.sha256, &ref.part);
}

const EffectPick* unanimous(const std::string& target, const std::array<EffectPick, 5>& picks) {
  const unsigned first = first_player(target), last = last_player(target);
  for (unsigned i = first + 1; i <= last; ++i)
    if (!(picks[first] == picks[i])) return nullptr;
  return &picks[first];
}

// The existing publisher discovers targets through selections. The marker is
// derived from the profile's picks and never controls which bytes are merged.
void mark_picks(Profile* profile, const std::string& target) {
  auto& marker = profile->selections[selection_of(target)];
  marker = kVanillaSelection;
  for (const auto& [part, picks] : profile->effect_picks.at(target)) {
    const auto* pick = unanimous(target, picks);
    if (!pick) continue;
    for (const auto* id : {&pick->color, &pick->texture, &pick->model})
      if (const auto* asset = asset_by_id(*id); asset && is_effect_part(*asset) &&
          asset->info.target_path == target && asset->info.costume == part) {
        marker = *id;
        return;
      }
  }
}

bool compose_picks(const Profile& profile, const std::string& target,
                   const std::vector<uint8_t>& clean, std::vector<uint8_t>* out, size_t* effects) {
  const auto file = profile.effect_picks.find(target);
  if (file == profile.effect_picks.end()) return false;
  *out = clean;
  size_t count = 0;
  for (const auto& [part, picks] : file->second) {
    const auto* pick = unanimous(target, picks);
    if (!pick) continue;
    // Installed parts reference a single validated source across its channels.
    auto* asset = picked_effect(*pick, target, part);
    if (!asset) continue;
    std::string error;
    const auto bytes = load_runtime_asset_locked(*asset, &error);
    asset->info.available = bytes.size() == clean.size();
    if (!asset->info.available) {
      asset->info.availability_message = error;
      host::log("cosmetics: Broken part %s of %s (%s)", part.c_str(), target.c_str(), error.c_str());
      continue;
    }
    for (size_t i = 0; i < bytes.size(); ++i)
      if (bytes[i] != clean[i]) (*out)[i] = bytes[i];
    ++count;
  }
  if (effects) *effects = count;
  return true;
}

const Sources* stored_sources(const Profile& profile, const std::string& target) {
  for (const auto& [file, sources] : profile.effect_slots)
    if (lower(file) == lower(target)) return &sources;
  return nullptr;
}

// The file's sources now: the profile's, else (a profile from before slots) the selected effect's.
Sources sources_of(const Profile& profile, const effect_slots::Layout& layout, const std::vector<uint8_t>& clean) {
  if (const Sources* stored = stored_sources(profile, layout.target); stored && !stored->empty()) return *stored;
  const auto pick = profile.selections.find(selection_of(layout.target));
  if (pick == profile.selections.end() || pick->second == kVanillaSelection) return {};
  const AssetRecord* asset = asset_by_id(pick->second);
  effect_slots::Diff d;
  if (!asset || !standalone_effect(*asset) || !diff_of(*asset, layout, clean, &d)) return {};
  Sources out;
  if (!d.keeps_layout) out[kAllSlots] = asset->info.id;
  else for (const auto& slot : d.changed) out[slot] = asset->info.id;
  return out;
}

// `id` becomes the source of the slots `d` changes (every slot, laid out anew). Per effect that loses
// slots, the slots it loses.
std::map<std::string, std::vector<std::string>> take(Sources* s, const std::string& id, const effect_slots::Diff& d) {
  std::map<std::string, std::vector<std::string>> lost;
  if (!d.keeps_layout) {
    for (const auto& [slot, source] : *s)
      if (source != id) lost[source].push_back(slot);
    s->clear();
    (*s)[kAllSlots] = id;
    return lost;
  }
  const auto whole = s->find(kAllSlots);
  if (whole != s->end()) {
    if (whole->second != id) lost[whole->second].push_back(kAllSlots);
    s->erase(whole);
  }
  for (const auto& slot : d.changed) {
    const auto had = s->find(slot);
    if (had != s->end() && had->second != id) lost[had->second].push_back(slot);
    (*s)[slot] = id;
  }
  return lost;
}

// The file's selection follows its slots: one of their effects (`prefer` when it is one), else vanilla.
void store(Profile* profile, const std::string& target, Sources sources, const std::string& prefer = {}) {
  for (auto it = profile->effect_slots.begin(); it != profile->effect_slots.end();)
    it = lower(it->first) == lower(target) ? profile->effect_slots.erase(it) : std::next(it);
  const std::string key = selection_of(target);
  if (sources.empty()) {
    const auto pick = profile->selections.find(key);
    if (pick != profile->selections.end()) pick->second = kVanillaSelection;
    return;
  }
  std::string marker = sources.begin()->second;
  for (const auto& source : sources)
    if (source.second == prefer) marker = prefer;
  profile->selections[key] = marker;
  profile->effect_slots[target] = std::move(sources);
}

void order_by_layout(std::vector<std::string>* slots, const effect_slots::Layout& layout) {
  std::sort(slots->begin(), slots->end(), [&](const std::string& a, const std::string& b) {
    return layout.slot_index(a) < layout.slot_index(b);   // ("All effects" is -1: first)
  });
}

}  // namespace

}  // namespace cosmetic_internal

}  // namespace host::cosmetics

namespace host::skins {
LocalEffects local_effects(uint8_t port, uint8_t fighter) {
  using namespace host::cosmetics::cosmetic_internal;
  namespace wire = slippi::skin_wire;
  LocalEffects effects;
  if (port >= 4 || fighter >= wire::kCharacterCount || !host::release_scope::on(host::release_scope::kParticles))
    return effects;
  std::lock_guard<std::mutex> lock(g_mutex);
  if (!g_profile.enabled) return effects;
  migrate_online(port + 1);
  for (const auto& [target, parts] : g_profile.effect_picks) {
    if (!effect_fighter_matches(fighter, target)) continue;
    std::vector<uint8_t> stock;
    for (const auto& [part, picks] : parts) {
      const auto* asset = picked_effect(picks[0], target, part);
      if (!asset) continue;
      wire::Effect ref{};
      const bool has_ref = website_ref(*asset, ref);
      std::string error;
      const auto bytes = load_runtime_asset_locked(*asset, &error);
      if (bytes.empty()) continue;
      if (has_ref && effects.legacy.size() < wire::kMaxEffects) effects.legacy.push_back(ref);
      // Keep installed fighter posts on their verified website route, including
      // for peers that only know Ef slots. Local article drafts have no post.
      if ((!has_ref || !fighter_base_target(lower(target))) &&
          effects.direct.count < slippi::effect_patch::kMaxParts &&
          (!stock.empty() || clean_effect_file(target, &stock)) &&
          derive_effect_patch(target, part, stock, bytes, &effects.direct.parts[effects.direct.count])) {
        ++effects.direct.count;
      } else if (has_ref && effects.website.size() < wire::kMaxEffects) {
        effects.website.push_back(ref);
      }
    }
  }
  return effects;
}
}  // namespace host::skins

namespace host::cosmetics {

static std::vector<uint8_t> effect_draw_payload(const std::string& target, unsigned local_port, PeerEffectLookup lookup) {
  using namespace cosmetic_internal;
  const bool shared = effect_is_shared(target);
  const unsigned ports = !lookup ? 0x1f : local_port <= 4 ? 1u | (1u << local_port) : 1u;
  std::array<std::shared_ptr<const EffectParts>, 4> peers;
  if (lookup && !shared)
    for (unsigned p = 1; p <= 4; ++p)
      if (p != local_port) peers[p - 1] = lookup(p - 1);

  std::lock_guard<std::mutex> lock(g_mutex);
  const auto file = g_profile.effect_picks.find(target);
  const bool installed = g_profile.enabled && file != g_profile.effect_picks.end();
  if (installed && lookup && !shared) migrate_online(local_port);
  const bool received = std::any_of(peers.begin(), peers.end(), [&](const auto& peer) {
    return peer && std::any_of(peer->begin(), peer->end(), [&](const auto& part) { return part->target == target; });
  });
  if (!installed && !received) return {};

  std::vector<uint8_t> clean;
  const bool local_stock = installed && clean_effect_file(target, &clean);
  // Peer parts already carry the stock identity checked when they were built.
  // Only a local installed asset needs to read the stock file here.
  uint32_t retail_size = local_stock ? uint32_t(clean.size()) : 0;
  uint32_t archive_root = 0;
  std::vector<uint8_t> out(MU_FX_HEADER);
  const auto put = [&](size_t at, uint32_t value) {
    for (unsigned i = 0; i < 4; ++i) out[at + i] = uint8_t(value >> (24 - 8 * i));
  };
  size_t selected_bytes = 0;
  uint32_t count = 0;
  const auto append = [&](uint32_t root, uint32_t size, const std::vector<EffectDrawPatch>& patches, unsigned mask) {
    if (patches.empty() || (retail_size && retail_size != size) || (count && archive_root != root)) return;
    size_t end = out.size();
    for (const auto& patch : patches)
      end += (MU_FX_RECORD + patch.bytes.size() + MU_FX_ALIGN - 1) & ~(size_t(MU_FX_ALIGN) - 1);
    if (end > MU_FX_LIMIT) {
      host::log("cosmetics: %s exceeds the draw asset limit; using Standard for this part", target.c_str());
      return;
    }
    archive_root = root;
    retail_size = size;
    for (const auto& patch : patches) {
      const size_t at = out.size();
      const size_t length = patch.bytes.size();
      out.resize((at + MU_FX_RECORD + length + MU_FX_ALIGN - 1) & ~(size_t(MU_FX_ALIGN) - 1));
      put(at, patch.offset);
      put(at + 4, uint32_t(length));
      put(at + 8, patch.kind);
      put(at + 12, mask);
      std::copy(patch.bytes.begin(), patch.bytes.end(), out.begin() + at + MU_FX_RECORD);
      selected_bytes += length;
      ++count;
    }
  };
  if (local_stock) for (const auto& [part, picks] : file->second) {
    std::map<std::string, unsigned> owners;
    for (unsigned port = shared ? 0 : 1; port <= (shared ? 0u : 4u); ++port) {
      if (!(ports & (1u << port))) continue;
      if (auto* asset = picked_effect(picks[lookup ? 0 : port], target, part))
        owners[asset->info.id] |= 1u << port;
    }
    for (const auto& [id, mask] : owners) {
      auto& asset = *asset_by_id(id);
      std::string error;
      const auto bytes = load_runtime_asset_locked(asset, &error);
      std::vector<EffectDrawPatch> patches;
      uint32_t root;
      if (bytes.empty() || !effect_draw_patches(asset, clean, bytes, &root, &patches)) {
        asset.info.available = false;
        asset.info.availability_message = error;
        host::log("cosmetics: Broken part %s of %s (%s)", part.c_str(), target.c_str(), error.c_str());
        continue;
      }
      append(root, uint32_t(clean.size()), patches, mask);
    }
  }
  for (unsigned p = 1; p <= 4; ++p)
    if (const auto& peer = peers[p - 1])
      for (const auto& part : *peer)
        if (part->target == target)
          append(part->root, part->retail_size, part->patches, 1u << p);
  if (!count) return {};
  put(0, uint32_t(out.size()));
  put(4, archive_root);
  put(8, retail_size);
  put(12, count);
  put(16, shared ? 1 : 0);
  host::log("cosmetics: %s draw picks loaded %zu bytes (%zu payload, %u records, retail DAT %u)",
            target.c_str(), out.size(), selected_bytes, count, retail_size);
  return out;
}

void effect_draw_command(const uint8_t* request, size_t size, PeerEffectLookup lookup, std::vector<uint8_t>& reply) {
  // Only the game thread sends these requests. A size query prepares the
  // packet and its immediate follow-up takes ownership of the bytes.
  static std::vector<uint8_t> pending;
  static std::string target;
  if (size < 4 || size > 35 || !host::release_scope::on(host::release_scope::kParticles)) return;
  const std::string requested((const char*)request + 3, size - 3);
  if (request[1] == 0) {
    target = requested;
    pending = effect_draw_payload(target, request[2], lookup);
    if (!pending.empty()) reply.assign(pending.begin(), pending.begin() + MU_FX_HEADER);
  } else if (request[1] == 1 && target == requested && !pending.empty()) {
    reply = std::move(pending);
    pending.clear();
  }
}

namespace cosmetic_internal {

bool standalone_effect(const AssetRecord& asset) {
  return asset.info.kind == "effect_visual" && asset.source_kind == "standalone_effect";
}

bool compose_effect_file_locked(const Profile& profile, const std::string& target, const std::vector<uint8_t>& clean,
                                std::vector<uint8_t>* out, size_t* effects, std::string* error) {
  if (compose_picks(profile, target, clean, out, effects)) return true;
  const std::vector<const AssetRecord*> choices = selected_effects_locked(profile, target);
  const effect_slots::Layout* layout = layout_of(target, clean);
  const Sources sources = layout ? sources_of(profile, *layout, clean) : Sources{};
  if (sources.empty()) {
    if (effects) *effects = choices.size();
    return compose_effects_locked(target, choices, clean, out, error);
  }
  // Each source once: checked as every effect is (materialize_effect_dat_impl), and laid out as the
  // disc's file unless it is served whole.
  std::map<std::string, std::vector<uint8_t>> files;
  const auto file_of = [&](const std::string& id, bool whole) -> const std::vector<uint8_t>* {
    const auto have = files.find(id);
    if (have != files.end()) return &have->second;
    const AssetRecord* asset = asset_by_id(id);
    if (!asset) { *error = "An effect chosen for " + target + " is no longer installed."; return nullptr; }
    effect_slots::Diff d;
    if (!whole && (!diff_of(*asset, *layout, clean, &d) || !d.keeps_layout)) {
      *error = asset->info.name + " is not laid out as the game's " + target + "."; return nullptr;
    }
    std::vector<uint8_t> candidate = load_runtime_asset_locked(*asset, error), served;
    std::string classification;
    if (candidate.empty() || !materialize_effect_dat_impl(target, clean, candidate, &served, &classification, error))
      return nullptr;
    return &(files[id] = std::move(served));
  };
  std::vector<uint8_t> base;
  const auto whole = sources.find(kAllSlots);
  if (whole != sources.end()) {
    const std::vector<uint8_t>* file = file_of(whole->second, true);
    if (!file) return false;
    base = *file;
  } else {
    std::vector<const std::vector<uint8_t>*> per(layout->slots.size(), nullptr);
    for (const auto& [slot, id] : sources) {
      const int at = layout->slot_index(slot);
      if (at < 0) continue;   // (a slot of an older table)
      if (!(per[size_t(at)] = file_of(id, false))) return false;
    }
    if (!effect_slots::compose(*layout, clean, per, &base, error)) return false;
    // The slots of different effects together: their banks still hold together (they are the
    // disc's tables with each effect's own bytes, so they do).
    data_safety::Archive archive(base);
    std::string defect;
    if (base != clean && (!archive.parse() || !data_safety::effect_banks_valid(archive, &defect))) {
      *error = target + " made from its slots does not hold together (" + defect + ")."; return false;
    }
  }
  // An older effect of one move (a project's "EfFxData.dat#upb") is merged on top, as before.
  std::vector<const AssetRecord*> rest;
  for (const AssetRecord* choice : choices)
    if (!standalone_effect(*choice)) rest.push_back(choice);
  if (effects) *effects = files.size() + rest.size();
  if (rest.empty()) { *out = std::move(base); return true; }
  std::vector<uint8_t> over;
  if (!compose_effects_locked(target, rest, clean, &over, error)) return false;
  if (over.size() != clean.size() || base.size() != clean.size()) {
    *error = "The effects chosen for " + target + " cannot be combined."; return false;
  }
  for (size_t i = 0; i < clean.size(); ++i) {
    if (over[i] == clean[i]) continue;
    if (base[i] != clean[i] && base[i] != over[i]) {
      *error = "Conflict: two effects chosen for " + target + " change the same bytes."; return false;
    }
    base[i] = over[i];
  }
  *out = std::move(base);
  return true;
}

bool assign_effect_locked(Profile* profile, const AssetRecord& asset, std::string* error) {
  if (is_effect_part(asset)) {
    const auto& target = asset.info.target_path;
    auto& parts = profile->effect_picks[target];
    const auto [added, inserted] = parts.try_emplace(asset.info.costume);
    if (inserted)
      for (unsigned p = 0; p <= last_player(target); ++p) added->second[p] = pick_of(asset);
    mark_picks(profile, target);
    return true;
  }
  if (!standalone_effect(asset)) return false;
  std::vector<uint8_t> clean;
  const effect_slots::Layout* layout = nullptr;
  effect_slots::Diff d;
  if (!clean_effect_file(asset.info.target_path, &clean) || !(layout = layout_of(asset.info.target_path, clean)) ||
      !diff_of(asset, *layout, clean, &d)) {
    if (error) *error = "no slots for " + asset.info.target_path;
    return false;
  }
  Sources sources = sources_of(*profile, *layout, clean);
  const auto lost = take(&sources, asset.info.id, d);
  for (const auto& [id, slots] : lost) {
    const AssetRecord* other = asset_by_id(id);
    host::log("cosmetics: %s takes %zu slot(s) of %s from %s", asset.info.name.c_str(), slots.size(),
              layout->target.c_str(), other ? other->info.name.c_str() : id.c_str());
  }
  store(profile, layout->target, std::move(sources), asset.info.id);
  // An older effect of one move of the file goes back to the disc's own (it would not merge).
  for (auto& pick : profile->selections)
    if (pick.second != kVanillaSelection && pick.first != selection_of(layout->target) &&
        lower(pick.first).rfind(lower(layout->target) + "#", 0) == 0)
      pick.second = kVanillaSelection;
  return true;
}

bool release_effect_locked(Profile* profile, const AssetRecord& asset) {
  if (is_effect_part(asset)) {
    const auto& target = asset.info.target_path;
    const auto file = profile->effect_picks.find(target);
    if (file == profile->effect_picks.end()) return false;
    for (auto& [part, ports] : file->second)
      for (auto& pick : ports)
        for (auto* id : {&pick.color, &pick.texture, &pick.model})
          if (*id == asset.info.id) id->clear();
    mark_picks(profile, target);
    return true;
  }
  if (!standalone_effect(asset)) return false;
  std::vector<uint8_t> clean;
  const effect_slots::Layout* layout = nullptr;
  if (!clean_effect_file(asset.info.target_path, &clean) || !(layout = layout_of(asset.info.target_path, clean)))
    return false;
  Sources sources = sources_of(*profile, *layout, clean);
  std::vector<std::string> freed;
  bool whole = false;
  for (auto it = sources.begin(); it != sources.end();) {
    if (it->second != asset.info.id) { ++it; continue; }
    if (it->first == kAllSlots) whole = true;
    else freed.push_back(it->first);
    it = sources.erase(it);
  }
  if (freed.empty() && !whole) return false;
  if (whole) freed = layout->slots;
  // Each freed slot: the newest other installed effect (of the file's layout) that changes it.
  const auto others = effects_of(layout->target);
  for (const auto& slot : freed)
    for (const AssetRecord* other : others) {
      effect_slots::Diff d;
      if (other->info.id == asset.info.id || !other->info.available || !diff_of(*other, *layout, clean, &d) ||
          !d.keeps_layout || std::find(d.changed.begin(), d.changed.end(), slot) == d.changed.end())
        continue;
      sources[slot] = other->info.id;
      host::log("cosmetics: %s of %s goes to %s", slot.c_str(), layout->target.c_str(), other->info.name.c_str());
      break;
    }
  // None: the newest one laid out anew, whole.
  if (sources.empty())
    for (const AssetRecord* other : others) {
      effect_slots::Diff d;
      if (other->info.id == asset.info.id || !other->info.available || !diff_of(*other, *layout, clean, &d)) continue;
      if (!d.keeps_layout) sources[kAllSlots] = other->info.id;
      break;
    }
  store(profile, layout->target, std::move(sources));
  return true;
}

void prune_effect_slots_locked(Profile* profile) {
  std::vector<std::string> files;
  for (const auto& entry : profile->effect_slots) files.push_back(entry.first);
  for (const auto& file : files) {
    Sources sources = profile->effect_slots[file];
    for (auto it = sources.begin(); it != sources.end();) {
      const AssetRecord* asset = asset_by_id(it->second);
      const bool ok = asset && standalone_effect(*asset) && asset->info.available &&
                      lower(asset->info.target_path) == lower(file);
      it = ok ? std::next(it) : sources.erase(it);
    }
    const auto pick = profile->selections.find(selection_of(file));
    store(profile, file, std::move(sources), pick == profile->selections.end() ? std::string() : pick->second);
  }
  for (const auto& [target, _] : profile->effect_picks) mark_picks(profile, target);
}

void forget_effect_slots_locked(Profile* profile, const std::string& target) {
  profile->effect_picks.erase(target);
  for (auto it = profile->effect_slots.begin(); it != profile->effect_slots.end();)
    it = lower(it->first) == lower(target) ? profile->effect_slots.erase(it) : std::next(it);
}

bool effect_would_take_locked(const std::string& target, const std::vector<uint8_t>& bytes, const std::string& digest,
                              std::vector<std::string>* slots, bool* whole, std::vector<EffectTaken>* taken) {
  slots->clear(); taken->clear(); *whole = true;
  std::vector<uint8_t> clean;
  if (!clean_effect_file(target, &clean)) return false;
  std::string error;
  const bool catalog = ready_locked(&error);
  // Its id when these very bytes are installed for this file already (it takes nothing from itself).
  std::string id = "(this file)";
  if (catalog)
    for (const auto& a : g_assets)
      if (standalone_effect(a) && a.info.sha256 == digest && lower(a.info.target_path) == lower(target)) id = a.info.id;
  const effect_slots::Layout* layout = layout_of(target, clean);
  effect_slots::Diff d;
  if (!layout || !effect_slots::diff(*layout, clean, bytes, &d, &error)) {
    // No slot table: one choice per file, which it takes from the effect chosen now.
    *slots = {effect_slots::kAllSlots};
    const auto pick = catalog ? g_profile.selections.find(selection_of(target)) : g_profile.selections.end();
    if (pick != g_profile.selections.end() && pick->second != kVanillaSelection && pick->second != id)
      if (const AssetRecord* other = asset_by_id(pick->second))
        taken->push_back({other->info.id, other->info.name, {effect_slots::kAllSlots}});
    return true;
  }
  *whole = !d.keeps_layout;
  *slots = d.changed;
  if (!catalog) return true;
  Sources sources = sources_of(g_profile, *layout, clean);
  for (auto& [other, lost] : take(&sources, id, d)) {
    const AssetRecord* asset = asset_by_id(other);
    order_by_layout(&lost, *layout);
    taken->push_back({other, asset ? asset->info.name : other, lost});
  }
  return true;
}

void load_effect_slots(const json& profile, Profile* out) {
  const auto picks = profile.find("effect_picks");
  if (picks != profile.end() && picks->is_object())
    for (auto target = picks->begin(); target != picks->end(); ++target) {
      if (target.key().size() > 64 || !target->is_object()) continue;
      auto& parts = out->effect_picks[target.key()];
      for (auto part = target->begin(); part != target->end(); ++part) {
        if (part.key().size() > 64 || !part->is_array() || part->size() != 5) continue;
        auto& ports = parts[part.key()];
        for (unsigned p = 0; p <= last_player(target.key()); ++p) {
          const auto& record = (*part)[p];
          if (!record.is_object()) continue;
          const auto read = [&](const char* key) {
            const auto v = record.find(key);
            return v != record.end() && v->is_string() && v->get_ref<const std::string&>().size() <= 160
                       ? v->get<std::string>() : std::string();
          };
          ports[p] = {read("color"), read("texture"), read("model")};
        }
        if (!effect_is_shared(target.key()) && ports[0] == EffectPick{} && !(*part)[0].contains("online")) {
          ports.needs_online_slot = true;
          ports[0] = ports[1];
        }
      }
    }
  const auto all = profile.find("effect_slots");
  if (all == profile.end() || !all->is_object()) return;
  for (auto file = all->begin(); file != all->end(); ++file) {
    if (!file.value().is_object() || file.key().size() > 64) continue;
    Sources sources;
    for (auto slot = file.value().begin(); slot != file.value().end(); ++slot)
      if (slot.value().is_string() && slot.key().size() <= 64 && slot.value().get<std::string>().size() <= 160)
        sources[slot.key()] = slot.value().get<std::string>();
    if (!sources.empty()) out->effect_slots[file.key()] = std::move(sources);
  }
}

json effect_picks_json(const Profile& profile) {
  json out = json::object();
  for (const auto& [target, parts] : profile.effect_picks) {
    auto& file = out[target] = json::object();
    for (const auto& [part, ports] : parts) {
      auto& records = file[part] = json::array();
      for (const auto& pick : ports) {
        json record = json::object();
        if (records.empty() && !effect_is_shared(target)) {
          if (ports.needs_online_slot) { records.push_back(std::move(record)); continue; }
          record["online"] = true;  // Distinguishes Standard from a pre-Online profile.
        }
        if (!pick.color.empty()) record["color"] = pick.color;
        if (!pick.texture.empty()) record["texture"] = pick.texture;
        if (!pick.model.empty()) record["model"] = pick.model;
        records.push_back(std::move(record));
      }
    }
  }
  return out;
}

json effect_slots_json(const Profile& profile) {
  json out = json::object();
  for (const auto& [file, sources] : profile.effect_slots) {
    json one = json::object();
    for (const auto& [slot, id] : sources) one[slot] = id;
    out[file] = std::move(one);
  }
  return out;
}

}  // namespace cosmetic_internal

EffectSample effect_sample(const std::string& id, std::vector<uint8_t>* preview) {
  namespace patch = slippi::effect_patch;
  EffectSample sample;
  std::lock_guard<std::mutex> lock(g_mutex);
  const auto* asset = asset_by_id(id);
  if (!asset || !is_effect_part(*asset)) return sample;
  std::string error;
  auto bytes = load_runtime_asset_locked(*asset, &error);
  if (bytes.empty()) return sample;
  const auto& target = asset->info.target_path;
  std::vector<uint8_t> stock;
  if (!clean_effect_file(target, &stock)) return sample;
  std::vector<EffectDrawPatch> draws;
  uint32_t root;
  if (!effect_draw_patches(*asset, stock, bytes, &root, &draws)) return sample;
  if (preview) {
    // Only substitute a checked, stock-layout archive. Standalone pictures
    // are renderer overlays, never an archive for HSD to parse.
    if (bytes.size() == stock.size() && *preview == stock) preview->swap(bytes);
    return sample;
  }
  slippi::skin_wire::Effect ref{};
  patch::Patch changes;
  const bool direct = derive_effect_patch(target, asset->info.costume, stock, bytes, &changes);
  sample.shareable = !effect_is_shared(target) && (direct || website_ref(*asset, ref));
  int best = -1;
  const auto consider = [&](uint32_t rgb) {
    const int r = rgb >> 16, g = (rgb >> 8) & 255, b = rgb & 255;
    const int peak = std::max({r, g, b});
    const int score = peak * 2 - std::min({r, g, b});
    if (score > best) { best = score; sample.rgb = rgb; }
  };
  if (direct) for (unsigned i = 0; i < changes.count; ++i) {
    const auto& e = changes.entries[i];
    if (e.kind == patch::Kind::Rgba || e.kind == patch::Kind::ParticleColor) consider(e.value >> 8);
    if (e.kind == patch::Kind::TextureTint) consider(effect_slots::palettes[e.value - 1].light);
  }
  if (best >= 0) return sample;
  for (const auto& d : draws) {
    const auto& b = d.bytes;
    if (d.kind == MU_FX_TRAIL || d.kind == MU_FX_PARTICLE_COLOR || (d.kind == MU_FX_COLOR && !direct))
      for (size_t i = 0; i + 3 <= b.size(); i += d.kind == MU_FX_TRAIL ? 3 : 4)
        consider((b[i] << 16) | (b[i + 1] << 8) | b[i + 2]);
    if (d.kind != MU_FX_SHINE && d.kind != MU_FX_TEXTURE) continue;
    unsigned w = MU_FX_SHINE_SIDE, h = w, fmt = 6;
    if (d.kind == MU_FX_TEXTURE) {
      // The stock GX image descriptor points to this texture range.
      w = 0;
      for (size_t j = 32; j + 12 <= stock.size(); j += 4) {
        const auto* p = stock.data() + j;
        if (be32(p) != d.offset) continue;
        const unsigned x = be32(p + 4) >> 16, y = be32(p + 4) & 65535, f = be32(p + 8);
        if (x && y && x <= 1024 && y <= 1024 && !data_safety::gx_palette_bytes(f) &&
            data_safety::gx_image_bytes(f, x, y) == b.size()) { w = x; h = y; fmt = f; break; }
      }
    }
    if (!w || data_safety::gx_image_bytes(fmt, w, h) != b.size()) continue;
    std::vector<uint8_t> pixels;
    gx::decode_texture(b.data(), w, h, fmt, nullptr, 0, pixels);
    for (size_t j = 0; j + 4 <= pixels.size(); j += 4)
      if (pixels[j + 3] > 64) consider(be32(pixels.data() + j) >> 8);
  }
  return sample;
}

EffectPick effect_pick(const std::string& target, const std::string& part, unsigned player) {
  std::lock_guard<std::mutex> lock(g_mutex);
  if (!valid_player(target, player)) return {};
  const auto file = g_profile.effect_picks.find(target);
  if (file == g_profile.effect_picks.end()) return {};
  const auto found = file->second.find(part);
  return found == file->second.end() ? EffectPick{} : found->second[player == kEffectOnline ? 0 : player];
}

bool set_effect_pick(const std::string& target, const std::string& part, unsigned player,
                     const std::string& asset_id, std::string* error) {
  std::string local;
  if (!error) error = &local;
  std::lock_guard<std::mutex> lock(g_mutex);
  if (!mutable_profile_locked(error)) return false;
  if (!valid_player(target, player)) {
    *error = "That player cannot own this part.";
    return false;
  }
  EffectPick pick;
  if (!asset_id.empty()) {
    const auto* asset = asset_by_id(asset_id);
    if (!asset || !is_effect_part(*asset) || asset->info.target_path != target || asset->info.costume != part ||
        load_runtime_asset_locked(*asset, error).empty()) {
      if (error->empty()) *error = "That effect part cannot be used.";
      return false;
    }
    pick = pick_of(*asset);
  }
  const Profile previous = g_profile;
  auto& picks = g_profile.effect_picks[target][part];
  picks.needs_online_slot = false;
  picks[player == kEffectOnline ? 0 : player] = std::move(pick);
  mark_picks(&g_profile, target);
  g_profile.enabled = true;
  ++g_profile.generation;
  if (save_profile_locked(error)) return true;
  g_profile = previous;
  return false;
}

bool effect_slots_of(const std::string& target, EffectSlots* out, std::string* error) {
  std::string local; if (!error) error = &local;
  *out = EffectSlots{};
  std::lock_guard<std::mutex> lock(g_mutex);
  if (!ready_locked(error)) return false;
  std::vector<uint8_t> clean;
  if (!clean_effect_file(target, &clean)) { *error = "The game disc is needed to read " + target + "."; return false; }
  const effect_slots::Layout* layout = layout_of(target, clean);
  if (!layout) { *error = "No slots for " + target + "."; return false; }
  const Sources sources = sources_of(g_profile, *layout, clean);
  out->target = layout->target;
  const auto others = effects_of(layout->target);
  std::map<std::string, effect_slots::Diff> diffs;
  for (const AssetRecord* effect : others) {
    out->effects.push_back(effect->info.id);
    effect_slots::Diff d;
    if (effect->info.available && diff_of(*effect, *layout, clean, &d)) diffs[effect->info.id] = d;
  }
  const auto whole = sources.find(effect_slots::kAllSlots);
  if (whole != sources.end()) {
    out->whole_id = whole->second;
    if (const AssetRecord* a = asset_by_id(whole->second)) out->whole_name = a->info.name;
  }
  for (size_t i = 0; i < layout->slots.size(); ++i) {
    EffectSlot slot;
    slot.name = layout->slots[i];
    const auto source = sources.find(slot.name);
    if (source != sources.end()) {
      slot.source_id = source->second;
      if (const AssetRecord* a = asset_by_id(source->second)) slot.source_name = a->info.name;
    }
    for (const AssetRecord* effect : others) {
      const auto d = diffs.find(effect->info.id);
      if (d != diffs.end() && d->second.keeps_layout &&
          std::find(d->second.changed.begin(), d->second.changed.end(), slot.name) != d->second.changed.end())
        slot.choices.push_back(effect->info.id);
    }
    // Shown: a slot of a player-facing part, or one an installed effect changes.
    if (layout->listed[i] || !slot.choices.empty() || !slot.source_id.empty()) out->slots.push_back(std::move(slot));
  }
  return true;
}

bool effect_takes(const std::string& asset_id, std::vector<std::string>* slots, bool* whole,
                  std::vector<EffectTaken>* taken, std::string* error) {
  std::string local; if (!error) error = &local;
  slots->clear(); taken->clear(); *whole = true;
  std::lock_guard<std::mutex> lock(g_mutex);
  if (!ready_locked(error)) return false;
  const AssetRecord* asset = asset_by_id(asset_id);
  if (!asset || asset->info.kind != "effect_visual") { *error = "That effect is not installed."; return false; }
  std::vector<uint8_t> clean;
  const effect_slots::Layout* layout = nullptr;
  effect_slots::Diff d;
  if (!standalone_effect(*asset) || !clean_effect_file(asset->info.target_path, &clean) ||
      !(layout = layout_of(asset->info.target_path, clean)) || !diff_of(*asset, *layout, clean, &d)) {
    // One choice per file: it takes the file from the effect chosen now.
    const auto pick = g_profile.selections.find(selection_key(*asset));
    if (pick != g_profile.selections.end() && pick->second != kVanillaSelection && pick->second != asset_id)
      if (const AssetRecord* other = asset_by_id(pick->second))
        taken->push_back({other->info.id, other->info.name, {effect_slots::kAllSlots}});
    return true;
  }
  *whole = !d.keeps_layout;
  *slots = d.changed;
  Sources sources = sources_of(g_profile, *layout, clean);
  for (auto& [id, lost] : take(&sources, asset_id, d)) {
    const AssetRecord* other = asset_by_id(id);
    order_by_layout(&lost, *layout);
    taken->push_back({id, other ? other->info.name : id, lost});
  }
  return true;
}

bool use_effect(const std::string& asset_id, std::string* error) {
  std::string local; if (!error) error = &local;
  std::lock_guard<std::mutex> lock(g_mutex);
  if (!mutable_profile_locked(error)) return false;
  const AssetRecord* asset = asset_by_id(asset_id);
  if (!asset || asset->info.kind != "effect_visual") { *error = "That effect is not installed."; return false; }
  Profile previous = g_profile;
  std::string why;
  if (!assign_effect_locked(&g_profile, *asset, &why)) {
    // One choice per file, as before slots.
    const std::string key = selection_key(*asset);
    g_profile.selections[key] = asset_id;
    for (auto& pick : g_profile.selections)
      if (pick.first != key && pick.second != kVanillaSelection &&
          pick.first.rfind(asset->info.target_path + "#", 0) == 0)
        pick.second = kVanillaSelection;
  }
  g_profile.enabled = true;
  ++g_profile.generation;
  if (!compose_effects_with_open_disc_locked(asset->info.target_path, g_profile, error) || !save_profile_locked(error)) {
    g_profile = std::move(previous);
    return false;
  }
  host::log("cosmetics: %s used for %s", asset->info.name.c_str(), asset->info.target_path.c_str());
  return true;
}

bool set_effect_slot(const std::string& target, const std::string& slot, const std::string& asset_id, std::string* error) {
  std::string local; if (!error) error = &local;
  std::lock_guard<std::mutex> lock(g_mutex);
  if (!mutable_profile_locked(error)) return false;
  std::vector<uint8_t> clean;
  if (!clean_effect_file(target, &clean)) { *error = "The game disc is needed to read " + target + "."; return false; }
  const effect_slots::Layout* layout = layout_of(target, clean);
  if (!layout) { *error = "No slots for " + target + "."; return false; }
  if (slot != effect_slots::kAllSlots && layout->slot_index(slot) < 0) { *error = "No slot " + slot + "."; return false; }
  Sources sources = sources_of(g_profile, *layout, clean);
  // A slot of a file served whole: the whole file goes, its other slots are the disc's own.
  if (slot != effect_slots::kAllSlots && sources.count(effect_slots::kAllSlots)) sources.clear();
  if (asset_id.empty()) {
    if (slot == effect_slots::kAllSlots) sources.clear();
    else sources.erase(slot);
  } else {
    const AssetRecord* asset = asset_by_id(asset_id);
    effect_slots::Diff d;
    if (!asset || !standalone_effect(*asset) || lower(asset->info.target_path) != lower(layout->target) ||
        !diff_of(*asset, *layout, clean, &d)) {
      *error = "That effect is not one of " + target + "'s."; return false;
    }
    if (slot == effect_slots::kAllSlots) take(&sources, asset_id, d);
    else if (!d.keeps_layout || std::find(d.changed.begin(), d.changed.end(), slot) == d.changed.end()) {
      *error = asset->info.name + " does not change " + slot + "."; return false;
    } else sources[slot] = asset_id;
  }
  Profile previous = g_profile;
  store(&g_profile, layout->target, std::move(sources), asset_id);
  g_profile.enabled = true;
  ++g_profile.generation;
  if (!compose_effects_with_open_disc_locked(layout->target, g_profile, error) || !save_profile_locked(error)) {
    g_profile = std::move(previous);
    return false;
  }
  host::log("cosmetics: %s of %s from %s", slot.c_str(), layout->target.c_str(),
            asset_id.empty() ? "the disc" : asset_id.c_str());
  return true;
}

}  // namespace host::cosmetics
