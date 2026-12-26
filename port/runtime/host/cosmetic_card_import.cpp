// Card imports: what a download started from one Mods category may install (cosmetic_mods.h
// import_costume_card, import_stage_card). The general importer (cosmetic_import.cpp import_file)
// decides what a file is from its name and content; these take one kind only, named by the caller,
// and refuse the whole download when it holds anything else.
// SPDX-License-Identifier: GPL-2.0-or-later
#include "cosmetic_mods_internal.h"

namespace host::cosmetics {
namespace cosmetic_internal {
namespace {

// A card's download as an archive: the site's export of one card is a DAT or two, or a stage's files,
// a few pictures, and for a skin with a voice its fighter's sound bank.
constexpr host::archive::Limits kCardZipLimits{16, kMaxCardFileBytes, 3 * kMaxCardFileBytes, 250};

std::string site_sha256(const std::string& text) {
  if (text.size() != 64) return {};
  std::string out = lower(text);
  for (const char c : out)
    if (!((c >= '0' && c <= '9') || (c >= 'a' && c <= 'f'))) return {};
  return out;
}

bool is_zip(const std::vector<uint8_t>& bytes) {
  return bytes.size() >= 4 && std::memcmp(bytes.data(), "PK\x03\x04", 4) == 0;
}

// A name for the log: printable, short.
std::string log_name(const std::string& name) {
  std::string out;
  for (const char c : name.substr(0, 80)) out += (unsigned char)c < 0x20 || (unsigned char)c > 0x7E ? '?' : c;
  return out;
}

// What a file that was refused is, in a few words for the log.
std::string what_it_is(const std::string& name, const std::vector<uint8_t>& bytes) {
  const testing::DatInspection dat = inspect_costume_impl(bytes);
  if (dat.ok) return "a costume file for " + dat.character + " (" + dat.target_path + ")";
  VisualLayout layout;
  std::string ignored;
  if (parse_visual_layout(bytes, &layout, &ignored)) {
    if (std::find(layout.roots.begin(), layout.roots.end(), "map_head") != layout.roots.end()) return "a stage file";
    for (const auto& root : layout.roots)
      if (root.rfind("eff", 0) == 0) return "an effect file";
  }
  size_t kind = 0;
  const char* who = nullptr;
  if (pause_filename(name)) return "a pause screen file";
  if (fighter_sound_identity(name, &kind, &who)) return "a fighter's sound and animation file";
  return "a file that is no costume and no stage (" + (dat.error.empty() ? std::string("unknown") : dat.error) + ")";
}

struct CardFile {
  std::string member;                 // its name in the archive, "" for the download itself
  testing::DatInspection dat;
  std::vector<uint8_t> bytes;
};

CardImport refused(const std::string& message, const std::string& detail) {
  CardImport out;
  out.wrong_kind = true;
  out.result.message = message;
  out.detail = detail;
  host::log("card import: refused: %s", detail.c_str());
  return out;
}

// Two installed costumes recorded as each other's partner file (pair_costumes), saved with the catalog.
bool pair_locked(const std::string& a_id, const std::string& b_id, std::string* error, bool defer_save = false) {
  const auto find = [](const std::string& id) {
    return std::find_if(g_assets.begin(), g_assets.end(), [&](const AssetRecord& item) { return item.info.id == id; });
  };
  const auto a = find(a_id), b = find(b_id);
  if (a_id.empty() || a_id == b_id || a == g_assets.end() || b == g_assets.end() || a->info.kind != "character_costume" ||
      b->info.kind != "character_costume") {
    *error = "Those are not two installed costumes.";
    return false;
  }
  if (lower(costume_partner_slot(a->info.target_path)) != lower(b->info.target_path)) {
    *error = b->info.target_path + " is not the partner file of " + a->info.target_path + ".";
    return false;
  }
  if (a->info.partner_id == b_id && b->info.partner_id == a_id) return true;
  const std::vector<AssetRecord> before = g_assets;
  for (auto& other : g_assets)
    if (other.info.partner_id == a_id || other.info.partner_id == b_id) other.info.partner_id.clear();
  a->info.partner_id = b_id;
  b->info.partner_id = a_id;
  if (!defer_save && !save_catalog_locked(error)) { g_assets = before; return false; }
  host::log("cosmetics: %s (%s) and %s (%s) are one costume: each the other's partner file", a_id.c_str(),
            a->info.target_path.c_str(), b_id.c_str(), b->info.target_path.c_str());
  return true;
}

// Nana's slot for Popo's and Popo's for Nana's (the same place in each one's costume order).
constexpr const char* kPopo[] = {"PlPpNr.dat", "PlPpGr.dat", "PlPpOr.dat", "PlPpRe.dat"};
constexpr const char* kNana[] = {"PlNnNr.dat", "PlNnYe.dat", "PlNnAq.dat", "PlNnWh.dat"};

}  // namespace
}  // namespace cosmetic_internal

std::string costume_partner_slot(const std::string& target) {
  const std::string low = lower(target);
  for (size_t i = 0; i < std::size(kPopo); ++i) {
    if (low == lower(kPopo[i])) return kNana[i];
    if (low == lower(kNana[i])) return kPopo[i];
  }
  // Zelda and Sheik share their colors: the same color code in the other's file.
  if (low.size() == 10 && low.compare(0, 4, "plzd") == 0) return "PlSk" + target.substr(4);
  if (low.size() == 10 && low.compare(0, 4, "plsk") == 0) return "PlZd" + target.substr(4);
  return {};
}

bool pair_costumes(const std::string& skin_id, const std::string& partner_id, std::string* error) {
  std::string local;
  if (!error) error = &local;
  std::lock_guard<std::mutex> lock(g_mutex);
  if (!mutable_profile_locked(error)) return false;
  return pair_locked(skin_id, partner_id, error);
}

CardImport import_costume_card(const std::string& path_text, const CardCostume& expect,
                              const std::string& separate_partner) {
  CardImport out;
  {
    std::lock_guard<std::mutex> lock(g_mutex);
    if (!mutable_profile_locked(&out.result.message)) return out;
  }
  // (an empty hash: the site lists none, and the caller decided the card is installed all the same)
  const std::string want = site_sha256(expect.sha256);
  if (want.empty() && !expect.sha256.empty()) {
    out.result.message = "Not checked by SSBM Nucleus yet.";
    return out;
  }
  if (expect.fighter.size() != 4 || lower(expect.fighter).compare(0, 2, "pl") != 0)
    return refused("Its card names no fighter.", "the card names no fighter (\"" + log_name(expect.fighter) + "\")");
  const fs::path path = fs::u8path(path_text);
  std::error_code ec;
  const uint64_t size = fs::file_size(path, ec);
  std::vector<uint8_t> file;
  std::string error;
  if (ec || size > kMaxCardFileBytes || !read_bounded(path, kMaxCardFileBytes, &file, &error)) {
    out.too_large = !ec && size > kMaxCardFileBytes;
    out.result.message = out.too_large ? "The file is too large." : "The download could not be read.";
    host::log("card import: refused: %s", out.too_large ? "a costume download past the size limit of a card's file" : "the download could not be read");
    return out;
  }

  // What the download holds: one costume file, or an archive of costume files and pictures.
  std::vector<CardFile> dats;
  Zip zip;
  std::vector<ZipEntry> pictures;
  const ZipEntry* bank = nullptr;   // the skin's voice (docs/voice-mods.md), when the archive brings one
  const bool archive = is_zip(file);
  if (!archive) {
    CardFile one;
    one.dat = inspect_costume_impl(file);
    if (!one.dat.ok) return refused("Not a costume file.", "the download is " + what_it_is(path_filename_utf8(path), file));
    one.bytes = std::move(file);
    dats.push_back(std::move(one));
    if (!separate_partner.empty()) {
      CardFile other;
      const fs::path partner_path = fs::u8path(separate_partner);
      other.member = path_filename_utf8(partner_path);
      if (!read_bounded(partner_path, kMaxCardFileBytes, &other.bytes, &error))
        return refused("The partner file could not be read.", error);
      other.dat = inspect_costume_impl(other.bytes);
      if (!other.dat.ok) return refused("Not a costume file.", "the partner download is not a costume file");
      dats.push_back(std::move(other));
    }
  } else {
    if (!zip.open_memory(std::move(file), kCardZipLimits, &error))
      return refused("The download is damaged.", "the download is an archive this build does not unpack: " + error);
    for (const ZipEntry& entry : zip.entries()) {
      if (entry.folder()) continue;
      const std::string ext = entry.extension();
      if (ext == ".png") { pictures.push_back(entry); continue; }
      if (ext == ".ssm") {
        if (bank) return refused("Holds two sound banks.", "the download holds two sound banks, " + log_name(bank->name) + " and " + log_name(entry.name));
        bank = &entry;
        continue;
      }
      if (ext != ".dat" && ext != ".usd")
        return refused("Holds files that are no costume.", "the download holds " + log_name(entry.name) + ", which is no costume file, picture or sound bank");
      CardFile one;
      one.member = entry.name;
      if (!zip.read(entry, &one.bytes, &error)) return refused("The download is damaged.", log_name(entry.name) + ": " + error);
      one.dat = inspect_costume_impl(one.bytes);
      if (!one.dat.ok)
        return refused("Holds files that are no costume.", "the download holds " + log_name(entry.name) + ", " + what_it_is(entry.name, one.bytes));
      // (the same costume twice, as .dat and .usd with the same content, is one costume)
      const bool twice = std::any_of(dats.begin(), dats.end(), [&](const CardFile& other) {
        return lower(other.dat.target_path) == lower(one.dat.target_path) && other.bytes == one.bytes;
      });
      if (!twice) dats.push_back(std::move(one));
    }
    if (dats.empty()) return refused("No costume file in it.", "the download holds no costume file");
  }

  // The card's own file: a costume of the card's fighter. Which color is the file's own word (its
  // root symbols), not the card's: many posts publish one file under several colors' names, and it is
  // installed as the costume it is, as every import has always done.
  const std::string fighter = lower(expect.fighter);
  int own = -1;
  for (size_t i = 0; i < dats.size(); ++i) {
    if (lower(dats[i].dat.target_path).compare(0, 4, fighter) != 0) continue;
    if (own >= 0) return refused("Holds files that are no costume.", "the download holds two costume files for the card's fighter");
    own = (int)i;
  }
  if (own < 0) {
    const auto& first = dats.front().dat;
    return refused("A costume for another fighter.", "the download is a costume file for " + first.character + " (" +
                                                          first.target_path + "), the card is for " + expect.fighter);
  }
  // Besides it, only the partner file of a two-file fighter, for the same color. The partner
  // fighter's file for another color is not that (the site's export adds a post's first file of the
  // other climber when the post lists none for the color): it is left out, and only the card's own
  // file is installed. Any other costume refuses the download.
  const std::string partner_slot = lower(costume_partner_slot(dats[(size_t)own].dat.target_path));
  int partner = -1;
  for (size_t i = 0; i < dats.size(); ++i) {
    if ((int)i == own) continue;
    const std::string target = lower(dats[i].dat.target_path);
    if (!partner_slot.empty() && target == partner_slot && partner < 0) { partner = (int)i; continue; }
    if (!partner_slot.empty() && target != partner_slot && target.compare(0, 4, partner_slot, 0, 4) == 0 && out.partner_note.empty()) {
      out.partner_note = "the partner file in it is for another color (" + dats[i].dat.target_path + ")";
      host::log("card import: %s is not installed: not the partner file for %s", dats[i].dat.target_path.c_str(),
                dats[(size_t)own].dat.target_path.c_str());
      continue;
    }
    return refused("Holds files that are no costume.",
                   "the download also holds a costume file for " + dats[i].dat.character + " (" + dats[i].dat.target_path +
                       "), which is not the card's costume" + (partner_slot.empty() ? "" : " or its partner file"));
  }
  out.sha256 = sha256(dats[(size_t)own].bytes);
  if (!want.empty() && out.sha256 != want) {
    out.mismatch = true;
    out.result.message = "The file changed on the site. Try again.";
    host::log("card import: refused: the costume file's SHA-256 %s is not the one the site lists (%s)", out.sha256.c_str(), want.c_str());
    return out;
  }
  bool take_partner = partner >= 0;
  if (partner >= 0) {
    out.partner_sha256 = sha256(dats[(size_t)partner].bytes);
    const std::string listed = site_sha256(expect.partner_sha256);
    if (!listed.empty() ? out.partner_sha256 != listed : !expect.unlisted_partner) {
      take_partner = false;
      out.partner_note = !listed.empty() ? "its hash is not the one the site lists for it" : "the site lists no file for it";
      host::log("card import: the partner file %s is not installed: %s", dats[(size_t)partner].dat.target_path.c_str(),
                out.partner_note.c_str());
    }
  }

  if ((expect.require_partner || !separate_partner.empty()) && !take_partner)
    return refused("The partner costume was refused.", out.partner_note);

  // The voice: the bank is checked as a local import's, for the card's own costume. One that fails
  // is left out and the skin installed without it.
  std::vector<uint8_t> voice;
  if (bank) {
    VoiceCheck check;
    const char* brief = "sound bank damaged";
    if (bank->size > kMaxVoiceFileBytes) {
      brief = "sound bank too large";
      out.voice_detail = "it is " + std::to_string(bank->size / 1024) + " KB; a skin's sound bank file is at most " +
                         std::to_string(kMaxVoiceFileBytes / 1024) + " KB";
    } else if (!zip.read(*bank, &voice, &out.voice_detail) ||
               !check_voice(voice, bank->name, dats[(size_t)own].dat.target_path, &check, &out.voice_detail, &brief)) {
      voice.clear();
    }
    if (voice.empty()) {
      out.voice_note = brief;
      host::log("card import: the sound bank %s is not installed: %s", log_name(bank->name).c_str(), out.voice_detail.c_str());
    }
  }

  // The pictures: csp.png and stc.png for one costume; for two, each by the costume its name says.
  std::vector<VaultCompanionPlan> own_pictures, partner_pictures;
  for (const ZipEntry& entry : pictures) {
    VaultCompanionPlan picture;
    picture.source_member = entry.name;
    std::vector<VaultCompanionPlan>* mine = nullptr;
    const std::string name = lower(path_filename_utf8(fs::u8path(entry.name)));
    if (name == "screenshot_0.png" || name == "preview.png") {
      picture.kind = "preview";
      mine = &own_pictures;
      if (!zip.read(entry, &picture.bytes, &error) || !png_companion(picture.bytes, &error)) continue;
    } else if (dats.size() == 1) {
      if (companion_label(entry).empty()) continue;
      picture.kind = stock_picture_name(entry.name) ? "stock" : "csp";
      mine = &own_pictures;
    } else {
      // Each by the costume its name says: an extra color by the code m-ex gives it ("csp_PlPpBr.png",
      // which no slot has), else by the slot it plays in.
      const auto names_extra = [&](int i) {
        return i >= 0 && !dats[(size_t)i].dat.extra_colour.empty() &&
               picture_names_file(entry.name, costume_published_slot(dats[(size_t)i].dat));
      };
      std::string named, kind;
      if (names_extra(own)) {
        mine = &own_pictures;
      } else if (names_extra(partner)) {
        mine = &partner_pictures;
      } else {
        if (!portrait_slot_from_name_impl(entry.name, &named, &kind)) continue;
        if (lower(named) == lower(dats[(size_t)own].dat.target_path)) mine = &own_pictures;
        else if (partner >= 0 && lower(named) == partner_slot) mine = &partner_pictures;
        else continue;
      }
      picture.kind = mine && kind.empty() ? (stock_picture_name(entry.name) ? "stock" : "csp") : kind;
    }
    if (std::any_of(mine->begin(), mine->end(), [&](const VaultCompanionPlan& item) { return item.kind == picture.kind; })) continue;
    if (picture.bytes.empty() && (!zip.read(entry, &picture.bytes, &error) || !png_companion(picture.bytes, &error)))
      return refused("A picture in it is not a PNG.", log_name(entry.name) + ": " + error);
    mine->push_back(std::move(picture));
  }

  std::lock_guard<std::mutex> lock(g_mutex);
  const char* source_kind = archive ? "zip" : "dat";
  auto& first = dats[(size_t)own];
  if (!costume_install_fits_locked(out.sha256, first.dat.target_path, &out.result))
    return out;
  if (take_partner) {
    if (!costume_install_fits_locked(out.partner_sha256, dats[(size_t)partner].dat.target_path, &out.result))
      return out;
  } else if (expect.partner_card && !partner_slot.empty() &&
             !costume_install_fits_locked(site_sha256(expect.partner_sha256), costume_partner_slot(first.dat.target_path), &out.result)) {
    return out;
  }
  auto before = g_assets;
  auto profile = g_profile;
  auto own_result = install_asset_locked(path, source_kind, first.member, std::move(first.bytes), first.dat,
                                         std::move(own_pictures), true);
  ImportResult other;
  if (own_result.ok && take_partner) {
    auto& second = dats[(size_t)partner];
    other = install_asset_locked(path, source_kind, second.member, std::move(second.bytes), second.dat,
                                 std::move(partner_pictures), true);
  }
  const auto publish = [&] {
    if (!expect.mod_id || !expect.file_id) return save_catalog_locked(&error);
    std::vector<Origin> origins{{own_result.asset_id, expect.mod_id, expect.file_id, out.sha256, expect.archive_sha256}};
    if (take_partner && expect.partner_file_id)
      origins.push_back({other.asset_id, expect.mod_id, expect.partner_file_id, out.partner_sha256, expect.archive_sha256});
    return record_origins_locked(origins, &error, true);
  };
  if (!own_result.ok || (take_partner && (!other.ok || !pair_locked(own_result.asset_id, other.asset_id, &error, true))) ||
      !publish()) {
    // Only folders for newly staged entries belong to this transaction.
    for (const auto& asset : g_assets) {
      const auto existing = std::find_if(before.begin(), before.end(), [&](const AssetRecord& record) {
        return record.info.id == asset.info.id;
      });
      if (existing == before.end()) fs::remove_all(g_root / L"assets" / fs::u8path(asset.info.id), ec);
    }
    g_assets = std::move(before);
    g_profile = std::move(profile);
    out.result = !own_result.ok ? std::move(own_result) : take_partner && !other.ok ? std::move(other) : ImportResult{};
    if (!error.empty()) out.result.message = error;
  } else {
    out.result = std::move(own_result);
    if (take_partner) {
      out.result.already_present &= other.already_present;
      out.partner_asset_id = other.asset_id;
    }
    if (!voice.empty()) {
      const ImportResult attached = attach_voice_locked(out.result.asset_id, voice, bank->name);
      out.voice = attached.ok;
      if (attached.ok) out.result.message += " " + attached.message;
      else { out.voice_note = "bank could not be kept"; out.voice_detail = attached.message; }
    }
  }
  if (out.result.ok && std::atomic_load(&g_runtime)->initialized) out.result.message += " Restart to apply the staged profile safely.";
  g_message = out.result.message;
  return out;
}

#ifndef MU_STAGE_SKINS_DISABLED
namespace {
// The stage skins a card installs: one of the six legal stages, or one of Pokemon Stadium's four forms.
bool legal_stage_file(const std::string& target) {
  return is_pool_stage(target) || !stadium_form_file(target).empty();
}
}  // namespace

CardImport import_stage_card(const std::string& path_text, const std::string& site_hash, const std::string& target,
                             const std::vector<std::string>& stadium_forms, bool stadium_companion) {
  CardImport out;
  {
    std::lock_guard<std::mutex> lock(g_mutex);
    if (!mutable_profile_locked(&out.result.message)) return out;
  }
  // (an empty hash: the site lists none, and the caller decided the card is installed all the same)
  const std::string want = site_sha256(site_hash);
  if (want.empty() && !site_hash.empty()) {
    out.result.message = "Not checked by SSBM Nucleus yet.";
    return out;
  }
  const fs::path path = fs::u8path(path_text);
  std::error_code ec;
  const uint64_t size = fs::file_size(path, ec);
  std::vector<uint8_t> file;
  std::string error;
  if (ec || size > kMaxCardFileBytes || !read_bounded(path, kMaxCardFileBytes, &file, &error)) {
    out.too_large = !ec && size > kMaxCardFileBytes;
    out.result.message = out.too_large ? "The file is too large." : "The download could not be read.";
    host::log("card import: refused: %s", out.too_large ? "a stage download past the size limit of a card's file" : "the download could not be read");
    return out;
  }
  // The stage a file is for: the one the card names, else the one its own name gives.
  const auto stage_of = [&](const std::string& name, std::string* file_target) {
    std::string label;
    if (!target.empty() && stadium_form_file(name).empty()) { *file_target = target; return true; }
    return stage_dat_target(name, file_target, &label);
  };
  // One stage file, checked: a stage of this game (its map), for a legal stage, and no costume.
  const auto stage_resource = [&](const std::string& member, std::vector<uint8_t> bytes, const std::string& file_target,
                                  VaultResourcePlan* resource, std::string* why) {
    const std::string name = member.empty() ? path_filename_utf8(path) : member;
    if (inspect_costume_impl(bytes).ok) { *why = log_name(name) + " is " + what_it_is(name, bytes); return false; }
    if (!make_standalone_stage(path, member, std::move(bytes), resource, why, file_target)) {
      *why = log_name(name) + ": " + *why;
      return false;
    }
    return true;
  };

  VaultPlan plan;
  std::string base_target;
  if (!is_zip(file)) {
    const std::string name = path_filename_utf8(path);
    if (!stage_of(name, &base_target)) return refused("Cannot tell its stage.", log_name(name) + " names no stage, and its card names none");
    if (!legal_stage_file(base_target))
      return refused("Not a skin for a legal stage.", log_name(name) + " is for " + base_target + ", which is not one of the six legal stages");
    out.sha256 = sha256(file);
    VaultResourcePlan stage;
    if (!stage_resource({}, std::move(file), base_target, &stage, &error)) return refused("Not a stage skin file.", error);
    plan.resources.push_back(std::move(stage));
  } else {
    Zip zip;
    if (!zip.open_memory(std::move(file), kCardZipLimits, &error))
      return refused("The download is damaged.", "the download is an archive this build does not unpack: " + error);
    const ZipEntry* screenshot = nullptr;
    std::vector<std::pair<const ZipEntry*, std::string>> stages;   // (entry, its stage file)
    for (const ZipEntry& entry : zip.entries()) {
      if (entry.folder()) continue;
      const std::string ext = entry.extension();
      if (ext == ".png") {
        if (!screenshot || lower(entry.name).find("screenshot_0") != std::string::npos) screenshot = &entry;
        continue;
      }
      std::string file_target;
      if (ext != ".dat" && ext != ".usd")
        return refused("Holds files that are no stage skin.", "the download holds " + log_name(entry.name) + ", which is no stage file or picture");
      if (!stage_of(entry.name, &file_target) || !legal_stage_file(file_target))
        return refused("Holds files that are no stage skin.", "the download holds " + log_name(entry.name) + ", which is no file of a legal stage");
      if (stadium_form_file(file_target).empty()) {
        if (!base_target.empty()) return refused("Holds files that are no stage skin.", "the download holds two stages");
        base_target = file_target;
      }
      stages.emplace_back(&entry, file_target);
    }
    // (one of Pokemon Stadium's forms on its own is that form's card)
    if (base_target.empty() && stages.size() == 1) base_target = stages.front().second;
    if (base_target.empty()) return refused("No stage skin file in it.", "the download holds no stage's own file");
    if (lower(base_target) == "grps.dat" && stages.size() != 1 && stages.size() != 5)
      return refused("A Stadium look needs all four transformations or none.", "the download holds a partial Stadium set");
    for (const auto& [entry, file_target] : stages) {
      // Besides the stage itself, only Pokemon Stadium's forms, each once, with a Stadium skin.
      const bool form = !stadium_form_file(file_target).empty() && lower(file_target) != lower(base_target);
      if (form && lower(base_target) != "grps.dat")
        return refused("Holds files that are no stage skin.", "the download holds " + log_name(entry->name) + ", a Pokemon Stadium form, with a skin for " + base_target);
      if (std::count_if(stages.begin(), stages.end(), [&](const auto& other) { return lower(other.second) == lower(file_target); }) != 1)
        return refused("Holds files that are no stage skin.", "the download holds two files for " + file_target);
      std::vector<uint8_t> bytes;
      if (!zip.read(*entry, &bytes, &error)) return refused("The download is damaged.", log_name(entry->name) + ": " + error);
      if (!form) out.sha256 = sha256(bytes);
      VaultResourcePlan stage;
      if (!stage_resource(entry->name, std::move(bytes), file_target, &stage, &error)) return refused("Not a stage skin file.", error);
      plan.resources.push_back(std::move(stage));
    }
    if (screenshot) {
      std::vector<uint8_t> preview;
      if (zip.read(*screenshot, &preview, &error) && png_companion(preview, &error))
        for (auto& stage : plan.resources) stage.companions.push_back({"preview", screenshot->name, preview});
    }
  }
  if (!want.empty() && out.sha256 != want) {
    out.mismatch = true;
    out.result.message = "The file changed on the site. Try again.";
    host::log("card import: refused: the stage file's SHA-256 %s is not the one the site lists (%s)", out.sha256.c_str(), want.c_str());
    return out;
  }
  plan.stage_records = plan.resources.size();
  plan.stadium_forms = stadium_forms;
  plan.stadium_companion = stadium_companion;
  std::lock_guard<std::mutex> lock(g_mutex);
  out.result = install_vault_locked(path, std::move(plan), "standalone_stage");
  // (a stage pool's skin is in its pool from the next match: plan_stage_skin)
  if (out.result.ok && std::atomic_load(&g_runtime)->initialized && !pool_stage_of(base_target))
    out.result.message += " Restart to apply the staged profile safely.";
  g_message = out.result.message;
  return out;
}
#else
CardImport import_stage_card(const std::string&, const std::string&, const std::string&,
                             const std::vector<std::string>&, bool) {
  CardImport out;
  out.result.message = "Stage skins are unavailable in this build.";
  return out;
}
#endif

}  // namespace host::cosmetics
