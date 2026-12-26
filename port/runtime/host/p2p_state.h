// State shared by the command-line peer-to-peer session and the Slippi host.
// SPDX-License-Identifier: GPL-2.0-or-later
#pragma once
#include <array>
#include <atomic>
#include <cstdint>
#include <memory>
#include <mutex>
#include <string>
#include <vector>
#include "../abi/mu_commands.h"

namespace host::netplay {

// Mode ids shared with the game (MuOnlineMatch.mode in mu_host.h). -1 is offline.
enum Mode : int { kOffline = -1, kDirect = 2, kTeams = 3 };
// What a session publishes. Written on the simulation thread, read from any thread.
struct Session {
  std::atomic<int> mode{kOffline};       // set from the moment a session is being set up
  std::atomic<bool> in_match{false};     // the match itself is running
  std::atomic<bool> in_menus{false};     // negotiating or waiting, not in the match
  std::atomic<int> local_slot{0};        // the in-game slot (0-3) of the local player
  std::atomic<int> ping_ms{0};
};
inline Session& session() { static Session s; return s; }

inline int session_mode() { return session().mode.load(std::memory_order_relaxed); }
inline bool is_online_match() { return session().in_match.load(std::memory_order_relaxed); }
inline bool in_online_menus() { return session().in_menus.load(std::memory_order_relaxed); }
inline int local_player_slot() { return session().local_slot.load(std::memory_order_relaxed); }
inline int ping_ms() { return session().ping_ms.load(std::memory_order_relaxed); }

// Names for the overlay only; they never enter the synchronized game state.
namespace detail {
inline std::mutex& mutex() { static std::mutex m; return m; }
inline std::shared_ptr<const std::array<std::string, 4>>& names() {
  static std::shared_ptr<const std::array<std::string, 4>> n;
  return n;
}
}  // namespace detail
inline void set_player_names(const std::array<std::string, 4>& names) {
  auto snapshot = std::make_shared<const std::array<std::string, 4>>(names);
  std::lock_guard<std::mutex> lock(detail::mutex());
  detail::names() = std::move(snapshot);
}
inline std::shared_ptr<const std::array<std::string, 4>> player_names() {
  if (!is_online_match()) return {};
  std::lock_guard<std::mutex> lock(detail::mutex());
  return detail::names();
}

// A match the game should enter without any menu. The Source Port host answers the game's
// online_test_match callback from this: the game then boots to the match scene, waits there for the
// match state (MU_CMD_GET_MATCH_STATE) to report a connected, ready match, and starts it.
struct MatchRequest {
  bool requested = false;
  bool harness = false;    // true: an automated test (the game may use scripted pads)
  int mode = kDirect;
  int local_port = 0;      // the controller port the local pad is read from (0-3)
};
namespace detail {
inline MatchRequest& request() { static MatchRequest r; return r; }
}  // namespace detail
inline void set_match_request(const MatchRequest& request) {
  std::lock_guard<std::mutex> lock(detail::mutex());
  detail::request() = request;
}
inline MatchRequest match_request() {
  std::lock_guard<std::mutex> lock(detail::mutex());
  return detail::request();
}

// True for the command ids a network session owns (the rest are the host's own features).
inline bool is_session_command(uint8_t cmd) {
  return (cmd >= MU_CMD_ONLINE_INPUTS && cmd <= MU_CMD_REPORT_MATCH_STATUS) ||
         (cmd >= MU_CMD_GET_DELAY && cmd <= MU_CMD_MUSIC_VOLUME) ||
         (cmd >= MU_CMD_GET_RANK && cmd <= MU_CMD_GET_RANK_VISIBILITY);
}

// The session's handler: fills `reply` and returns true for a command it answers.
using CommandHandler = bool (*)(uint8_t cmd, const uint8_t* payload, uint32_t size, std::vector<uint8_t>& reply);
namespace detail {
inline std::atomic<CommandHandler>& handler() { static std::atomic<CommandHandler> h{nullptr}; return h; }
}  // namespace detail
inline void set_command_handler(CommandHandler handler) { detail::handler().store(handler); }
// The host uses this to route commands to the active peer-to-peer session.
inline bool has_command_handler() { return detail::handler().load() != nullptr; }

inline bool handle(uint8_t cmd, const uint8_t* payload, uint32_t size, std::vector<uint8_t>& reply) {
  const CommandHandler handler = detail::handler().load();
  return handler && handler(cmd, payload, size, reply);
}

}  // namespace host::netplay
