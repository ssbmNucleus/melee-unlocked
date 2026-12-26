/* SPDX-License-Identifier: GPL-2.0-or-later */
#include <mu_wire.gen.h>

/* Feed the full, zero-padded reply to this parser, including for 3.6.4's short reply. */
static void parse_match_state(MuMatchState* m, const u8* r)
{
    _Static_assert(sizeof m->raw == MUW_MATCH_STATE_RX_SIZE &&
                   sizeof m->names == MUW_MATCH_STATE_RX_PLAYER_NAME_BYTES * MUW_MATCH_STATE_RX_PLAYER_NAME_COUNT &&
                   sizeof m->codes == MUW_MATCH_STATE_RX_CONNECT_CODE_BYTES * MUW_MATCH_STATE_RX_CONNECT_CODE_COUNT &&
                   sizeof m->uids == MUW_MATCH_STATE_RX_UID_BYTES * MUW_MATCH_STATE_RX_UID_COUNT &&
                   sizeof m->local_name == MUW_MATCH_STATE_RX_LOCAL_NAME_BYTES &&
                   sizeof m->opp_name == MUW_MATCH_STATE_RX_OPPONENT_NAME_BYTES &&
                   sizeof m->error == MUW_MATCH_STATE_RX_ERROR_TEXT_BYTES &&
                   sizeof m->game_info == MUW_MATCH_STATE_RX_GAME_INFO_BYTES &&
                   sizeof m->match_id == MUW_MATCH_STATE_RX_MATCH_ID_BYTES,
                   "MuMatchState stores the complete match-state fields");
    memcpy(m->raw, r, sizeof m->raw);
    m->connection_state = muw_match_state_rx_connection_state(r);
    m->local_ready = muw_match_state_rx_local_ready(r);
    m->remote_ready = muw_match_state_rx_remote_ready(r);
    m->local_index = muw_match_state_rx_local_player_index(r);
    m->remote_index = muw_match_state_rx_remote_player_index(r);
    m->rng_offset = muw_match_state_rx_rng_offset(r);
    m->delay_frames = muw_match_state_rx_delay_frames(r);
    m->user_chat_msg = muw_match_state_rx_sent_chat_id(r);
    m->opp_chat_msg = muw_match_state_rx_chat_id(r);
    m->chat_player_index = muw_match_state_rx_chat_player_index(r);
    m->user_rank = muw_match_state_rx_rank(r, 0);
    m->opp_rank = muw_match_state_rx_rank(r, 1);
    memcpy(m->local_name, muw_match_state_rx_local_name(r), sizeof m->local_name);
    for (unsigned int i = 0; i < MUW_MATCH_STATE_RX_PLAYER_NAME_COUNT; ++i) {
        memcpy(m->names[i], muw_match_state_rx_player_name(r, i), sizeof m->names[i]);
        memcpy(m->codes[i], muw_match_state_rx_connect_code(r, i), sizeof m->codes[i]);
        memcpy(m->uids[i], muw_match_state_rx_uid(r, i), sizeof m->uids[i]);
    }
    memcpy(m->opp_name, muw_match_state_rx_opponent_name(r), sizeof m->opp_name);
    memcpy(m->error, muw_match_state_rx_error_text(r), sizeof m->error);
    memcpy(m->game_info, muw_match_state_rx_game_info(r), sizeof m->game_info);
    memcpy(m->match_id, muw_match_state_rx_match_id(r), sizeof m->match_id);
    m->alt_stage_mode = muw_match_state_rx_alt_stage_mode(r);
}
