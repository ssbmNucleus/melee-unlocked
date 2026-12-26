"""Feed build packets through the production reader and writer without an ENet connection."""
from online_menu_test import OnlineMenuTest, ROOT, fixture


def main():
    hle = ROOT / "port/runtime/hle"
    net = (hle / "slippi_net.cpp").read_text(encoding="utf-8")
    online = (hle / "slippi_online.cpp").read_text(encoding="utf-8")
    provider = (ROOT / "port/mods/new_stage_provider.cpp").read_text(encoding="utf-8")
    packet = net[net.index("void Packet::append("):net.index("// Tests only (MELEE_TEST_MM_HOST")]
    build_case = net[net.index("    case NP_MSG_MU_BUILD:"):net.index("    case NP_MSG_MU_EARLY_PAD:")]
    stage_checks = net[net.index("bool NetplayClient::AllStageSeatsConnected"):
                       net.index("void NetplayClient::RefreshStages")]
    stage_checks += net[net.index("NetplayClient::StageChoice::Status NetplayClient::StageStatusLocked"):
                        net.index("NetplayClient::StageChoice::Status NetplayClient::StageStatus(")]
    stage_checks += fixture.extract(net, "NetplayClient::ResolveStage")
    program = r"""
#include <algorithm>
#include <cassert>
#include <sstream>
#define private public
#include "slippi_net.h"
#undef private
#include "product_identity.h"

namespace host {
template<class... Args> void log(const char*, Args...) {}
namespace test_env {
const char* getenv(const char*) { return nullptr; }
const char* automated_getenv(const char*) { return nullptr; }
}
namespace skins { bool enabled() { return false; } bool effects_enabled() { return false; } }
namespace online_fighters { bool enabled() { return false; } }
namespace gameplay { bool vanilla_only() { return false; } }
namespace release_scope {
constexpr int kNewStages = 0;
bool stages_enabled = true;
bool on(int) { return stages_enabled; }
bool gate(int c, const char*) { return on(c); }
}
namespace new_stages {
struct { int direct = 2, teams = 3; } context;
""" + fixture.extract(provider, "enabled") + r"""
}
}
namespace gx { uint32_t shield_color_online() { return 0; } }
namespace slippi {
namespace online {
bool early_inputs_accept() { return false; }
StageContentBridge g_stage_content{[](int mode) { return host::new_stages::enabled(nullptr, MU_MATCH_PEER, 0, mode) != 0; }, nullptr, nullptr};
""" + fixture.extract(online, "stage_content_enabled") + r"""
Config& config() {
  static Config settings;
  return settings;
}
}

NetplayClient::NetplayClient(std::vector<std::string>, std::vector<uint16_t>, uint8_t count,
                             uint16_t, bool, uint8_t player, std::vector<std::string>, int mode,
                             std::vector<TicketSeat>, RoomProof)
    : remote_player_count_(count), player_idx_(player), mode_(mode) {}
NetplayClient::~NetplayClient() = default;
int NetplayClient::SenderPort(_ENetPeer*) const { return 1; }
void NetplayClient::SendPrematchPing() {}
void NetplayClient::SendItemsChoice() {}
void NetplayClient::SendSquad() {}
constexpr uint8_t kItemSwitchSnapshot = 4;
uint8_t NetplayClient::ItemSwitchCoordinator() const { return 0; }
void NetplayClient::SendItemSwitch(uint8_t, uint8_t, uint32_t, ItemSwitchSettings) {}

Packet sent;
void NetplayClient::Send(Packet& packet) { sent = packet; }
""" + packet + fixture.extract(net, "NetplayClient::SendBuild") + fixture.extract(
        net, "NetplayClient::SquadRepeatsAllowed"
    ) + stage_checks + r"""
void NetplayClient::OnData(Packet& packet, _ENetPeer* peer) {
  uint8_t type = 0;
  packet >> type;
  switch (type) {
""" + build_case + r"""
  }
}
}

int main() {
  using namespace slippi;
  NetplayClient receiver({}, {}, 1, 0, true, 0, {}, Matchmaking::DIRECT);
  receiver.match_info_.remote[0].player_idx = 1;
  auto receive = [&](Packet build) {
    receiver.OnData(build, nullptr);
    assert(receiver.remote_build_[0].received);
    assert(receiver.remote_build_[0].product == product::kWireName);
    assert(receiver.remote_build_[0].items_rule && receiver.remote_build_[0].squad_rule);
    return receiver.SquadRepeatsAllowed();
  };

  Packet prefix;
  for (uint8_t byte : std::vector<uint8_t>{NP_MSG_MU_BUILD, 'M', 'U', 'B', 1, 1, 0, 0, 0,
                                          0, 0, MU_BUILD_CAPS2_GECKO, 0x0C, 0, 0})
    prefix << byte;
  const std::string word = product::kWireName;
  prefix << static_cast<uint8_t>(word.size());
  for (uint8_t byte : word) prefix << byte;
  prefix << uint8_t{1} << uint8_t{'1'};

  Packet review = prefix;
  review << uint8_t{MU_BUILD_CAPS4_ITEMS | MU_BUILD_CAPS4_SQUAD | 0x20};
  assert(!receive(review) && "retired caps4 bit does not advertise Squad Strike repeats");

  NetplayClient sender({}, {}, 1, 0, false, 1, {}, Matchmaking::DIRECT);
  sender.SendBuild();
  assert(sent.size() == prefix.size() + 2);
  assert((sent.data()[sent.size() - 2] & 0x20) == 0);
  assert((sent.data()[sent.size() - 2] & MU_BUILD_CAPS4_CUSTOM_STAGES) != 0);
  assert(sent.data()[sent.size() - 1] == (MU_BUILD_CAPS5_SQUAD_REPEATS | MU_BUILD_CAPS5_STAGE_REFRESH | MU_BUILD_CAPS5_FRESH_MATCH_INFO));
  assert(receive(sent));
  assert(receiver.remote_build_[0].custom_stages);
  assert(receiver.remote_build_[0].fresh_match_info);

  // The netlee-next build ends at caps4. Receiving one after a caps5 peer clears repeat support.
  Packet previous(sent.data(), sent.size() - 1);
  assert(!receive(previous));
  assert(!receiver.remote_build_[0].custom_stages);
  assert(!receiver.remote_build_[0].fresh_match_info);

  NetplayClient teams({}, {}, 1, 0, false, 1, {}, Matchmaking::TEAMS);
  teams.SendBuild();
  assert((sent.data()[sent.size() - 2] & MU_BUILD_CAPS4_CUSTOM_STAGES) != 0);
  for (int mode : {Matchmaking::RANKED, Matchmaking::UNRANKED, Matchmaking::PARTY}) {
    NetplayClient fixed({}, {}, 1, 0, false, 1, {}, mode);
    fixed.SendBuild();
    assert((sent.data()[sent.size() - 2] & MU_BUILD_CAPS4_CUSTOM_STAGES) == 0);
  }

  const content_wire::Stage stage{3, {1}, "Tower of Heaven"};
  const auto token = content_wire::kStageTokenFirst;
  for (int local = 0; local < PLAYER_COUNT_MAX; ++local) {
    NetplayClient lobby({}, {}, REMOTE_PLAYER_MAX, 0, false, local, {}, Matchmaking::TEAMS);
    lobby.status_ = NetplayClient::ConnectStatus::CONNECTED;
    lobby.local_stages_ = content_wire::StageList{static_cast<uint8_t>(local), {stage}};
    lobby.local_stage_pick_ = stage;
    for (int port = 0, remote = 0; port < PLAYER_COUNT_MAX; ++port) {
      if (port == local) continue;
      lobby.player_active_[port] = true;
      lobby.match_info_.remote[remote].player_idx = port;
      lobby.remote_build_[remote].received = lobby.remote_build_[remote].custom_stages = true;
      lobby.remote_stage_picks_[remote] = stage;
      lobby.remote_stages_[remote++] = content_wire::StageList{static_cast<uint8_t>(port), {stage}};
    }
    auto choices = lobby.StageChoices();
    assert(choices.size() == 1 && choices.front().status == content_wire::StageChoice::Available);
    for (int picker = 0; picker < PLAYER_COUNT_MAX; ++picker)
      assert(lobby.ResolveStage(picker, token, nullptr));

    const int changed = PLAYER_COUNT_MAX - 1;
    auto& entries = local == changed ? lobby.local_stages_->entries
                                     : lobby.remote_stages_[lobby.PlayerIdxFromPort(changed)]->entries;
    entries.front().content[0] ^= 2;
    choices = lobby.StageChoices();
    assert(choices.size() == 1 && choices.front().status == content_wire::StageChoice::CopyNeeded);

    entries.clear();
    choices = lobby.StageChoices();
    assert(choices.size() == 1 && choices.front().status == content_wire::StageChoice::CopyNeeded);

    lobby.player_active_[local == changed ? 0 : changed] = false;
    choices = lobby.StageChoices();
    assert(choices.size() == 1 && choices.front().status == content_wire::StageChoice::SeatLeft);
    for (int picker = 0; picker < PLAYER_COUNT_MAX; ++picker)
      assert(!lobby.ResolveStage(picker, token, nullptr));
  }

  host::release_scope::stages_enabled = false;
  sender.SendBuild();
  assert((sent.data()[sent.size() - 2] & MU_BUILD_CAPS4_CUSTOM_STAGES) == 0);
}
"""
    OnlineMenuTest().compile_fixture(
        "squad-build-capabilities", program, "-DMU_SQUAD=1", "-I", str(hle),
        "-I", str(ROOT / "port/runtime/host"), "-I", str(ROOT / "port/runtime/abi"),
    )


if __name__ == "__main__":
    main()
