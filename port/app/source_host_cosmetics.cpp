// Source Port host: publish cosmetic files over the disc and handle character-select cycling.
// SPDX-License-Identifier: GPL-2.0-or-later
#include "source_host_internal.h"
#include "mu_wire.gen.h"
#include "mu_content_service.h"

namespace source_port {
namespace host_internal {

// ---- cosmetic packs (costumes, stage and effect visuals) ----
// Resolve the catalog's selections against the disc table. Virtual slots hold replacements
// independently of the original file's length.

// The alias entry of `entry` (disc entry i's skin) for online play: the disc's copy for a skin not
// used online, its own range serving the online form for a costume that has one.
void add_cosmetic_alias(int32_t entry, uint32_t i, uint32_t vanilla_start, uint32_t length, bool online_allowed,
                        bool online_form) {
  if (!online_allowed) {
    const int32_t alias = (int32_t)g_fst.size();
    g_fst.push_back({vanilla_start, be32(g_fst_raw.data() + (size_t)i * 12 + 8), false, g_fst[i].stadium_original});
    g_cosmetic_alias[entry] = alias;
    return;
  }
  if (!online_form) return;
  const uint64_t span = ((uint64_t)length + 0xFFFFu) & ~0xFFFFull;
  if (g_cosmetic_next + span > 0xFFFF0000ull) {
    host::log("cosmetics: no room for the online form of entry %u; online it reads the skin's own entry", i);
    return;
  }
  const int32_t alias = (int32_t)g_fst.size();
  g_fst.push_back({(uint32_t)g_cosmetic_next, length, false, g_fst[i].stadium_original});
  g_cosmetic_files.push_back({(uint32_t)g_cosmetic_next, vanilla_start, length, false, true});
  g_cosmetic_next += span;
  g_cosmetic_alias[entry] = alias;
}

// A new entry for disc entry i's skin, in its own range past kCosmeticBase, and its alias entry for
// online play (add_cosmetic_alias). -1 when the range is full.
int32_t add_cosmetic_entry(uint32_t i, uint32_t vanilla_start, uint32_t length, bool online_allowed,
                           bool online_form = false) {
  const uint64_t span = ((uint64_t)length + 0xFFFFu) & ~0xFFFFull;
  if (g_cosmetic_next + span > 0xFFFF0000ull) return -1;
  const int32_t entry = (int32_t)g_fst.size();
  g_fst.push_back({(uint32_t)g_cosmetic_next, length, false, g_fst[i].stadium_original});
  g_cosmetic_files.push_back({(uint32_t)g_cosmetic_next, vanilla_start, length, false});
  g_cosmetic_next += span;
  add_cosmetic_alias(entry, i, vanilla_start, length, online_allowed, online_form);
  return entry;
}

void load_cosmetics(bool always_vanilla_unsafe) {
  if (g_fst_raw.size() < 12) return;
  if (always_vanilla_unsafe) host::cosmetics::freeze_for_online_session();
  std::vector<uint8_t>& fst = g_cosmetic_fst;
  fst = g_fst_raw;
  host::cosmetics::apply_to_fst(fst.data(), (uint32_t)fst.size());
  const uint32_t count = be32(fst.data() + 8);
  uint64_t& next = g_cosmetic_next;
  g_raw_paths.assign(count, std::string());
  for (const auto& path : g_paths)
    if (path.second > 0 && (uint32_t)path.second < count) g_raw_paths[(size_t)path.second] = path.first;
  for (uint32_t i = 1; i < count && i < g_fst.size(); ++i) {
    const uint8_t* e = fst.data() + i * 12;
    if (e[0]) continue;
    const uint32_t vanilla_start = be32(e + 4), length = be32(e + 8);
    if (host::cosmetics::read(vanilla_start, 0, nullptr, 0) == host::cosmetics::OverrideRead::NotOverridden) continue;
    const uint64_t span = ((uint64_t)length + 0xFFFFu) & ~0xFFFFull;
    if (next + span > 0xFFFF0000ull) { host::log("cosmetics: selections exceed the cosmetic range; rest skipped"); break; }
    g_cosmetic_files.push_back({(uint32_t)next, vanilla_start, length, false});
    g_fst[i].offset = (uint32_t)next;
    g_fst[i].length = length;
    next += span;
    g_cosmetic_live[{i, host::cosmetics::applied_asset(vanilla_start)}] = (int32_t)i;
    add_cosmetic_alias((int32_t)i, i, vanilla_start, length, host::cosmetics::online_allowed(vanilla_start),
                       host::cosmetics::has_online_form(vanilla_start));
  }
  host::cosmetics::set_online_probe(native_online_mode);
  // Opponents' skins set to Direct and Teams only ask which mode the session is (opponent_skins.h Scope).
  host::skins::set_mode_probe([]() -> int { return slippi::online::connection_mode(); });
  const auto profile = host::cosmetics::session_profile();
  host::log("cosmetics: %zu disc files overridden (profile %s%s)", g_cosmetic_files.size(),
            profile.fingerprint.empty() ? "vanilla" : profile.fingerprint.c_str(),
            always_vanilla_unsafe ? ", visual-only rule forced" : "");
}

// Serves a read inside the cosmetic range; false when the offset is outside it.
bool read_cosmetic(uint32_t offset, void* dst, uint32_t size, bool* ok) {
  if (offset < kCosmeticBase || g_cosmetic_files.empty()) return false;
  const auto upper = std::upper_bound(g_cosmetic_files.begin(), g_cosmetic_files.end(), offset,
      [](uint32_t address, const CosmeticFile& f) { return address < f.start; });
  if (upper == g_cosmetic_files.begin()) { *ok = false; return true; }
  CosmeticFile& f = *std::prev(upper);
  *ok = (f.online_form ? host::cosmetics::read_online_form(f.vanilla_start, offset - f.start, dst, size)
                       : host::cosmetics::read(f.vanilla_start, offset - f.start, dst, size)) ==
        host::cosmetics::OverrideRead::Success;
  if (!f.logged) {
    f.logged = true;
    host::log("cosmetics: first read of the override at %08X (disc copy %08X)%s%s", f.start, f.vanilla_start,
              f.online_form ? ", its online form" : "", host::cosmetics::session_profile().frozen ? ", online rule active" : "");
  }
  return true;
}

// ---- character select L / R skin cycling (mn/mncharsel.c, shim/mu_content.c) ----
// payload: port, fighter, costume, direction; optional fifth byte is the allowed offline colors.
// reply: changed, optional new costume for a five-byte request, then the choice's name (MU_CMD_SKIN_CYCLE).

// The slot's disc files after the catalog published it again: each one gets the entry that serves
// it now, and the path opens that entry. A skin is a new entry number in its own range past
// kCosmeticBase, so nothing the game preloaded under the old number is reused; a skin not proven to
// change looks alone also gets the alias entry that names the disc's copy for online play, as at
// startup. False when a file could not be given an entry (the caller puts the old pick back).
bool publish_cosmetic_files(const std::string& slot, const host::cosmetics::RepublishResult& result) {
  if (!result.ok) return false;
  bool ok = true;
  for (const auto& file : result.files) {
    const uint32_t i = file.fst_index;
    if (i >= g_raw_paths.size() || g_raw_paths[i].empty() || (size_t)i * 12 + 12 > g_fst_raw.size()) continue;
    const uint32_t vanilla_length = be32(g_fst_raw.data() + (size_t)i * 12 + 8);
    // (an effect file's key names its bytes too: one asset id can head several compositions)
    const std::pair<uint32_t, std::string> key{
        i, file.overridden ? file.asset_id + (file.content.empty() ? "" : "#" + file.content) : std::string()};
    int32_t entry;
    const auto known = g_cosmetic_live.find(key);
    // An entry made at another length is not used again: a stage's shared length (its pool's or the random
    // pick's) can grow after an install, and the game stops on a file whose length is not its archive's own
    // (HSD_ArchiveParse). The pick gets a new entry at its length instead.
    const uint32_t wanted_length = file.overridden ? file.length : vanilla_length;
    if (known != g_cosmetic_live.end() && known->second >= 0 && (size_t)known->second < g_fst.size() &&
        g_fst[(size_t)known->second].length == wanted_length) entry = known->second;
    else if (!file.overridden && g_fst[i].offset == file.vanilla_start) entry = (int32_t)i;
    else if (!file.overridden) {
      entry = (int32_t)g_fst.size();
      g_fst.push_back({file.vanilla_start, vanilla_length, false, g_fst[i].stadium_original});
    } else {
      entry = add_cosmetic_entry(i, file.vanilla_start, file.length, file.online_allowed, file.online_form);
      if (entry < 0) {
        host::log("cosmetics: selections exceed the cosmetic range; %s keeps its previous skin", slot.c_str());
        ok = false;
        continue;
      }
    }
    g_cosmetic_live[key] = entry;
    g_paths[g_raw_paths[i]] = entry;
  }
  return ok;
}

bool republish_cosmetic_slot(const std::string& slot) {
  return publish_cosmetic_files(slot, host::cosmetics::republish_slot(
      g_cosmetic_fst.data(), static_cast<uint32_t>(g_cosmetic_fst.size()), slot));
}

// What the Mods menu's installs and removals changed (host/mods_menu.h take_republish), published again
// on the game thread: an effect file under a new entry number, so the next match loads the installed
// effect (or the disc's own again) with no restart. Never in a replay or a Vanilla run (no Mods menu).
void republish_from_mods_menu() {
  for (const auto& [file, kind] : host::mods_menu::take_republish()) {
    if (g_cosmetic_fst.empty()) continue;
    if (kind == host::mods_menu::FileKind::Effect)
      publish_cosmetic_files(file, host::cosmetics::republish_effect(g_cosmetic_fst.data(), (uint32_t)g_cosmetic_fst.size(), file));
    else if (kind == host::mods_menu::FileKind::Stage)
      mu_content_refresh_stage_presentation(file.c_str());
    else
      republish_cosmetic_slot(file);
  }
  refresh_named_content(MU_CONTENT_CHANGE_READY);
}

void cycle_costume_skin(int character, int costume, int direction, std::vector<uint8_t>& reply,
                        uint32_t allowed_costumes) {
  reply.assign(1, 0);
  if (g_replaying || g_cosmetic_fst.empty()) return;
  std::string slot = host::cosmetics::costume_slot_file(character, costume);
  // An m-ex screen may currently show an added color. The offline fighter-wide request can
  // return to a native slot; the original per-color command still requires a native slot.
  if (slot.empty() && !allowed_costumes) return;
  host::cosmetics::LiveCycle pick;
  if (allowed_costumes) {
    const auto cycle = host::cosmetics::cycle_character_live(character, costume, direction, allowed_costumes);
    pick = cycle.pick;
    if (pick.changed) { slot = cycle.target; costume = cycle.costume; }
  } else pick = host::cosmetics::cycle_slot_live(slot, direction);
  if (!pick.ok || !pick.changed) {
    if (!pick.message.empty()) host::log("cosmetics: %s skin not changed (%s)", slot.c_str(), pick.message.c_str());
    return;
  }
  // The Ice Climbers: Nana's slot changed with Popo's (pick.partner_slot), and is published the same
  // way. A slot that cannot be given an entry gets its previous pick back; so does Nana's when
  // Popo's failed, so the pair never ends half changed by a failure.
  const auto put_back = [](const std::string& which, const std::string& previous_id) {
    std::string error;
    host::cosmetics::select_variant_live(which, previous_id, &error);
    republish_cosmetic_slot(which);
  };
  if (!republish_cosmetic_slot(slot)) {
    put_back(slot, pick.previous_id);
    if (!pick.partner_slot.empty()) put_back(pick.partner_slot, pick.partner_previous_id);
    return;
  }
  if (!pick.partner_slot.empty()) {
    if (republish_cosmetic_slot(pick.partner_slot))
      host::log("cosmetics: character select pairs %s with %s", pick.partner_slot.c_str(), slot.c_str());
    else put_back(pick.partner_slot, pick.partner_previous_id);
  }
  // The pictures the new choice brings (its portrait and stock icon), for the renderer's next frame.
  std::vector<gx::texture_replacements::CosmeticCompanion> companions;
  for (const auto& item : host::cosmetics::active_companions())
    companions.push_back({item.kind, item.target_path, item.path});
  gx::texture_replacements::refresh_cosmetic_companions(std::move(companions));
  host::log("cosmetics: character select picked %s for %s", pick.name.c_str(), slot.c_str());
  uint8_t head[MUW_SKIN_CYCLE_MASKED_RX_SIZE] = {};
  muw_skin_cycle_masked_rx_set_changed(head, 1);
  if (allowed_costumes) muw_skin_cycle_masked_rx_set_costume(head, (unsigned)costume);
  reply.assign(head, head + (allowed_costumes ? MUW_SKIN_CYCLE_MASKED_RX_SIZE : MUW_SKIN_CYCLE_RX_SIZE));
  reply.insert(reply.end(), pick.name.begin(), pick.name.begin() + (std::ptrdiff_t)std::min<size_t>(pick.name.size(), 63));
}

}  // namespace host_internal
}  // namespace source_port
