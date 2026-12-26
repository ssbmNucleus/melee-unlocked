// In-game Mods menu host half (`MU_CMD_MOD_BROWSER` subs 8-14; game half: shim/mu_mods_menu.c,
// mu_mods_gallery.c). Fetches SSBM Nucleus listings/cards/pictures and runs installs/removes on
// separate background queues (PNG/JPEG <= 4 MB / 4096 px; SHA-256 verified per-file installs only).
// See docs/guide/mods-and-files.md and docs/guide/areas/mods-menu-core.md.
// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
#include <cstdint>
#include <string>
#include <utility>
#include <vector>

namespace host::mods_menu {

enum Status { kLoading = 0, kReady = 1, kError = 2 };
enum CardState { kNotInstalled = 0, kDownloading = 1, kInstalled = 2, kFailed = 3, kRemoving = 4, kRemoved = 5 };
constexpr int kPerPage = 100;

// Text the game's menu font draws: letters, digits, space and . , ' " : - (a Latin letter with a mark
// becomes the letter, curly quotes and dashes the plain ones; other characters become a space or are
// left out), at most `max` bytes. Exposed for tests.
std::string drawable(const std::string& text, size_t max);
// A picture as the game takes it: an HSD archive with one joint, "mu_mods_picture_joint", a square
// one unit tall (and as wide as the picture's shape) standing on its lower edge, textured with the
// RGBA8 pixels (`width` x `height`, multiples of 4). Exposed for tests.
std::vector<uint8_t> picture_archive(const std::vector<uint8_t>& gx_pixels, int width, int height);

// Game thread, never blocking. mode 0 Browse, 1 Manage; category 0 Characters, 1 Stages, 2 Effects
// (the site's type=effects: a fighter's effect files, listed by fighter as Characters is, installed
// through host::cosmetics::import_effect). `again`: the same list back from the search's name entry,
// its fighter, page and search kept.
void open(int mode, int category, bool again = false);
// 0 (none: a list has no page before), 1 Browse's next posts at the end of the list (or reading them
// again after a failure; false while they are on their way or when there are no more), 2 previous
// character, 3 next character, 4 try again, 5 open the pack of `row`, 6 back from a pack to the posts,
// 7 "Install all" of the pack shown, 9 the fighters' list (Browse Characters opens on it: "All
// fighters" and each fighter in the game's roster order): the fighter of `row`, 10 back to the
// fighters' list (on the fighter shown; a search ends). A pack's list and Manage are whole lists.
// Effects (mods_menu_effect_slots.cpp) answers 9 and 10 a level at a time: Browse, a fighter's moves
// ("Falcon Punch - Honduran Falcon Punch", "All effects - ..."), 9 on one its effects (each installed
// one that changes it, "Standard", "Get more": the fighter's posts as before), 9 on an effect uses it
// for that move; Manage, the fighters with effects installed and "All installed" (the cards, to remove),
// a fighter's moves, 9 on one its next effect. 10 is one level back.
bool change(int op, int row = -1);
// Browse's search (the game's name entry): the posts whose title or creator has `words` (the site's
// q), from the first page; "" ends it. The words are kept to what the menu font draws, at most 24.
// False when nothing changed.
bool search(const std::string& words);
// CMD_MOD_BROWSER replies (source_host_mods_menu.cpp documents the layouts).
void list(int first, int count, std::vector<uint8_t>& reply);
void detail(int row, std::vector<uint8_t>& reply);
void picture(int row, std::vector<uint8_t>& reply);
// A pack's row in the viewer: its post's words (detail) and its own picture, the post's first
// screenshot, else its first card's portrait (picture). 0xFF / not ready for a row that is not a pack.
void pack_detail(int row, std::vector<uint8_t>& reply);
void pack_picture(int row, std::vector<uint8_t>& reply);
// Where the list's cursor is (its row, on line `line` of the screen): the pictures of the rows on
// screen and of the next screen are fetched ahead of the viewer, that row's first.
void prefetch(int row, int line);
// A in the viewer: install (Browse) or remove (Manage) that row. `file_id` (0: not checked) is the card
// the viewer showed (detail's last field): a row that is another card now is refused. False when refused.
// An effect installed over moves another effect gives is held unused, its words naming what it would
// override ("This will override" and a line per effect); A on it then (after the game's own "Press A
// again") uses it.
bool action(int row, int file_id = 0);
void init_portrait_link();  // read and clear the launch credential before spawning child processes
void cancel_portrait_retake();
void portrait_retake(int row, int op, int index, const std::string& pose, std::vector<uint8_t>& reply);
void set_blocked(bool blocked);
// The fighters folder of this run (Browse and Manage Fighters install into it and list it; empty: none,
// and the category says fighters are off).
void set_fighters_folder(const std::string& folder_utf8);
// The disc files to publish again, once each: a slot a removal took a selected skin from (a costume
// slot or a stage), and an effect file an install or a removal changed. The game thread publishes them
// (host::cosmetics::republish_slot / republish_stage / republish_effect), so the next match has the
// change without a restart.
enum class FileKind { Costume, Stage, Effect };
std::vector<std::pair<std::string, FileKind>> take_republish();

// Tests (port/tests/mods_menu_fuzz_test.cpp): nothing goes to the network (no worker starts), and
// Browse's first page is read from a /mods reply `body` as if it had just been fetched. False when
// the body is not a list of posts (the page is then the error a bad reply gives).
void set_offline_for_test(bool offline);
bool load_browse_page_for_test(int category, int filter, const std::string& body);
// The next batch of the Browse list shown (the one change(1) asked for) as if the site had just
// answered `body`: appended to the list, as list() then shows it.
bool load_more_for_test(const std::string& body);
// A pack's own list as if /cards?mod_id=`mod_id` had just answered `body` (the list shown's category
// and fighter); the name a row's card would be installed under; whether its portrait (1) and stock icon
// (2) would be left out at install (another file's of its post).
bool load_pack_for_test(int mod_id, const std::string& body);
// The fighters' counts of `category` as if /cards/counts had just answered `status` with `body`; false
// when they are not a list of counts (the fighters' list then shows none).
bool load_counts_for_test(int category, int status, const std::string& body);
std::string install_name_for_test(int row);
// One card installed, or one installed costume removed, as A on its row does, on the calling thread
// (tests with a stand-in site): `post_json` is a post as /mods/{id} answers it ({"data": {...}}); its
// cards are read and paired as a list's are. For New Stages, pass a /cards item. The card `file_id` is
// installed. The answer is the row's result line ("Installed.", a failure's reason).
std::string install_for_test(int category, const std::string& post_json, int file_id);
// Manage's rows of `category` as "<asset>" or "<asset>+<partner asset>", by title.
std::vector<std::string> manage_rows_for_test(int category);
std::string remove_for_test(int category, const std::string& asset_id);
int withheld_for_test(int row);

}  // namespace host::mods_menu
