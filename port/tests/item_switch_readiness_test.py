"""Run the production setup verdicts and Item Switch handlers with a simulated clock."""
import sys

from online_menu_test import OnlineMenuTest, ROOT, fixture
from source_test_helpers import body


def main():
    online = (ROOT / "port/runtime/hle/slippi_online.cpp").read_text(encoding="utf-8")
    net = (ROOT / "port/runtime/hle/slippi_net.cpp").read_text(encoding="utf-8")
    net_handlers = "".join(
        net[net.index(start):net.index(end, net.index(start))]
        for start, end in (
            ("constexpr uint8_t kItemSwitchVersion", "const char* const SLIPPI_SEMVER"),
            ("void Packet::append(", "// Tests only"),
            ("void NetplayClient::AutoLcancelSelection::CheckDeadline(", "// ---- Squad Strike"),
            ("NetplayClient::RemoteBuild NetplayClient::GetRemoteBuild(", "bool NetplayClient::EveryRemoteReadsGoneOwnFrames"),
            ("void NetplayClient::SendSetupHash(", "void NetplayClient::SendSlippiPadSuggestion"),
        )
    )
    items_start = net.index("    case NP_MSG_MU_ITEMS: {")
    items = net[items_start:net.index("    case NP_MSG_MU_ITEM_SWITCH:", items_start)]
    hash_state = online[online.index("struct SetupHashState {"):online.index("bool g_play_session_active")]
    item_gate = online[online.index("        if (items_choice.on) {"):
                       online.index("\n      }\n      // Squad Strike in Direct:", online.index("        if (items_choice.on) {"))]
    program = r"""
#include <algorithm>
#include <cassert>
#include <cstdio>
#include <cstring>
#include <optional>
#include <sstream>
#define private public
#include "slippi_net.h"
#undef private
#include "mu_item_switch.h"

struct _ENetPeer { struct { unsigned host, port; } address; };
using ENetPeer = _ENetPeer;
namespace host {
int skipped_hash_logs;
template<class... Args> void log(const char* format, Args...) {
  if (std::strstr(format, "has no setup hash; not checked")) ++skipped_hash_logs;
}
namespace test_env { const char* getenv(const char*) { return nullptr; } }
namespace skins { bool busy; bool match_files_working() { return busy; } }
}
namespace slippi {
static uint64_t now_ms = 1000;
uint64_t time_ms() { return now_ms; }
Matchmaking::LocalPeer Matchmaking::local_peer{};
bool local_auto_lcancel_rule() { return true; }

NetplayClient::NetplayClient(std::vector<std::string>, std::vector<uint16_t>, uint8_t count,
                             uint16_t, bool decider, uint8_t player, std::vector<std::string>, int mode,
                             std::vector<TicketSeat>, RoomProof)
    : remote_player_count_(count), is_decider_(decider), player_idx_(player), mode_(mode) {
  status_ = ConnectStatus::CONNECTED;
}
NetplayClient::~NetplayClient() = default;
void NetplayClient::SendAsync(std::unique_ptr<Packet> packet) { async_queue_.push_back(std::move(packet)); }
""" + net_handlers + 'int NetplayClient::SenderPort(ENetPeer* peer) const {' + body(net, 'SenderPort') + r"""}
void NetplayClient::OnData(Packet& packet, ENetPeer* peer) {
  uint8_t type;
  if (!(packet >> type)) return;
  switch (type) {
""" + items + r"""
  }
}
}
using namespace slippi;
static struct { Matchmaking::OnlinePlayMode mode = Matchmaking::TEAMS; } g_last_search;
static NetplayClient* g_netplay;
static NetplayClient::ItemSwitchSettings g_item_switch_draft;
static bool g_item_switch_draft_open, g_item_switch_draft_changed, g_item_switch_live_open;
static uint64_t g_item_switch_last_input_ms;
static std::optional<uint64_t> g_item_switch_snapshot_since_ms;
static struct { int items = 0; } g_recent_mm_result;
bool items_offered() { return true; }
bool in_online_menus() { return true; }
""" + hash_state + "".join(fixture.extract(online, name) for name in (
        "item_switch_snapshot_timed_out", "setup_hash_gate", "item_switch_command"
    )) + r"""
// All remote builds, selections and Items choices are known. Only the setup
// messages under test can keep the four-seat lobby in character select.
int poll_ready(std::string& why, bool local_ready = true) {
  bool remote_ready = true;
  const auto items_choice = g_netplay->Choice(ChoiceRule::Items);
  NetplayClient::ItemSwitchSettings item_settings;
  std::optional<uint32_t> item_switch_revision;
  bool waiting_for_item_switch_snapshot = false;
""" + item_gate + r"""
  if (item_switch_snapshot_timed_out(waiting_for_item_switch_snapshot)) return -1;
  if (!local_ready || !remote_ready) return 0;
  return setup_hash_gate(g_netplay->RemoteMachineCount(), 42, 77, item_switch_revision, &why);
}

void deliver_editor(NetplayClient& sender, _ENetPeer& peer) {
  auto& packet = *sender.async_queue_.front();
  uint8_t type;
  packet >> type;
  assert(type == NP_MSG_MU_ITEM_SWITCH);
  g_netplay->ReceiveItemSwitch(packet, &peer);
  sender.async_queue_.pop_front();
}

void check_auto_lcancel() {
  constexpr auto rule = ChoiceRule::AutoLcancel;
  for (int mode : {Matchmaking::DIRECT, Matchmaking::TEAMS}) {
    const int peers = mode == Matchmaking::DIRECT ? 1 : 3;
    NetplayClient client({}, {}, peers, 0, true, 0, {}, mode);
    client.sent_choices_ = static_cast<uint8_t>(rule);
    for (int i = 0; i < peers; ++i) {
      client.match_info_.remote[i].player_idx = i + 1;
      client.remote_build_[i].received = client.remote_build_[i].auto_lcancel_rule = true;
      client.auto_lcancel_[i].locked_at_ms = now_ms;
      client.auto_lcancel_[i].confirmed = 1;
    }
    const auto agreed = client.Choice(rule);
    assert(agreed.on && !agreed.pending && !agreed.unsupported);

    // The last seat declines, including when the first three seats in Teams all opted in.
    client.auto_lcancel_[peers - 1].confirmed = 0;
    const auto veto = client.Choice(rule);
    assert(!veto.on && !veto.pending && !veto.unsupported && veto.blocker == peers);

    // A received build from before the rule cannot opt in.
    client.auto_lcancel_[peers - 1].confirmed = -1;
    client.remote_build_[peers - 1].auto_lcancel_rule = false;
    const auto older_peer = client.Choice(rule);
    assert(!older_peer.on && !older_peer.pending && older_peer.unsupported && older_peer.blocker == peers);
  }
  std::puts("Auto L-cancel requires both Direct seats or all four Teams seats, with compatible builds.");
}

void check_direct_auto_lcancel_deadline() {
  constexpr auto assist_rule = ChoiceRule::AutoLcancel;
  NetplayClient client({}, {}, 1, 0, true, 0, {}, Matchmaking::DIRECT);
  _ENetPeer peer{{1, 2}};
  client.active_connections_["fixture"][&peer].player_idx = 1;
  client.match_info_.remote[0].player_idx = 1;
  client.sent_choices_ = uint8_t(assist_rule) | uint8_t(ChoiceRule::Items);
  auto& build = client.remote_build_[0];
  build.received = build.auto_lcancel_rule = build.items_rule = true;
  auto& assist = client.auto_lcancel_[0];
  assist.locked_at_ms = now_ms;
  now_ms += MU_SETUP_HASH_SETTLE_MS - 1;
  assert(client.Choice(assist_rule).pending && client.ItemsPending());
  ++now_ms;
  const auto deadline = client.Choice(assist_rule);
  assert(!deadline.pending && !deadline.on && deadline.unsupported && !client.ItemsPending());
  Packet late;
  late << uint8_t(NP_MSG_MU_ITEMS) << uint8_t('M') << uint8_t('U') << uint8_t('I')
       << uint8_t(1) << uint8_t(1) << uint8_t(0) << uint8_t(1);
  client.OnData(late, &peer);
  assert(assist.timed_out && assist.preview == -1 && assist.confirmed == -1);
  const auto after_late = client.Choice(assist_rule);
  assert(!after_late.pending && !after_late.on && after_late.unsupported);
}

void check_build_grace_boundary() {
  NetplayClient client({}, {}, 1, 0, true, 0, {}, Matchmaking::DIRECT);
  client.match_info_.remote[0].player_idx = 1;
  client.sent_choices_ = uint8_t(ChoiceRule::Items) | uint8_t(ChoiceRule::AutoLcancel);
  const uint64_t connected = now_ms;
  client.connected_at_ms_ = connected;
  now_ms = connected + kBuildWaitMs - 1;
  assert(client.ItemsPending() && client.Choice(ChoiceRule::AutoLcancel).pending);
  ++now_ms;
  const auto choice = client.Choice(ChoiceRule::AutoLcancel);
  assert(!client.ItemsPending() && !choice.pending && choice.unsupported && !choice.on);
}

void check_fresh_match_info_capability() {
  NetplayClient client({}, {}, 3, 0, true, 0, {}, Matchmaking::TEAMS);
  assert(!client.UsesFreshMatchInfo());
  client.sent_fresh_match_info_.store(true);
  for (auto& build : client.remote_build_) build.fresh_match_info = true;
  assert(client.UsesFreshMatchInfo());
  client.remote_build_[2].fresh_match_info = false;
  assert(!client.UsesFreshMatchInfo());  // a mixed or still-unannounced peer
  client.remote_build_[2].fresh_match_info = true;
  client.sent_fresh_match_info_.store(false);
  assert(!client.UsesFreshMatchInfo());  // our test client suppresses the capability
}

int main() {
#ifdef DIRECT_DEADLINE_ONLY
  check_direct_auto_lcancel_deadline();
#else
  check_auto_lcancel();
  check_build_grace_boundary();
  check_fresh_match_info_capability();
  {
    NetplayClient legacy({}, {}, 1, 0, true, 0, {}, Matchmaking::DIRECT);
    g_netplay = &legacy;
    host::skins::busy = true;   // no approval barrier: never hold a legacy peer
    std::string reason;
    assert(setup_hash_gate(1, 42, 77, std::nullopt, &reason) == 1 && reason.empty());
    assert(host::skipped_hash_logs == 1);
    g_setup_hash = {};
  }
  {
    NetplayClient client({}, {}, 1, 0, true, 0, {}, Matchmaking::DIRECT);
    g_netplay = &client;
    client.remote_build_[0].setup_hash = true;
    std::string why;
    auto gate = [&](uint64_t inputs) { return setup_hash_gate(1, inputs, 77, std::nullopt, &why); };
    assert(gate(41) == 0 && client.async_queue_.empty());
    now_ms += 1499;
    client.setup_hash_[0] = {true, {1, 42, 77}};
    assert(gate(42) == 0 && client.async_queue_.empty());
    ++now_ms;
    assert(gate(42) == 1 && client.async_queue_.size() == 1);
    g_setup_hash = {};   // approval withdrawn: the same unfinished file cannot hold us again
    assert(gate(42) == 1 && client.async_queue_.size() == 2);
    host::skins::busy = false;
    g_setup_hash = {};
  }
  NetplayClient receiver({}, {}, 3, 0, false, 1, {}, Matchmaking::TEAMS);
  NetplayClient coordinator({}, {}, 3, 0, true, 0, {}, Matchmaking::TEAMS);
  g_netplay = &receiver;
  std::array<_ENetPeer, 3> peers{{{{1, 1}}, {{1, 3}}, {{1, 4}}}};
  constexpr uint8_t remote_ports[] = {0, 2, 3};
  receiver.sent_choices_ = static_cast<uint8_t>(ChoiceRule::Items);
  for (int i = 0; i < 3; ++i) {
    receiver.server_.push_back(&peers[i]);
    receiver.match_info_.remote[i].player_idx = remote_ports[i];
    auto& build = receiver.remote_build_[i];
    build.received = build.setup_hash = build.items_rule = build.item_switch = true;
    build.items_choice = 1;
    if (i) receiver.setup_hash_[i] = {true, {remote_ports[i], 42, 77}};
  }
  coordinator.match_info_.remote[0].player_idx = 1;
  coordinator.match_info_.remote[1].player_idx = 2;
  coordinator.match_info_.remote[2].player_idx = 3;

  // The local player's port is not a remote index, including the four-player sentinel.
  Packet impostor;
  impostor << uint8_t(NP_MSG_MU_ITEM_SWITCH) << kItemSwitchVersion << kItemSwitchSnapshot
           << uint8_t(1) << uint8_t(1) << uint32_t(1) << uint8_t(MU_ITEM_SWITCH_MEDIUM)
           << uint32_t(0) << uint8_t(0) << uint32_t(1);
  uint8_t type;
  assert(impostor >> type);
  receiver.ReceiveItemSwitch(impostor, &peers[0]);
  assert(!receiver.item_switch_snapshot_received_);

  // Only the coordinator relays an authorized editor's updates.
  coordinator.server_ = {&peers[0], &peers[1], &peers[2]};
  coordinator.remote_build_[0].item_switch = true;
  receiver.SendItemSwitch(MU_ITEM_SWITCH_OPEN, 1, 0, {});
  auto& request = *receiver.async_queue_.front();
  assert(request >> type);
  coordinator.ReceiveItemSwitch(request, &peers[0]);
  assert(coordinator.item_switch_editors_ & (1u << 1));
  receiver.async_queue_.clear();
  coordinator.item_switch_editors_ = 0;
  coordinator.item_switch_revision_ = 0;
  coordinator.async_queue_.clear();

  std::string why;
  assert(poll_ready(why, false) == 0);
  now_ms += 120000;
  assert(poll_ready(why) == 0 && !g_setup_hash.have);
  const uint64_t locked_at = now_ms;
  now_ms = locked_at + kConnectTimeoutMs - 1;
  assert(poll_ready(why) == 0);
  ++now_ms;
  assert(poll_ready(why) == -1 && why.empty());
  now_ms = locked_at + 120000;
  assert(poll_ready(why) == -1 && !g_setup_hash.have);
  std::puts("Silent Teams coordinator reaches the eight-second disconnect deadline.");

  coordinator.SendItemSwitch(kItemSwitchSnapshot, 0, 0, {});
  deliver_editor(coordinator, peers[0]);
  assert(poll_ready(why) == 0);
  const auto defaults = receiver.GetItemSwitchMatchState();
  assert(!defaults.busy && defaults.revision == 0);
  assert(defaults.settings.frequency == MU_ITEM_SWITCH_MEDIUM && defaults.settings.mask == UINT32_MAX);
  receiver.setup_hash_[0] = {true, {0, 42, 77}};
  assert(poll_ready(why) == 1);
  std::puts("An untouched snapshot and matching approvals release Teams with Medium and the default set.");

  receiver.remote_build_[2].items_choice = 0;
  g_setup_hash = {};
  receiver.async_queue_.clear();
  assert(poll_ready(why) == 1 && receiver.async_queue_.size() == 1);
  coordinator.SetItemSwitchEditor(true);
  deliver_editor(coordinator, peers[0]);
  assert(receiver.GetSetupHash(0).received && poll_ready(why) == 1);

  std::vector<uint8_t> reply;
  const uint8_t open[]{MU_ITEM_SWITCH_OPEN}, close[]{MU_ITEM_SWITCH_CLOSE};
  assert(item_switch_command(open, sizeof open, reply) && reply.size() == 5);
  assert(receiver.GetItemSwitchMatchState().busy && poll_ready(why) == 1);
  assert(receiver.async_queue_.size() == 2);   // original approval and editor open
  assert(item_switch_command(close, sizeof close, reply) && poll_ready(why) == 1);
  assert(receiver.async_queue_.size() == 4 && receiver.async_queue_.back()->data()[0] == NP_MSG_MU_SETUP_HASH);
  std::puts("One player has Items off. Local and remote opens preserve readiness, and closing sends a fresh approval.");
#endif
}
"""
    defines = ('-DDIRECT_DEADLINE_ONLY',) if '--direct-deadline' in sys.argv else ()
    OnlineMenuTest().compile_fixture("item-switch-readiness", program,
                                    "-I", str(ROOT / "port/runtime/abi"), "-I", str(ROOT / "port/runtime/host"),
                                    "-D_GLIBCXX_ASSERTIONS", *defines)


if __name__ == "__main__":
    main()
