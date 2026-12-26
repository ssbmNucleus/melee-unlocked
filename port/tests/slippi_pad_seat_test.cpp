// In-memory fixture for the production pad and ACK receive branches.
// SPDX-License-Identifier: GPL-2.0-or-later
#include <cassert>
#include <cstdio>
#include <sstream>
#define private public
#include "slippi_netplay_receive.h"
#undef private
#include "slippi_input_suggestions.h"
#include "opponent_skins.h"
#include "mu_content_wire.h"

struct _ENetPeer { slippi::TicketSeat::Endpoint address; };
using ENetPeer = _ENetPeer;
struct ENetPacket {};
static int acks_sent = 0, disconnects = 0;
constexpr int ENET_PACKET_FLAG_UNSEQUENCED = 1;
ENetPacket* enet_packet_create(const void*, size_t, int) { return nullptr; }
void enet_peer_send(ENetPeer*, int, ENetPacket*) { ++acks_sent; }
void enet_peer_disconnect(ENetPeer*, int) { ++disconnects; }

static int ambiguity_logs = 0, invalid_pad_ports = 0, suggestion_mistakes = 0, selection_logs = 0;
static int invalid_selection_logs = 0;
static uint8_t last_routed_message = 0;
namespace host::http { std::string sha256_hex(const void*, size_t) { std::abort(); } }
namespace host {
void log(const char* format, ...) {
  if (std::strstr(format, "seat ownership could not be established")) ++ambiguity_logs;
  if (std::strstr(format, "pad packet with invalid player idx")) ++invalid_pad_ports;
  if (std::strstr(format, "suggestion wrong:")) ++suggestion_mistakes;
  if (std::strstr(format, "received selections from player")) ++selection_logs;
  if (std::strstr(format, "invalid selection packet")) ++invalid_selection_logs;
}
namespace test_env {
const char* getenv(const char* key) { return std::strcmp(key, "MELEE_EARLY_TRACE") == 0 ? "1" : nullptr; }
}
}

namespace host::skins {
static unsigned skinned, applied, cleared;
bool enabled() { return true; }
slippi::effect_patch::Inbox::Result receive_effect_patch(slippi::effect_patch::Inbox&,
    const uint8_t*, size_t, uint64_t) { std::abort(); }
void opponent_selected(int, uint8_t, uint8_t, const std::vector<slippi::skin_wire::Record>& records) {
  if (!records.empty()) ++skinned;
}
bool opponent_effects_selected(int, uint8_t, const slippi::skin_wire::Message&,
                               const slippi::effect_patch::Batch& batch) {
  if (batch.count) ++applied;
  else ++cleared;
  return true;
}
}

namespace slippi {
static uint64_t fixture_now = 1000;
uint64_t time_us() { return fixture_now; }
uint64_t time_ms() { return fixture_now / 1000; }
static bool local_auto_lcancel_rule() { return false; }
void NetplayClient::AutoLcancelSelection::CheckDeadline() { std::abort(); }
static std::vector<uint8_t> dropped, reports;
void NetplayClient::ForceDisconnectPlayer(uint8_t port) { dropped.push_back(port); }
bool NetplayClient::ProcessPlayerDrops() { return true; }
void NetplayClient::AddPlayerDropReportInputs(uint8_t port, int32_t frame, uint8_t count, const uint8_t* data) {
  assert(frame == 7 && count == 1 && data[0] == 0x42);
  reports.push_back(port);
}
NetplayClient::NetplayClient(std::vector<std::string>, std::vector<uint16_t>, uint8_t count,
                             uint16_t, bool, uint8_t player, std::vector<std::string>, int mode,
                             std::vector<TicketSeat> seats, RoomProof)
    : ticket_seats_(std::move(seats)), remote_player_count_(count), player_idx_(player), mode_(mode) {
  for (int i = 0; i < count; ++i) {
    match_info_.remote[i].player_idx = uint8_t(i + 1);
    player_active_[i + 1] = true;
  }
}
NetplayClient::~NetplayClient() = default;

// PRODUCTION_RECEIVE

static void receive_pad(NetplayClient& client, ENetPeer& peer, uint8_t seat, int32_t frame = 1,
                        int32_t checksum_frame = 1, uint32_t checksum = 101, bool include_pads = true) {
  Packet packet;
  packet << uint8_t(NP_MSG_SLIPPI_PAD) << frame << seat << checksum_frame << checksum;
  const uint8_t pad[PAD_WIRE_SIZE] = {42};
  for (int i = 0; include_pads && i < frame; ++i) packet.append(pad, sizeof(pad));
  client.OnData(packet, &peer);
}

static void receive_ack(NetplayClient& client, ENetPeer& peer, uint8_t seat, int32_t frame = 1) {
  Packet packet;
  packet << uint8_t(NP_MSG_SLIPPI_PAD_ACK) << frame << seat;
  client.OnData(packet, &peer);
}

static void packet_routing_and_bounds() {
  const std::vector<TicketSeat> seats{{1, {1, 42001}, {}}, {2, {1, 42002}, {}},
                                      {3, {1, 42003}, {}}};
  ENetPeer peers[] = {{{1, 42001}}, {{1, 42002}}, {{1, 42003}}, {{1, 42004}}};
  NetplayClient client({}, {}, 3, 0, true, 0, {}, Matchmaking::TEAMS, seats);
  client.server_ = {&peers[0], &peers[1], &peers[2]};
  for (uint8_t i = 0; i < 3; ++i)
    client.active_connections_[peer_key(&peers[i])][&peers[i]] = {uint8_t(i + 1), false};
  assert(client.SenderPort(&peers[1]) == 2 && client.SenderPort(&peers[3]) == -1);

  // An ambiguous endpoint can use legacy routing, but its PAD still needs a remote port.
  client.player_active_[0] = true;
  receive_pad(client, peers[3], 0, 1, 0, 0, false);
  assert(invalid_pad_ports == 1 && client.remote_pads_[0].empty());

  // The status bar's primary ping follows the first remote, even after another remote ACKs.
  fixture_now = 5000;
  client.ack_timers_[0].push_back({1, 2000});
  client.ack_timers_[1].push_back({1, 1000});
  receive_ack(client, peers[0], 1);
  receive_ack(client, peers[1], 2);
  assert(client.last_ping_ms_ == 3 && client.remote_ping_ms_[1] == 4);
  fixture_now = 1000;

  // A suggestion occupies exactly its ten-byte header and eight-byte pad.
  suggestions::start_game(true, 3);
  Packet suggestion;
  suggestion << uint8_t(NP_MSG_SLIPPI_PAD_SUGGESTION) << uint8_t(1) << int32_t(2) << uint32_t(1);
  const uint8_t pad[PAD_DATA_SIZE] = {0};
  suggestion.append(pad, sizeof pad);
  client.OnData(suggestion, &peers[0]);
  assert(suggestions::stats().received == 1);
  receive_pad(client, peers[0], 1);
  assert(suggestion_mistakes == 0);
  suggestions::end_game();

  // A drop report from a live remote can contribute inputs until the despawn is finalized.
  const auto drop = [&](uint8_t sender) {
    Packet packet;
    packet << uint8_t(NP_MSG_SLIPPI_PLAYER_DROP) << sender << uint8_t(2) << int32_t(7) << uint8_t(1);
    const uint8_t inputs[PAD_WIRE_SIZE] = {0x42};
    packet.append(inputs, sizeof inputs);
    client.OnData(packet, &peers[0]);
  };
  drop(0);
  assert(dropped.empty() && reports.empty());
  drop(1);
  assert((dropped == std::vector<uint8_t>{2}) && (reports == std::vector<uint8_t>{2}));
  client.despawn_frames_[2] = 20;
  drop(1);
  assert(dropped.size() == 2 && reports.size() == 1);

  // A decoded approval belongs to the actual connection naming that seat.
  const auto approval = [&](ENetPeer& from, uint8_t port) {
    Packet packet;
    uint8_t data[MU_SETUP_HASH_WIRE]{};
    const MuSetupHash hash{port, 187, 309};
    assert(mu_setup_hash_encode(&hash, data, sizeof data) == sizeof data);
    packet << uint8_t(NP_MSG_MU_SETUP_HASH);
    packet.append(data, sizeof data);
    client.OnData(packet, &from);
  };
  approval(peers[0], 2);
  assert(!client.setup_hash_[1].received);
  approval(peers[1], 2);
  assert(client.setup_hash_[1].received && client.setup_hash_[1].value.inputs == 187);
}

static void legacy_packet_dispatch() {
  NetplayClient client({}, {}, 1, 0, true, 0, {}, Matchmaking::DIRECT);
  ENetPeer peer{{1, 42001}};
  auto& build = client.remote_build_[0];
  build.received = true;
  build.layout = 0;
  const auto route = [&](uint8_t wire) {
    Packet packet;
    packet << wire;
    last_routed_message = 0;
    client.OnData(packet, &peer);
    return last_routed_message;
  };
  assert(route(NP_MSG_MU_LEGACY_ARENA) == NP_MSG_MU_ARENA);
  assert(route(NP_MSG_MU_PICK_PREVIEW) == NP_MSG_MU_GECKO);
  assert(route(NP_MSG_MU_ARENA) == NP_MSG_MU_ARENA);
  client.active_connections_[peer_key(&peer)][&peer] = {1, false};
  build.warmup = true;
  Packet legacy_warmup;
  legacy_warmup << uint8_t(NP_MSG_MU_WARMUP_UPSTREAM) << uint8_t('M') << uint8_t('U') << uint8_t('W');
  client.OnData(legacy_warmup, &peer);
  assert(last_routed_message == NP_MSG_MU_WARMUP);
  Packet gecko;
  gecko << uint8_t(NP_MSG_MU_GECKO) << uint8_t('M') << uint8_t('U') << uint8_t('W');
  client.OnData(gecko, &peer);
  assert(last_routed_message == NP_MSG_MU_GECKO);
  build.layout = 2;
  assert(route(NP_MSG_MU_PICK_PREVIEW) == NP_MSG_MU_PICK_PREVIEW);
}

static void delayed_selections_still_apply() {
  namespace fx = effect_patch;
  ENetPeer peers[] = {{{1, 42001}}, {{1, 42002}}, {{1, 42003}}};
  NetplayClient client({}, {}, 3, 0, true, 0, {}, Matchmaking::TEAMS);
  client.server_ = {&peers[0], &peers[1], &peers[2]};
  for (uint8_t i = 0; i < 3; ++i)
    client.active_connections_[peer_key(&peers[i])][&peers[i]] = {uint8_t(i + 1), false};
  fx::Patch patch;
  patch.count = 1;
  patch.schema = 1;
  const auto effect = fx::encode(patch);
  const auto select = [&](uint8_t seat, uint8_t character, uint16_t stage, bool cosmetics) {
    const uint8_t i = seat - 1;
    skin_wire::Message skin;
    skin.sender_port = seat;
    skin_wire::Record record;
    record.port = seat;
    record.character = character;
    record.costume = 1;
    record.file.mod_id = record.file.file_id = 1;
    record.file.sha256[0] = 1;
    skin.records.push_back(record);
    client.skins_pending_set_[i] = true;
    client.skins_pending_[i] = skin_wire::encode(skin);
    assert(!client.skins_pending_[i].empty());
    assert(client.effect_inbox_[i].receive(effect.bytes.data(), effect.size, time_ms(),
        [](auto...) { return true; }) == fx::Inbox::Result::Accepted);
    PlayerSelections pick;
    pick.player_idx = seat;
    pick.character_id = character;
    pick.character_color = 1;
    pick.is_character_selected = true;
    pick.team_id = seat % 2;
    pick.stage_id = stage;
    pick.is_stage_selected = true;
    Packet packet;
    client.WriteSelections(packet, pick);
    assert(packet.size() > 2 && packet.data()[0] == NP_MSG_SLIPPI_MATCH_SELECTIONS && packet.data()[2] == 1);
    const auto skinned = host::skins::skinned, applied = host::skins::applied;
    client.OnTransportData(packet.data(), packet.size(), &peers[i]);
    const auto& actual = client.match_info_.remote[i];
    assert(actual.is_character_selected && actual.character_id == character && actual.character_color == 1 &&
           actual.stage_id == stage && actual.team_id == pick.team_id);
    assert(host::skins::skinned == skinned + cosmetics && host::skins::applied == applied + cosmetics);
    assert(!client.skins_pending_set_[i] && client.effect_inbox_[i].take().count == 0);
  };
  fixture_now = 1000;
  // Queued lock-ins, stage refreshes and resends arrive in one receive window.
  for (unsigned i = 0; i < 16; ++i) select(1, uint8_t(i), 32, true);
  client.remote_game_started_[0] = true;
  client.remote_checksums_[0] = {3, 123};
  select(1, 17, 31, false);
  assert(!client.remote_game_started_[0] && client.remote_checksums_[0].value == 0);
  assert(host::skins::cleared == 1 && selection_logs == 16);
  select(2, 2, 32, true);
  select(3, 3, 32, true);
  const uint8_t short_selection = NP_MSG_SLIPPI_MATCH_SELECTIONS;
  for (unsigned i = 0; i < 20; ++i) {
    client.OnTransportData(&short_selection, sizeof short_selection, &peers[0]);
    client.OnTransportData(&short_selection, sizeof short_selection, &peers[1]);
  }
  assert(invalid_selection_logs == 15);
  fixture_now += 1000000;
  select(1, 2, 32, true);
}

static void ack_progress_never_goes_back() {
  const std::vector<TicketSeat> seats{{1, {1, 42001}, {}}, {2, {1, 42002}, {}}};
  ENetPeer peers[] = {{{1, 42001}}, {{1, 42002}}};
  // Valid, duplicate, backwards, and wrong-seat ACKs can occur in any order.
  for (int trace = 0; trace < 9 * 9 * 9 * 9; ++trace) {
    NetplayClient client({}, {}, 2, 0, true, 0, {}, Matchmaking::TEAMS, seats);
    int32_t highest[2]{};
    int encoded = trace;
    for (int step = 0; step < 4; ++step, encoded /= 9) {
      const int action = encoded % 9;
      const int source = action % 3 == 1 ? 1 : 0;
      const int destination = action % 3 == 0 ? 0 : 1;
      const int32_t frame = action / 3 + 1;
      receive_ack(client, peers[source], uint8_t(destination + 1), frame);
      if (source == destination) highest[destination] = std::max(highest[destination], frame);
      // Acknowledged progress only increases within a match, and only for the sender's seat.
      assert(client.last_frame_acked_[0] == highest[0] && client.last_frame_acked_[1] == highest[1]);
    }
  }
}

static void newest_checksum_survives_reordering() {
  const std::vector<TicketSeat> seats{{1, {1, 42001}, {}}};
  ENetPeer peer{{1, 42001}};
  {
    NetplayClient client({}, {}, 1, 0, true, 0, {}, Matchmaking::DIRECT, seats);
    client.server_ = {&peer};
    receive_pad(client, peer, 1, 2, 2, 102);
    receive_pad(client, peer, 1, 1, 1, 101);
    assert(client.remote_checksums_[0].frame == 2 && client.remote_checksums_[0].value == 102);
  }
  for (int trace = 0; trace < 6 * 6 * 6 * 6; ++trace) {
    NetplayClient client({}, {}, 1, 0, true, 0, {}, Matchmaking::DIRECT, seats);
    client.server_ = {&peer};
    int32_t newest_input = 0, newest_checksum = 0;
    uint32_t sample = 0;
    int encoded = trace;
    for (int step = 0; step < 4; ++step, encoded /= 6) {
      const int32_t frame = encoded % 6 / 3 + 1;
      const int32_t checksum_frame = encoded % 3 + 1;
      const uint32_t checksum = 101 + step;
      receive_pad(client, peer, 1, frame, checksum_frame, checksum);
      if (checksum_frame > newest_checksum) {
        newest_checksum = checksum_frame;
        sample = checksum;
      }
      newest_input = std::max(newest_input, frame);
      // A reordered or repeated report does not replace the newest checksum sample.
      assert(client.remote_checksums_[0].frame == newest_checksum && client.remote_checksums_[0].value == sample);
      // Confirmed input is applied once per seat and frame, including overlapping reports.
      assert(client.remote_pads_[1].size() == static_cast<size_t>(newest_input));
      assert(client.remote_pad_history_[1].size() == static_cast<size_t>(newest_input));
    }
  }
}
}

int main() {
  using namespace slippi;
#ifdef CHECK_DUPLICATE_TIMING
  const std::vector<TicketSeat> seats{{1, {1, 42001}, {}}, {2, {1, 42002}, {}}};
  NetplayClient client({}, {}, 2, 0, true, 0, {}, Matchmaking::TEAMS, seats);
  ENetPeer peers[] = {{{1, 42001}}, {{1, 42002}}};
  client.server_ = {&peers[0], &peers[1]};
  for (int frame = 1; frame <= ONLINE_LOCKSTEP_INTERVAL + 2; ++frame) {
    for (uint8_t seat = 1; seat <= 2; ++seat) {
      auto& peer = peers[seat - 1];
      auto& offsets = client.frame_offset_data_[seat - 1];
      receive_pad(client, peer, seat, frame, frame, 101, false);
      assert(offsets.idx == (frame - 1) % ONLINE_LOCKSTEP_INTERVAL);
      receive_pad(client, peer, seat, frame);
      const auto sampled = offsets.buf;
      receive_pad(client, peer, seat, frame);
      receive_pad(client, peer, seat, frame - 1);
      assert(offsets.idx == frame % ONLINE_LOCKSTEP_INTERVAL && offsets.buf == sampled);
      assert(sampled.size() == static_cast<size_t>(std::min(frame, ONLINE_LOCKSTEP_INTERVAL)));
      assert(client.remote_pad_history_[seat].size() == static_cast<size_t>(frame));
    }
  }
  return 0;
#elif defined(CHECK_RETIRED_PEER)
  const std::vector<TicketSeat> seats{{1, {1, 42001}, {}}};
  NetplayClient client({}, {}, 1, 0, true, 0, {}, Matchmaking::DIRECT, seats);
  ENetPeer live{{1, 42001}}, retired{{1, 42001}};
  client.server_ = {&retired};
  client.active_connections_[peer_key(&live)][&live] = {1, false};
  client.active_connections_[peer_key(&retired)][&retired] = {1, false};
  receive_pad(client, live, 1);
  assert(disconnects == 1 && client.server_[0] == &live);
  assert(client.active_connections_.at(peer_key(&retired)).at(&retired).is_disconnected);
  receive_ack(client, live, 1, 1);
  client.ack_timers_[0].push_back({2, 900});
  receive_ack(client, retired, 1, 2);
  receive_pad(client, retired, 1, 2, 2, 102);
  assert(client.last_frame_acked_[0] == 1 && client.ack_timers_[0].size() == 1);
  assert(client.remote_checksums_[0].frame == 1 && client.remote_pad_history_[1].size() == 1);
  assert(client.frame_offset_data_[0].buf.size() == 1 && acks_sent == 1 && client.retired_pad_traffic_ == 2);
  receive_ack(client, live, 1, 2);
  assert(client.last_frame_acked_[0] == 2 && client.ack_timers_[0].empty());

  const std::vector<TicketSeat> shared{{1, {1, 42001}, {}}, {2, {1, 42001}, {}}};
  NetplayClient teams({}, {}, 2, 0, true, 0, {}, Matchmaking::TEAMS, shared);
  teams.server_ = {&live, &retired};
  teams.active_connections_[peer_key(&live)][&live] = {1, false};
  teams.active_connections_[peer_key(&retired)][&retired] = {2, false};
  receive_pad(teams, live, 1);
  receive_pad(teams, retired, 2);
  receive_ack(teams, live, 1);
  receive_ack(teams, retired, 2);
  assert(teams.remote_pad_history_[1].size() == 1 && teams.remote_pad_history_[2].size() == 1);
  assert(teams.last_frame_acked_[0] == 1 && teams.last_frame_acked_[1] == 1 && disconnects == 1);
  assert(teams.unchecked_pad_traffic_ == 4 && !teams.retired_pad_traffic_);
  return 0;
#else
  const std::vector<TicketSeat> seats{{2, {1, 42002}, {}}, {1, {1, 42001}, {2, 43001}}};
  assert(ticket_seat(seats, 1, 42002) == 2);
  assert(ticket_seat(seats, 2, 43001) == 1);
  assert(ticket_seat(seats, 2, 43011) == 1);
  assert(ticket_seat(seats, 1, 42011) == -1);
  assert(ticket_seat({seats[0]}, 1, 42011) == 2); // sole remote behind a translated port
  assert(ticket_seat({seats[0], {1, seats[0].primary, {}}}, 1, 42002) == -1);

  NetplayClient client({}, {}, 2, 0, true, 0, {}, Matchmaking::TEAMS, seats);
  ENetPeer definite{{1, 42001}}, second{{1, 42002}}, ambiguous{{1, 42011}};
  client.server_ = {&definite, &second};
  client.ack_timers_[0].push_back({1, 900});
  client.ack_timers_[1].push_back({1, 800});

  receive_pad(client, definite, 2);
  receive_ack(client, definite, 2);
  assert(client.wrong_seat_pads_ == 1 && client.wrong_seat_acks_ == 1);
  assert(client.remote_pads_[2].empty() && client.remote_pad_history_[2].empty());
  assert(client.remote_checksums_[1].value == 0 && client.frame_offset_data_[1].buf.empty());
  assert(client.last_frame_acked_[1] == 0 && client.ack_timers_[1].size() == 1 && client.ping_us_[1] == 0);
  assert(acks_sent == 0 && disconnects == 0 && ambiguity_logs == 0);

  receive_pad(client, definite, 1);
  receive_ack(client, definite, 1);
  assert(client.remote_pads_[1].size() == 1 && client.remote_pads_[1].front()->buf[0] == 42);
  assert(client.remote_checksums_[0].value == 101 && client.frame_offset_data_[0].buf.size() == 1);
  assert(client.last_frame_acked_[0] == 1 && client.ack_timers_[0].empty() && client.ping_us_[0] == 100);
  assert(acks_sent == 1 && disconnects == 0 && ambiguity_logs == 0);

  // A same-host connection at a translated port keeps the old receive behavior.
  receive_pad(client, ambiguous, 2);
  receive_ack(client, ambiguous, 2);
  assert(client.remote_pads_[2].size() == 1 && client.remote_checksums_[1].value == 101);
  assert(client.last_frame_acked_[1] == 1 && client.ack_timers_[1].empty() && client.ping_us_[1] == 200);
  assert(acks_sent == 2 && disconnects == 0 && ambiguity_logs == 1);
  assert(client.wrong_seat_pads_ == 1 && client.wrong_seat_acks_ == 1);
  ack_progress_never_goes_back();
  newest_checksum_survives_reordering();
  packet_routing_and_bounds();
  legacy_packet_dispatch();
  delayed_selections_still_apply();
  std::puts("PAD and ACK ownership and bounded receive sequences passed");
#endif
}
