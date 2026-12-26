#pragma once
#include "slippi_net.h"

namespace slippi::rotation {
inline bool ticket_ok(const Matchmaking::ParsedTicket& t, const UserInfo& me, const std::string& opponent) {
  if (!t.ok || t.players.size() != 2 || t.local_player_index < 0 || t.local_player_index > 1 ||
      opponent.empty() || me.uid.empty() || me.connect_code.empty() || me.connect_code == opponent) return false;
  for (const auto& p : t.players) {
    if (p.is_bot || p.port < 1 || p.port > 2) return false;
    if (p.port - 1 == t.local_player_index) {
      if (p.uid != me.uid || p.connect_code != me.connect_code) return false;
    } else if (p.uid.empty() || p.uid == me.uid || p.connect_code != opponent) return false;
  }
  return t.players[0].port != t.players[1].port;
}

inline bool retry_connection(const Matchmaking::MatchSearchSettings& search, bool local) {
  return !local && !search.pair.round;
}
} // namespace slippi::rotation
