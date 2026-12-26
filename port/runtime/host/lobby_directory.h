// Doubles lobbies host half (`MU_CMD_LOBBY` 0xC9 and Gallery `0xC5` subs 9-14 while open;
// docs/guide/areas/doubles-lobbies.md). Talks to `https://ssbmnucleus.net` (dev override
// `MELEE_TEST_LOBBY_API=http://127.0.0.1:<port>[/<path>]`) on a worker thread; never sends play keys,
// UIDs, or connect codes and never logs owner/join tokens.
// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

namespace host::lobby_directory {

// The player's side of a lobby, read on the game thread when it is needed.
struct Identity {
  std::string name;     // host_name_from()
  std::string build;    // gameplay identity
  std::string client;   // client_string()
};
using IdentitySource = Identity (*)();

// The Slippi display name as the directory takes it: letters, digits, spaces and . _ ! ? -, 1 to 15
// characters, no space at either end and no two in a row. "Player" when nothing is left, or when the
// name is the connect code (a player with no display name: the code is never sent).
std::string host_name_from(const std::string& display_name, const std::string& connect_code);
// "retail" for the retail game, else the first 16 hex digits of the mod content's id in lower case;
// empty when that id is not hex.
// "<wire name>/<version>", the version as x.y.z (0.0.0 when it is not one).
std::string client_string(const char* wire_name, const char* version);

// The player's setting ("doubleslobbies" in the settings file): on by default.
void set_enabled(bool on);
bool enabled();

// CMD_LOBBY (0xC9) from the game (shim/mu_lobby_list.c documents the requests). `allowed`: this run
// may offer lobbies at all (not Vanilla, not a replay).
void command(const uint8_t* p, size_t n, bool allowed, IdentitySource identity, std::vector<uint8_t>& reply);
// CMD_MOD_BROWSER 9 to 14 while the lobby list is open (the Gallery's list screen shows the lobbies):
// true when answered here.
bool gallery(const uint8_t* p, size_t n, std::vector<uint8_t>& reply);
// Leaving the game: a hosted lobby is closed and a join given up (a short, best-effort DELETE).
void shutdown();

}  // namespace host::lobby_directory
