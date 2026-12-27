// Native cosmetic catalog, import, and file-aware disc overrides.
// SPDX-License-Identifier: GPL-2.0-or-later
#pragma once

#include "../hle/mu_effect_patch.h"

#include <cstdint>
#include <memory>
#include <set>
#include <string>
#include <utility>
#include <vector>

namespace host::cosmetics {

struct EffectDrawPatch {
  uint32_t offset, kind;
  std::vector<uint8_t> bytes;
};
struct EffectDrawPart {
  std::string target, name;
  uint32_t root = 0, retail_size = 0;
  std::vector<EffectDrawPatch> patches;
};
using EffectParts = std::vector<std::shared_ptr<const EffectDrawPart>>;
using PeerEffectLookup = std::shared_ptr<const EffectParts> (*)(int port);
// Prepare and transfer renderer bytes for one loaded retail DAT. The lookup
// is supplied only in online matches and returns ready peer choices without waiting.
void effect_draw_command(const uint8_t* request, size_t size, PeerEffectLookup peer, std::vector<uint8_t>& reply);
std::vector<EffectDrawPart> peer_draw_parts(uint8_t fighter, std::vector<uint8_t> verified,
                                           std::vector<std::string> wanted);
// Build the value schema from the disc before opening the netplay connection.
void prepare_effect_patches();
uint32_t effect_patch_schema_hash(const std::string& target);
bool effect_patch_slot(uint8_t part, uint32_t schema, const slippi::effect_patch::Entry& entry);
bool effect_patch_draw(uint8_t fighter, const slippi::effect_patch::Batch& batch, EffectParts* out);

#ifdef MU_STAGE_SKINS_DISABLED
constexpr bool kStageSkinsEnabled = false;
#else
constexpr bool kStageSkinsEnabled = true;
#endif

// The first importer intentionally accepts bounded, structurally validated resources. These caps
// are part of the file format contract, not merely UI advice.
constexpr uint64_t kMaxAssetBytes = 64ull * 1024 * 1024;
constexpr uint64_t kMaxArchiveBytes = 512ull * 1024 * 1024;
// A skin's sound bank as the site's export carries it and as an opponent's is fetched: a voice
// slot of samples (640 KiB, MU_VOICE_SAMPLE_BYTES) and 16 KiB for the header and sound table (the
// largest fighter bank's table, zs.ssm with 62 sounds, is under 9 KiB).
constexpr uint64_t kMaxVoiceFileBytes = 656ull << 10;
constexpr uint32_t kMaxArchiveEntries = 4096;

struct AssetInfo {
  std::string id;
  std::string name;
  std::string kind;              // character_costume, fighter_sound, stage_visual, effect_visual, or pause_screen
  std::string target_path;       // logical GALE01 FST path, e.g. PlFxGr.dat
  std::string character;
  std::string costume;
  std::string scope;             // effect move key; empty for costumes and stages
  std::string effect_part;       // named, separately validated Particles part
  std::string preview_path;      // validated imported PNG, when available
  // A costume's own portrait and stock icon (UTF-8 paths of validated PNGs), each empty when it has none.
  std::string csp_path, stock_path;
  bool retaken_portrait = false;
  std::string sha256;
  std::vector<std::string> roots;
  std::vector<std::string> dependencies;
  std::vector<std::string> unsupported_companions;
  bool available = true;
  std::string availability_message;
  bool selected = false;
  // What happens to this choice in online play, for the launch that is running. Filled only for a
  // choice that was applied at startup; online_message is empty otherwise. The message is short
  // enough for one status line: "61 joints match", "rest pose differs", "textures only".
  bool online_allowed = true;
  std::string online_message;
  std::string source_name;  // the file used to install this asset
  // A two-file fighter's costume: the installed costume that is its other file (Nana's for Popo's,
  // Sheik's for Zelda's, and the other way round), recorded when the two were installed together
  // (pair_costumes); empty when it has none.
  std::string partner_id;
  // The fighter sound bank this skin brings with it ("fox.ssm"), or empty; voice_source is the file
  // it was imported from. See docs/voice-mods.md.
  std::string voice;
  std::string voice_source;
};

// Pure helpers shared by the one-shot CLI and its window-free tests.
namespace cli {
inline std::string slot_key(const AssetInfo& asset) {
  return asset.target_path + (asset.scope.empty() ? "" : "#" + asset.scope);
}
inline bool known_slot(const std::vector<AssetInfo>& catalog, const std::string& slot) {
  for (const auto& asset : catalog) if (slot_key(asset) == slot) return true;
  return false;
}
inline std::string online_column(const std::string& kind, bool known, bool allowed,
                                 const std::string& reason) {
  if (kind != "character_costume") return {};
  if (!known) return " | online unknown (pass --iso)";
  if (allowed) return " | online ok";
  return " | online off: " + reason;
}
}  // namespace cli

struct ImportResult {
  bool ok = false;
  bool already_present = false;
  std::string asset_id;
  std::string message;
  std::string verdict;   // an effect refused: its check's verdict (EffectVerdict: "broken", "not_an_effect")
  bool skin_limit = false;
};

struct EffectOrigin {
  uint32_t mod = 0, file = 0;
  std::string sha256;  // the site's original DAT or archive, before extracting a part
};
struct EffectFile {
  std::string name;
  std::vector<uint8_t> bytes;
  EffectOrigin origin;
};
struct EffectPart {
  enum Component { Color = 1, Texture = 2, Model = 4 };
  std::string target, name, character, reason;
  std::vector<uint8_t> bytes;  // retail DAT with only this part changed, a fixed Shine image or compiled mesh batches
  unsigned components = 0;
  bool broken = false;
  EffectOrigin origin;
  std::string variant;  // pack label for alternatives to the same part
};
bool read_effect_files(const std::string& path, std::vector<EffectFile>* files, std::string* error);
std::vector<EffectPart> inspect_effect_parts(const EffectFile& file);
ImportResult install_effect_parts(const std::string& title, const std::vector<EffectPart>& parts);

// Index 0 is Everyone (ownerless archives). Indices 1 through 4 are controller ports.
// Online occupies the unused zero record of fighter files on disk. Keep
// player zero reserved for Everyone in the public API.
inline constexpr unsigned kEffectOnline = 5;
struct EffectPick {
  std::string color, texture, model;
  bool operator==(const EffectPick& b) const {
    return color == b.color && texture == b.texture && model == b.model;
  }
};
// Gallery samples use the same checked bytes and delivery routes as a match.
struct EffectSample {
  uint32_t rgb = 0x929bad;  // neutral for geometry without color
  bool shareable = false;
};
EffectSample effect_sample(const std::string& id, std::vector<uint8_t>* preview = nullptr);
bool effect_is_shared(const std::string& target);
EffectPick effect_pick(const std::string& target, const std::string& part, unsigned player);
bool set_effect_pick(const std::string& target, const std::string& part, unsigned player,
                     const std::string& asset_id, std::string* error = nullptr);

struct SessionProfile {
  uint64_t generation = 0;
  std::string fingerprint;
  uint32_t active_assets = 0;
  bool frozen = false;
};

struct CompanionOverride {
  std::string kind;         // csp or stock
  std::string target_path;  // costume slot whose native selector texture is replaced
  std::string path;         // validated absolute PNG path for this immutable launch
};

// Stores the catalog beside port-settings.ini and loads the current desired profile. Safe to call
// more than once. The running profile is not changed by configure/import/toggle operations.
void configure(const std::string& settings_path);

// DAT files, bounded single-costume ZIPs, and saved Nucleus vault ZIPs are supported. Vault
// character variants commit as one transaction; supported project stages/effects remain subject to
// their fail-closed runtime validation policies.
ImportResult import_file(const std::string& path);
// ---- a download started from one Mods category (the Mods menu's installs) ----
// import_file above decides what a file is from its name and content, so a download could install
// any kind it holds. A card of Characters installs a costume and a card of Stages a stage skin, and
// these take that kind only, whatever the download holds and whatever a release switch says:
//   import_costume_card  one costume file of the card's fighter, installed as the costume its own
//                        root symbols say (the color in a card's file name is not held against it:
//                        one file is often published under several colors' names); for a two-file
//                        fighter also the partner file for the same color (Nana's with Popo's,
//                        Sheik's with Zelda's and the other way round). As one .dat/.usd, or an
//                        archive of those and PNG pictures.
//   import_stage_card    a stage skin for one of the six legal stages (is_pool_stage); with a Pokemon
//                        Stadium skin also its forms (GrPs1 to GrPs4). As one .dat/.usd, or an archive
//                        of those and PNG pictures.
// A costume card's archive may also hold one fighter sound bank (.ssm, any name: the site's export
// of a skin with a voice): checked as a local import's (docs/voice-mods.md) and attached as the
// skin's voice. A bank that fails the check does not refuse the skin: the skin is installed without
// it, `voice_note` says why. Two banks refuse the download.
// Anything else in the download (a file of another kind, a costume of another fighter or color, a
// vault's metadata, a second sound bank, a menu, an effect or a fighter file, a stage that is not
// legal, any other file) refuses the whole download: `wrong_kind`, a short `result.message` for the
// menu and `detail` for the log. The file the card names must have the SHA-256 the site lists for it
// (`mismatch` otherwise; an empty hash means the site lists none and nothing is compared: whether such
// a card is installed at all is the caller's rule, mod_browser.h kRequireSiteHash), and no file may be
// larger than kMaxCardFileBytes (`too_large`).
// 16 MiB: the game itself loads no costume file past 16 MiB (shim/mu_port_costume.c), the largest
// skin on the site is 3.9 MB and the largest stage file seen 2.8 MB.
constexpr uint64_t kMaxCardFileBytes = 16ull << 20;
struct CardCostume {
  std::string sha256;    // the site's SHA-256 of the card's own file (64 hex digits), or empty: none listed
  std::string fighter;   // the card's fighter as a costume file code: "PlFx"; "PlPp" Popo, "PlNn" Nana
  // The partner file of a two-file fighter, when the download brings it: installed when its SHA-256
  // is `partner_sha256` (the site's, when the post lists that file on its own); with no listing of
  // its own, only when `unlisted_partner` allows it (it then came in the listed card's own package).
  std::string partner_sha256;
  bool unlisted_partner = false;
  bool require_partner = false; // a separate matching download is available if the export is incomplete
  bool partner_card = false;
  uint32_t mod_id = 0, file_id = 0, partner_file_id = 0;  // the site's cards, when this is a site install
  std::string archive_sha256;
};
struct CardImport {
  ImportResult result;             // the card's own file
  bool wrong_kind = false, mismatch = false, too_large = false;
  std::string detail;              // wrong_kind: what the download held, for the log
  std::string sha256;              // the SHA-256 of the card's own file as found in the download
  std::string partner_asset_id;    // the partner file, when it was installed too
  std::string partner_sha256;      // its SHA-256, when the download held one
  std::string partner_note;        // why a partner file in the download was not installed
  bool voice = false;              // the download's sound bank is the skin's voice now
  std::string voice_note;          // why the download's sound bank is not: a few words for the menu
  std::string voice_detail;        // and the whole reason, for the log
};
CardImport import_costume_card(const std::string& path, const CardCostume& expect,
                              const std::string& separate_partner = {});
// `target`: the stage file the card names ("GrNBa.dat"), or empty to take it from the file's own name.
// A Stadium base card can name four previously imported form cards, in GrPs1-4 order.
CardImport import_stage_card(const std::string& path, const std::string& sha256, const std::string& target,
                             const std::vector<std::string>& stadium_forms = {}, bool stadium_companion = false);
// The other costume file of a two-file fighter for the same color: Nana's for Popo's and Popo's for
// Nana's (the same place in each one's color order: PlPpGr.dat and PlNnYe.dat), Sheik's for Zelda's
// and Zelda's for Sheik's (the same color code). Empty for every other costume file.
std::string costume_partner_slot(const std::string& target_path);
// Records two installed costumes as one two-file costume, each the other's partner (AssetInfo
// partner_id; kept in the catalog): the select screen and a match then wear them together
// (partner_skin), and removing one from the Mods menu removes both. Only for two imports whose files
// are each other's partner slot (costume_partner_slot): anything else is refused, with *error. A
// costume paired before is unpaired from its old partner.
bool pair_costumes(const std::string& skin_id, const std::string& partner_id, std::string* error = nullptr);
struct StageSlot { std::string target_path, name; };
std::vector<StageSlot> stage_slots();
// A raw stage DAT with a custom filename: the user chooses which stage it replaces.
ImportResult import_stage_dat(const std::string& path, const std::string& target_path);
// A fighter's (or the common) effect file on its own: a loose DAT under any name, or the site's
// export zip of an effects card (the file plus "preview.png"). Its disc file comes from its roots
// (or its name); the effect checks the vault uses decide, and a refusal is one short plain sentence.
// It is installed as kind effect_visual and selected; while the game runs, the caller publishes its
// disc file again (republish_effect) so the next match loads it, with no restart.
// `select` false: installed only, a source of no slot until use_effect (the Mods menu asks first when
// it would take slots from other effects).
ImportResult import_effect(const std::string& path, bool select = true);
// An installed effect's picture for the lists (a PNG), replacing the one it had.
ImportResult set_effect_preview(const std::string& asset_id, const std::string& png_path);

// ---- an effect file's slots (effect_slots.h) ----
// A fighter's effect file the slot table covers (EfCaData.dat) is served slot by slot: each slot
// (Falcon Punch, Falcon Kick, ...) from one installed effect file or the disc's own, so effects that
// keep the disc file's layout combine. One laid out anew is served whole ("All effects"). Any other
// effect file is one choice per file, as before.
struct EffectSlot {
  std::string name;                   // "Falcon Punch"
  std::string source_id, source_name; // the effect it comes from; empty: the disc's own ("Standard")
  std::vector<std::string> choices;   // the installed effects that change it, newest first (ids)
};
struct EffectSlots {
  std::string target;                 // "EfCaData.dat"
  std::string whole_id, whole_name;   // an effect laid out anew served whole, else empty
  std::vector<EffectSlot> slots;      // the slots a player sees, in the table's order
  std::vector<std::string> effects;   // every installed effect of the file, newest first (ids)
};
// False when the table does not cover `target` or the disc's file cannot be read.
bool effect_slots_of(const std::string& target, EffectSlots* out, std::string* error = nullptr);
// What an installed effect changes (its slots; `whole` when laid out anew or not covered) and what
// using it would take from other effects: one entry per effect, with the slots it would lose.
struct EffectTaken { std::string asset_id, name; std::vector<std::string> slots; };
bool effect_takes(const std::string& asset_id, std::vector<std::string>* slots, bool* whole,
                  std::vector<EffectTaken>* taken, std::string* error = nullptr);
// ---- an effect mod checked (cosmetic_effect_check.cpp; --check-effect, --check-effects) ----
// What a mod's effect file does in this game, decided from its contents against the disc's own file by
// the checks every effect passes when it is served (materialize_effect_dat_impl) and those a mod's file
// failed by in the effects study (docs/guide/areas/effects.md), never by playing a match. import_effect
// takes the same verdict, so the Mods menu and the command line agree.
//   works                taken; the next match shows it (the Mods menu publishes its file again)
//   works_after_restart  taken, but its disc file is read only when the game starts (effect_file_live)
//   not_an_effect        no effect of this game: `really` says what it is ("a model swap of Peach's items")
//   broken               an effect file the game cannot use: `reason` says why
// Empty when it could not be checked: no game disc open, or the path cannot be read (`reason` says so).
struct EffectVerdict {
  std::string verdict, reason;        // reason: a few plain words for a player; empty when it works
  std::string really;                 // not_an_effect: what it is instead
  std::string detail;                 // the checks' own words
  std::string file;                   // the file judged ("Fox.zip/EfFxData.dat" for one in a zip)
  std::string target, character;      // its disc file ("EfCaData.dat") and whose effects ("Captain Falcon")
  std::vector<std::string> slots;     // the slots it changes (effect_slots.h); "All effects" for a file with no slot table
  bool whole = false;                 // served whole: laid out anew, or a file with no slot table
  std::vector<EffectTaken> overrides; // installed effects it would take slots from when used
  std::string sha256;
  uint64_t size = 0;
  std::vector<EffectVerdict> parts;   // a zip's or folder's effect files, each judged (the mod: the worst of them)
};
inline constexpr int kEffectChecksVersion = 1;   // in the JSON; a stored verdict of another version is stale
// A .dat/.usd, a .zip (the site's export of an effects card) or a folder of DATs, against the open disc;
// `overrides` against the installed catalog (configure).
EffectVerdict check_effect(const std::string& path);
std::string effect_verdict_json(const EffectVerdict& verdict);   // one line
// The verdicts a mod is not installed for.
inline bool effect_verdict_refuses(const std::string& verdict) { return verdict == "broken" || verdict == "not_an_effect"; }

// The effect becomes the source of every slot it changes (the whole file when laid out anew).
bool use_effect(const std::string& asset_id, std::string* error = nullptr);
// One slot from one installed effect that changes it, or the disc's own (asset_id empty).
bool set_effect_slot(const std::string& target, const std::string& slot, const std::string& asset_id,
                     std::string* error = nullptr);

// A portrait (the character select picture) or a stock icon for one costume slot, imported on its
// own with no costume file. It is a catalog entry of its own (kind character_portrait, target
// "<slot>#portrait"), switched on and off like any other choice, and it shows wherever the selected
// skin has no picture of its own. `slot` is the costume's disc file name ("PlFxGr.dat"); `kind` is
// "csp" for the portrait or "stock" for the stock icon.
ImportResult import_portrait(const std::string& png_path, const std::string& slot, const std::string& kind);
// ---- a skin's own portrait and stock icon, given to it after the import ----
// The rule the pictures follow: a selected skin that has its own picture shows it; the costume's
// added picture (the entry above) fills in only where the skin has none. These give one installed
// skin its own picture of that kind ("csp" or "stock"), replacing the one it had.
ImportResult set_skin_portrait(const std::string& skin_id, const std::string& png_path, const std::string& kind);
using PortraitInstall = std::pair<uint64_t, uint64_t>;  // the skin and its partner, if installed
PortraitInstall portrait_install(const std::string& skin_id, const std::string& model_hash);
// Save a rendered CSP for the same install the renderer read. Returns its new path.
std::string retake_skin_portrait(const std::string& skin_id, const std::string& model_hash,
                                PortraitInstall install, const std::vector<uint8_t>& png,
                                const std::string& pose);
// The same with the picture of another catalog entry: another skin's own, or a costume's added one.
// The bytes are copied, so removing the source later changes nothing.
bool set_skin_portrait_from(const std::string& skin_id, const std::string& source_asset_id,
                            const std::string& kind, std::string* error = nullptr);
// Takes the skin's own picture away: the costume's added picture, or the game's own, shows then.
bool clear_skin_portrait(const std::string& skin_id, const std::string& kind, std::string* error = nullptr,
                         bool keep_preview = false);
// Every other catalog entry of the same fighter that has a picture of that kind, for a picker.
struct PortraitChoice { std::string asset_id, label; };
std::vector<PortraitChoice> portrait_choices(const std::string& skin_id, const std::string& kind);
// Which picture of that kind shows while the skin is the selected one.
enum class PortraitSource { Standard, Own, Costume };
PortraitSource skin_portrait_source(const std::string& skin_id, const std::string& kind);
// ---- voice mods: a skin's own fighter sound bank (docs/voice-mods.md) ----
// Attaches a replacement sound bank (.ssm) to an installed skin, or replaces the one it has. The
// bank must be the skin's fighter's, with the same sounds as the game's bank (see the .cpp). The
// same checks run for a bank inside a mod zip (import_file), which calls this for its costume.
ImportResult import_voice(const std::string& ssm_path, const std::string& asset_id);
// Takes the bank away from a skin again.
bool remove_voice(const std::string& asset_id, std::string* error = nullptr);

struct VoicePack {
  int bank = -1;
  std::string sha256;
  std::shared_ptr<const std::vector<uint8_t>> bytes;
};
// The chosen skin's bank for the audio language, validated against the disc.
VoicePack costume_voice(const std::string& asset_id, bool japanese);
std::string costume_partner(const std::string& slot);
VoicePack peer_costume_voice(const std::vector<uint8_t>& bytes, const std::string& slot, const std::string& hash,
                            bool japanese);

// True while this game runs in lockstep with another (a Friends console session): no stage skin is
// served then (a saved pick or a random draw could differ between the
// two games), and both load the game's own stage file.
using LockstepProbe = bool (*)();
void set_lockstep_probe(LockstepProbe probe);
// Every costume slot of the retail game, in the game's own order, for a slot picker.
struct CostumeSlot { std::string target_path, character, costume; };
std::vector<CostumeSlot> costume_slots();

std::vector<AssetInfo> assets();
// Lightweight catalog snapshot for character select. Paths describe installed companions.
std::vector<AssetInfo> css_costumes(uint32_t* generation);
uint32_t catalog_generation();
// Status only: validates an installed skin against the open disc.
// Does not select assets, publish a runtime profile, or persist the comparison.
std::string online_status_column(const std::string& asset_id, bool compare_with_open_disc);
bool refresh_catalog(std::string* error = nullptr);
bool rename_asset(const std::string& asset_id, const std::string& display_name,
                  std::string* error = nullptr);
// Takes an installed (imported) skin out of the catalog and deletes its stored files. A slot that
// had it selected goes back to the standard choice; `freed_target` then names that slot, which the
// caller publishes again (republish_slot / republish_stage) so the change shows without a restart.
// Refused while an online session freezes the profile.
bool remove_asset(const std::string& asset_id, std::string* error = nullptr, std::string* freed_target = nullptr);
bool profile_enabled();
// Selects the first exact-ISO-validated project effect for every effect target in one profile
// transaction. Character and stage selections are preserved.
bool enable_project_effects(std::string* error = nullptr);
bool select_variant(const std::string& target_path, const std::string& asset_id,
                    std::string* error = nullptr);
bool disable_target(const std::string& target_path, std::string* error = nullptr);
bool restore_vanilla(std::string* error = nullptr);
std::string last_message();

// True when the desired on-disk profile differs from the immutable profile captured for this
// process. The settings UI uses this to say exactly when a restart is required.
bool pending_restart();
bool runtime_initialized();

// Validated companion PNGs belonging to the immutable profile captured by apply_to_fst(). Missing
// or changed files are omitted so the renderer naturally falls back to the vanilla texture.
std::vector<CompanionOverride> active_companions();
// Called after the vanilla FST has been copied into guest RAM. It resolves selected logical paths
// against that exact ISO, patches their FST lengths, and publishes an immutable read snapshot.
void apply_to_fst(uint8_t* fst, uint32_t fst_size);

// ---- character select L / R skin cycling (both engines) ----
// A skin picked on the character select screen is saved like a Mods tab choice and applied at once,
// with no restart: the slot's disc file is published again before the match opens it.

// The costume slot ("PlFxGr.dat") of a character select fighter number (0 Captain Falcon to 25
// Ganondorf) and a costume index in the game's order; empty when the game has no such costume. The
// Ice Climbers give Popo's slot.
std::string costume_slot_file(int css_character, int costume);
struct CostumeSlotAddress {
  int fighter = -1, costume = -1;
};
// The retail CSS ring and color for this file. Nana's companion files have no ring of their own.
CostumeSlotAddress costume_slot_address(const std::string& target);
// The game's own character select portrait of that fighter number and costume, from the disc's
// MnSlChr.usd, as RGBA rows from the top. Sheik shows Zelda's portrait (they share a cell). False
// when the disc has no such picture. Any thread; the file is read once.
bool standard_portrait(int css_character, int costume, std::vector<uint8_t>* rgba, int* width, int* height);
// The game's own stock icon of that fighter number and costume (the disc's HUD file), as RGBA rows from
// the top; false when the disc has none. Any thread; the file is read once.
bool standard_stock_icon(int css_character, int costume, std::vector<uint8_t>* rgba, int* width, int* height);
// Like select_variant for a costume slot, without the restart: an empty asset_id is the standard
// costume. Inside the online flow (between the games of a set too) a skin can be picked when its bones
// can be made the standard costume's (verdict online_allowed); the standard costume always can.
bool select_variant_live(const std::string& slot, const std::string& asset_id, std::string* error = nullptr);
// One step through the slot's choices: the standard costume, then each installed skin in catalog
// order. direction > 0 is the next one. Choices select_variant_live refuses are stepped over.
// `name` is short enough for a label ("Standard", "My skin", "Pack name (alt L)").
// The Ice Climbers are two costume files, and the character select names Popo's. When Popo's slot
// changes, Nana's follows where the same pack (and the same set of it) has a skin for her, and goes
// back to the standard costume when she wore the partner of Popo's previous skin and the new one
// has none. A pick of her own (another pack, an import) is left alone. partner_slot is her slot
// when it changed with this step (the caller publishes it again too), partner_previous_id what it
// held before ("" the standard costume).
struct LiveCycle {
  bool ok = false, changed = false;
  std::string asset_id, previous_id, name, message;
  std::string partner_slot, partner_previous_id;
};
LiveCycle cycle_slot_live(const std::string& slot, int direction);
struct CharacterCycle {
  LiveCycle pick;
  std::string target;
  int costume = -1;
};
// Offline: all of this fighter's native colors and installed skins, with their actual slot kept.
// allowed_costumes excludes colors occupied by another player of the same fighter. Online callers
// keep cycle_slot_live: their team/lock-in costume rules are unchanged.
CharacterCycle cycle_character_live(int character, int costume, int direction, uint32_t allowed_costumes = ~0u);
// ---- installed skins as costume slots (host/costume_slots.h) ----
// When enabled, installed costumes get their own character-select slots after the retail colors.
// Vanilla launches and replays leave these slots off.
void set_imports_as_costume_slots(bool on);
bool imports_as_costume_slots();
// Puts every costume slot whose saved choice is an installed costume back to the standard costume, so
// that costume is offered as a slot of its own instead of replacing its retail colour on every port.
// Once at startup, before apply_to_fst. How many slots changed; 0 and `error` when the profile is
// frozen or cannot be saved.
uint32_t release_imported_selections(std::string* error = nullptr);
// The installed costume that belongs with `skin_id` in `partner_target` (Nana's file for Popo's, or
// Sheik's for Zelda's): the one recorded as its partner (pair_costumes), else the same pack and set,
// or for a vault import the one the vault names as its pair. Empty when there is none.
std::string partner_skin(const std::string& skin_id, const std::string& partner_target);
// Publishes one costume slot again from the saved profile: the same work apply_to_fst does for it,
// on the table apply_to_fst patched at startup. The slot's entries get their new lengths and the
// read snapshot is swapped as a whole, so a reader sees the old file or the new one, never a mix.
// `files` lists the slot's disc files (the .dat and its English twin) as they are served now.
struct RepublishedFile {
  uint32_t fst_index = 0, vanilla_start = 0, length = 0;
  bool overridden = false, online_allowed = true;
  bool online_form = false;   // a costume served online in another form (has_online_form)
  std::string asset_id;
  // Which bytes, where one asset id can serve different ones: an effect file is composed of every
  // effect picked for it, named after the first. Empty for the rest. (The caller's entry key.)
  std::string content;
};
struct RepublishResult {
  bool ok = false;
  std::string message;
  std::vector<RepublishedFile> files;
};
RepublishResult republish_slot(uint8_t* fst, uint32_t fst_size, const std::string& slot);
// ---- stage select skin cycling (both engines) ----
// The same two steps for a stage file ("GrSt.dat", with or without a leading slash): one step
// through the standard stage and the stage skins installed for that file, saved like a Mods tab
// choice, then the file published again. Online too, between games (the player's own screen only).
LiveCycle cycle_stage_live(const std::string& stage_file, int direction);
RepublishResult republish_stage(uint8_t* fst, uint32_t fst_size, const std::string& stage_file);
// ---- effect files (the Mods menu's Particles) ----
// One effect file ("EfCaData.dat", "PlFx.dat") published again from the saved profile, the same work
// apply_to_fst does for it: every effect picked for that file composed over the disc's, or the
// disc's own file when none is. An effect installed or removed while the game runs is then what the
// next match loads (the caller gives the file a new entry number, so no copy the game preloaded
// under the old one is used). Not a costume slot or a stage: "That is not an effect file."
RepublishResult republish_effect(uint8_t* fst, uint32_t fst_size, const std::string& effect_file);
// Default off. Takes effect at the next match; saved fixed choices are preserved.
bool random_stage_skins();
bool set_random_stage_skins(bool enabled, std::string* error = nullptr);
// Called once before match DVD preload, with a host-owned monotonically increasing token.
// Repeated calls with that token retain the same choice, including during rollback.
RepublishResult plan_stage_skin(uint8_t* fst, uint32_t fst_size, const std::string& stage_file,
                               uint64_t match_token);
// ---- stage pools: the six legal stages (cosmetic_stage_pools.cpp) ----
// Yoshi's Story, Fountain of Dreams, Pokemon Stadium, Battlefield, Final Destination and Dream Land each
// have a pool: the standard stage (unless the player switched it off) and every stage skin installed for
// that stage (a mod disc's skins keep their own rules). plan_stage_skin picks one member at random for
// every match on the stage, with the host's own random source (never the game's), and an install joins
// its pool at once, with no restart. The game normally serves the installed skin online and in replays.
// Other stages keep their fixed selection or random setting while Vanilla is on. A Stadium skin may
// bring all four transformations (GrPs1-4: Fire, Grass, Water, Rock), served with it; never fewer.
struct StagePoolMember {
  std::string asset_id, name;
  bool enabled = true;
  std::vector<std::string> forms;   // Pokemon Stadium: its four transformations' assets, in order; else empty
  std::string refusal;             // shown in Manage when the match cannot serve the look
};
struct StagePool {
  std::string target_path, name;    // "GrNBa.dat", "Battlefield"
  bool vanilla_on = true;           // the standard stage is in the pool
  std::vector<StagePoolMember> skins;
};
// The six pools in stage-select order, followed by other slots with installed looks.
std::vector<StagePool> stage_pools(bool menu_poll = false);
std::string stage_pool_refusal(const std::string& asset_id);
// Whether `stage_file` ("GrNBa.dat", "/GrPs", any case) is one of the six.
bool is_pool_stage(const std::string& stage_file);
// The standard stage in or out of a stage's pool; used from the next match.
bool set_pool_vanilla(const std::string& target_path, bool on, std::string* error = nullptr);
// Exclude or restore an installed look, keeping at least one look enabled in the pool.
bool set_stage_skin_enabled(const std::string& asset_id, bool enabled, std::string* error = nullptr);
int stadium_form_index(const std::string& path);
bool stage_fits_load_buffer(const std::string& path, size_t size);
bool stage_gameplay_matches(const std::vector<uint8_t>& clean, const std::vector<uint8_t>& candidate,
                            std::string* detail);
// Used when gameplay must match the original: a skin that matches can be used as is, otherwise its
// gameplay values are restored or its meshes are drawn over the original stage (stage_graft.h).
// `online` gets the changed bytes, or is left empty when the skin itself matches (may be null);
// false when neither form is safe.
bool stage_online_form(const std::vector<uint8_t>& clean, const std::vector<uint8_t>& skin,
                       std::vector<uint8_t>* online, std::string* detail, const std::string& stage_file = "");
// A stage file in place of the original (an installed skin, a mod pack's or a loose overlay file)
// with no model for a piece the original has, or a shorter list of pieces: `served` gets it with the
// original's model put back for each, marked not drawn (stage_graft.h restore_missing_models), and
// `undrawn` those pieces. `served` stays empty when nothing is missing. False when the file cannot be
// read or the pieces cannot be put back; `detail` says why, or what was put back.
bool stage_skin_missing_models(const std::vector<uint8_t>& clean, const std::vector<uint8_t>& skin,
                               std::vector<uint8_t>* served, std::string* detail,
                               std::set<uint32_t>* undrawn = nullptr);
// The skin serving this disc file now, or empty for the disc's own file.
std::string applied_asset(uint32_t vanilla_file_start);

enum class OverrideRead { NotOverridden, Success, Failed };
// Handles a file-relative read. The final aligned DVD read may extend up to 31 bytes past the
// logical asset length; that padding is zeroed. Arbitrary out-of-range reads fail closed.
OverrideRead read(uint32_t vanilla_file_start, uint32_t file_offset, void* dst, uint32_t size);
// A skin whose online form differs from what is served offline (a costume with the standard rest pose,
// or a stage skin under the strict rule). Such a file gets a second entry for online play, so a
// copy the game cached offline under the first entry's number is never used online.
bool has_online_form(uint32_t vanilla_file_start);
// The same read as read(), always of the file's online form (the second entry's reads).
OverrideRead read_online_form(uint32_t vanilla_file_start, uint32_t file_offset, void* dst, uint32_t size);

// Integration hook for the practice/matchmaking branch. The runtime asset snapshot is already
// immutable for the entire process; these calls additionally expose queue/match freeze state to
// diagnostics without coupling this module to matchmaking internals.
void freeze_for_online_session();
void thaw_after_online_session();
SessionProfile session_profile();
// The online rule also applies whenever this probe says the game is in its online flow (the online
// menus and character select come before any search, and the character select already loads the
// fighter files). Each engine installs its own: the game's current mode is Slippi's online mode.
using OnlineProbe = bool (*)();
void set_online_probe(OnlineProbe probe);
// Frozen for a search or match, or inside the online flow.
bool online_active();
// False when this disc file has an override that is not used online (a costume skin that
// costume_online_form refuses).
bool online_allowed(uint32_t vanilla_file_start);
// How many applied costumes show the standard costume online (each costume counts once, also when
// two disc files serve it). *stages gets the same count for stage choices.
uint32_t swapped_online_count(uint32_t* stages = nullptr);

// Online rule for costumes: the _Share_joint skeleton equals the standard costume's (same joints,
// same hierarchy, same rest pose; see the .cpp). On success *detail says how many joints matched;
// on failure it says what differs.
bool costume_skeleton_matches(const std::vector<uint8_t>& clean, const std::vector<uint8_t>& candidate,
                              std::string* detail);
// The rule a costume skin in a disc slot (a mod disc, a pack, an L / R pick) plays online by: the
// standard costume's rest pose copied onto every joint (*fixed, may be null), and refused for anything
// else the peer rule compares (costume_served_form.h peer_skin_policy): the tree's shape and joint count,
// the non-visual joint flags, a constraint, a joint's class name, a joint root the standard file does not
// have, and a mesh skinned to a bone with no bind matrix. Refused: the disc's own costume online.
bool costume_online_form(const std::vector<uint8_t>& clean, const std::vector<uint8_t>& candidate,
                         std::vector<uint8_t>* fixed, std::string* detail);
// Whether the game can draw the costume at all: false when a blended (envelope) mesh names a joint
// that has no inverse bind matrix, which stops the game on any machine. *detail names the bone.
bool costume_draw_safe(const std::vector<uint8_t>& candidate, std::string* detail);
// The same for a stage file (its map_head models).
bool stage_draw_safe(const std::vector<uint8_t>& candidate, std::string* detail);
// The same verdict in a few words for a status line: "rest pose differs", "61 joints match".
std::string online_reason_short(const std::string& detail);

// A catalog costume's file as the game would load it, and where its drawn picture is kept (the
// costume slots and opponents' skins). False for anything that is not an available costume.
// *extra_colour (when given): the color the file was made for when it is an extra color ("Yx"; the
// bytes are then its Default slot's, testing::inspect_costume), else "".
bool costume_file(const std::string& asset_id, std::vector<uint8_t>* bytes, std::string* thumbnail_path,
                  bool* read_failed = nullptr, std::string* extra_colour = nullptr, std::string* problem = nullptr);
std::string costume_thumbnail_path(const std::string& asset_id);
// The extra color an installed costume was made for ("Yx": its roots, as published, name a color its
// fighter has no file for, and its target is that fighter's Default slot), else "". An extra color
// plays in its Default slot only (owner, 2026-11-30): never in a Teams color or any other recolor.
std::string costume_extra_colour(const AssetInfo& asset);

// A costume's root symbols renamed from one color of its fighter to another: Ply<Fighter>5K<from>_...
// to Ply<Fighter>5K<to>_..., and Jigglypuff's hats Ply<Fighter><from>Hat_.... Both colors are taken
// literally: "" is the Default color, whose symbols have no code. Only the string table is written again, every symbol from its checked
// text in the same order; the data block, the relocations and the root records' offsets keep their
// bytes. The one rename every costume gets on its way to another slot: the served form's (step 3) and
// an extra color's (below). False, with *error, for a file whose tables do not hold together.
bool rename_costume_colour(const std::vector<uint8_t>& bytes, const std::string& fighter, const std::string& from,
                           const std::string& to, std::vector<uint8_t>* out, std::string* error);

namespace testing {
struct DatInspection {
  bool ok = false;
  std::string error;
  std::string target_path;
  std::string character;
  std::string costume;
  std::vector<std::string> roots;
  // inspect_costume only: the color the file was made for when its fighter has no such costume file
  // ("Yx", an m-ex extra color; "Bk" for a Fox), the target then the fighter's Default slot. Empty for
  // a file whose roots name the target themselves.
  std::string extra_colour;
};
// The retail costume slot a file's roots name (Ply<Fighter>5K<color>_Share_joint), exactly one.
DatInspection inspect_dat(const std::vector<uint8_t>& bytes);
// inspect_dat, and else a costume made for a color its fighter does not have (m-ex's extra colors,
// PlyFalco5KYx_Share_joint; or a color code another fighter has, a Fox "Bk"): its only root ending in
// _Share_joint (any other refuses it) is Ply<Fighter>5K<Cc>_Share_joint, a color that fighter has no file for, and renamed
// to that fighter's Default color (rename_costume_colour) the file is exactly the Default slot. Such a
// skin plays over the Default costume (owner, 2026-11-30): installed with "PlFcNr.dat" as its target,
// extra_colour "Yx", and handed to the game with its roots renamed (`renamed`, when given: the file as
// that slot names it; for any other file, untouched). The catalog keeps the file itself, as published.
DatInspection inspect_costume(const std::vector<uint8_t>& bytes, std::vector<uint8_t>* renamed = nullptr);
}  // namespace testing
// The costume a file is as published: its target ("PlFcNr.dat"), or for an extra color the name m-ex
// gives it ("PlFcYx.dat", which no retail slot has). Two files of one archive are one costume only when
// this is the same; each still plays in its target.
std::string costume_published_slot(const testing::DatInspection& dat);
namespace testing {
bool visual_dat_only(const std::vector<uint8_t>& clean, const std::vector<uint8_t>& candidate,
                     std::string* error);
// Check whether the original particle programs are preserved.
bool effect_particles_same(const std::vector<uint8_t>& clean, const std::vector<uint8_t>& pack);
bool costume_structure_safe(const std::vector<uint8_t>& bytes, const std::vector<uint8_t>* standard, std::string* why);
bool stage_structure_safe(const std::vector<uint8_t>& bytes, std::string* why);
bool parse_bank(const std::vector<uint8_t>& bytes, std::string* error);
// The public costume_skeleton_matches, kept under its old name for the tests.
bool costume_skeleton_matches(const std::vector<uint8_t>& clean, const std::vector<uint8_t>& candidate,
                              std::string* error);
bool materialize_effect_dat(const std::string& target_path,
                            const std::vector<uint8_t>& clean,
                            const std::vector<uint8_t>& candidate,
                            std::vector<uint8_t>* runtime,
                            std::string* classification,
                            std::string* error);
// The costume slot and kind ("csp" or "stock") a picture's file name identifies: the costume's
// file code ("PlFxGr stock.png") or a fighter and a color ("Fox Green.png"). False when the name
// does not identify exactly one costume.
bool portrait_slot_from_name(const std::string& name, std::string* slot, std::string* kind);
// Validates ZIP central-directory structure, paths, flags, methods, and resource sizes without
// extracting. Returned entries use '/' separators exactly as the archive records them.
bool inspect_zip(const std::string& path, std::vector<std::string>* entries, std::string* error);
// The fighter bank a sound bank file is ("fox.ssm") and which of the game's two it fits ("English"
// or "Japanese"), from its own header. False, with the reason, for anything the importer refuses.
// `stock_sounds`: how many of its sounds lie outside its samples and keep the game's own sound.
bool inspect_bank(const std::vector<uint8_t>& bytes, std::string* bank, std::string* language, std::string* error,
                  uint32_t* stock_sounds = nullptr);
// Merge only audio fields from a fighter animation archive into its clean equivalent.
bool merge_fighter_sounds(const std::vector<uint8_t>& clean, const std::vector<uint8_t>& mod,
                          size_t fighter_kind, std::vector<uint8_t>* merged, std::string* error);
}

}  // namespace host::cosmetics
