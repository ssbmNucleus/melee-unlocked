"""Execute the production ENet connection loop against a deterministic socket-free fake."""
from pathlib import Path
import subprocess
import sys
import unittest
import online_menu_test as menu
ROOT = Path(__file__).resolve().parents[2]

class SlippiFallbackTest(unittest.TestCase):
    def test_ticket_parser_preserves_one_entry_per_remote(self):
        source = (ROOT / 'port/runtime/hle/slippi_net.cpp').read_text()
        from source_test_helpers import body
        helpers = source[source.index('static const json* json_member('):source.index('uint64_t time_us()')]
        parser = source[source.index('static Matchmaking::ParsedTicket parse_ticket('):source.index('bool Matchmaking::ingest_ticket(')]
        fixture = ('#include "slippi_net.h"\n#include "slippi_address.h"\n'
                   '#include <nlohmann/json.hpp>\n#include <cctype>\n'
                   'using json=nlohmann::json;\nnamespace slippi {\n' + helpers +
                   'std::vector<std::string> User::GetDefaultChatMessages() {' + body(source,'GetDefaultChatMessages') + '}\n' +
                   'bool Matchmaking::IsBlockedMatch(OnlinePlayMode mode,const std::vector<std::string>& blocked,'
                   'const std::vector<UserInfo>& players,int local_index) {' + body(source,'IsBlockedMatch') + '}\n' +
                   parser + '}\n' + (ROOT / 'port/tests/slippi_ticket_test.cpp').read_text())
        menu.OnlineMenuTest().compile_fixture('39-slippi-ticket', fixture, '-I', str(ROOT / 'port/runtime/host'))

    def test_pad_seat_ownership(self):
        self.run_receive_fixture()

    @staticmethod
    def run_receive_fixture(*defines):
        source = (ROOT / 'port/runtime/hle/slippi_net.cpp').read_text()
        packet = source[source.index('static std::string peer_key('):source.index('// Tests only (MELEE_TEST_MM_HOST')]
        seat_check = menu.fixture.extract(source, 'NetplayClient::CheckPadSeat')
        from source_test_helpers import body
        sender = 'int NetplayClient::SenderPort(ENetPeer* peer) const {' + body(source, 'SenderPort') + '}\n'
        start = source.index('    case NP_MSG_SLIPPI_PAD: {', source.index('void NetplayClient::OnData('))
        dispatch = source[source.index('void NetplayClient::OnData('):start]
        transport = source[source.index('void NetplayClient::OnTransportData('):source.index('void NetplayClient::OnData(')]
        selections = source[source.index('void NetplayClient::WriteSelections('):source.index('std::unique_ptr<PlayerSelections> NetplayClient::ReadChatMessage(')]
        handlers = source[start:source.index('    case NP_MSG_SLIPPI_CHAT_MESSAGE:', start)]
        hash_start = source.index('    case NP_MSG_MU_SETUP_HASH: {', start)
        handlers += source[hash_start:source.index('    case NP_MSG_MU_PICK_PREVIEW:', hash_start)]
        fixture = (ROOT / 'port/tests/slippi_pad_seat_test.cpp').read_text()
        fixture = fixture.replace('// PRODUCTION_RECEIVE', packet + seat_check + sender + selections + transport + dispatch + handlers + '''
    case NP_MSG_MU_ARENA:
    case NP_MSG_MU_PICK_PREVIEW:
    case NP_MSG_MU_GECKO:
    case NP_MSG_MU_WARMUP:
      last_routed_message = mid;
      break;
    default:
      break;
  }
}
''')
        menu.OnlineMenuTest().compile_fixture('slippi-pad-seat', fixture, '-I', str(ROOT / 'port/runtime/host'),
                                              '-D_GLIBCXX_ASSERTIONS', *defines)

    def test_production_connect_loop(self):
        source = (ROOT / 'port/runtime/hle/slippi_net.cpp').read_text()
        start = source.index('void NetplayClient::ThreadFunc() {')
        end = source.index('  // Test only. MELEE_NET_LAG_MS', start)
        loop = source[start:end] + '}\n'
        menu.OnlineMenuTest().compile_fixture('39-slippi-fallback', r'''
#include "slippi_address.h"
#include <string>
#include <atomic>
#include <vector>
#include <map>
#include <algorithm>
#include <cstdint>
#include <cstdlib>
#include <cstdio>
#include <cstring>
#define CHECK(x) do { if(!(x)) { std::fprintf(stderr,"line %d: %s\n",__LINE__,#x); std::abort(); } ++checks; } while(0)
int checks=0, scenario=0, resets=0, connects=0;
uint64_t clock_ms=0, fallback_at=0;
struct ENetAddress { unsigned host=0; uint16_t port=0; };
unsigned public_host() { const unsigned char b[4]={203,0,113,2}; unsigned h; std::memcpy(&h,b,4); return h; }
struct ENetPeer { ENetAddress address; } lan{{1,41000}}, pub{{public_host(),42000}};
struct ENetHost { int socket=0,intercept=0; } host_object;
struct ENetPacket { unsigned char* data=nullptr; size_t dataLength=0; };
struct ENetEvent { int type=0; ENetPeer* peer=nullptr; ENetPacket* packet=nullptr; };
constexpr int ENET_EVENT_TYPE_RECEIVE=1, ENET_EVENT_TYPE_DISCONNECT=2, ENET_EVENT_TYPE_CONNECT=3;
int yg_enet_is_socket(int) { return 0; } bool yg_enet_enabled() { return true; }
void enet_packet_destroy(ENetPacket*) {}
void enet_peer_reset(ENetPeer*) { ++resets; }
void disable_packet_throttle_drops(ENetPeer*) {}   // Slippi 3.7.0: every connected peer
ENetPeer* enet_host_connect(ENetHost*,const ENetAddress* a,int,int) {
 ++connects;fallback_at=clock_ms; CHECK(a->host==public_host() && a->port==42000); return &pub;
}
int enet_host_service(ENetHost*,ENetEvent* e,int ms) {
 clock_ms+=ms;
 if (scenario==0 && clock_ms==500) {e->type=ENET_EVENT_TYPE_CONNECT;e->peer=&lan;return 1;}
 if (scenario==1 && clock_ms==2500) {e->type=ENET_EVENT_TYPE_CONNECT;e->peer=&pub;return 1;}
 if (scenario==3 && clock_ms==2500) {e->type=ENET_EVENT_TYPE_CONNECT;e->peer=&lan;return 1;}
 if (scenario==3 && clock_ms==3000) {e->type=ENET_EVENT_TYPE_CONNECT;e->peer=&pub;return 1;}
 return 0;
}
namespace host { void log(const char*,...) {} }
namespace slippi {
uint64_t time_ms() {return clock_ms;}
constexpr uint64_t kConnectTimeoutMs=8000;   // slippi_net.h
constexpr int intercept_callback=1;
struct Packet {Packet(unsigned char*,size_t) {}};
struct ActiveConnectionInfo {int player_idx=0;};
unsigned peer_key(ENetPeer* p) {return p->address.host;}
class NetplayClient {
 public:
 enum class ConnectStatus { INITIATED,CONNECTED,FAILED };
 std::atomic<ConnectStatus> status_{ConnectStatus::INITIATED};
 std::atomic<bool> do_loop_{true};
 std::atomic<uint64_t> connected_at_ms_{0};
 int remote_player_count_=1,builds=0;
 ENetHost* client_=&host_object;
 std::vector<ENetPeer*> server_{&lan};
 std::vector<std::string> public_fallbacks_{"203.0.113.2:42000"};
 std::vector<int> failed_connections_;
 std::map<unsigned,std::map<ENetPeer*,ActiveConnectionInfo>> active_connections_;
 std::atomic<bool> player_active_[4]{};
 struct {struct {int player_idx=1;}remote[3];}match_info_;
 void* own_udp_ingress_=nullptr;
 void OnTransportData(const uint8_t*,size_t,ENetPeer*) {std::abort();}
 bool in_room_=false;
 struct {std::string proof;} room_;
 Packet* RoomPacket() {std::abort();}
 void Send(Packet&) {std::abort();}
 int RoomVerified() {std::abort();}
 void SendBuild() {++builds;}
 void ThreadFunc();
};
''' + loop + r'''
}
int main() {
 using namespace slippi;
 for(scenario=0;scenario<4;++scenario) {
   clock_ms=fallback_at=0;resets=connects=0;NetplayClient client;
   client.ThreadFunc();
   if(scenario==0) {
     CHECK(client.status_==NetplayClient::ConnectStatus::CONNECTED);
     CHECK(connects==0 && resets==0 && clock_ms==500 && client.server_[0]==&lan);
   } else {
     CHECK(connects==1 && fallback_at==2000 && client.server_.size()==1);
     CHECK(resets==(scenario==3 ? 2 : 1));
     if(scenario==2) {
       CHECK(client.status_==NetplayClient::ConnectStatus::FAILED && clock_ms==8000);
       CHECK(client.failed_connections_==std::vector<int>{0} && client.builds==0);
     } else {
       CHECK(client.status_==NetplayClient::ConnectStatus::CONNECTED && client.server_[0]==&pub);
       CHECK(client.active_connections_[public_host()][&pub].player_idx==1 && client.builds==1);
     }
   }
 }
 printf("production fallback loop: %d checks passed\n",checks);
}
''')

if __name__ == '__main__':
    if len(sys.argv) == 2 and sys.argv[1] in ('--duplicate-timing', '--retired-peer'):
        macro = 'CHECK_DUPLICATE_TIMING' if sys.argv[1] == '--duplicate-timing' else 'CHECK_RETIRED_PEER'
        try:
            SlippiFallbackTest.run_receive_fixture('-D' + macro)
        except subprocess.CalledProcessError as error:
            # Distinguish the fixture's negative assertion from compilation and launch problems.
            sys.exit(1 if len(error.cmd) == 1 and error.returncode == 1 else 2)
    else:
        unittest.main()
