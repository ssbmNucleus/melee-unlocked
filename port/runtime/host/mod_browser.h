// SSBM Nucleus HTTP client (`ssbmnucleus.net` HTTPS only, 30 req/min, off the game thread).
// Design inspired by GurekamDhillon's Nucleus browser (GPL-3.0). Site downloads route through
// SHA-256-checked `install_file`/`install_export` (never `import_file`); the legacy Y-button
// browser's `download()` is closed (`kOldBrowserInstalls = false`). See docs/guide/mods-and-files.md.
// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
#include <string>
#include <vector>

namespace host::cosmetics { struct EffectFile; }

namespace host::mod_browser {

enum Tab { kCostumes = 0, kStageSkins = 1, kFighters = 2, kTabCount = 3 };
enum Sort { kMostDownloaded = 0, kNewest = 1, kMostLiked = 2, kSortCount = 3 };
enum RowState { kNone = 0, kQueued = 1, kDownloading = 2, kInstalled = 3, kFailed = 4, kUnsupported = 5 };
enum Status { kLoading = 0, kReady = 1, kError = 2 };

// What the player asked to see. `fighter` is an index into fighters() (0: all of them) and only
// narrows the costumes; `search` is matched by the site against the posts' titles.
struct Query {
  int tab = kCostumes;
  int sort = kMostDownloaded;
  int fighter = 0;
  std::string search;
};

struct Row {
  int id = 0;
  std::string title, author;
  int downloads = 0;
  int state = kNone;
  std::string note;   // why a download failed, or what an installed mod is offered as
};

struct View {
  int status = kLoading;
  std::string message;   // the error, when status is kError
  int page = 0, pages = 0;
  bool has_next = false;
  std::vector<Row> rows;
};

constexpr int kRowsPerPage = 8;
constexpr int kMaxSearch = 24;
inline const char* credit() { return "Mods from SSBM Nucleus - ssbmnucleus.net"; }
// The fighter filter's choices, as the site names them: "" (all) first.
const std::vector<std::string>& fighters();

// The page the game shows: starts fetching it when it is not held yet (or is older than ten
// minutes), and answers with what is known now. Game thread; never blocks.
View view(const Query& query, int page);
// Queues one mod of the pages viewed so far for download and installation. False when the id is
// not one of them or is already queued. Game thread; never blocks.
// Closed since 0.1.2 (always false): this older browser's install had no site hash and no kind rule.
bool download(int id);
// Refuses everything while this is set: an online session keeps the cosmetic profile as it was.
void set_blocked(bool blocked);
// Where fighter plugins are kept: the folder the game library reads (mexft_plugins.c).
void set_fighters_folder(const std::string& folder);
// Whether a kept plugin file will load: signed by Nucleus, or approved by the player (app/plugin_gate.h).
// Installing never approves one; an unapproved plugin's row says it waits for approval. Unset: not asked.
void set_plugin_check(bool (*would_load)(const std::string& path));
// Legacy install notification (costume cards save their origin with the catalog): the asset a file became,
// the post's and the file's SSBM Nucleus ids and the SHA-256 of the downloaded file (or the member
// taken out of the zip). For an export, archive_sha256 holds the zip's SHA-256. Worker thread.
// Unset: not told.
void set_skin_installed(void (*installed)(const std::string& asset_id, int mod_id, int file_id, const std::string& downloaded_sha256,
                                          const std::string& archive_sha256));

// For opponents' skins online (host/skin_fetch.h). The API address this run uses, and one blocking
// GET of a file into `out_utf8` by the rules above: SSBM Nucleus and its subdomains over HTTPS (the
// test stand-in only in a run started by automation), redirects that leave them refused, at most
// `limit` bytes (`too_large` is set when the body ran past it; `status`, optional, gets the HTTP
// status when the site answered). Not refused by set_blocked: it changes nothing installed. Worker
// threads only.
std::string api_address();
bool get_file(const std::string& url, const std::string& out_utf8, uint64_t limit, std::string* error, bool* too_large = nullptr,
              int* status = nullptr, const std::string& expected_sha256 = {});
// How long a GET may wait for the answer's first byte (and each later read): a list page 20 s, a
// picture 12 s, a file 30 s; connecting 6 s. A GET the site did not answer in time, or could not be
// reached for, or whose connection dropped while the answer came, or answered 502/503/504/52x, is
// tried once more. Every attempt logs one line ("net: GET
// <host><path> -> <status, or the WinHTTP error code> ... in <seconds>"). Requests to the site's
// /api/ are kept to 30 a minute, and after a 429 none is sent until its Retry-After has passed.
enum Wait { kWaitList = 0, kWaitPicture = 1, kWaitFile = 2 };
struct NetResult {
  int status = 0;              // the HTTP status, 0 when none came
  unsigned long error = 0;     // the WinHTTP error code when none came
  bool timed_out = false;      // the site did not answer in time (twice)
  bool too_large = false;      // the response exceeded the requested size limit
  int retry_after = 0;         // a 429's wait, in seconds
};
// The same GET into memory (the in-game Mods menu's pages and pictures, host/mods_menu.h). `status`
// (optional) gets the HTTP status when the site answered. Worker threads only.
bool get_text(const std::string& url, std::string* body, uint64_t limit, std::string* error, int* status = nullptr,
              int wait = kWaitList, NetResult* net = nullptr);
// A picture's GET for the Mods menu's copies on disk (host/mods_menu.cpp), as get_text with kWaitPicture:
// `etag` (a copy's, may be empty) goes as If-None-Match; `*not_modified` is set when the site answered
// 304 (the copy stands, `body` stays empty); `*new_etag` is the answer's ETag (printable, at most 200
// characters, else empty). Every request of the run shares one WinHTTP session, so a host's connection
// is used again. Worker threads only.
bool get_picture(const std::string& url, const std::string& etag, std::string* body, uint64_t limit, std::string* error,
                 bool* not_modified, std::string* new_etag, NetResult* net = nullptr);

// Manage's lookup of an installed mod's listing, using a path relative to the API base.
// Uses a separate budget and sends at most one GET.
enum class PictureListing { Ready, Missing, Deferred, Failed };
PictureListing get_picture_listing(const std::string& path, std::string* body, uint64_t limit);

// The in-game Mods menu's install of one file of a post (one card): downloaded through the API's own
// download_url, imported by its category, and named after `title`. Costume cards save their origin
// as part of the install. The site's SHA-256 of the file (`expected_sha256`,
// 64 hex digits) is always enforced when the card has one: a download whose hash (or size, when
// `expected_size` >= 0) differs is not installed (`mismatch` set). A card the site lists no hash for:
// with require_site_hash() it is not installed and nothing is downloaded for it (`unlisted` set);
// without, it is installed with no comparison, as before, and one log line says so. An install never sends the view marker an opponent's skin is fetched with
// (skin_fetch.h download_view_address): an address whose query names a view is refused, so every
// install counts. Refused while set_blocked. Worker threads only.
struct Installed {
  bool ok = false, already = false, mismatch = false;
  bool unlisted = false;          // the site lists no SHA-256 for the card's file: nothing was downloaded
  bool wrong_kind = false;        // the download is not (only) what the card's category installs
  bool too_large = false;         // the download, or a file in it, is past the size limit
  bool slow = false;              // the site did not answer in time

  std::string asset_id, message;
  std::string partner_asset_id;   // install_export: the other half the export brought, when it did
  std::string partner_note;       // install_export: why the other half the export brought was not installed
  bool voice = false;             // install_export: the export's sound bank is the skin's voice now
  std::string voice_note;         // install_export: why the export's sound bank was left out, in a few words
  std::string verdict;            // an effect refused: its check's verdict (host::cosmetics::EffectVerdict)
  bool skin_limit = false;
};
// The rollout switch for "a file the site lists no SHA-256 for is refused", for the Mods menu's
// installs (install_file, install_export) and for opponents' skins (skin_fetch.h fetch_skin).
//   false  a card, or an opponent's file, the site lists NO hash for is taken as 0.1.1 took it (one
//          log line says the site lists none). Today most files on the site have no hash yet.
//   true   it is refused: nothing is installed or shown that the site lists no hash for.
// Either way a hash the site does list is always enforced: a download that differs from it is
// refused, and so is an opponent's file whose stated hash is not the listed one.
// The one line to flip, once the site gives every approved file a hash:
constexpr bool kRequireSiteHash = false;
bool require_site_hash();
void set_require_site_hash_for_test(bool required);   // tests run both values

// What a card installs: the kind of the Mods category it was started from, and nothing else. A
// download that is another kind of file, or brings other kinds with it, is refused whole (`wrong_kind`),
// whatever the release's category switches say: a Characters card installs a costume file of its
// fighter (host::cosmetics::import_costume_card), a Stages card a stage skin for a legal stage
// (import_stage_card). An effects card supplies verified DATs to its checklist.
struct CardKind {
  enum Kind { kCostume, kStageSkin, kEffect } kind = kCostume;
  // kCostume: the card's fighter as a costume file code ("PlFx"; the Ice Climbers "PlPp" for Popo's
  // card and "PlNn" for Nana's). Required: a card that names no fighter installs nothing.
  std::string fighter;
  // kStageSkin: `stage_file` (from the site's /cards: the disc file the card replaces, already checked
  // to be one of this game's stage slots) is the slot it goes to; else the slot is worked out from the
  // file's name and `stage` (stage_slot_for below).
  std::string stage, stage_file;
  std::vector<std::string> stadium_forms;   // GrPs1-4 asset IDs for a Stadium base card
  bool stadium_companion = false;
  std::vector<cosmetics::EffectFile>* effect_files = nullptr;  // inspect a verified download without installing
  // kCostume, install_export: the partner file's own card of the same post (Nana's for Popo's), when
  // the post lists one: its file id and the site's SHA-256 of it. A partner file the export brings
  // must then have that hash.
  int partner_file_id = 0;
  std::string partner_sha256;
  bool require_partner = false;
};
struct CostumeDownload {
  int file_id;
  std::string url, name, sha256;
  int64_t size;
};
Installed install_file(int mod_id, int file_id, const std::string& url, const std::string& file_name,
                       const std::string& title, const std::string& expected_sha256, int64_t expected_size,
                       const CardKind& kind, const CostumeDownload* partner = nullptr);
// The stage slot (disc file, "GrNLa.dat") a stage file goes to when its own name is not a disc file's:
// the disc name it starts with ("GrNLaWaffle.dat"), else the card's stage ("Final Destination") when it
// names one slot. Empty when neither does, or when the name is a disc file's own. Exposed for tests.
std::string stage_slot_for(const std::string& file_name, const std::string& stage);
// The same for a card with no download of its own (a file of a mod uploaded through the site: most
// mods since early 2026). Fetched as the site's "Add to Nucleus" button has the SSBM Nucleus desktop
// app fetch it (nucleus://import?url=...): the site's per-file export,
//   GET https://ssbmnucleus.net/api/posts/<mod_id>/export-nucleus/<file_id>
// (export_url below; `url` is the card's own export_url from the API, taken only when it is exactly
// that address, or empty), counted as a download of the mod: an install never sends the view parameter
// an opponent's skin is fetched with (skin_fetch.h kViewQuery; an address with it is refused here,
// as any other). It answers with a small zip of that
// card's DAT ("PlCaNrMod.dat"; a stage's "GrNBa.dat"), its portrait "csp.png" and stock icon
// "stc.png"; for the Ice Climbers both halves with "<code>_csp.png" and "<code>_stc.png" each; for a
// skin with a voice also its fighter's sound bank, one ".ssm" of any name (docs/voice-mods.md). At
// most 16 MB (host::cosmetics::kMaxCardFileBytes; an effects card's export 32 MB) and 16 files. The card's own
// DAT is the one of its slot (PlXxYy in `card_file_name`), else the only one; the hook is told its
// asset, the ids, the DAT and the export zip's SHA-256 (and the other half's, under
// `partner_file_id`, when there is one). `bundled` is set when the export brought the other half.
// The DAT in the export is the card's file renamed, so its SHA-256 must be the card's when the card
// has one (`expected_sha256`, 64 hex digits; a DAT that differs is not installed, `mismatch` set).
// A card with none: as install_file (require_site_hash()).
// The mod's whole zip is never read: the cards' files sit in it at paths of their own, often in
// nested zips. Refused while set_blocked. Worker threads only.
std::string export_url(int mod_id, int file_id);
// An effects export checks the listed DAT before returning the archive's DATs to the checklist.
Installed install_export(int mod_id, int file_id, const std::string& url, const std::string& card_file_name,
                         const std::string& title, const std::string& expected_sha256, const CardKind& kind,
                         bool* bundled = nullptr);

}  // namespace host::mod_browser
