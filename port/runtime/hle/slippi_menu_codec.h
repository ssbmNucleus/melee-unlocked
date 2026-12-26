// Byte layouts of the Slippi commands the online menus send (payloads exclude the command byte,
// console byte order) and of the replies they read. Reference codecs shared by the host tests and
// tools; the native game's shim builds the same bytes.
// SPDX-License-Identifier: GPL-2.0-or-later
#pragma once
#include <cstdint>
#include <cstring>
#include <string>
#include "../abi/mu_wire.gen.h"

namespace slippi::menu {

// B9 online status reply, B5 selections, B4 find opponent, BB chat, BE suggestion (request, reply).
enum : uint32_t { B9_SIZE = 42, NAME_LEN = 31, CODE_LEN = 10, B5_SIZE = 9, B4_SIZE = 19, BB_SIZE = 2, BE_SIZE = 31, BE_REPLY_SIZE = 30 };

inline uint32_t rd_be32(const uint8_t* p) { return (uint32_t)p[0] << 24 | (uint32_t)p[1] << 16 | (uint32_t)p[2] << 8 | p[3]; }
inline void wr_be32(uint8_t* p, uint32_t v) { p[0] = (uint8_t)(v >> 24); p[1] = (uint8_t)(v >> 16); p[2] = (uint8_t)(v >> 8); p[3] = (uint8_t)v; }
inline std::string cstr(const uint8_t* p, uint32_t max) { uint32_t n = 0; while (n < max && p[n]) ++n; return std::string((const char*)p, n); }

struct MatchState {
  uint8_t state, local_ready, remote_ready, local_index, remote_index, delay;
  uint8_t user_chat, opp_chat, chat_player, alt_stage;
  uint32_t rng_offset;
  std::string local_name, names[4], opp_name, codes[4], uids[4], error, match_id;
  const uint8_t* game_info;   // 312 raw bytes, console layout
};
inline bool parse_match_state(const uint8_t* r, uint32_t n, MatchState* m) {
  if (n != MUW_MATCH_STATE_RX_SIZE) return false;
  m->state = muw_match_state_rx_connection_state(r);
  m->local_ready = muw_match_state_rx_local_ready(r);
  m->remote_ready = muw_match_state_rx_remote_ready(r);
  m->local_index = muw_match_state_rx_local_player_index(r);
  m->remote_index = muw_match_state_rx_remote_player_index(r);
  m->rng_offset = muw_match_state_rx_rng_offset(r);
  m->delay = muw_match_state_rx_delay_frames(r);
  m->user_chat = muw_match_state_rx_sent_chat_id(r);
  m->opp_chat = muw_match_state_rx_chat_id(r);
  m->chat_player = muw_match_state_rx_chat_player_index(r);
  m->local_name = cstr(muw_match_state_rx_local_name(r), MUW_MATCH_STATE_RX_LOCAL_NAME_BYTES);
  for (unsigned int i = 0; i < MUW_MATCH_STATE_RX_PLAYER_NAME_COUNT; ++i) {
    m->names[i] = cstr(muw_match_state_rx_player_name(r, i),
                   MUW_MATCH_STATE_RX_PLAYER_NAME_BYTES);
    m->codes[i] = cstr(muw_match_state_rx_connect_code(r, i),
                   MUW_MATCH_STATE_RX_CONNECT_CODE_BYTES);
    m->uids[i] = cstr(muw_match_state_rx_uid(r, i),
                   MUW_MATCH_STATE_RX_UID_BYTES);
  }
  m->opp_name = cstr(muw_match_state_rx_opponent_name(r), MUW_MATCH_STATE_RX_OPPONENT_NAME_BYTES);
  m->error = cstr(muw_match_state_rx_error_text(r), MUW_MATCH_STATE_RX_ERROR_TEXT_BYTES);
  m->game_info = muw_match_state_rx_game_info(r);
  m->match_id = cstr(muw_match_state_rx_match_id(r), MUW_MATCH_STATE_RX_MATCH_ID_BYTES);
  m->alt_stage = muw_match_state_rx_alt_stage_mode(r);
  return true;
}

struct OnlineStatus { uint8_t app_state; std::string name, code; };
inline bool parse_online_status(const uint8_t* r, uint32_t n, OnlineStatus* s) {
  if (n != B9_SIZE) return false;
  s->app_state = r[0]; s->name = cstr(r + 1, NAME_LEN); s->code = cstr(r + 1 + NAME_LEN, CODE_LEN);
  return true;
}

// stage_opt: 0 unset, 1 pick, 3 random. team: Teams index - 1, else 0.
inline void encode_selections(uint8_t out[B5_SIZE], uint8_t team, uint8_t character, uint8_t color,
                              uint16_t stage, uint8_t stage_opt, uint8_t mode, uint8_t alt_stage) {
  out[0] = team; out[1] = character; out[2] = color; out[3] = 1;
  out[4] = (uint8_t)(stage >> 8); out[5] = (uint8_t)stage; out[6] = stage_opt; out[7] = mode; out[8] = alt_stage;
}
// name_text: the name-entry buffer, 3 bytes per letter (2 Shift-JIS bytes + 1); 9 letters fill 18 bytes.
inline void encode_find_opponent(uint8_t out[B4_SIZE], uint8_t mode, const uint8_t* name_text, uint32_t letters) {
  std::memset(out, 0, B4_SIZE);
  out[0] = mode;
  for (uint32_t i = 0; i < letters && i < 9; ++i) { out[1 + i * 2] = name_text[i * 3]; out[2 + i * 2] = name_text[i * 3 + 1]; }
}
inline void encode_chat(uint8_t out[BB_SIZE], uint8_t message_id) { out[0] = message_id; out[1] = 0; }
// scroll: 1 older, 2 newer, 3 reset.
inline void encode_suggestion(uint8_t out[BE_SIZE], const uint8_t input[24], uint8_t len, uint32_t index,
                              uint8_t scroll, uint8_t mode) {
  std::memcpy(out, input, 24); out[24] = len; wr_be32(out + 25, index); out[29] = scroll; out[30] = mode;
}
struct Suggestion { uint8_t found; uint8_t text[24]; uint8_t len; uint32_t index; };
inline bool parse_suggestion(const uint8_t* r, uint32_t n, Suggestion* s) {
  if (n != BE_REPLY_SIZE) return false;
  s->found = r[0]; std::memcpy(s->text, r + 1, 24); s->len = r[25]; s->index = rd_be32(r + 26);
  return true;
}

}  // namespace slippi::menu
