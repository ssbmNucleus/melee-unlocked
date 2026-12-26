// Command ids, payload bounds and the call contract the native game uses to reach the Slippi host.
// SPDX-License-Identifier: GPL-2.0-or-later
#pragma once
#include <cstdint>
#include <cstring>
#include <vector>
#include "../abi/mu_commands.h"
#include "../abi/mu_wire.gen.h"
#include "../abi/mu_pick_preview.h"
// Based on Squad Strike by Chris (x9x9x9x9x9), https://github.com/x9x9x9x9x9/squad-strike v1.0.0, used with the author's permission (11-03-2026)
#include "../abi/mu_squad_wire.h"

namespace slippi::online {

// Slippi's command ids under the host's names; the numbers are the registry's (abi/mu_commands.h).
enum Cmd : uint8_t {
  CMD_ONLINE_INPUTS = MU_CMD_ONLINE_INPUTS, CMD_CAPTURE_SAVESTATE = MU_CMD_CAPTURE_SAVESTATE,
  CMD_LOAD_SAVESTATE = MU_CMD_LOAD_SAVESTATE, CMD_GET_MATCH_STATE = MU_CMD_GET_MATCH_STATE,
  CMD_FIND_OPPONENT = MU_CMD_FIND_OPPONENT, CMD_SET_MATCH_SELECTIONS = MU_CMD_SET_MATCH_SELECTIONS,
  CMD_OPEN_LOGIN = MU_CMD_OPEN_LOGIN, CMD_LOGOUT = MU_CMD_LOGOUT, CMD_UPDATE = MU_CMD_UPDATE_APP,
  CMD_GET_ONLINE_STATUS = MU_CMD_GET_ONLINE_STATUS, CMD_CLEANUP_CONNECTION = MU_CMD_CLEANUP_CONNECTION,
  CMD_SEND_CHAT_MESSAGE = MU_CMD_SEND_CHAT_MESSAGE, CMD_GET_NEW_SEED = MU_CMD_GET_NEW_SEED,
  CMD_REPORT_GAME = MU_CMD_REPORT_GAME, CMD_FETCH_CODE_SUGGESTION = MU_CMD_FETCH_CODE_SUGGESTION,
  CMD_OVERWRITE_SELECTIONS = MU_CMD_OVERWRITE_SELECTIONS, CMD_GP_COMPLETE_STEP = MU_CMD_GP_COMPLETE_STEP,
  CMD_GP_FETCH_STEP = MU_CMD_GP_FETCH_STEP, CMD_REPORT_SET_COMPLETE = MU_CMD_REPORT_SET_COMPLETE,
  CMD_GET_PLAYER_SETTINGS = MU_CMD_GET_PLAYER_SETTINGS, CMD_REPORT_MATCH_STATUS_UPDATE = MU_CMD_REPORT_MATCH_STATUS,
  CMD_GET_DELAY = MU_CMD_GET_DELAY, CMD_GET_RANK = MU_CMD_GET_RANK, CMD_FETCH_RANK = MU_CMD_FETCH_RANK,
  CMD_GET_RANK_VISIBILITY = MU_CMD_GET_RANK_VISIBILITY, CMD_NATIVE_MENU_FLAGS = MU_CMD_NATIVE_MENU_FLAGS,
};

// Results of a native command call, mirrored by the host ABI comment in mu_host.h.
enum : int32_t {
  NATIVE_COMMAND_OK = 0,
  NATIVE_COMMAND_UNKNOWN = -1,
  NATIVE_COMMAND_BOUNDS = -2,
  NATIVE_COMMAND_NEEDS_NATIVE_ROLLBACK = -3,
};

namespace bridge_detail {
inline uint32_t be32(const uint8_t* p) { return ((uint32_t)p[0] << 24) | ((uint32_t)p[1] << 16) | ((uint32_t)p[2] << 8) | p[3]; }
}  // namespace bridge_detail

// Fixed EXI payload sizes. Unknown commands pass here; the dispatcher reports them itself.
inline bool command_payload_valid(uint8_t cmd, const uint8_t* payload, uint32_t payload_len) {
  // Based on Squad Strike by Chris (x9x9x9x9x9), https://github.com/x9x9x9x9x9/squad-strike v1.0.0, used with the author's permission (11-03-2026)
  if (cmd == MU_SQUAD_COMMAND) {
    if (!payload || !payload_len) return false;
    switch (payload[0]) {
      case MUW_SQUAD_OP_CHOOSE: return payload_len == 2 && payload[1] <= 1; // chosen row
      // Count zero is a bounded invalidation transaction: the handler clears the
      // previous lineup and rejects lock-in. Do not filter it out before dispatch.
      case MUW_SQUAD_OP_SELECT: return payload_len >= 2 && payload[1] <= MU_SQUAD_LINEUP &&
                     payload_len == 2u + 2u * payload[1]; // own lineup / clear
      case MUW_SQUAD_OP_BUDGET_BEGIN: return payload_len == 9; // begin budget digest, two u32 BE budgets
      case MUW_SQUAD_OP_BUDGET_FACT: return payload_len >= 10 && payload_len <= 137; // file fact
      case MUW_SQUAD_OP_BUDGET_FINISH: case MUW_SQUAD_OP_LEGACY_SETUP: return payload_len == 1; // finish digest / read setup
      case MU_SQUAD_OP_FRIEND: return payload_len == 2 && payload[1] <= MU_SQUAD_FRIEND_INTENT;
      default: return false;
    }
  }
  // Live pick previews: {send, wire} every character-screen frame, or {read}.
  if (cmd == MU_PICK_PREVIEW_COMMAND)
    return payload && ((payload_len == 1u + MU_PICK_PREVIEW_WIRE && payload[0] == MU_PICK_PREVIEW_OP_SEND) ||
                       (payload_len == 1 && payload[0] == MU_PICK_PREVIEW_OP_READ));
  if (!muw_payload_valid(cmd, payload, payload_len)) return false;
  if (cmd == CMD_CLEANUP_CONNECTION && payload_len) {
    // 1: hold Z, 2: finished a match in Friends, 3: returned to the main menu.
    const auto reason = muw_cleanup_connection_tx_reason(payload);
    return reason >= 1 && reason <= 3;
  }
  if (cmd == CMD_NATIVE_MENU_FLAGS && payload_len)
    return muw_replay_gate_tx_phase(payload) <= 1;
  if (cmd == CMD_LOAD_SAVESTATE) {
    // The preserve-block list ends with a zero address. The last 4-byte slot cannot hold a
    // nonzero address because there is no room for its length.
    for (uint32_t i = MUW_LOAD_SAVESTATE_TX_PRESERVE; i + 4 <= payload_len; i += 8) {
      if (bridge_detail::be32(payload + i) == 0) return true;
      if (i + 8 > payload_len) return false;
    }
    return false;
  }
  return true;
}

// The whole native call contract. `handle(cmd, payload, size, reply)` returns false for commands
// it does not own.
template <class Handler>
int32_t native_command(uint8_t command, const uint8_t* payload, uint32_t payload_size,
                       uint8_t* response, uint32_t response_capacity, uint32_t* response_size,
                       uint32_t minimum_capacity, Handler&& handle) {
  if (!response_size) return NATIVE_COMMAND_BOUNDS;
  *response_size = 0;
  if (!response || response_capacity < minimum_capacity || (payload_size && !payload))
    return NATIVE_COMMAND_BOUNDS;
  if (!command_payload_valid(command, payload, payload_size)) {
    // Based on Squad Strike by Chris (x9x9x9x9x9), https://github.com/x9x9x9x9x9/squad-strike v1.0.0, used with the author's permission (11-03-2026)
    // A malformed selection must invalidate match 1 too. Dispatch only the
    // canonical bounded clear, never the rejected bytes, then retain the error.
    if (command == MU_SQUAD_COMMAND && payload_size && payload[0] == MUW_SQUAD_OP_SELECT) {
      const uint8_t clear[] = {MUW_SQUAD_OP_SELECT, 0};
      std::vector<uint8_t> ignored;
      handle(command, clear, sizeof clear, ignored);
    }
    return NATIVE_COMMAND_BOUNDS;
  }
  std::vector<uint8_t> reply;
  if (!handle(command, payload, payload_size, reply)) return NATIVE_COMMAND_UNKNOWN;
  if (reply.size() > response_capacity) return NATIVE_COMMAND_BOUNDS;
  if (!reply.empty()) std::memcpy(response, reply.data(), reply.size());
  *response_size = (uint32_t)reply.size();
  return NATIVE_COMMAND_OK;
}

}  // namespace slippi::online
