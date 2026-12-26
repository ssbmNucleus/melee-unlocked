// Private loopback room transport. No account, remote host or external matchmaking fallback.
#include "slippi_rotation.h"
#include "../abi/mu_wire.gen.h"
#include "test_env.h"
#include <enet/enet.h>
#include <chrono>
#include <cstdio>
#include <cstring>

namespace slippi::rotation {
namespace {
using Clock = std::chrono::steady_clock;
ENetSocket connection = ENET_SOCKET_NULL;
Clock::time_point deadline;
std::string pending;
uint8_t partial[MUW_ROTATION_RX_INVITE], state[MUW_ROTATION_RX_SIZE];
size_t used;
uint32_t queued_ready;

bool valid() {
  const unsigned n = muw_rotation_rx_count(partial);
  if (!n || n > 8 || muw_rotation_rx_notice(partial)[MUW_ROTATION_RX_NOTICE_BYTES - 1] ||
      muw_rotation_rx_me(partial) >= n || muw_rotation_rx_owner(partial) >= n ||
      muw_rotation_rx_end(partial) > n || muw_rotation_rx_last(partial) > n ||
      muw_rotation_rx_phase(partial) > MU_ROT_FINISH ||
      (muw_rotation_rx_phase(partial) && muw_rotation_rx_end(partial) < 2) ||
      muw_rotation_rx_revision(partial) <= muw_rotation_rx_revision(state)) return false;
  for (unsigned i = 0; i < n; ++i) {
    const auto* name = muw_rotation_rx_members_name(partial, i);
    if (!*name || name[9] || !muw_rotation_rx_members_port(partial, i)) return false;
    for (; *name; ++name)
      if (!((*name >= 'a' && *name <= 'z') || (*name >= 'A' && *name <= 'Z') ||
            (*name >= '0' && *name <= '9'))) return false;
  }
  return muw_rotation_rx_members_port(partial, muw_rotation_rx_me(partial)) == Matchmaking::local_peer.local_port;
}

bool open_room() {
  if (!enet_ready()) return false;
  ENetAddress address{};
  address.port = static_cast<uint16_t>(online::config().rotation_port.load());
  address.host = ENET_HOST_TO_NET_32(0x7f000001u);
  connection = enet_socket_create(ENET_SOCKET_TYPE_STREAM);
  if (connection == ENET_SOCKET_NULL || enet_socket_set_option(connection, ENET_SOCKOPT_NONBLOCK, 1) ||
      enet_socket_connect(connection, &address)) return false;
  enet_socket_set_option(connection, ENET_SOCKOPT_NODELAY, 1);
  deadline = Clock::now() + std::chrono::seconds(5);
  const unsigned port = Matchmaking::local_peer.local_port;
  const char* name = host::test_env::getenv("MELEE_TEST_ROTATION_NAME");
  char hello[24] = "ROT2";
  std::snprintf(hello + 4, 8, "%s", SLIPPI_SEMVER);
  hello[12] = static_cast<char>(port >> 8);
  hello[13] = static_cast<char>(port);
  if (name && *name) std::snprintf(hello + 14, 10, "%.9s", name);
  else std::snprintf(hello + 14, 10, "P%u", port);
  pending.assign(hello, sizeof hello);
  return true;
}

// Bound work per poll, including partial reads and back pressure. Never wait on a game frame.
bool pump() {
  if (pending.size() > 4096 || (!muw_rotation_rx_revision(state) && Clock::now() > deadline)) return false;
  if (!pending.empty()) {
    enet_uint32 events = ENET_SOCKET_WAIT_SEND;
    if (enet_socket_wait(connection, &events, 0)) return false;
    if (events) {
      ENetBuffer b;
      b.data = pending.data();
      b.dataLength = pending.size();
      int n = enet_socket_send(connection, nullptr, &b, 1);
      if (n < 0) return false;
      pending.erase(0, n);
    }
  }
  for (int i = 0; i < 16; ++i) {
    enet_uint32 events = ENET_SOCKET_WAIT_RECEIVE;
    if (enet_socket_wait(connection, &events, 0)) return false;
    if (!events) break;
    ENetBuffer b;
    b.data = partial + used;
    b.dataLength = sizeof partial - used;
    int n = enet_socket_receive(connection, nullptr, &b, 1);
    if (n <= 0) return false;
    used += n;
    if (used == sizeof partial) {
      if (!valid()) return false;
      std::memcpy(state, partial, sizeof partial);
      used = 0;
    }
  }
  return true;
}
}  // namespace

namespace rooms {
void close();
void command(const uint8_t*, std::vector<uint8_t>&, bool);
}
bool enabled() {
  return hosted() || (Matchmaking::local_peer.enabled && online::config().rotation_port > 0);
}

void close() {
  rooms::close();
  if (connection != ENET_SOCKET_NULL) enet_socket_destroy(connection);
  connection = ENET_SOCKET_NULL;
  pending.clear();
  queued_ready = 0;
  used = 0;
  std::memset(state, 0, sizeof state);
}

void command(const uint8_t* request, std::vector<uint8_t>& reply, bool released) {
  const auto op = muw_rotation_tx_op(request);
  if (!enabled() || op == MU_ROT_LEAVE) { close(); return; }
  if (hosted()) return rooms::command(request, reply, released);
  if (op == MU_ROT_CREATE || op == MU_ROT_JOIN) {
    close();
    if (!open_room()) close();
  }
  if (connection != ENET_SOCKET_NULL) {
    // A previous ENet host still accepts connections while retiring. Neither
    // fighter may dial until BOTH old ports have been released.
    if (op == MU_ROT_READY) queued_ready = muw_rotation_tx_round(request);
    else if (op != MU_ROT_POLL) {
      queued_ready = 0;
      pending.append(reinterpret_cast<const char*>(request), MUW_ROTATION_TX_INVITE);
    }
    if (queued_ready && released) {
      uint8_t ready[MUW_ROTATION_TX_SIZE]{};
      muw_rotation_tx_set_op(ready, MU_ROT_READY);
      muw_rotation_tx_set_round(ready, queued_ready);
      pending.append(reinterpret_cast<const char*>(ready), MUW_ROTATION_TX_INVITE);
      queued_ready = 0;
    }
    if (!pump()) close();
  }
  if (connection == ENET_SOCKET_NULL) muw_rotation_rx_set_error(state, 1);
  reply.assign(state, state + sizeof state);
}

Matchmaking::RotationPair pair() {
  Matchmaking::RotationPair result;
  if (!enabled() || muw_rotation_rx_phase(state) != MU_ROT_SELECT || muw_rotation_rx_me(state) >= 2)
    return result;
  result.local = muw_rotation_rx_me(state);
  result.round = muw_rotation_rx_round(state);
  for (unsigned i = 0; i < 2; ++i) {
    result.port[i] = static_cast<uint16_t>(muw_rotation_rx_members_port(state, i));
    result.name[i] = reinterpret_cast<const char*>(muw_rotation_rx_members_name(state, i));
  }
  return result;
}
}  // namespace slippi::rotation
