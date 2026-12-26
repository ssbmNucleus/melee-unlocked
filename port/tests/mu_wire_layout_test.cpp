// The channel schema (runtime/abi/mu_wire.toml -> mu_wire.gen.h) against the code that still has
// its own numbers: the host payload check and Slippi 3.7.0's fixed offsets.
// SPDX-License-Identifier: GPL-2.0-or-later
#include "mu_commands.h"
#include "mu_wire.gen.h"
#include "native_slippi_bridge.h"
#include <cstdio>
#include <cstring>
#include <vector>
#define CHECK(x) do { if (!(x)) { std::fprintf(stderr, "line %d: %s\n", __LINE__, #x); return 1; } } while (0)

// Slippi 3.7.0's numbers, written out once more on purpose: these are fixed by Slippi's ASM and by
// every Slippi Dolphin peer. A schema edit that moves one of them must fail here, not in a match.
static_assert(MUW_ONLINE_INPUTS_TX_SIZE == 27, "Slippi TXB without its command byte");
static_assert(MUW_ONLINE_INPUTS_RX_SIZE == 559, "Slippi RXB");
static_assert(MUW_ONLINE_INPUTS_RX_PADS == 42 && MUW_ONLINE_INPUTS_RX_NEXT_PAD_RNG_BITS == 558, "Slippi RXB");
static_assert(MUW_MATCH_STATE_RX_SIZE == 1030 && MUW_MATCH_STATE_RX_MIN_SIZE == 962, "Slippi MSRB");
static_assert(MUW_MATCH_STATE_RX_ERROR_TEXT == 357 && MUW_MATCH_STATE_RX_GAME_INFO == 598, "Slippi MSRB");
static_assert(MUW_MATCH_STATE_RX_MATCH_ID == 910 && MUW_MATCH_STATE_RX_IS_BOT == 1026, "Slippi MSRB");
static_assert(MUW_REPORT_GAME_TX_SIZE == 368 && MUW_REPORT_GAME_TX_GAME_INFO == 56, "Slippi RGB");
static_assert(MUW_CAPTURE_SAVESTATE_TX_SIZE == 32 && MUW_LOAD_SAVESTATE_TX_SIZE == 32, "Slippi savestate payload");

int main() {
  // The original host's 80-byte lobby status with capped counts and text.
  const uint8_t lobby[] = {
      0x01, 0x01, 0x03, 0x08, 0x0b, 0x00, 0x43, 0x4f, 0x44, 0x45, 0x23, 0x31, 0x32, 0x33, 0x34, 0x00,
      0x48, 0x6f, 0x73, 0x74, 0x20, 0x31, 0x32, 0x33, 0x34, 0x35, 0x36, 0x37, 0x38, 0x39, 0x30, 0x00,
      0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
      0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
      0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00
  };
  CHECK(sizeof lobby == MUW_LOBBY_RX_SIZE);
  CHECK(muw_lobby_rx_on(lobby) == 1 && muw_lobby_rx_availability(lobby) == 1 && muw_lobby_rx_phase(lobby) == 3);
  CHECK(muw_lobby_rx_waiting(lobby) == 8 && muw_lobby_rx_flags(lobby) == 11 && muw_lobby_rx_reserved(lobby) == 0);
  CHECK(std::memcmp(muw_lobby_rx_code(lobby), "CODE#1234", 10) == 0);
  CHECK(std::memcmp(muw_lobby_rx_host_name(lobby), "Host 1234567890", 16) == 0);
  CHECK(muw_lobby_rx_message(lobby)[0] == 0);

  // The original stage icon reply, followed by part of the texture.
  const uint8_t icon[] = {1, 0, 64, 0, 56, 0, 0, 6, 0, 0x80, 0xff, 0x71};
  CHECK(muw_stage_select_icon_rx_ok(icon) == 1);
  CHECK(muw_stage_select_icon_rx_width(icon) == 64 && muw_stage_select_icon_rx_height(icon) == 56);
  CHECK(muw_stage_select_icon_rx_bytes(icon) == 6 && icon[MUW_STAGE_SELECT_ICON_RX_SIZE + 1] == 0x80);
  uint8_t icon_request[MUW_STAGE_SELECT_ICON_TX_SIZE] = {};
  muw_stage_select_icon_tx_set_op(icon_request, MUW_STAGE_SELECT_OP_ICON);
  muw_stage_select_icon_tx_set_index(icon_request, 4);
  muw_stage_select_icon_tx_set_offset(icon_request, 0x123456);
  const uint8_t icon_request_bytes[] = {1, 4, 0x12, 0x34, 0x56};
  CHECK(std::memcmp(icon_request, icon_request_bytes, sizeof icon_request_bytes) == 0);

  // The bridge must deliver a game-sized frame to its session callback.
  uint8_t request[MUW_ONLINE_INPUTS_TX_SIZE] = {};
  uint8_t response[4096] = {};
  uint32_t received = 0;
  bool delivered = false;
  auto answer = [&](uint8_t command, const uint8_t* payload, uint32_t size, std::vector<uint8_t>& reply) {
    delivered = command == MU_CMD_ONLINE_INPUTS && payload == request && size == sizeof request;
    reply.push_back(3);
    return true;
  };
  CHECK(slippi::online::native_command(MU_CMD_ONLINE_INPUTS, request, sizeof request, response,
                                sizeof response, &received, sizeof response, answer) == slippi::online::NATIVE_COMMAND_OK);
  CHECK(delivered && received == 1 && response[0] == 3);
  delivered = false;
  CHECK(slippi::online::native_command(MU_CMD_ONLINE_INPUTS, request, 25, response,
                                sizeof response, &received, sizeof response, answer) == slippi::online::NATIVE_COMMAND_BOUNDS);
  CHECK(!delivered && received == 0);

  // The legacy bridge's size rules, before non-size checks and extension dispatch.
  // Unlisted commands, including jukebox commands, had no common size check.
  struct Payload { unsigned id; int size; int alternate = -1; };
  const Payload legacy[] = {
      {0xB0, 27}, {0xB1, 32}, {0xB2, 32}, {0xB3, 0}, {0xB4, 19},
      {0xB5, 9}, {0xB6, 0}, {0xB7, 0}, {0xB8, 0}, {0xB9, 0},
      {0xBA, 0, 1}, {0xBB, 2}, {0xBC, 0}, {0xBD, 368}, {0xBE, 31},
      {0xBF, 14}, {0xC0, 5}, {0xC1, 1}, {0xC2, 1}, {0xC3, 0},
      {0xC4, 1}, {0xD5, 0}, {0xE3, 0}, {0xE4, 0}, {0xE5, 0}, {0xFA, 0, 5},
  };
  uint8_t bytes[400] = {1};  // an accepted cleanup reason, empty B2 preserve list, and replay phase 0
  const auto nucleus_size = [](unsigned id, int size) -> int {
    if (id == MU_CMD_ROTATION) return size == 26 ? 1 : 0;
    if (id == MU_CMD_CHAT_TICKET || id == MU_CMD_ZELDA_AS_SHEIK) return size == 0 ? 1 : 0;
    if (id == MU_CMD_CSS_FRAME)
      return size == 0 || size == MUW_ONLINE_OPTION_TX_SIZE || size == MUW_ONLINE_OPTION_WITH_MODE_TX_SIZE ||
             size == (int)MUW_CSS_FRAME_HAND_TX_SIZE || size == (int)MUW_CSS_FRAME_CAMERA_TX_SIZE ? 1 : 0;
    if (id == MU_CMD_BUTTON_LABEL) return size == MUW_BUTTON_LABEL_TX_SIZE ? 1 : 0;
    if (id == MU_CMD_SKIN_CYCLE)
      return size == MUW_SKIN_CYCLE_TX_SIZE || size == MUW_SKIN_CYCLE_MASKED_TX_SIZE ? 1 : 0;
    return -1;
  };
  for (unsigned id = 0; id <= 0xFF; ++id) {
    const Payload* rule = nullptr;
    for (const auto& candidate : legacy) {
      if (candidate.id == id) { rule = &candidate; break; }
    }
    for (int size = 0; size <= 400; ++size) {
      const int nucleus = nucleus_size(id, size);
      const bool listed = rule != nullptr || nucleus >= 0;
      const bool expected = nucleus >= 0 ? nucleus != 0 : (!rule || size == rule->size || size == rule->alternate);
      if (muw_payload_valid(id, bytes, size) != expected ||
          muw_payload_valid(id, nullptr, size) != (expected && (!listed || size == 0))) {
        std::fprintf(stderr, "command 0x%02X, %d bytes: legacy verdict %d\n", id, size, expected);
        return 1;
      }
      if (listed) CHECK(slippi::online::command_payload_valid((uint8_t)id, bytes, size) == expected);
    }
  }
  CHECK(slippi::online::command_payload_valid(MU_CMD_CLEANUP_CONNECTION, nullptr, 0));
  for (uint8_t reason = 0; reason <= 4; ++reason)
    CHECK(slippi::online::command_payload_valid(MU_CMD_CLEANUP_CONNECTION, &reason, 1) == (reason >= 1 && reason <= 3));

  // The accessors write big-endian bytes at the schema's offsets, and read back what they wrote.
  uint8_t tx[MUW_ONLINE_INPUTS_TX_SIZE] = {};
  muw_online_inputs_tx_set_frame(tx, -123);
  muw_online_inputs_tx_set_finalized_frame(tx, 0x01020304);
  muw_online_inputs_tx_set_finalized_checksum(tx, 0xA1B2C3D4u);
  muw_online_inputs_tx_set_delay(tx, 2);
  std::memset(muw_online_inputs_tx_pad_mut(tx), 0x5A, MUW_ONLINE_INPUTS_TX_PAD_BYTES);
  muw_online_inputs_tx_set_input_source(tx, 3);
  muw_online_inputs_tx_set_is_leaving(tx, 1);
  const uint8_t tx_bytes[MUW_ONLINE_INPUTS_TX_SIZE] = {
      0xFF, 0xFF, 0xFF, 0x85, 0x01, 0x02, 0x03, 0x04, 0xA1, 0xB2, 0xC3, 0xD4, 0x02,
      0x5A, 0x5A, 0x5A, 0x5A, 0x5A, 0x5A, 0x5A, 0x5A, 0x5A, 0x5A, 0x5A, 0x5A, 0x03, 0x01};
  CHECK(std::memcmp(tx, tx_bytes, sizeof tx) == 0);
  CHECK(muw_online_inputs_tx_frame(tx) == -123);
  CHECK(muw_online_inputs_tx_finalized_checksum(tx) == 0xA1B2C3D4u);
  CHECK(muw_online_inputs_tx_input_source(tx) == 3 && muw_online_inputs_tx_is_leaving(tx) == 1);

  // Arrays of structs and two-dimensional arrays land where Slippi's layout has them.
  std::vector<uint8_t> rx(MUW_ONLINE_INPUTS_RX_SIZE, 0);
  muw_online_inputs_rx_set_checksums_frame(rx.data(), 2, 77);
  muw_online_inputs_rx_set_checksums_value(rx.data(), 2, 0xDEADBEEFu);
  CHECK(rx[2 + 2 * 8 + 3] == 77 && rx[2 + 2 * 8 + 4] == 0xDE && rx[2 + 2 * 8 + 7] == 0xEF);
  muw_online_inputs_rx_set_latest_frame(rx.data(), 1, -1);
  CHECK(rx[30] == 0xFF && rx[33] == 0xFF && muw_online_inputs_rx_latest_frame(rx.data(), 1) == -1);
  CHECK(muw_online_inputs_rx_pads(rx.data(), 0, 0) == rx.data() + 42);
  CHECK(muw_online_inputs_rx_pads(rx.data(), 2, 6) == rx.data() + 42 + (2 * 7 + 6) * 12);
  CHECK(muw_online_inputs_rx_predicted_pads(rx.data(), 1, 3) == rx.data() + 306 + (7 + 3) * 12);

  std::vector<uint8_t> ms(MUW_MATCH_STATE_RX_SIZE, 0);
  muw_match_state_rx_set_rng_offset(ms.data(), 0x11223344u);
  CHECK(ms[5] == 0x11 && ms[8] == 0x44);
  CHECK(muw_match_state_rx_player_name(ms.data(), 3) == ms.data() + 46 + 3 * 31);
  CHECK(muw_match_state_rx_connect_code(ms.data(), 1) == ms.data() + 201 + 10);
  CHECK(muw_match_state_rx_uid(ms.data(), 2) == ms.data() + 241 + 2 * 29);
  muw_match_state_rx_set_ranked_global_placement(ms.data(), 3, 0xBEEF);
  CHECK(ms[962 + 3 * 16 + 8] == 0xBE && ms[962 + 3 * 16 + 9] == 0xEF);
  CHECK(muw_match_state_rx_ranked_global_placement(ms.data(), 3) == 0xBEEF);
  muw_match_state_rx_set_is_bot(ms.data(), 3, 1);
  CHECK(ms[1029] == 1);

  std::vector<uint8_t> report(MUW_REPORT_GAME_TX_SIZE, 0);
  muw_report_game_tx_set_winner(report.data(), -2);
  CHECK(report[13] == 0xFE && muw_report_game_tx_winner(report.data()) == -2);
  muw_report_game_tx_set_players_synced_percent(report.data(), 3, 0x0123);
  CHECK(report[20 + 3 * 9 + 7] == 0x01 && report[20 + 3 * 9 + 8] == 0x23);
  CHECK(muw_report_game_tx_game_info(report.data()) == report.data() + 56);

  // A short installed-fighter record and its sound tail, written and read through the stream.
  {
    unsigned char raw[MUW_ROSTER_RECORD_REPLY_LIMIT];
    muw_roster_record_writer writer = {raw, sizeof raw, 0, 0};
    muw_roster_record_put_present(&writer, 1);
    muw_roster_record_put_name(&writer, "Z", 1);
    const char* files[] = {"Pl.dat", "ft", "a.bin", "r.bin", "e.dat", "es", "c.dat", "cs", "k.dat", "ks"};
    muw_roster_record_put_fighter_file(&writer, files[0], 6);
    muw_roster_record_put_fighter_symbol(&writer, files[1], 2);
    muw_roster_record_put_anim_file(&writer, files[2], 5);
    muw_roster_record_put_result_file(&writer, files[3], 5);
    muw_roster_record_put_effect_file(&writer, files[4], 5);
    muw_roster_record_put_effect_symbol(&writer, files[5], 2);
    muw_roster_record_put_cap_file(&writer, files[6], 5);
    muw_roster_record_put_cap_symbol(&writer, files[7], 2);
    muw_roster_record_put_cap_effect_file(&writer, files[8], 5);
    muw_roster_record_put_cap_effect_symbol(&writer, files[9], 2);
    muw_roster_record_put_demo_result(&writer, "", 0);
    muw_roster_record_put_demo_intro(&writer, "", 0);
    muw_roster_record_put_demo_ending(&writer, "", 0);
    muw_roster_record_put_demo_wait(&writer, "", 0);
    muw_roster_record_put_actions(&writer, 1);
    muw_roster_record_put_series(&writer, 2);
    muw_roster_record_put_wall_jump(&writer, 1);
    muw_roster_record_put_sound_bank(&writer, 3);
    muw_roster_record_put_announcer(&writer, 4);
    muw_roster_record_put_victory(&writer, 5);
    muw_roster_record_put_result_scale(&writer, 0x3F800000u);
    muw_roster_record_put_team_red(&writer, 0);
    muw_roster_record_put_team_blue(&writer, 1);
    muw_roster_record_put_team_green(&writer, 2);
    muw_roster_record_put_costume_count(&writer, 1);
    muw_roster_record_put_costume_file(&writer, "c0.dat", 6);
    muw_roster_record_put_costume_joint(&writer, "j", 1);
    muw_roster_record_put_costume_material(&writer, "m", 1);
    muw_roster_record_put_costume_row(&writer, 7);
    muw_roster_record_put_item_count(&writer, 1);
    muw_roster_record_put_item_kind(&writer, 0);
    for (unsigned i = 0; i < MUW_ROSTER_RECORD_FUNCTION_COUNT; ++i) muw_roster_record_put_function(&writer, i + 1);
    muw_roster_record_put_two_entry_2(&writer, 9);
    muw_roster_record_put_joints(&writer, 2);
    for (unsigned i = 0; i < MUW_ROSTER_RECORD_PART_COUNT; ++i) muw_roster_record_put_part(&writer, i == 0 ? 1 : 255);
    muw_roster_record_put_ext_count(&writer, 1);
    muw_roster_record_put_ext_b0(&writer, 1);
    muw_roster_record_put_ext_b1(&writer, 2);
    muw_roster_record_put_ext_b2(&writer, 3);
    muw_roster_record_put_ext_b3(&writer, 4);
    CHECK(!writer.bad && writer.at < MUW_ROSTER_RECORD_MAX_BYTES);
    CHECK(raw[0] == 1 && raw[1] == 1 && raw[2] == 'Z');
    muw_roster_record_cursor reader = {raw, writer.at, 0, 0};
    unsigned int n = 0;
    CHECK(muw_roster_record_take_present(&reader) == 1);
    CHECK(muw_roster_record_take_name(&reader, &n)[0] == 'Z' && n == 1);
    CHECK(muw_roster_record_take_fighter_file(&reader, &n)[0] == 'P' && n == 6);
    for (int skip = 0; skip < 13; ++skip) (void)muw_roster_record_take_fighter_symbol(&reader, &n);
    // The thirteen calls above include the symbol; the remaining twelve strings were not all skipped.
    // Read the record again and check the fields that follow the strings.
    reader = {raw, writer.at, 0, 0};
    CHECK(muw_roster_record_take_present(&reader) == 1);
    for (int strings = 0; strings < 15; ++strings) (void)muw_roster_record_take_name(&reader, &n);
    CHECK(muw_roster_record_take_actions(&reader) == 1);
    CHECK(muw_roster_record_take_series(&reader) == 2);
    CHECK(muw_roster_record_take_wall_jump(&reader) == 1);
    CHECK(muw_roster_record_take_sound_bank(&reader) == 3);
    CHECK(muw_roster_record_take_announcer(&reader) == 4);
    CHECK(muw_roster_record_take_victory(&reader) == 5);
    CHECK(muw_roster_record_take_result_scale(&reader) == 0x3F800000u);
    CHECK(muw_roster_record_take_team_red(&reader) == 0);
    CHECK(muw_roster_record_take_team_blue(&reader) == 1);
    CHECK(muw_roster_record_take_team_green(&reader) == 2);
    CHECK(muw_roster_record_take_costume_count(&reader) == 1);
    CHECK(muw_roster_record_take_costume_file(&reader, &n)[0] == 'c' && n == 6);
    (void)muw_roster_record_take_costume_joint(&reader, &n);
    (void)muw_roster_record_take_costume_material(&reader, &n);
    CHECK(muw_roster_record_take_costume_row(&reader) == 7);
    CHECK(muw_roster_record_take_item_count(&reader) == 1);
    CHECK(muw_roster_record_take_item_kind(&reader) == 0);
    CHECK(muw_roster_record_take_function(&reader) == 1);
    for (unsigned i = 1; i < MUW_ROSTER_RECORD_FUNCTION_COUNT; ++i)
      CHECK(muw_roster_record_take_function(&reader) == i + 1);
    CHECK(muw_roster_record_take_two_entry_2(&reader) == 9);
    CHECK(muw_roster_record_take_joints(&reader) == 2);
    CHECK(muw_roster_record_take_part(&reader) == 1);
    for (unsigned i = 1; i < MUW_ROSTER_RECORD_PART_COUNT; ++i) CHECK(muw_roster_record_take_part(&reader) == 255);
    CHECK(muw_roster_record_take_ext_count(&reader) == 1);
    CHECK(muw_roster_record_take_ext_b0(&reader) == 1 && muw_roster_record_take_ext_b1(&reader) == 2);
    CHECK(muw_roster_record_take_ext_b2(&reader) == 3 && muw_roster_record_take_ext_b3(&reader) == 4);
    CHECK(!reader.bad && reader.at == writer.at);

    unsigned char tail_bytes[64];
    muw_roster_sound_tail_writer tail = {tail_bytes, sizeof tail_bytes, 0, 0};
    const uint8_t sound_row[4] = {9, 8, 7, 6};
    muw_roster_sound_tail_put_present(&tail, 1);
    muw_roster_sound_tail_put_bank(&tail, 56);
    muw_roster_sound_tail_put_file(&tail, "nf.ssm", 6);
    muw_roster_sound_tail_put_samples(&tail, 100);
    for (uint8_t b : sound_row) muw_roster_sound_tail_put_row(&tail, b);
    muw_roster_sound_tail_put_scripts(&tail, 3);
    muw_roster_sound_tail_put_call(&tail, 11);
    muw_roster_sound_tail_put_fallback(&tail, 12);
    const uint8_t tail_expect[] = {1, 56, 6, 'n', 'f', '.', 's', 's', 'm', 0, 0, 0, 100, 9, 8, 7, 6, 0, 3, 0, 0, 0, 11, 0, 0, 0, 12};
    CHECK(!tail.bad && tail.at == sizeof tail_expect && std::memcmp(tail_bytes, tail_expect, sizeof tail_expect) == 0);
    CHECK(writer.at + tail.at <= MUW_ROSTER_RECORD_REPLY_LIMIT);
  }

  // Chat ticket and the menu camera are big-endian, the same as every other multi-byte field.
  {
    unsigned char chat[MUW_CHAT_TICKET_RX_SIZE];
    muw_chat_ticket_rx_set_revision(chat, 0xA1B2C3D4u);
    const uint8_t chat_expect[] = {0xA1, 0xB2, 0xC3, 0xD4};
    CHECK(std::memcmp(chat, chat_expect, sizeof chat_expect) == 0);
    CHECK(muw_chat_ticket_rx_revision(chat) == 0xA1B2C3D4u);
    unsigned char camera[MUW_CSS_FRAME_CAMERA_TX_SIZE] = {};
    muw_css_frame_camera_tx_set_fov(camera, 0x3F800000u);
    const uint8_t fov_expect[] = {0x3F, 0x80, 0x00, 0x00};
    CHECK(std::memcmp(camera + MUW_CSS_FRAME_CAMERA_TX_FOV, fov_expect, sizeof fov_expect) == 0);
    CHECK(muw_css_frame_camera_tx_fov(camera) == 0x3F800000u);
  }

  std::puts("mu_wire layouts ok");
  return 0;
}
