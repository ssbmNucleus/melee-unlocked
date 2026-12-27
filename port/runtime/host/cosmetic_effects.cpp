// Cosmetic effects: effect files checked and made, their targets, composition of several
// effects into one file, import, previews, project effects.
// SPDX-License-Identifier: GPL-2.0-or-later
#include "cosmetic_mods_internal.h"
#include "effect_slots.h"
#include "model_check.h"
#include "effect_mesh.h"
#include "../gx/gx_texture.h"
#include "texture_pixels.h"
#include "mu_skin_wire.h"
#include "skin_fetch.h"
#include "../abi/mu_effect_draw.h"

namespace host::cosmetics {
namespace cosmetic_internal {

constexpr std::array<std::array<uint16_t, 23>, 3> kParticleSignatures{{
    {{0x0323, 0x0521, 0x0523, 0x0525, 0x0523, 0x0526, 0x0522, 0x0520,
      0x0522, 0x051f, 0x0521, 0x0524, 0x0525, 0x0527, 0x0526, 0x0527,
      0x0520, 0x051e, 0x051f, 0x051e, 0x0524, 0x0527, 0x0500}},
    {{0x1516, 0x151a, 0x1515, 0x151a, 0x151b, 0x151a, 0x151d, 0x1514,
      0x1517, 0x1516, 0x1518, 0x1515, 0x1519, 0x151b, 0x1519, 0x151c,
      0x1518, 0x151c, 0x1517, 0x151c, 0x151d, 0x151b, 0x1500}},
    {{0x2f0b, 0x2f10, 0x2f0d, 0x2f10, 0x2f11, 0x2f10, 0x2f13, 0x2f0a,
      0x2f0c, 0x2f0b, 0x2f0e, 0x2f0d, 0x2f0f, 0x2f11, 0x2f0f, 0x2f12,
      0x2f0e, 0x2f12, 0x2f0c, 0x2f12, 0x2f13, 0x2f11, 0x2f00}},
}};
constexpr std::array<uint8_t, 6> kFoxSideColor{{0x00, 0x99, 0xff, 0xff, 0xcc, 0xe6}};

bool exact_root(const VisualLayout& layout, const char* expected, const char* label,
                std::string* error) {
  if (layout.roots.size() == 1 && layout.roots[0] == expected) return true;
  *error = std::string(label) + " DAT root is not exactly " + expected + ".";
  return false;
}

bool find_particle_stream(const std::vector<uint8_t>& bytes, const VisualLayout& layout,
                          const std::array<uint16_t, 23>& signature, const char* label,
                          uint32_t* result, std::string* error) {
  size_t matches = 0;
  constexpr size_t stream_size = 23 * 4;
  for (uint32_t offset = 0; (uint64_t)offset + stream_size <= layout.data_size; offset += 4) {
    bool match = true;
    for (size_t index = 0; index < signature.size(); ++index) {
      if (be16(bytes.data() + 0x20ull + offset + index * 4 + 2) != signature[index]) {
        match = false; break;
      }
    }
    if (match) { *result = offset; ++matches; }
  }
  if (matches == 1) return true;
  *error = std::string(label) + " particle-color stream must occur exactly once; found " +
           std::to_string(matches) + ".";
  return false;
}

bool uniform_stream_color(const std::vector<uint8_t>& bytes, uint32_t offset,
                          const char* label, uint16_t* color, std::string* error) {
  *color = be16(bytes.data() + 0x20ull + offset);
  for (size_t index = 1; index < 23; ++index) {
    if (be16(bytes.data() + 0x20ull + offset + index * 4) != *color) {
      *error = std::string(label) + " particle-color stream is not uniform."; return false;
    }
  }
  return true;
}

// Effect targets: a fighter's effect archive (EfMrData.dat), the common effect archive
// (EfCoData.dat), or a fighter's base archive (PlMr.dat; Fox and Falco also take particle-colour
// edits). The code is any fighter family code, matched case-insensitively.
bool fighter_code_known(const std::string& code) {
  for (const auto& family : families) if (lower(family.file_code) == code) return true;
  return false;
}
bool effect_archive_target(const std::string& lowered) {
  // Ice Climbers and a few others use effect codes of their own (EfIcData.dat), so any two
  // letters pass here; the disc lookup before validation decides whether the file exists.
  return lowered.size() == 12 && lowered.compare(0, 2, "ef") == 0 &&
         lowered.compare(4, 8, "data.dat") == 0;
}
bool fighter_base_target(const std::string& lowered) {
  return lowered.size() == 8 && lowered.compare(0, 2, "pl") == 0 &&
         lowered.compare(4, 4, ".dat") == 0 && fighter_code_known(lowered.substr(2, 2));
}
// Every effect target: EfCoData.dat is loaded again for each match (gm/gmvs.c and the other match
// scenes: efAsync_LoadSync(0) right after efLib_Init, which forgets every effect file at each scene),
// a fighter's EfXxData.dat and PlXx.dat with the fighter for each match (ft/fighter.c Fighter_800679B0).
bool effect_file_live(const std::string& lowered) {
  return effect_archive_target(lowered) || fighter_base_target(lowered);
}

bool materialize_effect_dat_impl(const std::string& target_path,
                                 const std::vector<uint8_t>& clean,
                                 const std::vector<uint8_t>& candidate,
                                 std::vector<uint8_t>* runtime,
                                 std::string* classification,
                                 std::string* error) {
  runtime->clear(); classification->clear();
  const std::string target = lower(target_path);
  if (!effect_archive_target(target) && !fighter_base_target(target)) {
    *error = "Unsupported effect target: " + target_path + ".";
    return false;
  }
  std::string texture_error;
  if (visual_dat_only(clean, candidate, &texture_error)) {
    *runtime = candidate;
    *classification = "Texture-only effect validated against the exact clean ISO.";
    return true;
  }

  VisualLayout base, mod;
  if (!parse_visual_layout(clean, &base, error) || !parse_visual_layout(candidate, &mod, error))
    return false;
  if (target == "efcodata.dat") {
    *error = "Common effect DAT changes bytes outside validated texture payloads.";
    return false;
  }
  // A fighter's own effect archive holds only particle and effect model data, so a full
  // replacement with the same roots is taken as is. It is offline only: the online rule serves the
  // disc's file unless the change is textures alone (particles draw from the game's random seed).
  if (effect_archive_target(target)) {
    if (base.roots.empty() || base.roots != mod.roots) {
      *error = "Effect DAT roots do not match the clean resource."; return false;
    }
    if (clean == candidate) { *error = "Effect DAT is identical to the clean resource."; return false; }
    // Its particle programs and texture bank are read as the game's loader reads them (particle.c).
    data_safety::Archive archive(candidate);
    std::string defect;
    if (!archive.parse() || !data_safety::effect_banks_valid(archive, &defect)) {
      *error = "Effect DAT: " + (defect.empty() ? std::string("its archive tables do not hold together") : defect) + ".";
      return false;
    }
    // The game takes a model effect by its id with no bound (effect_slots::model_effects): one with fewer
    // than the disc's file is read past its table when the move asks for one of the missing ones.
    const int models = effect_slots::model_effects(candidate), retail = effect_slots::model_effects(clean);
    if (models < retail) {
      *error = models < 0 ? std::string("Effect DAT: its table of model effects cannot be read.")
                          : "Effect DAT holds " + std::to_string(models) + " model effects; the clean resource has " +
                                std::to_string(retail) + " (the game would read past its table).";
      return false;
    }
    *runtime = candidate;
    *classification = "Dedicated effect archive validated against the exact clean ISO.";
    return true;
  }

  const char* fighter_root = target == "plfx.dat" ? "ftDataFox" :
                             target == "plfc.dat" ? "ftDataFalco" : nullptr;
  if (!fighter_root) {
    *error = "Fighter DAT effect changes more than textures (" + texture_error + ").";
    return false;
  }
  if (!exact_root(base, fighter_root, "Clean", error) ||
      !exact_root(mod, fighter_root, "Candidate", error)) return false;

  *runtime = clean;
  std::array<uint32_t, 3> clean_offsets{}, candidate_offsets{};
  std::array<uint16_t, 3> candidate_colors{};
  for (size_t stream = 0; stream < kParticleSignatures.size(); ++stream) {
    std::string clean_label = "Clean #" + std::to_string(stream + 1);
    std::string candidate_label = "Candidate #" + std::to_string(stream + 1);
    if (!find_particle_stream(clean, base, kParticleSignatures[stream], clean_label.c_str(),
                              &clean_offsets[stream], error) ||
        !find_particle_stream(candidate, mod, kParticleSignatures[stream], candidate_label.c_str(),
                              &candidate_offsets[stream], error)) return false;
    uint16_t clean_color = 0;
    if (!uniform_stream_color(clean, clean_offsets[stream], clean_label.c_str(),
                              &clean_color, error) ||
        !uniform_stream_color(candidate, candidate_offsets[stream], candidate_label.c_str(),
                              &candidate_colors[stream], error)) return false;
    if (clean_color != 0xfc00) {
      *error = "Clean fighter DAT does not match the exact NTSC 1.02 color stream."; return false;
    }
    for (size_t record = 0; record < 23; ++record) {
      size_t source = 0x20ull + candidate_offsets[stream] + record * 4;
      size_t destination = 0x20ull + clean_offsets[stream] + record * 4;
      (*runtime)[destination] = candidate[source];
      (*runtime)[destination + 1] = candidate[source + 1];
    }
  }
  if (candidate_colors[0] == 0xfc00 || candidate_colors[0] != candidate_colors[1] ||
      candidate_colors[0] != candidate_colors[2]) {
    *error = "Candidate particle-color streams do not contain one coherent new color."; return false;
  }

  if (target == "plfx.dat") {
    if (clean.size() != candidate.size() || base.data_size != mod.data_size ||
        base.relocations != mod.relocations || base.roots != mod.roots ||
        base.relocation_start != mod.relocation_start ||
        std::memcmp(clean.data() + base.relocation_start,
                    candidate.data() + mod.relocation_start,
                    clean.size() - base.relocation_start)) {
      *error = "Fox fighter effect DAT changes layout, relocation, roots, or strings."; return false;
    }
    auto begin = clean.begin() + 0x20;
    auto end = begin + base.data_size;
    auto side = std::search(begin, end, kFoxSideColor.begin(), kFoxSideColor.end());
    if (side == end || std::search(side + 1, end, kFoxSideColor.begin(), kFoxSideColor.end()) != end) {
      *error = "Clean Fox side-B color field is not unique."; return false;
    }
    size_t offset = (size_t)std::distance(clean.begin(), side);
    std::copy(candidate.begin() + offset, candidate.begin() + offset + kFoxSideColor.size(),
              runtime->begin() + offset);
    if (*runtime != candidate) {
      *error = "Fox fighter DAT changes bytes outside verified particle-color fields."; return false;
    }
  }
  if (*runtime == clean) { *error = "Effect DAT does not change a verified particle color."; return false; }
  *classification = "Effect colors merged into the exact clean fighter archive.";
  return true;
}

std::string effect_scope(const AssetRecord& asset) {
  if (asset.info.kind != "effect_visual") return {};
  if (is_effect_part(asset)) return "effects";
  const std::string& id = asset.source_id;
  if (id.rfind("effect:", 0) != 0) return lower(asset.info.costume);
  const size_t begin = id.find(':', 7);
  if (begin == std::string::npos) return lower(asset.info.costume);
  const size_t end = id.find(':', begin + 1);
  return lower(id.substr(begin + 1, end == std::string::npos ? end : end - begin - 1));
}

std::string effect_label(const std::string& scope) {
  if (scope == "upb") return "Fire Fox";
  if (scope == "shine") return "Reflector (Shine)";
  if (scope == "sideb") return "Fox Illusion";
  if (scope == "laser") return "Laser";
  if (scope == "common_shield") return "Shields";
  return scope;
}

// The disc archive an effect DAT replaces, from its root: "effMarioDataTable" is EfMrData.dat and
// "ftDataMario" is PlMr.dat. Nucleus names its files freely, so the root is the reliable name.
bool effect_target_from_roots(const std::vector<std::string>& roots, std::string* path) {
  if (roots.size() != 1) return false;
  const std::string& root = roots[0];
  for (const auto& family : families) {
    if (root == std::string("eff") + family.root_name + "DataTable") {
      *path = std::string("Ef") + family.file_code + "Data.dat"; return true;
    }
    if (root == std::string("ftData") + family.root_name) {
      *path = std::string("Pl") + family.file_code + ".dat"; return true;
    }
  }
  return false;
}

bool effect_target(const std::string& character, const std::string& scope,
                   const std::string& model_file,
                   std::string* path, std::string* group, std::string* slot) {
  const std::string who = lower(character), what = lower(scope);
  *group = character;
  // Any other scope: the model file names the disc archive it replaces (EfMrData.dat, PlFc.dat).
  const std::string base = fs::path(model_file).filename().string();
  const bool named = effect_archive_target(lower(base)) || fighter_base_target(lower(base));
  if (who == "fox" && (what == "upb" || what == "shine")) {
    *path = "EfFxData.dat"; *slot = effect_label(what); return true;
  }
  if (who == "fox" && (what == "laser" || what == "sideb")) {
    *path = "PlFx.dat"; *slot = effect_label(what); return true;
  }
  if (who == "falco" && what == "laser") {
    *path = "PlFc.dat"; *slot = "Laser effects"; return true;
  }
  if (what == "common_shield") {
    *path = "EfCoData.dat"; *group = "Global"; *slot = "Shields"; return true;
  }
  if (named) {
    *path = base; *slot = effect_label(what); return true;
  }
  return false;
}

bool materialize_effect_with_open_disc(const std::string& target_path,
                                       const std::vector<uint8_t>& candidate,
                                       std::vector<uint8_t>* runtime,
                                       std::string* classification,
                                       std::string* error) {
  uint32_t offset = 0, size = 0;
  if (host::disc_find_file(target_path, &offset, &size) != host::DiscFileResult::Found) {
    *error = "The exact clean ISO resource is unavailable; validation is deferred until launch.";
    return false;
  }
  if (!size || size > kMaxAssetBytes) {
    *error = "The clean ISO resource is outside supported bounds."; return false;
  }
  std::vector<uint8_t> clean(size);
  if (!host::disc_read(offset, clean.data(), size)) {
    *error = "The clean ISO resource could not be read for visual-only validation."; return false;
  }
  return materialize_effect_dat_impl(target_path, clean, candidate, runtime, classification, error);
}

std::vector<const AssetRecord*> selected_effects_locked(const Profile& profile,
                                                         const std::string& target) {
  std::vector<const AssetRecord*> selected;
  for (const auto& pick : profile.selections) {
    if (pick.second == kVanillaSelection) continue;
    auto asset = std::find_if(g_assets.begin(), g_assets.end(), [&](const AssetRecord& item) {
      return item.info.id == pick.second && item.info.kind == "effect_visual" &&
             item.info.target_path == target && selection_key(item) == pick.first;
    });
    if (asset != g_assets.end()) selected.push_back(&*asset);
  }
  return selected;
}

bool compose_effects_locked(const std::string& target,
                            const std::vector<const AssetRecord*>& choices,
                            const std::vector<uint8_t>& clean,
                            std::vector<uint8_t>* combined, std::string* error) {
  *combined = clean;
  std::vector<const AssetRecord*> owners(clean.size(), nullptr);
  for (const AssetRecord* choice : choices) {
    std::vector<uint8_t> candidate = load_runtime_asset_locked(*choice, error);
    if (candidate.empty()) return false;
    std::vector<uint8_t> materialized;
    std::string classification;
    if (!materialize_effect_dat_impl(target, clean, candidate, &materialized,
                                     &classification, error)) return false;
    if (materialized.size() != clean.size()) {
      // A full archive replacement of another length cannot be merged with other choices.
      if (choices.size() != 1) {
        *error = "Effect materialization changed the clean resource size."; return false;
      }
      *combined = std::move(materialized);
      return true;
    }
    for (size_t offset = 0; offset < clean.size(); ++offset) {
      if (materialized[offset] == clean[offset]) continue;
      if (owners[offset] && (*combined)[offset] != materialized[offset]) {
        std::ostringstream message;
        message << "Conflict: " << owners[offset]->info.name << " and " << choice->info.name
                << " both alter " << target << " at 0x" << std::hex << offset << ".";
        *error = message.str(); return false;
      }
      (*combined)[offset] = materialized[offset];
      owners[offset] = choice;
    }
  }
  return true;
}

bool compose_effects_with_open_disc_locked(const std::string& target,
                                          const Profile& profile, std::string* error) {
  uint32_t offset = 0, size = 0;
  if (host::disc_find_file(target, &offset, &size) != host::DiscFileResult::Found || !size || size > kMaxAssetBytes) {
    *error = "The exact clean ISO effect resource is unavailable."; return false;
  }
  std::vector<uint8_t> clean(size), combined;
  if (!host::disc_read(offset, clean.data(), size)) {
    *error = "The clean ISO effect resource could not be read."; return false;
  }
  return compose_effect_file_locked(profile, target, clean, &combined, nullptr, error);
}

}  // namespace cosmetic_internal

// ---- an effect file on its own (SSBM Nucleus's effects: docs/public-api.md, "the file under its own
// name") ----
// The game's effect archives and whose effects they are (ef/efasync.c efAsync_DatEntries): the ones
// the fighters' own roots (effect_target_from_roots) do not name, the shared one and the Ice Climbers'.
struct EffectArchive { const char* code; const char* root; const char* who; };
constexpr EffectArchive kOtherEffectArchives[] = {
    {"Co", "effCommonDataTable", "Common"},
    {"Mn", "effMenuDataTable", "Common"},
    {"Ic", "effIceclimberDataTable", "Ice Climbers"},
};

bool effect_is_shared(const std::string& target) {
  const auto name = lower(target);
  return name == "efcodata.dat" || name == "efmndata.dat";
}

bool cosmetic_internal::effect_fighter_matches(uint8_t fighter, const std::string& target) {
  if (target.size() < 4 || effect_is_shared(target)) return false;
  const auto code = target.substr(2, 2);
  if (slippi::skin_wire::two_file_character(fighter)) {
    if (fighter == 14 && (code == "Ic" || code == "Nn")) return true;
    if (fighter != 14 && (code == "Zd" || code == "Sk")) return true;
  }
  const auto costume = costume_slot_file(fighter, 0);
  if (costume.size() < 4) return false;
  const auto actor = costume.substr(2, 2);
  return code == actor || (target == "EfFxData.dat" && actor == "Fc") ||
         (target == "EfMrData.dat" && actor == "Dr") || (target == "EfLkData.dat" && actor == "Cl") ||
         (target == "EfPkData.dat" && actor == "Pc");
}

// The disc file an effect file replaces and whose effects they are ("Fox"; "Common" for the shared
// archive): from its root ("effFoxDataTable" is EfFxData.dat, "ftDataFox" is PlFx.dat), which is the
// reliable name (Nucleus names its files freely), else from its own name when that is a disc file's
// ("EfFxData.dat", "PlFc.dat"). False when it is neither.
bool standalone_effect_target(const std::vector<std::string>& roots, const std::string& filename,
                              std::string* target, std::string* who) {
  const auto fighter_of = [&](const std::string& path) {
    const std::string code = lower(path.substr(2, 2));
    for (const auto& family : families)
      if (lower(family.file_code) == code) { *who = family.display_name; return true; }
    for (const auto& other : kOtherEffectArchives)
      if (lower(other.code) == code) { *who = other.who; return true; }
    return false;
  };
  for (const auto& other : kOtherEffectArchives)
    if (roots.size() == 1 && roots[0] == other.root) {
      *target = std::string("Ef") + other.code + "Data.dat"; *who = other.who; return true;
    }
  if (effect_target_from_roots(roots, target) && fighter_of(*target)) return true;
  const std::string name = lower(path_filename_utf8(fs::u8path(filename)));
  if (!effect_archive_target(name) && !fighter_base_target(name)) return false;
  // The disc's spelling: "Ef" or "Pl", the code's capital and small letter, the rest.
  std::string disc = name;
  disc[0] = (char)std::toupper((unsigned char)disc[0]);
  disc[2] = (char)std::toupper((unsigned char)disc[2]);
  if (disc.size() == 12) disc[4] = 'D';
  if (!fighter_of(disc)) return false;
  *target = disc;
  return true;
}

// The effect checks' reason (materialize_effect_dat_impl) in a few plain words for the player (the
// in-game viewer has one short line; the log keeps the checks' own words).
std::string plain_effect_refusal(const std::string& why) {
  const auto says = [&](const char* words) { return why.find(words) != std::string::npos; };
  if (says("unavailable")) return "The game disc is needed to check it.";
  if (says("identical")) return "It is the game's own file.";
  if (says("model effects")) return "It has fewer effects than the game's file.";
  if (says("roots do not match") || says("Unsupported effect target")) return "Not laid out as the game's file.";
  if (says("outside validated texture") || says("more than textures") || says("outside verified")) return "It changes more than textures.";
  if (says("olor")) return "Its color change does not fit.";
  if (why.rfind("Effect DAT: ", 0) == 0) return "Its effect data is damaged.";
  return "The game cannot use this file.";
}

namespace {
using model_check::DrawRange;
using data_safety::Archive;
namespace values = slippi::effect_patch;

struct ValueGroup {
  uint32_t at, kind;
  std::vector<uint8_t> stock;
  bool tev = false;  // Editor metadata only, outside the wire schema.
  int model = -1;
  uint8_t texture = 0;
};
struct ValueSlot {
  uint32_t at;
  size_t group;
  values::Kind kind;
  uint32_t stock;
  uint8_t width = 4, format = UINT8_MAX;
  uint32_t max = UINT32_MAX;
};
struct EffectSchema {
  EffectDrawPart draw;
  std::vector<ValueGroup> groups;
  std::vector<ValueSlot> slots;
  uint32_t hash = 0, wide_hash = 0, article_joint = 0;
};

// IDs follow effect_slots::table_files() and table_slots(), including empty
// rows. Their existing order is part of the protocol. Slots are sorted by stock
// data position within the part. Neither position nor draw address goes on wire.
std::vector<EffectSchema> effect_schemas;

uint32_t value_word(const uint8_t* bytes) {
  return uint32_t(bytes[0]) << 24 | uint32_t(bytes[1]) << 16 | uint32_t(bytes[2]) << 8 | bytes[3];
}

uint32_t value_mask(values::Kind kind) {
  if (kind == values::Kind::JointPass) return values::kJointPassMask;
  if (kind == values::Kind::MaterialBlend) return values::kMaterialBlendMask;
  return UINT32_MAX;
}

// GX vertex formats RGB565, RGB8, RGBX8, RGBA4, RGBA6, and RGBA8.
constexpr uint8_t vertex_bits[][4] = {{5, 6, 5, 0}, {8, 8, 8, 0}, {8, 8, 8, 0},
                                      {4, 4, 4, 4}, {6, 6, 6, 6}, {8, 8, 8, 8}};

uint32_t read_value(const uint8_t* bytes, const ValueSlot& slot) {
  if (slot.kind == values::Kind::TevTrack) return bytes[0];
  if (slot.kind == values::Kind::TevValue) return bytes[0] | (slot.width == 2 ? uint32_t(bytes[1]) << 8 : 0);
  if (slot.kind == values::Kind::ParticleColor) {
    uint32_t packed = 0;
    for (unsigned i = 0; i < slot.width; ++i) packed = (packed << 8) | bytes[i];
    return packed;
  }
  if (slot.format == UINT8_MAX) return value_word(bytes);
  uint32_t packed = 0, rgba = 0;
  for (unsigned i = 0; i < slot.width; ++i) packed = (packed << 8) | bytes[i];
  unsigned shift = slot.width * 8;
  for (unsigned bits : vertex_bits[slot.format]) {
    shift -= bits;
    const unsigned channel = bits ? ((packed >> shift) & ((1u << bits) - 1)) << (8 - bits) : 255;
    rgba = (rgba << 8) | channel;
  }
  return rgba;
}

uint32_t key_max(const DrawRange& range) {
  return std::min((1u << (8 * range.size)) - 1, 1u << range.format);
}

void texture_ranges(const Archive& disk, uint32_t table, std::vector<DrawRange>* ranges) {
  uint32_t bank;
  if (!disk.pointer(table + 4, &bank)) return;
  std::string error;
  if (!data_safety::texture_bank_valid(disk, bank, &error)) return;
  for (uint32_t i = 0, groups = disk.word(bank); i < groups; ++i) {
    const uint32_t offset = disk.word(bank + 4 + i * 4);
    if (!offset) continue;
    const uint32_t group = bank + offset, num = disk.word(group), format = disk.word(group + 4);
    const uint64_t image = data_safety::gx_image_bytes(format, disk.word(group + 12), disk.word(group + 16));
    const uint64_t palette = data_safety::gx_palette_bytes(format);
    for (uint64_t j = 0, end = data_safety::texture_group_entries(disk, group); j < end; ++j) {
      const uint32_t entry = disk.word(uint32_t(group + 0x18 + j * 4));
      if (entry) ranges->push_back({bank + entry, uint32_t(j < num ? image : palette), 0xFF, DrawRange::Texture});
    }
  }
}

uint32_t pointer(const Archive& disk, uint32_t field) {
  uint32_t target;
  return disk.pointer(field, &target) ? target : UINT32_MAX;
}

// ftData.x48 -> article -> model descriptor -> joint. The disc registers
// the shot first and the blaster second for both Fox and Falco.
uint32_t article_joint(const Archive& disk, uint32_t root, unsigned index) {
  const auto items = pointer(disk, root + 0x48);
  if (items == UINT32_MAX) return UINT32_MAX;
  const auto article = pointer(disk, items + 4 * index);
  if (article == UINT32_MAX) return UINT32_MAX;
  const auto model = pointer(disk, article + 0x10);
  return model == UINT32_MAX ? UINT32_MAX : pointer(disk, model);
}

void stock_values(const std::string& target, const std::vector<std::string>& names,
                  const std::vector<uint8_t>& clean, EffectSchema* schemas, const char* fighter = nullptr) {
  Archive disk(clean);
  effect_slots::Layout layout;
  std::string error;
  if (!disk.parse()) return;
  uint32_t root;
  const int models = fighter ? 1 : effect_slots::model_effects(clean);
  if (fighter) {
    if (!disk.root(fighter, &root)) return;
    layout.slots = names;
    layout.owner.resize(clean.size());
  } else if (models < 0 || !disk.root_ending("DataTable", &root) ||
             !effect_slots::map_slots(target, clean, &layout, &error)) return;
  const uint8_t* data = clean.data() + 0x20;
  for (size_t i = 0; i < names.size(); ++i)
    schemas[i].draw = {target, names[i], root, uint32_t(clean.size()), {}};
  std::vector<DrawRange> all;
  std::map<uint32_t, int> model_at;
  if (!fighter) {
    for (const auto& [at, size] : effect_slots::particle_color_operands(clean))
      all.push_back({at, size, 0xFF, DrawRange::Color, UINT32_MAX, DrawRange::ParticleColor});
  }
  for (int m = 0; m < models; ++m) {
    const uint32_t desc = root + 8 + 0x14 * m;
    const auto joint = fighter ? article_joint(disk, root, m) : pointer(disk, desc + 4);
    if (joint == UINT32_MAX) continue;
    std::vector<DrawRange> ranges;
    if (!model_check::effect_draw_ranges(clean, joint, fighter ? UINT32_MAX : pointer(disk, desc + 8),
                                         fighter ? UINT32_MAX : pointer(disk, desc + 12), fighter != nullptr,
                                         &ranges, true).ok) continue;
    if (fighter) schemas[m].article_joint = joint;
    for (const auto& r : ranges) model_at.emplace(r.at, m);
    all.insert(all.end(), ranges.begin(), ranges.end());
  }
  std::map<uint32_t, uint32_t> model_extents;
  for (const auto& range : all)
    if (range.kind == DrawRange::Model && range.value == DrawRange::Untyped)
      model_extents[range.at] = std::max(model_extents[range.at], range.size);
  for (const auto& range : all) {
    // Article slots can only change packed vertex colors inside a verified stock list.
    if (fighter && range.value != DrawRange::Vertex) continue;
    const unsigned owner = layout.owner[0x20 + range.at];
    const auto name = std::find(names.begin(), names.end(), layout.slots[owner]);
    if (name == names.end()) continue;
    auto& schema = schemas[name - names.begin()];
    uint32_t at = range.at, size = range.size, source = at, extent = size, draw_at = at, draw_kind = MU_FX_COLOR;
    uint8_t format = UINT8_MAX;
    uint32_t max = UINT32_MAX;
    values::Kind kind;
    switch (range.value) {
      case DrawRange::TevRgba:
      case DrawRange::Rgba: kind = values::Kind::Rgba; break;
      case DrawRange::ParticleColor:
        kind = values::Kind::ParticleColor;
        draw_kind = MU_FX_PARTICLE_COLOR;
        max = UINT32_MAX >> (32 - 8 * size);
        break;
      case DrawRange::JointPass:
        kind = values::Kind::JointPass;
        at &= ~3u;
        source = draw_at = at;
        size = extent = 4;
        break;
      case DrawRange::MaterialBlend: kind = values::Kind::MaterialBlend; break;
      case DrawRange::Vertex:
        kind = values::Kind::Rgba;
        format = range.format;
        source = draw_at = range.source;
        extent = model_extents.at(source);
        if (extent > 512) continue;
        draw_kind = MU_FX_MODEL;
        break;
      case DrawRange::KeyValue:
        kind = values::Kind::TevValue;
        source = draw_at = range.source;
        extent = range.source_size;
        draw_kind = MU_FX_KEYFRAME;
        max = key_max(range);
        break;
      case DrawRange::Untyped:
        if (range.track_keys == UINT32_MAX || data[at] < 12 || data[at] > 23) continue;
        kind = values::Kind::TevTrack;
        draw_at = range.track_keys;
        draw_kind = MU_FX_TRACK;
        break;
    }
    if (!std::all_of(layout.owner.begin() + 0x20 + source, layout.owner.begin() + 0x20 + source + extent,
                     [owner](uint8_t byte) { return byte == owner; })) continue;
    if (std::any_of(schema.slots.begin(), schema.slots.end(),
                    [at, size](const ValueSlot& slot) { return at < slot.at + slot.width && slot.at < at + size; })) continue;
    const auto known = std::find_if(schema.groups.begin(), schema.groups.end(), [&](const ValueGroup& group) {
      return draw_kind != MU_FX_TRACK && group.at == draw_at && group.kind == draw_kind &&
             (draw_kind != MU_FX_KEYFRAME || group.stock.front() == range.channel);
    });
    const size_t group = size_t(known - schema.groups.begin());
    if (known == schema.groups.end()) {
      schema.groups.push_back({draw_at, draw_kind, {data + source, data + source + extent}, range.value == DrawRange::TevRgba});
      if (kind != values::Kind::ParticleColor) schema.groups.back().model = model_at.at(range.at);
      if (draw_kind == MU_FX_KEYFRAME) schema.groups.back().stock.insert(schema.groups.back().stock.begin(), range.channel);
    }
    const auto add_slot = [&](uint32_t offset, uint8_t width) {
      ValueSlot slot{offset, group, kind, 0, width, format, max};
      slot.stock = read_value(data + offset, slot);
      schema.slots.push_back(slot);
    };
    if (kind == values::Kind::TevTrack || kind == values::Kind::TevValue ||
        kind == values::Kind::ParticleColor || format != UINT8_MAX) {
      add_slot(at, uint8_t(size));
    } else {
      for (uint32_t b = 0; b < size; b += 4) add_slot(at + b, 4);
    }
  }
  for (size_t i = 0; i < names.size(); ++i) {
    auto& slots = schemas[i].slots;
    std::sort(slots.begin(), slots.end(), [](const ValueSlot& a, const ValueSlot& b) { return a.at < b.at; });
    if (slots.size() > UINT16_MAX) schemas[i] = {};
  }
  uint32_t hash = 2166136261u;
  const auto add = [&](uint32_t value) {
    for (unsigned b = 0; b < 32; b += 8) hash = (hash ^ uint8_t(value >> b)) * 16777619u;
  };
  add(values::kVersion);
  add(effect_slots::table_retail_crc(target));
  for (size_t i = 0; i < names.size(); ++i) {
    for (uint8_t c : names[i]) add(c);
    add(0);
    const auto& schema = schemas[i];
    add(uint32_t(schema.slots.size()));
    for (const auto& slot : schema.slots) {
      const auto& group = schema.groups[slot.group];
      for (uint32_t value : {slot.at, uint32_t(slot.kind), slot.stock, uint32_t(slot.width),
                             uint32_t(slot.format), slot.max, group.at, group.kind, uint32_t(group.stock.size())})
        add(value);
    }
  }
  for (size_t i = 0; i < names.size(); ++i) schemas[i].hash = hash;
  // V3-only suffix. Keep every V2 index and hash stable. One preset ID
  // per verified, wholly owned stock image or palette, never peer pixels.
  add(values::kWideVersion);
  for (auto palette : effect_slots::palettes) { add(palette.light); add(palette.dark); }
  std::map<unsigned, size_t> budget;
  for (const auto& r : all) {
    if (fighter || r.kind != DrawRange::Texture || !r.size || (r.format != 5 && r.format != 14)) continue;
    const unsigned owner = layout.owner[0x20 + r.at];
    const auto name = std::find(names.begin(), names.end(), layout.slots[owner]);
    if (name == names.end() || budget[owner] + r.size > 65536 ||
        !std::all_of(layout.owner.begin() + 0x20 + r.at, layout.owner.begin() + 0x20 + r.at + r.size,
                     [owner](uint8_t byte) { return byte == owner; })) continue;
    auto& schema = schemas[name - names.begin()];
    if (std::any_of(schema.groups.begin(), schema.groups.end(), [&](const ValueGroup& g) {
          return r.at < g.at + g.stock.size() && g.at < r.at + r.size;
        })) continue;
    if (schema.slots.size() >= UINT16_MAX || r.size % (r.format == 14 ? 8 : 2)) continue;
    budget[owner] += r.size;
    add(owner); add(r.at); add(r.size); add(r.format);
    schema.slots.push_back({r.at, schema.groups.size(), values::Kind::TextureTint, 0, 0, UINT8_MAX, 5});
    schema.groups.push_back({r.at, MU_FX_TEXTURE, {data + r.at, data + r.at + r.size}, false,
                             model_at.at(r.at), r.format});
  }
  for (size_t i = 0; i < names.size(); ++i) schemas[i].wide_hash = hash;
}

// Integer-only color ramp. Preserve RGB5A3 opacity and CMPR transparent
// indices, including the endpoint order bit that selects transparency.
static std::vector<uint8_t> tinted(const ValueGroup& g, unsigned pick) {
  auto bytes = g.stock;
  const auto& palette = effect_slots::palettes[pick - 1];
  const bool cmpr = g.texture == 14;
  auto tint = [&](unsigned v) {
    const bool a3 = !cmpr && !(v & 0x8000);
    const unsigned bits = a3 ? 4 : 5, green = cmpr ? 6 : bits;
    const unsigned mask = (1u << bits) - 1, mid = (1u << green) - 1;
    const unsigned r = (v >> (bits + green) & mask) * 255 / mask;
    const unsigned b = (v & mask) * 255 / mask, green_byte = (v >> bits & mid) * 255 / mid;
    const unsigned light = (r + 2 * green_byte + b) / 4, intensity = std::max({r, green_byte, b});
    const auto channel = [&](int shift, unsigned top) {
      return (((palette.light >> shift & 255) * light + (palette.dark >> shift & 255) * (255 - light)) *
              intensity * top) / (255 * 255 * 255);
    };
    return (cmpr ? 0u : v & (a3 ? 0xf000 : 0x8000)) | channel(16, mask) << (green + bits) |
           channel(8, mid) << bits | channel(0, mask);
  };
  const auto put = [](uint8_t* p, unsigned v) { p[0] = uint8_t(v >> 8); p[1] = uint8_t(v); };
  for (size_t i = 0; i < bytes.size(); i += cmpr ? 8 : 2) {
    auto* p = bytes.data() + i;
    const unsigned first = be16(p);
    unsigned a = tint(first);
    if (cmpr) {
      const bool opaque = first > be16(p + 2);
      unsigned b = tint(be16(p + 2));
      if ((opaque && a < b) || (!opaque && a > b)) {
        std::swap(a, b);
        for (int j = 4; j < 8; ++j) p[j] ^= opaque ? 0x55 : (~p[j] >> 1) & 0x55;
      }
      if (opaque && a == b) { if (a < 65535) ++a; else --b; }
      put(p + 2, b);
    }
    put(p, a);
  }
  return bytes;
}

void write_value(uint8_t* bytes, const ValueSlot& slot, uint32_t value) {
  if (slot.kind == values::Kind::TevTrack) {
    bytes[0] = value ? uint8_t(slot.stock) : 0;
  } else if (slot.kind == values::Kind::TevValue) {
    for (unsigned b = 0; b < slot.width; ++b) bytes[b] = uint8_t(value >> (b * 8));
  } else if (slot.kind == values::Kind::ParticleColor) {
    for (unsigned b = 0; b < slot.width; ++b) bytes[b] = uint8_t(value >> ((slot.width - b - 1) * 8));
  } else if (slot.format != UINT8_MAX) {
    uint32_t packed = 0;
    unsigned channel = 24;
    for (unsigned bits : vertex_bits[slot.format]) {
      packed = (packed << bits) | ((value >> channel & 0xFF) >> (8 - bits));
      channel -= 8;
    }
    for (unsigned b = 0; b < slot.width; ++b) bytes[b] = uint8_t(packed >> ((slot.width - b - 1) * 8));
  } else {
    const uint32_t word = (slot.stock & ~value_mask(slot.kind)) | value;
    for (unsigned b = 0; b < 4; ++b) bytes[b] = uint8_t(word >> (24 - b * 8));
  }
}

// The model reader marks payloads it validated on both sides. In particular a
// changed primitive can only reference vertices already within the retail extent.
void model_ranges(const std::vector<uint8_t>& clean, const std::vector<uint8_t>& candidate,
                  uint32_t joint, uint32_t anim, uint32_t matanim, bool article,
                  std::vector<DrawRange>* ranges) {
  if (joint == UINT32_MAX) return;
  std::vector<DrawRange> retail, mod;
  const auto base = model_check::effect_draw_ranges(clean, joint, anim, matanim, article, &retail);
  const auto edit = model_check::effect_draw_ranges(candidate, joint, anim, matanim, article, &mod);
  if (!base.ok || !edit.ok) {
    host::log("effect model at %x: %s", joint, (base.ok ? edit.reason : base.reason).c_str());
    return;
  }
  for (const auto& r : retail) {
    if (r.value == DrawRange::KeyValue) {
      const auto* value = candidate.data() + 0x20 + r.at;
      if ((value[0] | (r.size == 2 ? uint32_t(value[1]) << 8 : 0)) <= key_max(r)) ranges->push_back(r);
      continue;
    }
    const auto m = std::find_if(mod.begin(), mod.end(), [&](const DrawRange& b) {
      return r.at == b.at && r.kind == b.kind && r.mask == b.mask;
    });
    if (m == mod.end()) continue;
    if (r.mask) ranges->push_back({r.at, std::min(r.size, m->size), r.mask, r.kind, UINT32_MAX, r.value});
    else if (!candidate[0x20 + r.at]) ranges->push_back({r.at, 1, 0xFF, r.kind, r.track_keys});
  }
}

// Some editors switch the laser from vertex colors to a constant diffuse
// material. The game builds the color expression once from the disc, before
// it knows the drawing player. Bake those tints into the stock RGBA6 lists.
// Only the two known 1.02 models have these four layers and vertex formats.
void bake_laser_tints(const std::vector<uint8_t>& stock, std::vector<uint8_t>& bytes) {
  const auto hash = crc32(stock.data(), stock.size());
  if (!(stock.size() == 259850 && hash == 0xbba608b2) &&
      !(stock.size() == 237784 && hash == 0x08a10672)) return;
  const uint32_t first = 0x20 + (hash == 0xbba608b2 ? 0x13e00 : 0x13420);
  constexpr unsigned materials[] = {0x74, 0xac, 0xe4, 0x110};
  for (unsigned i = 0; i < 4; ++i) {
    const auto mat = first - materials[i];
    const auto mode = mat + 0x18;
    if (value_word(bytes.data() + mode) != 0x60000000) continue;
    if (i == 3) {
      // White core. A changed material cannot be represented by this shortcut.
      if (std::equal(stock.begin() + mat, stock.begin() + mat + 20, bytes.begin() + mat))
        bytes[mode + 3] = stock[mode + 3];
      continue;
    }
    const auto list = first + i * 160;
    // Vertex colors are ignored in constant mode, even when an editor also
    // rewrote them. Require the same primitive, count and position indices.
    if (value_word(stock.data() + list) != value_word(bytes.data() + list)) continue;
    bool same_positions = true;
    for (unsigned at = list + 7; at < list + 96; at += 4)
      if (stock[at] != bytes[at]) same_positions = false;
    if (!same_positions) continue;
    const auto bits = value_word(bytes.data() + mat + 12);
    float alpha;
    std::memcpy(&alpha, &bits, sizeof(alpha));
    if (!(alpha >= 0 && alpha <= 1)) continue;
    const auto rgb = bytes.data() + mat + 4;
    const unsigned color = (rgb[0] >> 2) << 18 | (rgb[1] >> 2) << 12 | (rgb[2] >> 2) << 6 |
                           unsigned(alpha * 63 + 0.5f);
    for (unsigned at = list + 4; at < list + 96; at += 4) {
      bytes[at] = uint8_t(color >> 16);
      bytes[at + 1] = uint8_t(color >> 8);
      bytes[at + 2] = uint8_t(color);
    }
    for (unsigned field : {4, 12}) std::copy_n(stock.begin() + mat + field, 4, bytes.begin() + mat + field);
    bytes[mode + 3] = stock[mode + 3];
  }
}

// The textured Shine replaces the first, untextured disc mesh with a quad.
// Keep only a fixed-size image. Neither the supplied display list nor any
// pointers, transforms, particle programs or animation data reach the game.
constexpr uint8_t shine_tag[] = {'M', 'U', 'F', 'X', 'R', 'G', 'B', '1'};

bool shine_image(const std::vector<uint8_t>& bytes) {
  return bytes.size() == sizeof(shine_tag) + MU_FX_SHINE_BYTES &&
         std::equal(std::begin(shine_tag), std::end(shine_tag), bytes.begin());
}

uint32_t follow(const Archive& a, uint32_t at, std::initializer_list<unsigned> fields) {
  for (unsigned field : fields)
    if (!a.pointer(uint64_t(at) + field, &at)) return UINT32_MAX;
  return at;
}

std::vector<uint8_t> shine_pixels(const std::vector<uint8_t>& bytes, const Archive& a, uint32_t model) {
  const auto draw = follow(a, model, {4, 8, 16});
  const auto list = follow(a, draw, {12, 16});
  // Two triangles with position, normal and UV indices.
  if (!a.bounds(list, 24) || a.word(list) >> 8 != 0x900003 || a.word(list + 12) >> 8 != 0x900003)
    return {};
  const auto texture = follow(a, draw, {8, 8});
  const auto image = follow(a, texture, {0x4c});
  const auto data = follow(a, image, {0});
  if (!a.bounds(image, 24)) return {};
  const unsigned width = a.word(image + 4) >> 16, height = a.word(image + 4) & 65535;
  const unsigned format = a.word(image + 8);
  const auto size = data_safety::gx_image_bytes(format, width, height);
  if (!width || !height || width > 1024 || height > 1024 || !size || !a.bounds(data, size)) return {};
  const uint8_t* palette = nullptr;
  unsigned pal_format = 0;
  if (const auto n = data_safety::gx_palette_bytes(format)) {
    const auto desc = follow(a, texture, {0x50}), colors = follow(a, desc, {0});
    if (!a.bounds(desc, 14) || !a.bounds(colors, n) || a.word(desc + 4) > 2 ||
        (a.word(desc + 12) >> 16) * 2 < n) return {};
    palette = bytes.data() + 32 + colors;
    pal_format = a.word(desc + 4);
  }
  std::vector<uint8_t> rgba;
  gx::decode_texture(bytes.data() + 32 + data, width, height, format, palette, pal_format, rgba);
  constexpr int side = MU_FX_SHINE_SIDE;
  auto pixels = gx_rgba8(box_resize(rgba.data(), width, height, side, side), side, side);
  pixels.insert(pixels.begin(), std::begin(shine_tag), std::end(shine_tag));
  return pixels;
}

// A saved mesh names a retail model ordinal. Always resolve its draw targets
// anew from the disc, including for local reloads and peer downloads.
constexpr uint8_t mesh_tag[] = {'M','U','F','X','M','S','H','1'};
bool mesh_file(const std::vector<uint8_t>& bytes) {
  return bytes.size() >= sizeof(mesh_tag) && !std::memcmp(bytes.data(), mesh_tag, sizeof(mesh_tag));
}

struct MeshSlots {
  const std::string& target;
  const Archive& disk;
  uint32_t root;
  effect_slots::Layout layout;
  unsigned count = 0;
  bool fighter;

  MeshSlots(const std::string& file, const Archive& a, uint32_t table, const std::vector<uint8_t>& clean)
      : target(file), disk(a), root(table), fighter(fighter_base_target(lower(file))) {
    if (fighter) count = 4;
    else if (!effect_is_shared(file)) {
      std::string error;
      if (effect_slots::map_slots(target, clean, &layout, &error))
        count = unsigned(std::clamp(effect_slots::model_effects(clean), 0, 32));
    }
  }

  std::string name(unsigned i) const {
    if (i >= count) return {};
    if (!fighter) {
      if (i >= layout.model_slot.size() || size_t(layout.model_slot[i]) >= layout.slots.size()) return {};
      return layout.slots[layout.model_slot[i]];
    }
    if (target == "PlFc.dat" || target == "PlFx.dat") {
      if (i == 0) return "Laser";
      if (i == 1) return "Blaster model";
      if (target == "PlFc.dat" && i == 3) return "Falco Phantasm";
      if (target == "PlFx.dat" && i == 2) return "Fox Illusion";
    }
    if (target == "PlDr.dat" && i == 1) return "Pill";
    if ((target == "PlDr.dat" && i == 3) || (target == "PlMr.dat" && i == 2)) return "Cape";
    if (target == "PlPe.dat" && i == 1) return "Turnip";
    return {};
  }

  uint32_t joint(const Archive& a, uint32_t table, unsigned i) const {
    return fighter ? article_joint(a, table, i) : pointer(a, table + 12 + 20 * i);
  }

  bool requires_pose(unsigned i) const {
    if (fighter) return false;
    const unsigned j = joint(disk, root, i);
    return disk.bounds(j, 16) && disk.bounds(root + 8 + 20*i, 20) &&
           (disk.word(j+8) || disk.word(j+12) || disk.word(root+16+20*i));
  }
};

// Resolve the discarded retail event against the disc, never a supplied
// generator offset. The particles still exist and advance exactly as before.
static bool hide_emitters(const MeshSlots& slots, unsigned i, std::vector<EffectDrawPatch>* patches) {
  const Archive& a = slots.disk;
  unsigned bank, anim;
  if (slots.fighter || !a.pointer(slots.root, &bank) || !a.bounds(bank, 12) ||
      !effect_mesh::link(a, slots.root+16+20*i, anim)) return false;
  unsigned first = a.word(bank+4), count = a.word(bank+8);
  auto find = [&](unsigned id, unsigned& p) {
    if (id < first || id-first >= count || id-first > 4096 || !a.bounds(bank+12+4*(id-first),4)) return false;
    uint64_t offset = uint64_t(bank)+a.word(bank+12+4*(id-first));
    if (!a.bounds(offset, 61)) return false;
    p = unsigned(offset)+60;
    return true;
  };
  std::vector<unsigned> stack{anim};
  unsigned nodes = 0;
  while (!stack.empty()) {
    unsigned j = stack.back(), child, next, f;
    stack.pop_back();
    if (j == effect_mesh::none) continue;
    if (++nodes > 128 || !effect_mesh::link(a,j,child) || !effect_mesh::link(a,j+4,next)) return false;
    stack.push_back(child);
    stack.push_back(next);
    f = follow(a, j, {8,8});
    if (!a.bounds(f,20) || a.byte(f+12) != 40) continue;
    unsigned event, p;
    if (!effect_mesh::event_id(a, f, event) || (event & 63) != (a.word(bank)&63) || !find(event>>6,p)) continue;
    for (unsigned k = 0; k < 8 && a.bounds(p,4); ++k) {
      unsigned code = a.byte(p), source;
      if (code != 0xa5 && code != 0xef) break;
      if (!find((a.word(p)>>8)&65535, source)) return false;
      if (patches) patches->push_back({source, MU_FX_PARTICLE_HIDE, {1}});
      p += code == 0xa5 ? 3 : 4;
    }
  }
  return true;
}

std::string read_mesh(const MeshSlots& slots, const std::vector<uint8_t>& bytes,
                      std::vector<EffectDrawPatch>* patches, size_t& paint) {
  size_t at = sizeof(mesh_tag);
  std::string name;
  std::set<unsigned> seen;
  if (bytes.size() > effect_mesh::limit) return {};
  while (at < bytes.size()) {
    const unsigned i = bytes[at++];
    if (i == 255) {
      paint = at;
      break;
    }
    if (!seen.insert(i).second || slots.name(i).empty() || (!name.empty() && slots.name(i) != name)) return {};
    name = slots.name(i);
    std::vector<uint32_t> draws;
    if (!effect_mesh::draws(slots.disk, slots.joint(slots.disk, slots.root, i), draws) || draws.empty()) return {};
    for (unsigned draw : draws) {
      if (bytes.size() - at < 4) return {};
      const unsigned n = value_word(bytes.data() + at);
      if (n > bytes.size() - at || !mu_mesh_valid(bytes.data() + at, n)) return {};
      // Old model-only picks below an animated retail root need a
      // fresh conversion. Their stored triangles cannot recover a rig.
      if (n > 32 && slots.requires_pose(i) && !(bytes[at+43] & 1)) return {};
      if (bytes[at+4] && (draw != draws.front() || !hide_emitters(slots, i, patches))) return {};
      if (patches) patches->push_back({draw, MU_FX_MESH, {bytes.begin() + at, bytes.begin() + at + n}});
      at += n;
    }
  }
  return name;
}

std::vector<EffectPart> split_effect(const std::string& target, const std::string& who,
                                    const std::vector<uint8_t>& clean, const std::vector<uint8_t>& mod,
                                    uint32_t* draw_root = nullptr,
                                    std::vector<EffectDrawPatch>* patches = nullptr) {
  const auto failed = [&](const std::string& reason, bool broken) {
    return std::vector<EffectPart>{{target, "All effects", who, reason, {}, 0, broken}};
  };
  const auto name = lower(target);
  const bool fighter = fighter_base_target(name);
  const bool fox = name == "plfx.dat" || name == "plfc.dat";
  const uint32_t trail = name == "plms.dat" || name == "plfe.dat" ? 0x78 :
                         name == "pllk.dat" || name == "plcl.dat" ? 0x64 : 0;
  VisualLayout base, edited;
  std::string error;
  Archive disk(clean);
  if (!parse_visual_layout(clean, &base, &error) || !disk.parse())
    return failed("Its effect data is damaged.", true);
  if (mesh_file(mod)) {
    uint32_t table;
    if (base.roots.size() != 1 || !disk.root(base.roots.front().c_str(), &table)) return {};
    size_t paint = 0;
    const auto part = read_mesh({target, disk, table, clean}, mod, patches, paint);
    if (part.empty()) return failed("Damaged model.", true);
    if (draw_root) *draw_root = table;
    unsigned components = EffectPart::Model;
    if (paint) {
      // A single canonical paint part can accompany a replacement in
      // the same slot. No nested mesh records or unvalidated DAT bytes.
      if (mod.size() - paint != clean.size()) return failed("Damaged model paint.", true);
      std::vector<uint8_t> tail(mod.begin() + paint, mod.end());
      if (mesh_file(tail)) return failed("Nested model.", true);
      auto extra = split_effect(target, who, clean, tail, nullptr, patches);
      if (extra.size() != 1 || extra.front().name != part || !extra.front().reason.empty() ||
          extra.front().bytes != tail) return failed("Damaged model paint.", true);
      components |= extra.front().components;
    }
    return {{target, part, who, {}, mod, components}};
  }
  if (name == "effxdata.dat" && shine_image(mod)) {
    uint32_t table;
    if (!disk.root("effFoxDataTable", &table)) return failed("Missing Shine model.", true);
    const auto draw = follow(disk, table, {12, 8, 16});
    if (!disk.bounds(draw, 16)) return failed("Missing Shine mesh.", true);
    if (draw_root) *draw_root = table;
    if (patches) patches->push_back({draw, MU_FX_SHINE, {mod.begin() + sizeof(shine_tag), mod.end()}});
    return {{target, "Shine", who, {}, mod, EffectPart::Texture}};
  }
  const bool layout_matches = clean.size() == mod.size() &&
      std::equal(clean.begin(), clean.begin() + 0x20, mod.begin()) &&
      std::equal(clean.begin() + base.relocation_start, clean.end(), mod.begin() + base.relocation_start);
  const bool pointers_match = layout_matches && std::all_of(base.relocations.begin(), base.relocations.end(),
      [&](uint32_t at) {
        return std::equal(clean.begin() + 0x20 + at, clean.begin() + 0x24 + at, mod.begin() + 0x20 + at);
      });
  if (!pointers_match) {
    const auto incompatible = [&](const std::string& detail) {
      host::log("effect %s refused: %s", target.c_str(), detail.c_str());
      return failed("Incompatible file. Try another mod.", false);
    };
    if (fighter && (!fox || layout_matches))
      return incompatible(layout_matches ? "It changes pointers the game uses." : "It changes the game file's layout.");
    std::vector<uint8_t> normalized;
    const char* root = !fox ? nullptr : name == "plfx.dat" ? "ftDataFox" : "ftDataFalco";
    if (!effect_slots::normalize_layout(clean, mod, &normalized, &error, nullptr, root)) return incompatible(error);
    if (fox) bake_laser_tints(clean, normalized);
    return split_effect(target, who, clean, normalized, draw_root, patches);
  }
  if (!parse_visual_layout(mod, &edited, &error)) return failed("Its effect data is damaged.", true);
  if (base.roots.size() != 1) return failed("Not laid out as the game's file.", false);

  effect_slots::Layout layout;
  const bool mapped = !fighter && effect_slots::map_slots(target, clean, &layout, &error);
  std::vector<std::string> names = mapped ? layout.slots :
      std::vector<std::string>{effect_is_shared(target) ? "Shared effects" : "All effects"};
  if (fox) names = {"Laser", "Blaster model", name == "plfx.dat" ? "Fox Illusion" : "Falco Phantasm"};
  if (trail) names.push_back("Sword trail");
  const uint32_t size = base.data_size;
  std::vector<uint8_t> owner(size, 0), masks(size, 0), types(size, 0);
  std::vector<DrawRange> draw_ranges;
  if (mapped) std::copy_n(layout.owner.begin() + 0x20, size, owner.begin());
  const auto mark = [&](const DrawRange& r, int part = -1) {
    if (patches) draw_ranges.push_back(r);
    for (uint32_t i = r.at; i < r.at + r.size; ++i) {
      masks[i] |= r.mask;
      types[i] |= uint8_t(1u << r.kind);
      if (part >= 0) owner[i] = uint8_t(part);
    }
  };
  uint32_t root;
  if (!disk.root(base.roots[0].c_str(), &root)) return failed("Its effect table is damaged.", true);
  if (draw_root) *draw_root = root;
  if (fighter && !fox) {
    // Article materials and palettes use the same owner-scoped renderer as
    // the blaster. Never expose their geometry, joint state or render modes.
    for (unsigned i = 0; i < 4; ++i) {
      std::vector<DrawRange> ranges;
      model_ranges(clean, mod, article_joint(disk, root, i), UINT32_MAX, UINT32_MAX, true, &ranges);
      for (const auto& range : ranges)
        if (range.kind == DrawRange::Texture || range.value == DrawRange::Rgba ||
            range.value == DrawRange::TevRgba) mark(range);
    }
    if (base.images == edited.images && base.palettes == edited.palettes) {
      for (const auto& [_, image] : base.images) mark({image.target, image.size, 0xFF, DrawRange::Texture});
      for (const auto& [_, palette] : base.palettes) mark({palette.target, palette.size, 0xFF, DrawRange::Texture});
    }
    const auto attrs = pointer(disk, root + 4);
    // ftCo_800C2600 draws these nine bytes. The recorder reads only joint
    // and endpoint data from the following fields.
    if (trail && attrs <= size && trail + 0x11 <= size - attrs)
      mark({attrs + trail + 8, 9, 0xFF, DrawRange::Color}, int(names.size() - 1));
  }
  if (fox) {
    // ftFc_Init_OnLoad skips items[2]. Only take colors from the afterimage.
    for (int part = 0; part < 3; ++part) {
      const int item = part == 2 && name == "plfc.dat" ? 3 : part;
      std::vector<DrawRange> ranges;
      model_ranges(clean, mod, article_joint(disk, root, item), UINT32_MAX, UINT32_MAX, true, &ranges);
      for (const auto& range : ranges)
        if (part != 2 || range.kind == DrawRange::Color) mark(range, part);
    }
    auto colors = mod;
    for (uint32_t i = 0; i < size; ++i)
      colors[0x20 + i] = (mod[0x20 + i] & ~masks[i]) | (clean[0x20 + i] & masks[i]);
    std::vector<uint8_t> verified;
    std::string classification;
    const bool texture_only = colors != clean && visual_dat_only(clean, colors, &error);
    if (texture_only || (colors != clean &&
        materialize_effect_dat_impl(target, clean, colors, &verified, &classification, &error) && colors == verified))
    {
      if (texture_only) {
        for (const auto& [_, image] : base.images) mark({image.target, image.size, 0xFF, DrawRange::Texture}, 0);
        for (const auto& [_, palette] : base.palettes) mark({palette.target, palette.size, 0xFF, DrawRange::Texture}, 0);
      } else {
        for (const auto& signature : kParticleSignatures) {
          uint32_t at;
          if (find_particle_stream(clean, base, signature, "Clean", &at, &error))
            mark({at, 23 * 4, 0xFF, DrawRange::Model}, 0);
        }
      }
    }
  } else if (!fighter) {
    Archive candidate(mod);
    if (!candidate.parse() || !data_safety::effect_banks_valid(candidate, &error))
      return failed("Its effect data is damaged.", true);
    std::vector<DrawRange> ranges;
    texture_ranges(disk, root, &ranges);
    for (const auto& [at, length] : effect_slots::particle_color_operands(clean, true))
      ranges.push_back({at, length, 0xFF, DrawRange::Color, UINT32_MAX, DrawRange::ParticleColor});
    if (base.images == edited.images && base.palettes == edited.palettes) {
      for (const auto& [_, image] : base.images) ranges.push_back({image.target, image.size, 0xFF, DrawRange::Texture});
      for (const auto& [_, palette] : base.palettes) ranges.push_back({palette.target, palette.size, 0xFF, DrawRange::Texture});
    }
    const int models = effect_slots::model_effects(clean);
    for (int i = 0; i < models; ++i) {
      const uint32_t desc = root + 8 + 0x14 * i;
      model_ranges(clean, mod, pointer(disk, desc + 4), pointer(disk, desc + 8),
                   pointer(disk, desc + 12), false, &ranges);
    }
    for (const auto& range : ranges) mark(range);
  }
  std::vector<EffectPart> candidates(names.size()), out;
  constexpr auto gameplay_warning = "This could affect gameplay.";
  bool fighter_unsafe = false;
  for (uint32_t i = 0; i < size; ++i) {
    const uint8_t changed = clean[0x20 + i] ^ mod[0x20 + i];
    if (!changed) continue;
    auto& part = candidates[owner[i]];
    if (part.name.empty()) part = {target, names[owner[i]], who, {}, clean};
    if (changed & ~masks[i]) {
      if (part.reason.empty()) host::log("effect part %s rejected at %x", part.name.c_str(), i);
      part.reason = gameplay_warning;
      fighter_unsafe = fighter;
    }
    part.bytes[0x20 + i] = mod[0x20 + i];
    part.components |= types[i];
  }
  for (auto& part : candidates) {
    if (part.name.empty()) continue;
    // The trail part contains only the nine draw bytes on a fresh disc copy.
    if (fighter_unsafe && part.name != "Sword trail") part.reason = gameplay_warning;
    if (!part.reason.empty()) part.bytes.clear();
    out.push_back(std::move(part));
  }
  if (patches && out.size() == 1 && out.front().reason.empty()) {
    for (const auto& range : draw_ranges) {
      const auto begin = mod.begin() + 0x20 + range.at;
      if (std::equal(begin, begin + range.size, clean.begin() + 0x20 + range.at)) continue;
      if (range.track_keys != UINT32_MAX) {
        patches->push_back({range.track_keys, MU_FX_TRACK, {clean[0x20 + range.at]}});
      } else if (range.value == DrawRange::KeyValue) {
        const auto* keys = mod.data() + 0x20 + range.source;
        std::vector<uint8_t> data{range.channel};
        data.insert(data.end(), keys, keys + range.source_size);
        patches->push_back({range.source, MU_FX_KEYFRAME, std::move(data)});
      } else if (range.mask != 0xFF) {
        const uint32_t word = range.at & ~3u;
        const auto start = mod.begin() + 0x20 + word;
        if (std::none_of(patches->begin(), patches->end(), [&](const EffectDrawPatch& p) { return p.offset == word; }))
          patches->push_back({word, MU_FX_COLOR, {start, start + 4}});
      } else {
        const uint32_t kind = range.value == DrawRange::ParticleColor ? MU_FX_PARTICLE_COLOR :
            trail && out.front().name == "Sword trail" && range.kind == DrawRange::Color ? MU_FX_TRAIL : uint32_t(range.kind);
        patches->push_back({range.at, kind, {begin, begin + range.size}});
      }
    }
    std::stable_sort(patches->begin(), patches->end(), [](const EffectDrawPatch& a, const EffectDrawPatch& b) {
      if (a.offset != b.offset) return a.offset < b.offset;
      if (a.kind != b.kind) return a.kind < b.kind;
      return a.bytes.size() > b.bytes.size();
    });
    patches->erase(std::unique(patches->begin(), patches->end(), [](const EffectDrawPatch& a, const EffectDrawPatch& b) {
      return a.offset == b.offset && a.kind == b.kind &&
             ((a.kind != MU_FX_TRACK && a.kind != MU_FX_KEYFRAME) || a.bytes == b.bytes);
    }), patches->end());
  }
  return out;
}
}  // namespace

void prepare_effect_patches() {
  static std::once_flag prepared;
  std::call_once(prepared, [] {
    auto targets = effect_slots::table_files();
    // Append only. The original Ef IDs are part of the wire format.
    targets.insert(targets.end(), {"PlFx.dat", "PlFc.dat"});
    for (const auto& target : targets) {
      const char* fighter = target == "PlFx.dat" ? "ftDataFox" : target == "PlFc.dat" ? "ftDataFalco" : nullptr;
      const auto names = fighter ? std::vector<std::string>{"Laser"} : effect_slots::table_slots(target);
      const size_t first = effect_schemas.size();
      if (first + names.size() > 256) { effect_schemas.clear(); return; }
      effect_schemas.resize(first + names.size());
      std::vector<uint8_t> clean;
      if (clean_effect_file(target, &clean) && crc32(clean.data(), clean.size()) == effect_slots::table_retail_crc(target))
        stock_values(target, names, clean, effect_schemas.data() + first, fighter);
    }
  });
}

bool effect_patch_slot(uint8_t part, uint32_t hash, const values::Entry& entry) {
  if (part >= effect_schemas.size() || !hash) return false;
  const auto& schema = effect_schemas[part];
  if ((hash != schema.hash && hash != schema.wide_hash) || entry.slot >= schema.slots.size()) return false;
  const auto& slot = schema.slots[entry.slot];
  if (slot.kind != entry.kind || entry.value > slot.max || !values::valid_value(entry.kind, entry.value))
    return false;
  if (slot.format != UINT8_MAX) {
    uint8_t packed[4]{};
    write_value(packed, slot, entry.value);
    return read_value(packed, slot) == entry.value;
  }
  return true;
}

uint32_t effect_patch_schema_hash(const std::string& target) {
  for (const auto& schema : effect_schemas)
    if (schema.draw.target == target) return schema.hash;
  return 0;
}

bool cosmetic_internal::derive_effect_patch(const std::string& target, const std::string& part,
                                            const std::vector<uint8_t>& stock, const std::vector<uint8_t>& installed,
                                            values::Patch* out) {
  const auto it = std::find_if(effect_schemas.begin(), effect_schemas.end(), [&](const EffectSchema& schema) {
    return schema.draw.target == target && schema.draw.name == part;
  });
  if (it == effect_schemas.end() || stock.size() != it->draw.retail_size || installed.size() != stock.size() ||
      crc32(stock.data(), stock.size()) != effect_slots::table_retail_crc(target))
    return false;
  values::Patch patch;
  patch.part = uint8_t(it - effect_schemas.begin());
  patch.schema = it->hash;
  auto rebuilt = stock;
  for (size_t i = 0; i < it->slots.size(); ++i) {
    const auto& slot = it->slots[i];
    const auto* edit = installed.data() + 0x20 + slot.at;
    if (slot.kind == values::Kind::TextureTint) {
      const auto& group = it->groups[slot.group];
      if (std::equal(group.stock.begin(), group.stock.end(), edit)) continue;
      for (unsigned n = 1; n <= slot.max; ++n) {
        const auto bytes = tinted(group, n);
        if (!std::equal(bytes.begin(), bytes.end(), edit)) continue;
        if (patch.count == values::kMaxEntries) return false;
        patch.entries[patch.count++] = {uint16_t(i), slot.kind, n};
        std::copy(bytes.begin(), bytes.end(), rebuilt.begin() + 0x20 + slot.at);
        break;
      }
      continue;
    }
    const bool track = slot.kind == values::Kind::TevTrack;
    const uint32_t changed = read_value(edit, slot);
    if (changed == slot.stock) continue;
    if (track && changed != 0) return false;
    const uint32_t value = track ? 0 : changed & value_mask(slot.kind);
    if (patch.count == values::kMaxEntries || value > slot.max || !values::valid_value(slot.kind, value)) return false;
    patch.entries[patch.count++] = {uint16_t(i), slot.kind, value};
    write_value(rebuilt.data() + 0x20 + slot.at, slot, value);
  }
  if (!patch.count || rebuilt != installed) return false;
  if (values::needs_wide(patch)) patch.schema = it->wide_hash;
  *out = patch;
  return true;
}

// Local editor saves and received values must build the same draw records.
static std::shared_ptr<EffectDrawPart> rebuild_draw(const values::Patch& patch) {
  const auto& schema = effect_schemas[patch.part];
  if (patch.schema != (values::needs_wide(patch) ? schema.wide_hash : schema.hash)) return {};
  auto part = std::make_shared<EffectDrawPart>(schema.draw);
  std::map<size_t, std::vector<uint8_t>> changed;
  for (unsigned j = 0; j < patch.count; ++j) {
    const auto& e = patch.entries[j];
    if ((j && e.slot <= patch.entries[j - 1].slot) || !effect_patch_slot(patch.part, patch.schema, e)) return {};
    const auto& slot = schema.slots[e.slot];
    const auto& group = schema.groups[slot.group];
    if (e.kind == values::Kind::TextureTint) {
      part->patches.push_back({group.at, group.kind, tinted(group, e.value)});
    } else if (e.kind == values::Kind::TevTrack) {
      if (!e.value) part->patches.push_back({group.at, group.kind, group.stock});
    } else {
      auto& bytes = changed.try_emplace(slot.group, group.stock).first->second;
      const unsigned prefix = e.kind == values::Kind::TevValue ? 1 : 0;
      write_value(bytes.data() + prefix + slot.at - group.at, slot, e.value);
    }
  }
  for (auto& [index, bytes] : changed) {
    const auto& group = schema.groups[index];
    if (bytes != group.stock) part->patches.push_back({group.at, group.kind, std::move(bytes)});
  }
  return part;
}

bool effect_patch_draw(uint8_t fighter, const values::Batch& batch, EffectParts* out) {
  EffectParts ready;
  std::array<bool, 256> seen{};
  if (batch.count > values::kMaxParts) return false;
  for (unsigned i = 0; i < batch.count; ++i) {
    const auto& patch = batch.parts[i];
    if (patch.part >= effect_schemas.size() || !patch.count || patch.count > values::kMaxEntries) return false;
    if (std::exchange(seen[patch.part], true)) return false;
    if (!effect_fighter_matches(fighter, effect_schemas[patch.part].draw.target)) return false;
    auto part = rebuild_draw(patch);
    if (!part) return false;
    ready.push_back(std::move(part));
  }
  *out = std::move(ready);
  return true;
}

// Only the Fox/Falco bank has these model exports supported here. The
// descriptor and graph still have to match the named slot on the disc.
static int exported_model(const std::string& root) {
  if (root.size() < 28 || root.compare(0, 7, "Models_") != 0 || root[7] < '0' || root[7] > '5' ||
      root.compare(8, 20, "_(SBM_EffectModel[])") != 0 ||
      (root.size() > 28 && root[28] != ' ')) return -1;
  return root[7] - '0';
}

enum class LooseParticle { None, Bank, First, Image };
static LooseParticle loose_particle(const std::string& root) {
  if (root == "Particles") return LooseParticle::Bank;
  if (!root.rfind("Particles_0_(HSD_Particle[])", 0)) return LooseParticle::First;
  if (!root.rfind("ParticleImages_0_(HSD_TexGraphic[])", 0)) return LooseParticle::Image;
  return LooseParticle::None;
}

// Standalone exports carry no archive links. Match the stock bank or
// generator layout, then run the ordinary color/image checks on a disc copy.
static std::vector<uint8_t> particle_paint(const std::vector<uint8_t>& clean, const std::vector<uint8_t>& mod,
                                           LooseParticle kind) {
  Archive disk(clean), source(mod);
  uint32_t root, bank;
  if (!disk.parse() || !source.parse() || !disk.root("effFoxDataTable", &root) ||
      mod.size() < 32 || value_word(mod.data() + 8) || value_word(mod.data() + 16) ||
      crc32(clean.data(), clean.size()) != effect_slots::table_retail_crc("EfFxData.dat")) return {};
  const unsigned n = value_word(mod.data() + 4);
  const auto* data = mod.data() + 32;
  auto paint = clean;
  if (kind == LooseParticle::Image) {
    // Of the retail banks only Fox/Falco has this first group layout.
    if (n != 32 + 4096 || !disk.pointer(root + 4, &bank) || !disk.bounds(bank, 8) ||
        value_word(data + 24) != 32 || value_word(data + 28) != n) return {};
    const uint64_t group = uint64_t(bank) + disk.word(bank + 4);
    if (!disk.bounds(group, 28) || std::memcmp(data, clean.data() + 32 + group, 24)) return {};
    const uint64_t image = uint64_t(bank) + disk.word(group + 24);
    if (!disk.bounds(image, 4096)) return {};
    std::copy_n(data + 32, 4096, paint.begin() + 32 + image);
  } else {
    if (!disk.pointer(root, &bank) || !disk.bounds(bank, 1344)) return {};
    const bool first = kind == LooseParticle::First;
    if (n != (first ? 128u : 1344u)) return {};
    const unsigned begin = bank + (first ? disk.word(bank + 12) : 0);
    if (!disk.bounds(begin, n)) return {};
    for (auto [at, size] : effect_slots::particle_color_operands(clean, true))
      if (at >= begin && at - begin < n && size <= n - (at - begin))
        std::copy_n(data + (at - begin), size, paint.begin() + 32 + at);
    // A whole bank can also have damaged program bytes. Require the
    // exact stock index and generator headers, discard every instruction.
    const auto* stock = clean.data() + 32 + begin;
    if (first) {
      if (std::memcmp(data, paint.data() + 32 + begin, n)) return {};
    } else {
      if (std::memcmp(data, stock, 56)) return {};
      for (unsigned i = 0; i < 11; ++i) {
        const unsigned start = disk.word(bank + 12 + 4 * i);
        if (start > n - 60 || std::memcmp(data + start, stock + start, 60)) return {};
      }
    }
  }
  return paint;
}

static bool download_target(const std::vector<std::string>& roots, const std::string& file,
                            std::string* target, std::string* who) {
  if (roots.size() == 1 && (exported_model(roots[0]) >= 0 || loose_particle(roots[0]) != LooseParticle::None))
    return standalone_effect_target({"effFoxDataTable"}, file, target, who);
  return standalone_effect_target(roots, file, target, who);
}

// Rebuild from the disc when a repacker changed unrelated fighter objects.
// Match the same article and the same ordered renderer fields on both sides.
// Drop every other byte, even when the original also edits a state script.
static std::vector<uint8_t> article_paint(const std::vector<uint8_t>& clean, const std::vector<uint8_t>& mod,
                                          const std::string& root, bool fox) {
  Archive disk(clean), edit(mod);
  uint32_t x, y;
  if (!disk.parse() || !edit.parse() || !disk.root(root.c_str(), &x) || !edit.root(root.c_str(), &y)) return {};
  auto paint = clean;
  for (unsigned i = 0; i < 4; ++i) {
    const auto ranges = [&](const Archive& a, const std::vector<uint8_t>& file, uint32_t table) {
      std::vector<DrawRange> fields;
      const auto joint = article_joint(a, table, i);
      if (joint == UINT32_MAX ||
          !model_check::effect_draw_ranges(file, joint, UINT32_MAX, UINT32_MAX, true, &fields, true).ok)
        fields.clear();
      // A mesh can be omitted or replaced next to unchanged texture slots.
      fields.erase(std::remove_if(fields.begin(), fields.end(), [&](const DrawRange& f) {
        if (fox && i == 0) return f.value != DrawRange::Vertex && f.value != DrawRange::MaterialBlend &&
                                      f.value != DrawRange::Rgba;
        return f.kind != DrawRange::Texture && f.value != DrawRange::Rgba && f.value != DrawRange::TevRgba;
      }), fields.end());
      return fields;
    };
    const auto stock = ranges(disk, clean, x), source = ranges(edit, mod, y);
    const auto same = [](const DrawRange& a, const DrawRange& b) {
      return a.value == b.value && a.kind == b.kind && a.size == b.size && a.format == b.format;
    };
    if (!fox || i != 0) {
      // The reader ends each material with its RGBA block. Re-encoding one
      // texture (e.g. removing its palette) need not discard its neighbors.
      const auto end = [](const DrawRange& r) { return r.value == DrawRange::Rgba; };
      if (std::count_if(stock.begin(), stock.end(), end) != std::count_if(source.begin(), source.end(), end)) continue;
      auto src = source.begin();
      for (auto dst = stock.begin(); dst != stock.end();) {
        auto last = std::find_if(dst, stock.end(), end);
        if (last == stock.end()) break;
        ++last;
        const auto next = std::find_if(src, source.end(), end) + 1;
        if (std::equal(dst, last, src, next, same)) {
          auto from = src;
          for (auto to = dst; to != last; ++to, ++from)
            std::copy_n(mod.begin() + 32 + from->at, to->size, paint.begin() + 32 + to->at);
        }
        src = next;
        dst = last;
      }
      continue;
    }
    if (!std::equal(stock.begin(), stock.end(), source.begin(), source.end(), same)) continue;
    auto laser = clean;
    for (size_t j = 0; j < stock.size(); ++j) {
      const auto& field = stock[j];
      if (field.value != DrawRange::Vertex) {
        // Bake constant-color layers on a scratch copy. Only vertex colors
        // leave this copy, even if a material cannot be baked.
        if (field.value != DrawRange::Rgba || !j || stock[j - 1].value != DrawRange::MaterialBlend ||
            edit.word(source[j - 1].at) != 0x60000000 || !edit.bounds(source[j].at, 16) ||
            !disk.bounds(field.at, 16)) continue;
        put_be32(laser.data() + 32 + stock[j - 1].at, 0x60000000);
        std::copy_n(mod.begin() + 32 + source[j].at, 16, laser.begin() + 32 + field.at);
        continue;
      }
      std::copy_n(mod.begin() + 32 + source[j].at, field.size, laser.begin() + 32 + field.at);
    }
    bake_laser_tints(clean, laser);
    for (const auto& field : stock)
      if (field.value == DrawRange::Vertex)
        std::copy_n(laser.begin() + 32 + field.at, field.size, paint.begin() + 32 + field.at);
  }
  return paint;
}

static std::vector<EffectPart> paint_parts(const std::string& target, const std::string& who,
                                                const std::vector<uint8_t>& clean, const std::vector<uint8_t>& mod,
                                                const std::string& root, std::vector<EffectPart>* legacy) {
  const int index = exported_model(root);
  auto parts = split_effect(target, who, clean, mod);
  if (parts.empty() || std::any_of(parts.begin(), parts.end(), [](const EffectPart& p) { return p.reason.empty(); })) return parts;
  if (fighter_base_target(lower(target)) && !root.empty()) {
    const bool fox = target == "PlFx.dat" || target == "PlFc.dat";
    if (fox && clean.size() != mod.size()) {
      std::vector<uint8_t> normalized;
      std::string error;
      if (effect_slots::normalize_layout(clean, mod, &normalized, &error, nullptr, root.c_str())) return parts;
    }
    const auto paint = article_paint(clean, mod, root, fox);
    if (!paint.empty() && paint != clean) return split_effect(target, who, clean, paint);
    return parts;
  }
  Archive a(mod);
  uint32_t table;
  if (root.empty() || !a.parse() || !a.root(root.c_str(), &table)) return parts;
  std::vector<EffectPart> picture;
  if ((index == 0 || root == "effFoxDataTable") && a.bounds(table, index == 0 ? 20 : 28) &&
      a.word(table + (index == 0 ? 0 : 8)) == 0x3dcccccd) {
    const unsigned model = table + (index == 0 ? 0 : 8);
    // An image-only export lacks vertex arrays. A complete model must
    // preserve its own plane, size, keys and any startup recolors.
    const bool has_model = follow(a, model, {4, 8, 16, 12, 8}) != UINT32_MAX;
    if (!has_model || legacy) {
      auto pixels = shine_pixels(mod, a, model);
      if (!pixels.empty()) {
        auto image = split_effect(target, who, clean, pixels);
        if (has_model) *legacy = std::move(image);
        else picture = std::move(image);
        if (index == 0 && !picture.empty()) return picture;
      }
    }
  }
  auto paint = clean;
  // Repacked banks may attach different models to identical particle tables.
  // Copy just the stock pixel spans if every gap and header still matches.
  Archive disk(clean);
  uint32_t base, src, dst;
  const bool repacked = index < 0 && clean.size() != mod.size() && disk.parse() && disk.root(root.c_str(), &base);
  if (repacked && disk.pointer(base + 4, &dst) && a.pointer(table + 4, &src)) {
    std::vector<DrawRange> textures;
    texture_ranges(disk, base, &textures);
    std::sort(textures.begin(), textures.end(), [](auto& x, auto& y) { return x.at < y.at; });
    uint32_t at = dst;
    for (const auto& t : textures) {
      if (t.at < at || !a.bounds(src, t.at + t.size - dst) ||
          std::memcmp(clean.data() + 32 + at, mod.data() + 32 + src + (at - dst), t.at - at)) {
        paint = clean;
        break;
      }
      std::copy_n(mod.begin() + 32 + src + (t.at - dst), t.size, paint.begin() + 32 + t.at);
      at = t.at + t.size;
    }
  }
  // Color operands also belong to the selected slot. Carry them over
  // only if the entire program matches the disc apart from those bytes.
  if (repacked && disk.pointer(base, &dst) && a.pointer(table, &src) &&
      disk.bounds(dst, 12) && a.bounds(src, 12)) {
    auto colors = effect_slots::particle_color_operands(clean, true);
    auto original = paint;
    unsigned end = 0;
    for (auto [at, size] : colors) {
      if (at < dst || !disk.bounds(at, size) || !a.bounds(uint64_t(src) + at - dst, size)) {
        end = 0;
        break;
      }
      std::copy_n(mod.begin() + 32 + src + (at-dst), size, paint.begin() + 32 + at);
      end = std::max(end, unsigned(at - dst + size));
    }
    if (!end || std::memcmp(mod.data()+32+src, paint.data()+32+dst, end)) paint = std::move(original);
  }
  // A pack may replace one model and independently recolor another.
  const int end = index >= 0 ? index + 1 : target == "EfFxData.dat" ? effect_slots::model_effects(clean) : 0;
  for (int i = std::max(0, index); i < end; ++i) {
    std::vector<uint8_t> normalized;
    std::string error;
    if (!effect_slots::normalize_layout(clean, mod, &normalized, &error, nullptr, nullptr, i,
                                        index >= 0 ? root.c_str() : nullptr)) {
      if (index >= 0) return {{target, root, who, error}};
      continue;
    }
    for (size_t at = 0; at < clean.size(); ++at)
      if (normalized[at] != clean[at]) paint[at] = normalized[at];
  }
  if (index >= 0 || paint != clean) parts = split_effect(target, who, clean, paint);
  // An exported image can replace one effect in a bank of recolors.
  // Keep independently validated slots alongside it.
  if (!picture.empty()) {
    for (auto& p : parts)
      if (p.reason.empty() && p.name != picture.front().name) picture.push_back(std::move(p));
    return picture;
  }
  return parts;
}

static std::vector<EffectPart> downloaded_parts(const std::string& target, const std::string& who,
                                                const std::vector<uint8_t>& clean, const std::vector<uint8_t>& mod,
                                                const std::string& root, bool previous = false) {
  if (const auto kind = loose_particle(root); kind != LooseParticle::None) {
    auto paint = particle_paint(clean, mod, kind);
    if (paint.empty()) return {{target, root, who, "No matching particle colors or image."}};
    return split_effect(target, who, clean, paint);
  }
  std::vector<EffectPart> legacy;
  auto parts = paint_parts(target, who, clean, mod, root, previous ? &legacy : nullptr);
  if (root.empty() || clean == mod || mesh_file(mod) || shine_image(mod) ||
      (clean.size() == mod.size() && std::any_of(parts.begin(), parts.end(),
          [](const EffectPart& p) { return p.reason.empty(); }))) return parts;
  const int index = exported_model(root);
  Archive disk(clean), edit(mod);
  uint32_t base, table;
  if (!disk.parse() || !edit.parse() || !disk.root(index < 0 ? root.c_str() : "effFoxDataTable", &base) ||
      !edit.root(root.c_str(), &table)) return parts;
  MeshSlots slots(target, disk, base, clean);
  // A recognized article graph must still pass the existing whole-article
  // checks. Only use the new representation for a different graph.
  if (slots.fighter && (target == "PlFc.dat" || target == "PlFx.dat")) {
    std::vector<uint8_t> normalized;
    std::string error;
    if (clean.size() == mod.size() ||
        effect_slots::normalize_layout(clean, mod, &normalized, &error, nullptr, root.c_str())) return parts;
  }
  std::map<std::string, EffectPart> models;
  for (unsigned i = 0; i < slots.count; ++i) {
    const auto name = slots.name(i);
    if (name.empty() || (index >= 0 && unsigned(index) != i)) continue;
    const auto old = std::find_if(parts.begin(), parts.end(), [&](const EffectPart& p) {
      return p.name == name && p.reason.empty();
    });
    if (old != parts.end() && !slots.fighter) {
      if (index >= 0 || shine_image(old->bytes)) continue;
      std::vector<uint8_t> normalized;
      std::string error;
      if (effect_slots::normalize_layout(clean, mod, &normalized, &error, nullptr, nullptr, i)) continue;
    }
    std::vector<unsigned> stock, source;
    const unsigned joint = index < 0 ? slots.joint(edit, table, i) : pointer(edit, table + 4);
    if (!effect_mesh::draws(disk, slots.joint(disk, base, i), stock) || stock.empty() ||
        !effect_mesh::draws(edit, joint, source) || source.empty()) continue;
    // Some exporters preserve empty placeholder materials at the root
    // before the actual weapon. Never bind its first mesh to the last
    // (often hidden) child on the disc.
    if (source.size() > stock.size()) {
      auto first = std::find_if(source.begin(), source.end(), [&](unsigned draw) {
        return pointer(edit, draw + 12) != UINT32_MAX;
      });
      if (first != source.end()) source.erase(source.begin(), first);
    }
    using effect_mesh::Bytes;
    unsigned source_budget = 0, stock_budget = 0;
    const auto build = [&](const Archive& a, const Bytes& file, const std::vector<unsigned>& calls,
                           const effect_mesh::Pose* rig = nullptr) {
      effect_mesh::Compiler compiler{a, file};
      effect_mesh::Pose item(a);
      if (slots.fighter) {
        unsigned descriptor = &a == &disk ? base : table;
        unsigned paint = follow(a, descriptor, {72, 4 * i, 12, 4});
        if (paint != effect_mesh::none) {
          if (!item.walk(slots.joint(a, descriptor, i), effect_mesh::none, paint, effect_mesh::none, 0))
            return Bytes{};
          compiler.article = &item;
        }
      }
      Bytes result;
      for (size_t j = 0; j < stock.size(); ++j) {
        Bytes record(32);
        // A rig uses one draw on the retail root. Empty records suppress
        // every remaining stock draw, including alternating hidden joints.
        if (rig && j == 0) {
          for (unsigned call : calls) if (!compiler.compile(call, record, rig)) return Bytes{};
          if (rig->shared != effect_mesh::none) {
            Bytes common;
            if (!clean_effect_file("EfCoData.dat", &common) || crc32(common.data(), common.size()) != 0xb747fb66 ||
                !effect_mesh::burst(common, rig->shared, rig->period, record)) return Bytes{};
            record[4] = 1;
          }
        } else if (!rig && j < calls.size() && !compiler.compile(calls[j], record)) return Bytes{};
        if (!rig && j + 1 == stock.size())
          for (size_t k = j + 1; k < calls.size(); ++k)
            if (!compiler.compile(calls[k], record)) return Bytes{};
        effect_mesh::put(record, 0, unsigned(record.size()));
        if (result.size() + record.size() > effect_mesh::limit ||
            !mu_mesh_valid(record.data(), unsigned(record.size()))) return Bytes{};
        result.insert(result.end(), record.begin(), record.end());
      }
      (&a == &disk ? stock_budget : source_budget) = compiler.remaining;
      return result;
    };
    auto imported = build(edit, mod, source);
    if (imported.empty()) continue;
    const auto retail = build(disk, clean, stock);
    if (retail.empty() || (slots.fighter && imported == retail)) continue;
    // Matching material slots do not imply a matching article mesh.
    // Keep a paint-only pick when the triangle counts also agree.
    if (slots.fighter && old != parts.end() && source_budget == stock_budget) continue;
    if (!slots.fighter) {
      effect_mesh::Pose rig(edit);
      if (!rig.read(index < 0 ? table + 8 + 20*i : table)) continue;
      if (rig.animated || rig.joints.size() > 1 || slots.requires_pose(i)) {
        const bool same_geometry = imported == retail;
        imported = build(edit, mod, source, &rig);
        if (imported.empty()) continue;
        if (same_geometry) {
          effect_mesh::Pose original(disk);
          if (!original.read(base + 8 + 20*i)) continue;
          auto posed = build(disk, clean, stock, &original);
          if (posed.empty() || imported == posed) continue;
        }
      } else if (imported == retail) continue;
    }
    auto& part = models[name];
    if (part.name.empty())
      part = {target, name, who, {}, {std::begin(mesh_tag), std::end(mesh_tag)}, EffectPart::Model};
    if (part.bytes.size() + 1 + imported.size() > effect_mesh::limit) continue;
    part.bytes.push_back(uint8_t(i));
    part.bytes.insert(part.bytes.end(), imported.begin(), imported.end());
  }
  if (!models.empty()) {
    parts.erase(std::remove_if(parts.begin(), parts.end(), [](const EffectPart& p) { return !p.reason.empty(); }), parts.end());
    for (auto& [name, model] : models) {
      auto old = std::find_if(parts.begin(), parts.end(), [&](const EffectPart& p) { return p.name == name; });
      if (old != parts.end()) {
        if (old->bytes.size() != clean.size() || model.bytes.size() + 1 + clean.size() > effect_mesh::limit)
          continue;
        model.bytes.push_back(255);
        model.bytes.insert(model.bytes.end(), old->bytes.begin(), old->bytes.end());
        model.components |= old->components;
        // A peer can still request the exact hash of an earlier installation.
        if (!previous) parts.erase(old);
      }
      parts.push_back(std::move(model));
    }
  }
  parts.insert(parts.end(), legacy.begin(), legacy.end());
  return parts;
}

std::vector<EffectPart> inspect_effect_parts(const EffectFile& file) {
  std::vector<std::string> roots;
  if (file.name == "EfFxData.dat" && shine_image(file.bytes)) {
    roots = {"effFoxDataTable"};
  } else {
    const auto defect = host::dat::structure_error(file.bytes.data(), file.bytes.size(), host::dat::Rules::Loader, &roots);
    if (!defect.empty()) return {{{}, file.name, {}, defect, {}, 0, true}};
  }
  std::string target, who;
  if (!download_target(roots, file.name, &target, &who))
    return {{{}, file.name, {}, "Not an effect file of this game."}};
  std::vector<uint8_t> clean;
  if (!clean_effect_file(target, &clean)) return {{target, file.name, who, "The game disc could not be read."}};
  auto parts = downloaded_parts(target, who, clean, file.bytes, roots.size() == 1 ? roots[0] : "");
  for (auto& part : parts) part.origin = file.origin;
  return parts;
}

static bool editor_part(const AssetRecord& asset) {
  return is_effect_part(asset) && asset.source_id.find(":editor:") == std::strlen(kEffectPartSource) + 1;
}

bool cosmetic_internal::validate_effect_part(const AssetRecord& asset, const std::vector<uint8_t>& bytes,
                                             std::string* error) {
  std::vector<uint8_t> clean;
  if (!clean_effect_file(asset.info.target_path, &clean)) {
    *error = "The game disc could not be read.";
    return false;
  }
  if (editor_part(asset)) {
    prepare_effect_patches();
    values::Patch patch;
    if (bytes.size() == clean.size() && sha256(bytes) == asset.info.sha256 &&
        asset.source_id.substr(asset.source_id.rfind(':') + 1) == asset.info.sha256 &&
        derive_effect_patch(asset.info.target_path, asset.info.costume, clean, bytes, &patch)) return true;
    *error = "The saved effect is damaged or cannot be shared.";
    return false;
  }
  const auto parts = split_effect(asset.info.target_path, asset.info.character, clean, bytes);
  if (parts.size() == 1 && parts.front().name == asset.info.costume && parts.front().reason.empty()) return true;
  *error = "The saved part is damaged or changes data used by the game.";
  return false;
}

bool cosmetic_internal::effect_draw_patches(const AssetRecord& asset, const std::vector<uint8_t>& clean,
                                             const std::vector<uint8_t>& bytes, uint32_t* root,
                                             std::vector<EffectDrawPatch>* patches) {
  if (editor_part(asset)) {
    values::Patch patch;
    if (!derive_effect_patch(asset.info.target_path, asset.info.costume, clean, bytes, &patch)) return false;
    auto draw = rebuild_draw(patch);
    if (!draw || draw->patches.empty()) return false;
    *root = draw->root;
    *patches = std::move(draw->patches);
    return true;
  }
  const auto parts = split_effect(asset.info.target_path, asset.info.character, clean, bytes, root, patches);
  return parts.size() == 1 && parts.front().name == asset.info.costume && parts.front().reason.empty();
}

bool cosmetic_internal::is_effect_part(const AssetRecord& asset) {
  return asset.info.kind == "effect_visual" && asset.source_id.rfind(kEffectPartSource, 0) == 0;
}

static ImportResult install_parts(const std::string& title, const std::vector<EffectPart>& parts, bool select) {
  VaultPlan plan;
  if (parts.empty()) return {false, false, {}, "Check a part to install."};
  for (const auto& part : parts) {
    std::vector<uint8_t> clean;
    const auto checked = mesh_file(part.bytes) && clean_effect_file(part.target, &clean)
        ? split_effect(part.target, part.character, clean, part.bytes)
        : inspect_effect_parts({part.target, part.bytes});
    if (checked.size() != 1 || checked.front().target != part.target || checked.front().name != part.name ||
        !checked.front().reason.empty() || checked.front().components != part.components)
      return {false, false, {}, "This part cannot be installed.", "broken"};
    VaultResourcePlan resource;
    resource.source_id = std::string(kEffectPartSource) + std::to_string(part.components) + ":" +
                         (select ? part.target + ":" + part.name : "editor") + ":" + sha256(part.bytes);
    resource.display_name = part.variant.empty() ? title : part.variant + " - " + title;
    resource.kind = "effect_visual";
    resource.target_path = part.target;
    resource.group = checked.front().character;
    resource.slot = part.name;
    resource.bytes = part.bytes;
    resource.effect_origin = part.origin;
    plan.resources.push_back(std::move(resource));
  }
  std::lock_guard<std::mutex> lock(g_mutex);
  return install_vault_locked({}, std::move(plan), "standalone_effect", select);
}

ImportResult install_effect_parts(const std::string& title, const std::vector<EffectPart>& parts) {
  return install_parts(title, parts, true);
}

namespace effect_slots {
// A shared effect file can have different stock icons. Resolve the folder's
// fighter through the default costume, dropping any partner suffix.
bool folder_icon(const std::string& fighter, std::vector<uint8_t>* rgba, int* width, int* height) {
  static const auto icons = [] {
    std::map<std::string, int> result;
    for (const auto& slot : costume_slots()) {
      const auto address = costume_slot_address(slot.target_path);
      if (address.costume == 0) result[slot.character.substr(0, slot.character.find(" ("))] = address.fighter;
    }
    return result;
  }();
  const auto icon = icons.find(fighter);
  return icon != icons.end() && standard_stock_icon(icon->second, 0, rgba, width, height);
}

static const nlohmann::json& preview_data() {
  static const auto data = [] {
    static const char* const rows[] = {
#include "effect_preview.inc"
    };
    std::string text;
    for (auto row : rows) text += row;
    return nlohmann::json::parse(text);
  }();
  return data;
}

static bool editable(const EffectSchema& schema) {
  return std::any_of(schema.slots.begin(), schema.slots.end(), [](const ValueSlot& s) {
    return s.kind == values::Kind::Rgba || (s.kind == values::Kind::ParticleColor && s.width == 4) ||
           s.kind == values::Kind::JointPass;
  });
}

std::vector<std::pair<std::string, std::string>> ColorDraft::choices() {
  prepare_effect_patches();
  std::vector<std::pair<std::string, std::string>> out;
  for (const auto& s : effect_schemas) {
    if (!editable(s)) continue;
    out.emplace_back(s.draw.target, s.draw.name);
  }
  return out;
}

ColorDraft ColorDraft::open(size_t index) {
  ColorDraft d;
  for (const auto& s : effect_schemas) {
    if (!editable(s) || index-- != 0) continue;
    d.schema = size_t(&s - effect_schemas.data());
    d.target = s.draw.target;
    d.name = s.draw.name;
    Layout layout;
    std::string error;
    if (!clean_effect_file(d.target, &d.stock) || crc32(d.stock.data(), d.stock.size()) != table_retail_crc(d.target))
      return {};
    if (s.article_joint) {
      d.article_joint = s.article_joint;
      d.layers.push_back({"Beam", 0});
    } else {
      if (!map_slots(d.target, d.stock, &layout, &error)) return {};
      using Names = std::map<std::string, std::string>;
      d.read_layers(layout, layout.slot_index(d.name), preview_data().at("names").value(d.target.substr(2, 2), Names{}));
    }
    if (d.layers.empty()) return {};
    for (size_t i = 0; i < s.slots.size(); ++i) {
      const auto& slot = s.slots[i];
      const auto& group = s.groups[slot.group];
      Swatch::Type type;
      if (slot.kind == values::Kind::ParticleColor && slot.width == 4) type = Swatch::Particle;
      else if (slot.kind != values::Kind::Rgba) continue;
      else if (slot.format != UINT8_MAX) type = Swatch::Vertex;
      else type = group.tev ? Swatch::Ink : Swatch::Material;
      const uint32_t rgb = slot.stock >> 8;
      auto layer = std::find_if(d.layers.begin(), d.layers.end(), [&](const Layer& l) {
        return type == Swatch::Particle ? l.begin <= slot.at && slot.at < l.end : l.model == group.model;
      });
      if (layer == d.layers.end()) return {};
      auto& colors = layer->colors;
      auto it = std::find_if(colors.begin(), colors.end(), [&](const Swatch& c) {
        return c.type == type && c.original == rgb;
      });
      if (it == colors.end()) {
        colors.push_back({type, rgb, rgb, {}});
        it = colors.end() - 1;
      }
      it->slots.push_back(i);
    }
    d.bytes = d.stock;
    return d;
  }
  return {};
}

bool ColorDraft::paint() {
  const auto& s = effect_schemas[schema];
  auto copy = stock;
  for (auto& layer : layers) {
    // Hold animated ink only on this model. Leave alpha curves running.
    const bool ink = std::any_of(layer.colors.begin(), layer.colors.end(), [](const Swatch& c) {
      return c.type == Swatch::Ink && c.rgb != c.original;
    });
    for (const auto& slot : s.slots) {
      if (s.groups[slot.group].model != layer.model || layer.model < 0) continue;
      if (layer.tint && slot.kind == values::Kind::TextureTint) {
        const auto pixels = tinted(s.groups[slot.group], layer.tint);
        std::copy(pixels.begin(), pixels.end(), copy.begin() + 0x20 + slot.at);
      } else if (ink && slot.kind == values::Kind::TevTrack && slot.stock % 4 != 3)
        write_value(copy.data() + 0x20 + slot.at, slot, 0);
      else if (layer.pass && slot.kind == values::Kind::JointPass)
        write_value(copy.data() + 0x20 + slot.at, slot, (0x10040000u << (layer.pass - 1)) & values::kJointPassMask);
    }
    for (auto& color : layer.colors) {
      if (color.rgb == color.original) continue;
      for (size_t i : color.slots) {
        const auto& slot = s.slots[i];
        auto* dest = copy.data() + 0x20 + slot.at;
        write_value(dest, slot, (color.rgb << 8) | (slot.stock & 255));
        color.rgb = read_value(dest, slot) >> 8;
      }
    }
  }
  values::Patch patch;
  if (copy != stock && !derive_effect_patch(target, name, stock, copy, &patch)) return false;
  changed = patch.count;
  bytes = std::move(copy);
  return true;
}

bool ColorDraft::common_bank(std::vector<uint8_t>& reply) {
  if (clean_effect_file("EfCoData.dat", &reply) && crc32(reply.data(), reply.size()) == 0xb747fb66) return true;
  reply.clear();
  return false;
}

// Match traces select the action and native callbacks. Resolve the actual
// animation spans through ftData.xC. No costume or animation bytes ship here.
bool ColorDraft::actor(const std::string& fighter, std::vector<uint8_t>& reply) const {
  const auto& data = preview_data();
  const auto& moves = data.at("moves");
  if (fighter.size() != 4) return false;
  const auto key = fighter.substr(2) + "/" + name;
  auto found = moves.find(key);
  // A shared file lists moves used only by the other fighter.
  if (found == moves.end()) {
    const auto& aliases = data.at("aliases");
    found = moves.find(aliases.value(key, ""));
    if (found == moves.end()) return false;
  }
  const auto& move = *found;
  std::vector<uint8_t> packet{move.at("frames").get<uint8_t>(), move.at("bank").get<uint8_t>(),
                              uint8_t(move.at("cast").size()), 0};
  const auto put = [&](uint32_t v) {
    for (int shift = 24; shift >= 0; shift -= 8) packet.push_back(uint8_t(v >> shift));
  };
  const auto add = [&](const uint8_t* p, size_t n) {
    put(uint32_t(n));
    packet.resize((packet.size() + 31) & ~size_t(31));
    packet.insert(packet.end(), p, p + n);
  };
  struct Stock { std::vector<uint8_t> pl, aj; size_t table; };
  std::vector<Stock> cast;
  for (const auto& member : move.at("cast")) {
    const auto code = member.get<std::string>();
    const auto& crc = data.at("stock").at(code);
    auto& f = cast.emplace_back();
    std::vector<uint8_t> mesh;
    const auto load = [&](int i, const char* ext, std::vector<uint8_t>& dest) {
      return clean_effect_file("Pl" + code + ext, &dest) && crc32(dest.data(), dest.size()) == crc.at(i).get<uint32_t>();
    };
    if (!load(0, ".dat", f.pl) || !load(1, "AJ.dat", f.aj) || !load(2, "Nr.dat", mesh)) return false;
    const auto p = f.pl.data();
    const auto root = be32(p + 32 + be32(p + 4) + 4 * be32(p + 8));
    f.table = 32 + be32(p + 32 + root + 12);
    add(mesh.data(), mesh.size());
  }
  // A fixed-width event stream follows the aligned archives. Values from
  // motion and attachment tracks are in thousandths of game units.
  std::map<std::pair<int,int>, int> clips;
  std::vector<std::array<int, 14>> events;
  // Run the visual subset of the stock action script against its animation
  // clock. Never dispatch hitboxes, sound, items or other match side effects.
  std::map<int, std::vector<int>> triggers;
  const auto& actions = move.at("actions");
  auto script = [&](const Stock& f, size_t at, size_t index) {
    static constexpr uint8_t words[] = {
      1,1,1,1,1,2,1,2,1,1,5,5,1,1,1,1,1,3,1,1,1,1,1,1,1,1,1,1,1,1,
      1,1,1,1,3,1,1,1,7,4,1,1,1,1,1,1,1,1,1,1,1,1,1,1,3,3,2,1,4};
    const auto& a = actions[index];
    const int start = a[0], first = a[3].get<int>() / 1000;
    if (index && a[2] == actions[index-1][2] && first > 0) return; // hit stop
    size_t end = index + 1;
    while (end < actions.size() && actions[end][2] == a[2] && actions[end][3] != 0) ++end;
    int until = end < actions.size() ? actions[end][0].get<int>() : packet[0];
    size_t pc = be32(f.pl.data() + at + 12), loop = 0, back = 0;
    int frame = 0, repeat = 0;
    for (int step = 0; pc && step < 512 && pc + 36 <= f.pl.size(); ++step) {
      auto p = f.pl.data() + 32 + pc;
      unsigned op = p[0] >> 2;
      if (!op || op >= std::size(words) || pc + 32 + 4 * words[op] > f.pl.size()) break;
      unsigned value = be32(p) & 0x3ffffff;
      pc += 4 * words[op];
      if (op == 1) frame += value;
      if (op == 2) frame = value;
      if (op == 3) { loop = pc; repeat = value; }
      if (op == 4 && --repeat > 0) pc = loop;
      if (op == 5) { back = pc; pc = be32(p + 4); }
      if (op == 6) { pc = back; back = 0; }
      if (op == 7) pc = be32(p + 4);
      if (op != 10) continue;
      int tick = start + std::max(0, frame - first);
      for (size_t j = index + 1; j < end && actions[j][0] <= tick; ++j)
        tick = actions[j][0].get<int>() + frame - actions[j][3].get<int>() / 1000;
      if (tick >= until) break;
      const int id = be16(p + 4);
      if (id >= 1146) triggers[id].push_back(tick);
      else if (id >= 1011 && id <= 1043)
        events.push_back({tick, 6, id, int(p[0] & 3) * 64 + (p[1] >> 2),
                          int16_t(be16(p + 8)), int16_t(be16(p + 10)), int16_t(be16(p + 12))});
    }
  };
  size_t action_index = 0;
  int kind = 0;
  for (auto track : {"actions", "path", "models", "emitters", "items", "updates"}) {
    for (const auto& row : move.at(track)) {
      std::array<int, 14> event{row.at(0).get<int>(), kind};
      for (size_t i = 1; i < row.size() && i < 13; ++i) event[i + 1] = row.at(i).get<int>();
      if (kind == 0) {
        const auto& f = cast.at(event[2]);
        auto [it, fresh] = clips.emplace(std::make_pair(event[2], event[3]), int(clips.size()));
        const size_t at = f.table + 24ull * event[3];
        if (at + 20 > f.pl.size()) return false;
        script(f, at, action_index++);
        event[5] = f.pl[at + 16] >> 7;  // TransN movement already applied by physics.
        if (fresh) {
          const auto off = be32(f.pl.data() + at + 4), len = be32(f.pl.data() + at + 8);
          if (!len || uint64_t(off) + len > f.aj.size()) return false;
          add(f.aj.data() + off, len);
        }
        event[3] = it->second;
      }
      if (kind == 2 && row[0] == -1) {
        auto& calls = triggers[row[13].get<int>()];
        if (calls.empty()) return false;
        event[0] = calls.front();
        calls.erase(calls.begin());
      }
      events.push_back(event);
    }
    ++kind;
  }
  packet[3] = uint8_t(clips.size());
  std::stable_sort(events.begin(), events.end(), [](auto& a, auto& b) { return a[0] != b[0] ? a[0] < b[0] : a[1] < b[1]; });
  for (const auto& e : events) for (int v : e) put(v);
  reply.swap(packet);
  return true;
}

bool ColorDraft::save(const std::string& fighter, unsigned player, std::string* message) const {
  values::Patch patch;
  uint32_t root;
  std::vector<EffectDrawPatch> draws;
  const auto parts = split_effect(target, "", stock, bytes, &root, &draws);
  if (parts.size() != 1 || parts[0].name != name || !parts[0].reason.empty() || draws.empty() ||
      !derive_effect_patch(target, name, stock, parts[0].bytes, &patch)) return false;
  const auto installed = assets();
  std::string title;
  unsigned n = 0;
  do {
    title = fighter + " " + name + " " + std::to_string(++n);
  } while (std::any_of(installed.begin(), installed.end(), [&](const auto& a) { return a.name == title; }));
  const auto saved = install_parts(title, parts, false);
  *message = saved.message;
  return saved.ok && set_effect_pick(target, name, player, saved.asset_id, message);
}
}  // namespace effect_slots

static bool read_effect_archive(const Zip& zip, std::vector<EffectFile>* files, std::string* error) {
  uint64_t total = 0;
  for (const auto& entry : zip.entries()) {
    if (entry.extension() != ".dat" && entry.extension() != ".usd") continue;
    if (files->size() == kMaxDatCandidates || entry.size > kMaxAssetBytes - total) {
      *error = "Too much effect data in this download.";
      return false;
    }
    EffectFile file{entry.name.substr(entry.name.find_last_of('/') + 1)};
    std::string defect;
    if (!zip.read(entry, &file.bytes, &defect)) file.bytes.clear();
    total += entry.size;
    files->push_back(std::move(file));
  }
  if (!files->empty()) return true;
  *error = "No effect files in this download.";
  return false;
}

bool read_effect_files(const std::string& path_text, std::vector<EffectFile>* files, std::string* error) {
  const auto path = fs::u8path(path_text);
  files->clear();
  if (dat_extension(path_filename_utf8(path))) {
    EffectFile file{path_filename_utf8(path)};
    if (!read_bounded(path, kMaxAssetBytes, &file.bytes, error)) return false;
    files->push_back(std::move(file));
    return true;
  }
  Zip zip;
  return open_zip(path, &zip, error) && read_effect_archive(zip, files, error);
}

std::vector<EffectDrawPart> peer_draw_parts(uint8_t fighter, std::vector<uint8_t> verified,
                                           std::vector<std::string> wanted) {
  constexpr auto limit = host::skins::kMaxSkinBytes;
  std::vector<EffectFile> dats;
  if (verified.size() >= 4 && std::memcmp(verified.data(), "PK\x03\x04", 4) == 0) {
    std::string error;
    Zip zip;
    if (!zip.open_memory(std::move(verified), {64, limit, limit, 250}, &error) ||
        !read_effect_archive(zip, &dats, &error)) {
      host::log("opponent effects: archive refused: %s", error.c_str());
      return {};
    }
  } else {
    dats.push_back({{}, std::move(verified)});
  }
  std::vector<EffectDrawPart> parts;
  for (const auto& dat : dats) {
    if (wanted.empty()) break;
    // Resolve the target from the verified DAT itself. Only the chosen
    // fighter's named, draw-only parts can be applied to the sender's slot.
    std::vector<std::string> roots;
    std::string target, who;
    if (!host::dat::structure_error(dat.bytes.data(), dat.bytes.size(), host::dat::Rules::Loader, &roots).empty() ||
        !download_target(roots, dat.name, &target, &who) || !effect_fighter_matches(fighter, target))
      continue;
    std::vector<uint8_t> clean;
    if (!clean_effect_file(target, &clean)) continue;
    for (const auto& part : downloaded_parts(target, who, clean, dat.bytes, roots.size() == 1 ? roots[0] : "", true)) {
      if (!part.reason.empty()) continue;
      const auto match = std::find(wanted.begin(), wanted.end(), sha256(part.bytes));
      if (match == wanted.end()) continue;
      AssetRecord asset;
      asset.info.target_path = target;
      asset.info.costume = part.name;
      EffectDrawPart draw{target, part.name, 0, uint32_t(clean.size()), {}};
      if (effect_draw_patches(asset, clean, part.bytes, &draw.root, &draw.patches))
        parts.push_back(std::move(draw));
      wanted.erase(match);
    }
  }
  return parts;
}

// An effect file as a catalog resource, checked now against the open disc by the checks every effect
// passes when it is served (judge_effect_dat: materialize_effect_dat_impl and the checker's own). When it
// is not taken, `verdict` says why (its reason a short plain sentence).
bool make_standalone_effect(const fs::path& source, const std::string& member, std::vector<uint8_t> bytes,
                            VaultResourcePlan* resource, EffectVerdict* verdict) {
  const std::string filename = path_filename_utf8(member.empty() ? source : fs::u8path(member));
  judge_effect_dat(filename, bytes, verdict);
  if (verdict->verdict != "works" && verdict->verdict != "works_after_restart") {
    host::log("cosmetics: effect file %s refused (%s): %s", filename.c_str(),
              verdict->verdict.empty() ? "not checked" : verdict->verdict.c_str(), verdict->detail.c_str());
    return false;
  }
  const std::string& target = verdict->target;
  const std::string& who = verdict->character;
  const std::string digest = verdict->sha256;
  if (digest.empty()) { verdict->verdict.clear(); verdict->reason = "The file could not be checked."; return false; }
  host::log("cosmetics: effect %s for %s (%s): %s", filename.c_str(), target.c_str(), who.c_str(), verdict->detail.c_str());
  resource->source_id = "standalone-effect:" + target + ":" + digest;
  resource->kind = "effect_visual";
  resource->target_path = target;
  resource->group = who;
  // Its move key (selection_key: "EfFxData.dat#effects"): one effect file per disc file at a time.
  resource->slot = "Effects";
  resource->display_name = path_filename_utf8(fs::u8path(filename).stem());
  if (resource->display_name.empty() || lower(resource->display_name + ".dat") == lower(target))
    resource->display_name = who + " effects";
  resource->source_member = member;
  resource->bytes = std::move(bytes);
  return true;
}

ImportResult import_effect(const std::string& path_text, bool select) {
  {
    std::lock_guard<std::mutex> lock(g_mutex);
    std::string readiness;
    if (!mutable_profile_locked(&readiness)) return {false, false, {}, readiness};
  }
  const fs::path path = fs::u8path(path_text);
  const std::string extension = lower(path.extension().string());
  VaultPlan plan;
  std::string error;
  EffectVerdict verdict;
  if (extension == ".dat" || extension == ".usd") {
    std::vector<uint8_t> bytes;
    VaultResourcePlan effect;
    if (!read_bounded(path, kMaxAssetBytes, &bytes, &error)) return {false, false, {}, error};
    if (!make_standalone_effect(path, {}, std::move(bytes), &effect, &verdict))
      return {false, false, {}, verdict.reason, verdict.verdict};
    plan.resources.push_back(std::move(effect));
  } else if (extension == ".zip") {
    // The site's export of an effects card: the file under its own name and "preview.<ext>", the mod's
    // first screenshot (kept as the effect's picture when it is a PNG). Every DAT in it must be an
    // effect the checks take: a zip goes in whole or not at all.
    Zip zip;
    if (!open_zip(path, &zip, &error)) return {false, false, {}, error};
    const std::vector<ZipEntry>& entries = zip.entries();
    const ZipEntry* picture = nullptr;
    uint32_t candidates = 0;
    for (const auto& entry : entries) {
      const std::string name = lower(path_filename_utf8(fs::u8path(entry.name)));
      if (lower(fs::u8path(entry.name).extension().string()) == ".png" &&
          (!picture || (name.rfind("preview.", 0) == 0 &&
                        lower(path_filename_utf8(fs::u8path(picture->name))).rfind("preview.", 0) != 0)))
        picture = &entry;
      if (!dat_extension(entry.name)) continue;
      if (++candidates > kMaxDatCandidates) return {false, false, {}, "Too many files in it."};
      std::vector<uint8_t> bytes;
      VaultResourcePlan effect;
      if (!zip.read(entry, &bytes, &error)) return {false, false, {}, error};
      if (!make_standalone_effect(path, entry.name, std::move(bytes), &effect, &verdict))
        return {false, false, {}, verdict.reason, verdict.verdict};
      plan.resources.push_back(std::move(effect));
    }
    if (plan.resources.empty()) return {false, false, {}, "No effect file in it.", "not_an_effect"};
    std::vector<uint8_t> preview;
    std::string preview_error;
    if (picture && zip.read(*picture, &preview, &preview_error) && png_companion(preview, &preview_error))
      for (auto& effect : plan.resources) effect.companions.push_back({"preview", picture->name, preview});
  } else {
    return {false, false, {}, "Not an effect file of this game.", "not_an_effect"};
  }
  plan.effect_records = plan.resources.size();
  std::lock_guard<std::mutex> lock(g_mutex);
  ImportResult result = install_vault_locked(path, std::move(plan), "standalone_effect", select);
  g_message = result.message;
  return result;
}

ImportResult set_effect_preview(const std::string& asset_id, const std::string& png_path) {
  ImportResult result;
  std::vector<uint8_t> png;
  std::string error;
  if (!read_bounded(fs::u8path(png_path), 16ull * 1024 * 1024, &png, &error)) { result.message = error; return result; }
  std::lock_guard<std::mutex> lock(g_mutex);
  if (!mutable_profile_locked(&error)) { result.message = error; return result; }
  auto asset = std::find_if(g_assets.begin(), g_assets.end(), [&](const AssetRecord& item) {
    return item.info.id == asset_id && item.info.kind == "effect_visual";
  });
  if (asset == g_assets.end()) { result.message = "That effect is not installed."; return result; }
  if (!png_companion(png, &error)) { result.message = error; return result; }
  const std::string digest = sha256(png);
  if (digest.empty()) { result.message = "The picture could not be hashed."; return result; }
  AssetRecord::Companion picture;
  picture.kind = "preview";
  picture.stored_path = (fs::path(L"assets") / fs::u8path(asset_id) / L"companions" /
                         fs::u8path(player_picture_file("preview", digest))).generic_u8string();
  picture.sha256 = digest;
  picture.source_member = path_filename_utf8(fs::u8path(png_path));
  const auto had = std::find_if(asset->companions.begin(), asset->companions.end(),
                                [](const AssetRecord::Companion& c) { return c.kind == "preview"; });
  if (had != asset->companions.end() && had->sha256 == digest) {
    result.ok = result.already_present = true; result.asset_id = asset_id; return result;
  }
  const std::string old_path = had != asset->companions.end() ? had->stored_path : std::string();
  if (!write_atomic(stored_asset_path(picture.stored_path), png.data(), png.size(), &error)) { result.message = error; return result; }
  const AssetRecord previous = *asset;
  asset->companions.erase(std::remove_if(asset->companions.begin(), asset->companions.end(),
      [](const AssetRecord::Companion& c) { return c.kind == "preview"; }), asset->companions.end());
  asset->companions.push_back(picture);
  // (a picture only the lists show: the served file and the profile are the same as before)
  if (!save_state_locked(&error)) {
    *asset = previous;
    DeleteFileW(stored_asset_path(picture.stored_path).c_str());
    result.message = error; return result;
  }
  if (!old_path.empty() && old_path != picture.stored_path) DeleteFileW(stored_asset_path(old_path).c_str());
  result.ok = true; result.asset_id = asset_id; result.message = "Picture of " + asset->info.name + " set.";
  return result;
}

bool enable_project_effects(std::string* error) {
  std::string local; if (!error) error = &local;
  std::lock_guard<std::mutex> lock(g_mutex);
  if (!mutable_profile_locked(error)) return false;

  // Select one validated variant for each move, then ensure the selected moves
  // compose without writing different values to the same clean-resource byte.
  std::map<std::string, bool> targets;
  std::map<std::string, bool> disc_targets;
  std::map<std::string, std::string> selections;
  std::map<std::string, std::string> failures;
  for (auto& asset : g_assets) {
    if (asset.info.kind != "effect_visual") continue;
    const std::string& target = asset.info.target_path;
    const std::string key = selection_key(asset);
    targets[key] = true;
    disc_targets[target] = true;
    if (selections.find(key) != selections.end()) continue;

    std::string validation_error;
    std::vector<uint8_t> candidate = load_runtime_asset_locked(asset, &validation_error);
    asset.info.available = !candidate.empty();
    if (asset.info.available) {
      std::vector<uint8_t> runtime;
      std::string classification;
      asset.info.available = materialize_effect_with_open_disc(
          target, candidate, &runtime, &classification, &validation_error);
      if (asset.info.available) {
        asset.info.availability_message = classification;
        selections[key] = asset.info.id;
        failures.erase(key);
        continue;
      }
    }
    asset.info.availability_message = validation_error;
    failures[key] = validation_error;
  }
  if (targets.empty()) {
    *error = "No project effects are installed.";
    return false;
  }
  if (selections.size() != targets.size()) {
    std::ostringstream message;
    message << "Project effects were not changed because no safe variant validated for ";
    bool first = true;
    for (const auto& target : targets) {
      if (selections.find(target.first) != selections.end()) continue;
      if (!first) message << ", ";
      first = false;
      message << target.first;
      auto reason = failures.find(target.first);
      if (reason != failures.end() && !reason->second.empty()) message << " (" << reason->second << ")";
    }
    *error = message.str();
    return false;
  }

  Profile previous = g_profile;
  for (auto it = g_profile.selections.begin(); it != g_profile.selections.end();) {
    if (it->first.find('#') != std::string::npos) it = g_profile.selections.erase(it);
    else ++it;
  }
  g_profile.effect_slots.clear();
  for (const auto& selection : selections)
    g_profile.selections[selection.first] = selection.second;
  for (const auto& target : disc_targets) {
    if (!compose_effects_with_open_disc_locked(target.first, g_profile, error)) {
      g_profile = std::move(previous);
      return false;
    }
  }
  g_profile.enabled = true;
  ++g_profile.generation;
  if (!save_profile_locked(error)) { g_profile = std::move(previous); return false; }
  g_message = std::to_string(selections.size()) +
              " project effect move slots selected; restart to apply them.";
  return true;
}

// An effect file whose particle programs are the disc's own, byte for byte: the bank the first word of its
// data table ("eff...DataTable") points to. The programs decide how many particles start and every random
// number they draw, from the game's own generator, which the match shares; the texture bank and the effect
// models only change what is drawn. So such a file changes nothing in the match, online or in a replay. A
// file without programs (the table's first word not a pointer) only matches another without.
bool effect_particles_same(const std::vector<uint8_t>& clean, const std::vector<uint8_t>& pack) {
  struct Bank { const uint8_t* at = nullptr; size_t size = 0; bool none = false; };
  auto bank = [](const std::vector<uint8_t>& b, Bank* out) {
    if (b.size() < 0x20) return false;
    const uint32_t data_size = be32(b.data() + 4), relocs = be32(b.data() + 8), roots = be32(b.data() + 12),
                   refs = be32(b.data() + 16);
    const uint64_t tables = 0x20ull + data_size, names = tables + 4ull * relocs + 8ull * (roots + (uint64_t)refs);
    if (names > b.size()) return false;
    const uint8_t* data = b.data() + 0x20;
    uint32_t root = UINT32_MAX;
    for (uint32_t i = 0; i < roots; ++i) {
      const uint8_t* entry = b.data() + tables + 4ull * relocs + 8ull * i;
      const uint64_t name = names + be32(entry + 4);
      if (name >= b.size()) return false;
      const char* text = (const char*)b.data() + name;
      const size_t length = strnlen(text, b.size() - name);
      if (length > 9 && std::memcmp(text + length - 9, "DataTable", 9) == 0) root = be32(entry);
    }
    if (root == UINT32_MAX || root + 8ull > data_size) return false;
    std::vector<uint32_t> starts{data_size, root};
    bool relocated = false;
    for (uint32_t i = 0; i < relocs; ++i) {
      const uint32_t at = be32(b.data() + tables + 4ull * i);
      if (at + 4ull > data_size) return false;
      starts.push_back(be32(data + at));
      relocated |= at == root;
    }
    if (!relocated) { out->none = true; return true; }
    const uint32_t programs = be32(data + root);
    std::sort(starts.begin(), starts.end());
    const auto next = std::upper_bound(starts.begin(), starts.end(), programs);
    const uint32_t end = next == starts.end() ? data_size : *next;
    if (programs >= data_size || end <= programs) return false;
    out->at = data + programs; out->size = end - programs;
    return true;
  };
  Bank a, b;
  if (!bank(clean, &a) || !bank(pack, &b)) return false;
  if (a.none || b.none) return a.none && b.none;
  return a.size == b.size && std::memcmp(a.at, b.at, a.size) == 0;
}

}  // namespace host::cosmetics
