// Window-free receive rules shared by NetplayClient and its regression test.
// SPDX-License-Identifier: GPL-2.0-or-later
#pragma once
#include "slippi_net.h"

namespace slippi::receive {

enum class SelectionMessageResult { Accepted, Malformed, FighterRefused };

// The dispatcher has already consumed the message ID. Refuse foreign IDs before
// the packet can mutate readiness, inputs or cosmetics in a fixed-rules queue.
inline SelectionMessageResult SelectionMessage(Packet& packet, Matchmaking::OnlinePlayMode mode,
                                               PlayerSelections& s) {
  if (!(packet >> s.character_id >> s.character_color >> s.is_character_selected >> s.player_idx
        >> s.stage_id >> s.is_stage_selected >> s.rng_offset >> s.team_id >> s.alt_stage_mode))
    return SelectionMessageResult::Malformed;
  if (s.is_character_selected && s.character_id >= content_wire::kFirstId && Matchmaking::IsFixedRulesMode(mode))
    return SelectionMessageResult::FighterRefused;
  return SelectionMessageResult::Accepted;
}

// Caller holds selection_mutex_, timing_mutex_ and pad_mutex_. Confirmed pads
// can arrive and be ACKed before our first frame, even before this selection.
// Only a transition out of a started game owns stale inputs to discard.
inline void Selections(const PlayerSelections& incoming, PlayerSelections& merged, bool& running,
    std::deque<std::unique_ptr<Pad>>& pads, host::early_input::Buffer& early) {
  merged.Merge(incoming);
  if (running) {
    pads.clear();
    early.clear();
  }
  running = false;
}

// Each opponent crosses the rematch boundary independently. Consuming one
// shared flag lets only the first selection discard its previous game's pads.
inline void Selections(const PlayerSelections& incoming, PlayerSelections& merged,
    std::array<bool, REMOTE_PLAYER_MAX>& running, size_t peer,
    std::deque<std::unique_ptr<Pad>>& pads, host::early_input::Buffer& early) {
  Selections(incoming, merged, running[peer], pads, early);
}

enum class PadError { None, TooSmall, TooMany };
struct PadResult { int64_t inputs; PadError error; };

// Preserve the receive path's size checks and frame ordering. Header parsing, checksums,
// timing and ACK emission remain in NetplayClient::OnData.
inline PadResult PadInputs(int32_t frame, const uint8_t* data, size_t size,
    std::deque<std::unique_ptr<Pad>>& pads, std::deque<Pad>* history = nullptr) {
  constexpr int offset = 14;
  const int32_t head = pads.empty() ? 0 : pads.front()->frame;
  const int64_t count = (int64_t)frame - head;
  if (offset + count * PAD_WIRE_SIZE > (int64_t)size) return {count, PadError::TooSmall};
  if (count > 128) return {count, PadError::TooMany};
  for (int64_t i = count - 1; i >= 0; --i) {
    pads.push_front(std::make_unique<Pad>((int32_t)(frame - i), &data[offset + i * PAD_WIRE_SIZE]));
    if (history) {
      history->emplace_front((int32_t)(frame - i), &data[offset + i * PAD_WIRE_SIZE]);
      if (history->size() > 64) history->pop_back();   // SLIPPI_DROP_REPORT_INPUT_COUNT
    }
  }
  return {count, PadError::None};
}

} // namespace slippi::receive
