// Exhaustive bounded check of the rollback protocol, run on the production code.
//
// Two to four peers play a toy game. Each peer is the real game-side rollback loop (shim/mu_online.c
// inside the decomp's own scene loop, in rollback_model_game.c) answered by a real host-side input
// flow. There are two of those, and the checker drives either through one interface (HostApi):
//   slippi  the Slippi layer: the per-frame functions of port/runtime/hle/slippi_online.cpp and the
//           pad queue, send, receive and ack code of slippi_net.cpp
//   direct  the --p2p-* session: the per-frame members of mu_net/rollback_session.cpp over the whole
//           of mu_net/input_transport.cpp
// Both are cut out of their files unchanged at build time (tools/formal/extract_rollback_host.py)
// and compiled here inside small fixtures. A model network carries their packets and may delay,
// reorder, duplicate and lose them.
//
// The checker walks every schedule of that system inside the given bounds, breadth first, keeping
// each distinct state once, and checks the safety rules after every step and a liveness rule from
// every state. With --host both it runs the two hosts side by side on every schedule and reports
// the first step on which the two games differ. docs/formal-rollback.md states the rules and what
// the bounds leave out.
// SPDX-License-Identifier: GPL-2.0-or-later
#include <algorithm>
#include <array>
#include <cassert>
#include <chrono>
#include <climits>
#include <cmath>
#include <cstdarg>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <deque>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <random>
#include <sstream>
#include <string>
#include <tuple>
#include <unordered_map>
#include <vector>

#define NetplayClient FixtureUnusedRealClient
#include "slippi_net.h"
#include "mu_wire.gen.h"  // the extracted host code uses the generated layout accessors
#undef NetplayClient
#include "slippi_netplay_receive.h"
#include "slippi_time_sync.h"
#include "slippi_gone_port.h"
#include "slippi_input_suggestions.h"
#include "early_input.h"
#include <functional>
#include "session_types.h"
#include "early_input_rules.h"
#define private public    // the checker keeps and restores the transport's state (only this header is read that way)
#include "input_transport.h"
#undef private
#include "rollback_session.h"
#include "session_security.h"
#include "monocypher.h"
#include "rollback_model_game.h"

using namespace slippi;

// ---------------------------------------------------------------- the model's bounds
struct Bounds {
  int players = 2;      // peers in the match (the direct session plays two)
  int base = 148;       // first frame explored (the frames before it run in step, without faults)
  int frames = 4;       // frames explored after the base
  int delay = 2;        // input delay of every peer
  int capacity = 2;     // input packets in flight per sender and receiver; a newer one pushes the oldest out
  int acks = 1;         // acks in flight, the same way; 0: acks arrive at once
  int presses = 2;      // times a controller may change state (all players together)
  int drops = 0;        // packets the schedule may lose outright
  int dups = 0;         // packets it may deliver twice
  int syncs = 0;        // retraces on which the clock comparison reports a gap (halt or advance)
  int hitches = 0;      // retraces with a late or doubled pad timer
  int disconnects = 0;  // times a peer's connection may be declared lost
  int corrupts = 0;     // times a peer's game state may be flipped (a determinism fault)
  int inputs = 2;       // controller states to choose from each retrace
  bool strict = false;        // --host both: the two games must also agree on what is final and what is a guess, step by step
  bool stall_clock = false;   // keep the length of a wait for inputs exactly (the seven-second rule), on a clock of one frame a retrace
  int plant = 0;        // tests of the checker: 1 a delivered input packet has its newest pad changed, 2 six snapshot slots
  long max_states = 2000000;  // stop after this many (0: none); a state costs about 1 KB
  long states = 0;      // the number of states a complete search must count (0: any)
  bool liveness = true;
};
static Bounds B;
enum { kMaxFrame = 256, kMaxPlayers = 4 };
enum HostKind { kSlippi, kDirect };
static const char* const kHostNames[] = {"slippi", "direct"};

// ---------------------------------------------------------------- what the checker needs of a host
enum { kPads, kAck };
struct Wire {
  int kind = kPads, from = 0;   // an input packet or an ack, and the peer that sent it
  int hi = 0, lo = 0;           // input packet: the frames it carries; ack: the frame it names
  uint64_t age = 0;             // of two packets of one kind and sender, the lower was sent first
  int newest_pad = 0;           // input packet: where the pad of frame `hi` starts
};
struct HostApi {
  int id = 0;
  virtual ~HostApi() = default;
  virtual void on_inputs(const uint8_t* payload, unsigned size, std::vector<uint8_t>& reply) = 0;   // MU_CMD_ONLINE_INPUTS
  virtual void receive(const std::string& packet) = 0;
  virtual bool gone() const = 0;                        // this side's game has been told the match is over
  virtual void lose_connection() = 0;
  virtual void set_clock_gap(int32_t us) = 0;           // what the next clock comparison reports
  virtual void save(std::string& out) = 0;              // everything one step can leave for the next
  virtual void load(const char*& p) = 0;                // into a freshly made host
  virtual Wire wire(const std::string& packet) const = 0;      // a packet on its way to this host
  virtual bool useless(const std::string& packet) const = 0;   // it would change nothing here, now or later
};
static void model_send(int from, int to, const uint8_t* data, size_t size);   // to < 0: to every other peer

// Saving and restoring: each host names its fields once, and one of these two visits them.
template <class T> static void put(std::string& out, const T& v) { out.append((const char*)&v, sizeof v); }
template <class T> static void get(const char*& p, T& v) { std::memcpy(&v, p, sizeof v); p += sizeof v; }
using Pads = std::deque<std::unique_ptr<Pad>>;
using Sums = std::map<int32_t, uint32_t>;
struct Save {
  std::string& out;
  template <class T> void operator()(const T& v) { put(out, v); }
  void operator()(const Pads& pads) {
    put(out, (uint32_t)pads.size());
    for (const auto& pad : pads) { put(out, pad->frame); put(out, pad->checksum_frame); put(out, pad->checksum); out.append((const char*)pad->buf, PAD_FULL_SIZE); }
  }
  void operator()(const Sums& sums) {
    put(out, (uint32_t)sums.size());
    for (const auto& kv : sums) { put(out, kv.first); put(out, kv.second); }
  }
};
struct Load {
  const char*& p;
  template <class T> void operator()(T& v) { get(p, v); }
  void operator()(Pads& pads) {
    uint32_t n;
    get(p, n);
    for (uint32_t i = 0; i < n; ++i) {
      auto pad = std::make_unique<Pad>(0);
      get(p, pad->frame); get(p, pad->checksum_frame); get(p, pad->checksum);
      std::memcpy(pad->buf, p, PAD_FULL_SIZE); p += PAD_FULL_SIZE;
      pads.push_back(std::move(pad));
    }
  }
  void operator()(Sums& sums) {
    uint32_t n;
    get(p, n);
    for (uint32_t i = 0; i < n; ++i) { int32_t f; uint32_t c; get(p, f); get(p, c); sums[f] = c; }
  }
};

// ---------------------------------------------------------------- fixture: what the cut-out code calls
static bool g_verbose = false, g_progress = false;
static int g_log_host = 0;
static bool g_host_desync_logged = false;

namespace host {
void set_emulation_speed(double) {}
void vlog(const char* fmt, va_list args) {
  char line[512];
  vsnprintf(line, sizeof line, fmt, args);
  if (std::strstr(line, "DESYNC")) g_host_desync_logged = true;
  if (g_verbose) std::printf("      [host %c] %s\n", 'A' + g_log_host, line);
}
void log(const char* fmt, ...) {
  va_list args;
  va_start(args, fmt);
  vlog(fmt, args);
  va_end(args);
}
void* game_image = reinterpret_cast<void*>(1);   // the native game: the reply carries the eighth pad
struct { std::string replay_dir; } options;
double now_seconds() { return 0; }
unsigned retrace_count() { return 0; }
void input_mark_match_start() {}
void input_note_pad_frame(int) {}
int window_take_trace_mark() { return 0; }
namespace test_env { const char* getenv(const char*) { return nullptr; } }
namespace early_input {
void reset_stats() {}
template <class T, class U> void start(T, U) {}
void note_skipped() {}
void note_sent_pad(int, const uint8_t*) {}
void note_frame_done(bool, bool, const uint8_t*) {}
}  // namespace early_input
}  // namespace host

struct _ENetPeer { struct { uint32_t host; uint16_t port; } address; };   // host: the model peer at the other end
using ENetPeer = _ENetPeer;
struct ENetPacket { std::vector<uint8_t> bytes; };
enum { ENET_PACKET_FLAG_UNSEQUENCED = 2 };
static ENetPacket* enet_packet_create(const void* data, size_t size, int) {
  auto* p = new ENetPacket;
  p->bytes.assign((const uint8_t*)data, (const uint8_t*)data + size);
  return p;
}
static void enet_peer_send(ENetPeer* peer, int, ENetPacket* packet) {   // only acks go this way: byte 5 names the acker
  model_send(packet->bytes[5], (int)peer->address.host, packet->bytes.data(), packet->bytes.size());
  delete packet;
}
static void enet_peer_disconnect(ENetPeer*, int) {}
static std::string peer_key(ENetPeer*) { return "peer"; }
static void wakeup_thread(void*) {}

namespace slippi {
uint64_t time_us() { return 0; }

// std::atomic stand-ins the checker can copy.
template <class T> struct Cell {
  T v{};
  T load(std::memory_order = std::memory_order_seq_cst) const { return v; }
  void store(T x, std::memory_order = std::memory_order_seq_cst) { v = x; }
  T fetch_add(T d, std::memory_order = std::memory_order_seq_cst) { T old = v; v += d; return old; }
};

// The members the cut-out NetplayClient methods use, with the production names and types.
struct NetplayClient {
  enum class ConnectStatus { UNSET, INITIATED, CONNECTED, FAILED, DISCONNECTED };
  enum class DisconnectReason { NORMAL, POOR_PERFORMANCE };
  struct FrameTiming { int32_t frame = 0; uint64_t time_us = 0; };
  struct FrameOffsetData { int idx = 0; std::vector<int32_t> buf; };
  struct ActiveConnectionInfo { uint8_t player_idx = 0; bool is_disconnected = false; };
  struct ChecksumEntry { int32_t frame = 0; uint32_t value = 0; };

  int fx_id = 0;                 // which peer this is, also its port
  int fx_offset_us = 0;          // what CalcTimeOffsetUs answers this retrace (the schedule chooses)
  Cell<ConnectStatus> status_;
  Cell<uint32_t> pending_disconnect_reason_, disconnect_reason_;
  struct { void notify_all() {} } stage_refresh_;
  void* client_ = nullptr;
  std::mutex pad_mutex_, ack_mutex_, timing_mutex_;
  Pads local_pad_queue_;
  uint8_t remote_player_count_ = 1, player_idx_ = 0;
  MatchInfo match_info_;
  Cell<bool> player_active_[PLAYER_COUNT_MAX];
  Cell<int32_t> despawn_frames_[PLAYER_COUNT_MAX];
  int32_t last_frame_acked_[REMOTE_PLAYER_MAX] = {};
  std::deque<FrameTiming> ack_timers_[REMOTE_PLAYER_MAX];
  bool has_game_started_ = false;
  std::array<bool, REMOTE_PLAYER_MAX> remote_game_started_{};
  FrameTiming last_frame_timing_[REMOTE_PLAYER_MAX];
  FrameOffsetData frame_offset_data_[REMOTE_PLAYER_MAX];
  Pads remote_pads_[PLAYER_COUNT_MAX];
  std::deque<Pad> remote_pad_history_[PLAYER_COUNT_MAX];
  ChecksumEntry remote_checksums_[REMOTE_PLAYER_MAX];
  uint64_t ping_us_[REMOTE_PLAYER_MAX] = {};
  Cell<uint64_t> ping_sample_sum_us_, ping_sample_count_;
  Cell<uint32_t> last_ping_ms_, remote_ping_ms_[REMOTE_PLAYER_MAX], remote_count_seen_;
  std::unordered_map<std::string, std::map<ENetPeer*, ActiveConnectionInfo>> active_connections_;
  std::vector<ENetPeer*> server_;
  std::vector<TicketSeat> ticket_seats_;

  void setup(int id) {
    fx_id = id;
    player_idx_ = (uint8_t)id;
    remote_player_count_ = (uint8_t)(B.players - 1);
    for (int i = 0, j = 0; i < REMOTE_PLAYER_MAX; ++i, ++j) {
      if (j == id) ++j;
      match_info_.remote[i].player_idx = (uint8_t)j;
      if (i < remote_player_count_) player_active_[j].store(true);
    }
    status_.store(ConnectStatus::CONNECTED);
  }
  // Production helpers the cut-out code calls (slippi_net.h inline members).
  int RemotePortCount() const { return remote_player_count_; }
  uint8_t PlayerIdxFromPort(uint8_t port) const {
    for (int i = 0; i < remote_player_count_; ++i) if (match_info_.remote[i].player_idx == port) return (uint8_t)i;
    return 0xFF;
  }
  ConnectStatus GetSlippiConnectStatus() const { return status_.load(); }
  DisconnectReason GetDisconnectReason() const { return (DisconnectReason)disconnect_reason_.load(); }
  bool CheckPadSeat(ENetPeer*, uint8_t, NetMsg) { return true; }   // the ticket seat check, tested on its own
  void SendAsync(std::unique_ptr<Packet> packet) { model_send(fx_id, -1, packet->data(), packet->size()); }
  int LastPingMs() const { return 0; }
  uint32_t RemotePingMs(int) const { return 0; }
  double GetAndResetAvgPingMs() { return 0; }
  int32_t CalcTimeOffsetUs() { return fx_offset_us; }   // the clock comparison: chosen by the schedule
  void EarlyPads(int, int32_t, std::vector<host::early_input::Entry>&) {}
  // StartSlippiGame, the part that touches inputs (the rest resets menu state).
  void StartSlippiGame() {
    local_pad_queue_.clear();
    has_game_started_ = false;
    for (int i = 0; i < remote_player_count_; ++i) { last_frame_acked_[i] = 0; ack_timers_[i].clear(); }
  }
  // Cut out of slippi_net.cpp.
  void SendSlippiPad(std::unique_ptr<Pad> pad);
  std::unique_ptr<RemotePadOutput> GetSlippiRemotePad(int index, int max_frame_count, int32_t through_frame = INT32_MAX);
  void DropOldRemoteInputs(int32_t finalized_frame);
  void FillDroppedPlayerInputs(int32_t frame);
  void ForceDisconnectPlayer(uint8_t player_idx);
  void ForceDisconnect(DisconnectReason reason = DisconnectReason::NORMAL);
  void OnPad(Packet& packet, ENetPeer* peer);
  void OnAck(Packet& packet, ENetPeer* peer);
};

#include "rollback_net.inc"
}  // namespace slippi

namespace net_trace {
enum { kWait = 1, kShed = 2, kAdvance = 4, kDesync = 8, kMark = 16, kMarkVisual = 32, kMarkInput = 64, kMarkAudio = 128 };
void take_presents() {}
void begin_match() {}
void file_begin(const char*, const char*) {}
}  // namespace net_trace
namespace gecko_session { void match_started() {} }
namespace report { void match_status(const std::string&, const std::string&, const char*, const char*, bool) {} }
static void send_early_pad(int32_t, const uint8_t*) {}
static void send_suggestion(int32_t, uint32_t, const uint8_t*) {}
static inline uint32_t be32(const uint8_t* p) { return ((uint32_t)p[0] << 24) | ((uint32_t)p[1] << 16) | ((uint32_t)p[2] << 8) | p[3]; }
static inline void append_u32(std::vector<uint8_t>& q, uint32_t v) { for (int i = 3; i >= 0; --i) q.push_back((uint8_t)(v >> (8 * i))); }

// The Slippi layer as one peer's host: the process-wide state of slippi_online.cpp the per-frame
// functions use, as members, so several hosts fit in one process. The functions themselves are the
// production text.
struct Host : HostApi {
  NetplayClient net;
  struct Matchmaker {
    struct Row { int port; std::string display_name; bool is_bot; };
    std::vector<Row> GetPlayerInfo() { return {}; }
    unsigned RemotePlayerCount() { return (unsigned)(B.players - 1); }
  } mm;
  struct UserFixture {
    struct Row { std::string uid, play_key, display_name; };
    Row GetUserInfo() { return {"fixture", "fixture", "Fixture"}; }
    void ResetOnlineCompatibility() {}
  } user;
#define g_netplay (&net)
#define g_matchmaking (&mm)
#define g_user (&user)
  struct { int mode = Matchmaking::DIRECT; } g_last_search;
  struct Quality { bool should_terminate(int, int, int, bool, int64_t) { return false; } } g_quality;
  struct {
    bool active = false;
    unsigned frames = 0, held_up = 0, fell_behind = 0;
    struct { void add(uint64_t) {} } ping;
    void begin(int) { active = true; }
  } g_summary;
  struct Savestate {};
  std::vector<std::unique_ptr<Savestate>> g_available_savestates, g_active_savestates;
  uint32_t g_stall_frame_counts[REMOTE_PLAYER_MAX] = {};
  int g_frames_to_skip = 0, g_frames_to_advance = 0, g_fall_behind = 0, g_fall_far_behind = 0;
  bool g_currently_skipping = false, g_currently_advancing = false, g_poor_performance_logged = false;
  uint64_t g_match_rollbacks_start = 0, g_match_stalls = 0, g_match_input_waits = 0, g_match_advances = 0, g_rollbacks = 0;
  int g_input_wait_frames = 0, g_input_wait_latest = 0, g_input_wait_player = 0, g_match_delay = 0;
  int g_latched_delay = 0, g_trace_offset_us = 0;
  int g_gone_own_frames = -1;
  int32_t g_gone_last_frame[4] = {};
  uint32_t g_gone_ports = 0, g_checksums_compared = 0, g_checksums_mismatched = 0;
  bool g_trace_open = false, g_match_auto_lcancel = false, g_ready_auto_lcancel = false, g_in_online_match = false;
  bool g_trace_desync_pending = false;
  Sums g_local_checksums;
  int32_t g_last_checksum_frame[REMOTE_PLAYER_MAX] = {};
  struct { void Reset() {} } g_local_selections;
  struct {
    double wall;
    int frame, offset_us;
    uint16_t wait_frames, ping_ms;
    uint8_t flags, pad[PAD_DATA_SIZE];
  } g_trace_record{};
  unsigned g_local_player_index = 0;
  std::shared_ptr<const std::array<std::string, 4>> g_hud_names;
  std::string g_forced_error;
  struct { int frames; } g_game_facts{};
  struct { const char* id = "fixture-match"; } g_recent_mm_result;

  uint8_t bounded_remote_port_count() { return net.remote_player_count_; }
  bool opponent_runahead() { return false; }
  bool early_inputs_accept() { return false; }
  bool early_inputs_enabled() { return false; }
  bool is_disconnected() { return net.status_.load() != NetplayClient::ConnectStatus::CONNECTED; }
  bool official_matchmaking() { return false; }
  void trace_online_frame(const char*, int) {}
  void trace_close_tick() {}
  void finish_summary(const char*) {}

#include "rollback_online.inc"

  explicit Host(int peer) {
    id = peer;
    net.setup(peer);
    g_local_player_index = (unsigned)peer;
  }
  // Everything of a host that one step can leave for the next. Whatever is not listed here is rebuilt
  // from its defaults before every step (restoring makes a fresh host), so nothing unlisted can carry
  // over: counters for log lines, ping and timing samples (the schedule chooses the clock comparison
  // instead) and the session trace.
  template <class V> void fields(V&& v) {
    v(net.status_.v); v(net.local_pad_queue_);
    for (int i = 0; i < net.remote_player_count_; ++i) {
      const int port = net.match_info_.remote[i].player_idx;
      v(net.player_active_[port].v); v(net.last_frame_acked_[i]); v(net.remote_pads_[port]);
      v(net.remote_checksums_[i].frame); v(net.remote_checksums_[i].value);
      v(g_stall_frame_counts[i]); v(g_last_checksum_frame[i]);
    }
    v(g_input_wait_frames); v(g_frames_to_skip); v(g_frames_to_advance); v(g_currently_skipping); v(g_currently_advancing);
    v(g_local_checksums);
  }
  void save(std::string& out) override {
    // How long a wait has run only matters to the seven-second rule; without it, only whether one
    // runs (its log line). Local checksums every remote one has passed are never looked up again.
    int32_t compared = INT32_MAX;
    for (int i = 0; i < net.remote_player_count_; ++i) {
      if (!B.stall_clock) g_stall_frame_counts[i] = std::min<uint32_t>(g_stall_frame_counts[i], 1);
      compared = std::min(compared, g_last_checksum_frame[i]);
    }
    g_input_wait_frames = std::min(g_input_wait_frames, 1);
    g_local_checksums.erase(g_local_checksums.begin(), g_local_checksums.upper_bound(compared));
    fields(Save{out});
  }
  void load(const char*& p) override {
    fields(Load{p});
    g_in_online_match = g_summary.active = g_trace_open = net.has_game_started_ = true;
  }
  void on_inputs(const uint8_t* payload, unsigned size, std::vector<uint8_t>& reply) override {
    handle_online_inputs(payload, size, reply);
    if (reply.size() >= 559) reply[558] = 0;   // the random bits for the next pad: fixed, the toy game has no RNG specials
  }
  void receive(const std::string& bytes) override {   // NetplayClient::OnData, the two cases that carry inputs
    Packet packet((const uint8_t*)bytes.data(), bytes.size());
    ENetPeer peer{};
    peer.address.host = (uint8_t)bytes[5];
    uint8_t mid = 0;
    packet >> mid;
    if (mid == NP_MSG_SLIPPI_PAD) net.OnPad(packet, &peer);
    else if (mid == NP_MSG_SLIPPI_PAD_ACK) net.OnAck(packet, &peer);
  }
  bool gone() const override { return net.status_.load() != NetplayClient::ConnectStatus::CONNECTED; }
  void lose_connection() override { net.ForceDisconnect(); }
  void set_clock_gap(int32_t us) override { net.fx_offset_us = us; }
  Wire wire(const std::string& p) const override {
    const uint8_t* d = (const uint8_t*)p.data();
    Wire w;
    w.from = d[5];
    w.hi = w.lo = (int)be32(d + 1);
    w.age = (uint64_t)w.hi << 16;
    if (d[0] != NP_MSG_SLIPPI_PAD) { w.kind = kAck; return w; }
    const int count = ((int)p.size() - 14) / PAD_WIRE_SIZE;
    w.newest_pad = 14;
    w.lo = w.hi - count + 1;
    w.age |= 0xFFFF - count;   // of two resends of one frame the longer was sent before an ack came
    return w;
  }
  // An input packet with no frame past the newest one held and no newer checksum, an ack at or
  // below the newest ack. Both rules only tighten with time.
  bool useless(const std::string& p) const override {
    const uint8_t* d = (const uint8_t*)p.data();
    const Wire w = wire(p);
    const uint8_t pidx = net.PlayerIdxFromPort((uint8_t)w.from);
    if (w.kind == kAck) return w.hi <= net.last_frame_acked_[pidx];
    const auto& pads = net.remote_pads_[w.from];
    const auto& sum = net.remote_checksums_[pidx];
    const int32_t sum_frame = (int32_t)be32(d + 6);
    return w.hi <= (pads.empty() ? 0 : pads.front()->frame) && !(sum_frame > sum.frame || (sum_frame == sum.frame && sum.value == 0));
  }
#undef g_netplay
#undef g_matchmaking
#undef g_user
};

// The direct session as one peer's host: the members of RollbackSession::Impl the per-frame
// functions use. The handshake, the encryption and the agreement on further games are outside the
// model (mu_net_test covers them): packets travel opened, and the session starts verified.
namespace mu_net {
#include "rollback_p2p_constants.inc"
struct Session : HostApi {
  struct { void flush() {} } model_link, *link = &model_link;
  SessionOptions opt;
  SessionCounters counters;
  SessionDescriptor desc;
  SessionState state = SessionState::Ready;
  InputTransport transport;
  Sums checksums;
  crypto_blake2b_ctx transcript;
  Bytes32 digest{};
  std::vector<uint8_t> message, answer;
  uint64_t clock_us = 0;   // this side's clock: one host frame a retrace, and only while --stall-clock counts a wait

  uint64_t now() const { return clock_us; }
  void tick(uint64_t) {}             // the network pump: packets arrive as the schedule delivers them
  void advance_transcript() {}       // the input transcript feeds the result file, not the game
  void set_speed(double) {}
  void log(const char* fmt, ...) {
    va_list args;
    va_start(args, fmt);
    host::vlog(fmt, args);
    va_end(args);
  }
  bool send_plain(uint8_t, std::vector<uint8_t> bytes, bool) {
    std::memset(&bytes[bytes[0] == kMsgCommit ? 18 : 5], 0, 4);   // the send time: it only measures ping
    model_send(id, 1 - id, bytes.data(), bytes.size());
    return true;
  }

#include "rollback_p2p.inc"

  explicit Session(int peer) {
    id = peer;
    desc.input_delay = (uint8_t)B.delay;
    transport.reset(opt.game_frame_us);
  }
  // As Host::fields. Of the two pad rings only the frames that can still be read are kept: own pads
  // the peer has not acknowledged, and the peer's pads from the reply window's first frame on.
  template <class V> void fields(V&& v) {
    auto& t = transport;
    v(state); v(run.match_begun); v(run.last_frame); v(run.delay); v(run.peer_gone); v(run.wait_frames); v(clock_us);
    v(run.shedding); v(run.advancing); v(run.frames_to_shed); v(run.frames_to_advance); v(run.floor); v(run.last_compared);
    v(t.local_latest_); v(t.remote_latest_); v(t.peer_ack_); v(t.floor_); v(t.newest_remote_seen_);
    v(t.checksum_frame_); v(t.checksum_); v(t.remote_checksum_frame_); v(t.remote_checksum_);
    for (int32_t f = std::min(t.peer_ack_ + 1, t.local_latest_); f >= 1 && f <= t.local_latest_; ++f) v(t.local_[t.index(f)]);
    for (int32_t f = window_base(); f >= 1 && f <= t.remote_latest_; ++f) v(t.remote_[t.index(f)]);
    v(checksums);
  }
  void save(std::string& out) override {
    clock_us = B.stall_clock && run.wait_frames ? clock_us - run.wait_started_us : 0;   // only the length of a running wait matters
    run.wait_started_us = 0;
    run.wait_frames = std::min(run.wait_frames, 1);
    checksums.erase(checksums.begin(), checksums.upper_bound(run.last_compared));
    fields(Save{out});
  }
  void load(const char*& p) override { fields(Load{p}); }
  void on_inputs(const uint8_t* payload, unsigned, std::vector<uint8_t>& reply) override {
    if (B.stall_clock) clock_us += (uint64_t)opt.host_frame_us;
    // RollbackSession::on_inputs reads the payload; source_p2p.cpp then appends the early block.
    inputs(muw_online_inputs_tx_frame(payload), muw_online_inputs_tx_finalized_frame(payload), muw_online_inputs_tx_finalized_checksum(payload), (uint8_t)muw_online_inputs_tx_delay(payload), muw_online_inputs_tx_pad(payload), reply);
    early_block(muw_online_inputs_rx_latest_frame(reply.data(), 0), reply);
  }
  void receive(const std::string& p) override {   // Impl::on_packet, once the packet is opened
    answer.clear();
    if (transport.on_message((const uint8_t*)p.data(), p.size(), now(), answer) && !answer.empty()) send_plain(kChannelInput, answer, false);
    transport.offset_count_ = 0;   // no real send times: the schedule chooses the clock comparison
  }
  bool gone() const override { return run.peer_gone || !playable(); }
  void lose_connection() override { run.peer_gone = true; }   // Impl::tick, when the link says the connection is lost
  void set_clock_gap(int32_t us) override { transport.offsets_[0] = us; transport.offset_count_ = us != 0; }
  static int32_t le32(const uint8_t* d) { return (int32_t)(d[0] | d[1] << 8 | d[2] << 16 | (uint32_t)d[3] << 24); }   // the mu_net wire is little-endian
  Wire wire(const std::string& p) const override {
    const uint8_t* d = (const uint8_t*)p.data();
    Wire w;
    w.from = 1 - id;
    w.hi = w.lo = le32(d + 1);
    w.age = (uint64_t)w.hi << 40;
    if (d[0] != kMsgCommit) { w.kind = kAck; return w; }
    w.newest_pad = (int)kCommitHeader;
    w.lo = w.hi - d[5] + 1;
    w.age |= (uint64_t)le32(d + 14) << 20 | (uint32_t)le32(d + 6);   // a later COMMIT of one frame acknowledges no less
    return w;
  }
  // A COMMIT that brings no new frame, no newer acknowledgment and no other checksum pair; an ACK
  // at or below the newest. (A COMMIT of a frame carries that frame's checksum pair, always the same.)
  bool useless(const std::string& p) const override {
    const uint8_t* d = (const uint8_t*)p.data();
    const Wire w = wire(p);
    const auto& t = transport;
    if (w.kind == kAck) return w.hi <= t.peer_ack_;
    return w.hi <= t.remote_latest_ && le32(d + 14) <= t.peer_ack_ &&
           (w.hi < t.newest_remote_seen_ || (le32(d + 6) == t.remote_checksum_frame_ && (uint32_t)le32(d + 10) == t.remote_checksum_));
  }
};
}  // namespace mu_net

// ---------------------------------------------------------------- the world: the peers and a network
// With --host both there are two worlds, one per host implementation, taking the same steps.
struct World {
  int kind = kSlippi;
  std::string peer[kMaxPlayers];
  std::unique_ptr<HostApi> host[kMaxPlayers];
  std::vector<std::string> chan[kMaxPlayers];   // packets on their way to peer i, kept sorted
  int8_t truth[kMaxPlayers][kMaxFrame];         // the pad each peer sent for each frame (-1: not yet)
  int last_sent[kMaxPlayers];
  uint8_t corrupted[kMaxPlayers];
  int waited[kMaxPlayers];                      // --stall-clock: retraces in a row this peer's game was held back
  uint8_t heard[kMaxPlayers];                   // ... and which players' inputs have reached it, as bits
};
static World g_worlds[2];
static int g_world_count = 1;
static World* W = &g_worlds[0];   // the world the hosts and games now running belong to
#define EACH_WORLD for (int w_ = g_world_count; w_-- > 0 && (W = &g_worlds[w_]);)   // ends on the first, which stays current
static struct Used { uint8_t drop, dup, sync, hitch, disc, corrupt, press; } U;   // what the schedule has spent of its bounds
static int g_end = 0;                  // the frame every peer must settle through (the latest of their ends)
static int g_peer_end[kMaxPlayers];    // each peer explores `frames` frames from where the scripted steps left it
struct Action;
static std::vector<Action>* g_prefix = nullptr;   // scripted steps between the warm-up and the search
static std::string g_violation;

static void violate(const char* fmt, ...) {
  if (!g_violation.empty()) return;
  char line[2400];
  va_list args;
  va_start(args, fmt);
  vsnprintf(line, sizeof line, fmt, args);
  va_end(args);
  g_violation = line;
}

static std::unique_ptr<HostApi> make_host(int kind, int id) {
  if (kind == kDirect) return std::make_unique<mu_net::Session>(id);
  return std::make_unique<Host>(id);
}
static void deliver(int to, std::string bytes) {
  HostApi& h = *W->host[to];
  if (h.gone()) return;   // the connection is closed: nothing is read any more
  const int log_host = g_log_host;
  g_log_host = to;
  const Wire w = h.wire(bytes);
  if (w.kind == kPads) W->heard[to] |= 1 << w.from;
  if (w.kind == kPads && B.plant == 1 && g_end) bytes[w.newest_pad] ^= 1;   // once the search has started
  h.receive(bytes);
  g_log_host = log_host;
}
static void model_send(int from, int to, const uint8_t* data, size_t size) {
  const std::string p((const char*)data, size);
  for (int i = 0; i < B.players; ++i) {
    if (i == from || (to >= 0 && i != to)) continue;
    const Wire w = W->host[i]->wire(p);
    // Acks without delay or loss: the sender of the inputs learns at once that they arrived.
    if (w.kind == kAck && B.acks == 0) { deliver(i, p); continue; }
    auto& c = W->chan[i];
    if (std::find(c.begin(), c.end(), p) != c.end()) continue;   // an identical resend is already in flight
    c.push_back(p);
    // Bounded delay: with more than the bound of one kind and sender in flight, the oldest is lost.
    int count = 0, oldest = -1;
    uint64_t oldest_age = 0;
    for (size_t k = 0; k < c.size(); ++k) {
      const Wire other = W->host[i]->wire(c[k]);
      if (other.kind != w.kind || other.from != w.from) continue;
      ++count;
      if (oldest < 0 || other.age < oldest_age) { oldest = (int)k; oldest_age = other.age; }
    }
    if (count > (w.kind == kPads ? B.capacity : B.acks)) c.erase(c.begin() + oldest);
    // One order for every host, so a place in the channel names the same packet in both worlds.
    std::sort(c.begin(), c.end(), [&](const std::string& x, const std::string& y) {
      const Wire a = W->host[i]->wire(x), b = W->host[i]->wire(y);
      return std::make_tuple(a.kind, a.from, a.age, x) < std::make_tuple(b.kind, b.from, b.age, y);
    });
  }
}

extern "C" void rm_host_log(int host, const char* text) {
  if (g_verbose) std::printf("      [game %c] %s\n", 'A' + host, text);
}

// MU_CMD_ONLINE_INPUTS, as the host process answers it.
extern "C" int rm_host_inputs(int id, const unsigned char* payload, unsigned size, unsigned char* response,
                              unsigned capacity, unsigned* got) {
  std::vector<uint8_t> q;
  g_log_host = id;
  W->host[id]->on_inputs(payload, size, q);
  if (size == 27 && !q.empty() && (q[0] == 1 || q[0] == 4)) {
    // Not skipped and not disconnected: the pad went out stamped frame + delay.
    const int frame = (int)be32(payload) + payload[12];
    const uint8_t* pad = payload + 13;
    int code = pad[0] <= 1 ? pad[0] : 0x7F;
    for (int i = 1; i < 8; ++i) if (pad[i]) code = 0x7F;
    if (frame > 0 && frame < kMaxFrame) {
      if (W->last_sent[id] != 0 && frame != W->last_sent[id] + 1)
        violate("peer %c sent the pad of frame %d right after the pad of frame %d", 'A' + id, frame, W->last_sent[id]);
      if (W->truth[id][frame] >= 0 && W->truth[id][frame] != code)
        violate("peer %c sent two different pads for frame %d", 'A' + id, frame);
      W->truth[id][frame] = (int8_t)code;
      W->last_sent[id] = frame;
    }
  }
  const unsigned n = std::min<unsigned>((unsigned)q.size(), capacity);
  std::memcpy(response, q.data(), n);
  *got = n;
  return 0;
}

// ---------------------------------------------------------------- saving and restoring every world
// A packet that would change nothing at its receiver is as good as lost, and so is anything sent
// to a closed connection. Taking them out of the network merges states that behave the same.
static void prune_channels() {
  for (int to = 0; to < B.players; ++to) {
    const HostApi& h = *W->host[to];
    auto& c = W->chan[to];
    c.erase(std::remove_if(c.begin(), c.end(), [&](const std::string& p) { return h.gone() || h.useless(p); }), c.end());
  }
}
static std::string save_all() {
  std::string out;
  out.reserve(g_world_count * B.players * (rm_peer_size() + 1024));
  EACH_WORLD {
    prune_channels();
    for (int i = 0; i < B.players; ++i) { rm_canonicalize(&W->peer[i][0]); out += W->peer[i]; }
    for (int i = 0; i < B.players; ++i) {
      W->host[i]->save(out);
      put(out, (uint32_t)W->chan[i].size());
      for (const auto& pkt : W->chan[i]) { put(out, (uint32_t)pkt.size()); out += pkt; }
    }
    put(out, W->truth); put(out, W->last_sent); put(out, W->corrupted); put(out, W->waited); put(out, W->heard);
  }
  put(out, U);
  return out;
}
static void restore_all(const std::string& s) {
  const char* p = s.data();
  EACH_WORLD {
    for (int i = 0; i < B.players; ++i) { W->peer[i].assign(p, rm_peer_size()); p += rm_peer_size(); }
    for (int i = 0; i < B.players; ++i) {
      W->host[i] = make_host(W->kind, i);
      W->host[i]->load(p);
      uint32_t n;
      get(p, n);
      W->chan[i].clear();
      for (uint32_t k = 0; k < n; ++k) { uint32_t len; get(p, len); W->chan[i].emplace_back(p, len); p += len; }
    }
    get(p, W->truth); get(p, W->last_sent); get(p, W->corrupted); get(p, W->waited); get(p, W->heard);
  }
  get(p, U);
  assert(p == s.data() + s.size());
}

// Zero runs squeezed out: most of a state is zero.
static std::string squeeze(const std::string& s) {
  std::string out;
  for (size_t i = 0; i < s.size();) {
    if (s[i] == 0) {
      size_t run = 1;
      while (i + run < s.size() && s[i + run] == 0 && run < 0xFFFF) ++run;
      out.push_back(0); out.push_back((char)(run & 0xFF)); out.push_back((char)(run >> 8));
      i += run;
    } else out.push_back(s[i++]);
  }
  return out;
}
static std::string unsqueeze(const std::string& s) {
  std::string out;
  for (size_t i = 0; i < s.size();) {
    if (s[i] == 0) { out.append((size_t)((uint8_t)s[i + 1] | ((uint8_t)s[i + 2] << 8)), '\0'); i += 3; }
    else out.push_back(s[i++]);
  }
  return out;
}
struct Key {
  uint64_t a, b;
  bool operator==(const Key& o) const { return a == o.a && b == o.b; }
};
struct KeyHash { size_t operator()(const Key& k) const { return (size_t)k.a; } };
static Key key_of(const std::string& s) {
  uint64_t a = 1469598103934665603ull, b = 0x9E3779B97F4A7C15ull;
  size_t i = 0;
  for (; i + 8 <= s.size(); i += 8) {
    uint64_t w;
    std::memcpy(&w, s.data() + i, 8);
    a = (a ^ w) * 0x100000001B3ull;
    a ^= a >> 29;
    b = (b + w) * 0xD6E8FEB86659FD93ull;
    b ^= b >> 32;
  }
  for (; i < s.size(); ++i) {
    a = (a ^ (unsigned char)s[i]) * 0x100000001B3ull;
    b = (b + (unsigned char)s[i] + 1) * 0xD6E8FEB86659FD93ull;
    b ^= b >> 32;
  }
  return {a ^ s.size(), b};
}

// ---------------------------------------------------------------- actions
enum Kind : uint8_t { kTick, kDeliver, kDup, kDrop, kDisconnect, kCorrupt };
// What a clock comparison may report: in step, 4.8 frames ahead, 1.8 frames behind, 3.6 frames ahead.
enum { kInStep, kClocks = 4 };
static const int32_t kClockUs[kClocks] = {0, 80000, -30000, 60000};
static const char* const kClockNames[kClocks] = {"", " clock=ahead", " clock=behind", " clock=ahead-a-little"};
struct Action {
  uint8_t kind = 0, peer = 0;   // peer: who ticks, or who the packet is going to
  uint8_t a = 0;                // tick: the controller state; packet actions: index in the sorted channel
  uint8_t clock = 0, option = 0;
};
static std::string describe(const Action& x) {
  char s[96];
  const char p = 'A' + x.peer;
  switch (x.kind) {
    case kTick:
      snprintf(s, sizeof s, "tick %c input=%d%s%s", p, x.a, kClockNames[x.clock % kClocks],
               x.option == RM_OPT_DOUBLE_ALARM ? " timer=double" : x.option == RM_OPT_LATE_ALARM ? " timer=late" : "");
      break;
    case kDeliver: snprintf(s, sizeof s, "deliver %d to %c", x.a, p); break;
    case kDup: snprintf(s, sizeof s, "duplicate %d to %c", x.a, p); break;
    case kDrop: snprintf(s, sizeof s, "lose %d to %c", x.a, p); break;
    case kDisconnect: snprintf(s, sizeof s, "disconnect %c", p); break;
    default: snprintf(s, sizeof s, "corrupt %c", p); break;
  }
  return s;
}
static std::string encode(const Action& x) {
  char s[32];
  snprintf(s, sizeof s, "%d.%d.%d.%d.%d", x.kind, x.peer, x.a, x.clock, x.option);
  return s;
}

static RmView view(int i) {
  RmView v;
  rm_view(W->peer[i].data(), &v);
  return v;
}

struct Coverage {
  uint64_t rollbacks = 0, stalls = 0, advances = 0;
  unsigned deepest = 0;
} g_cover;

static void tick(int i, int input, int clock, int option) {
  HostApi& h = *W->host[i];
  const RmView before = view(i);
  h.set_clock_gap(kClockUs[clock % kClocks]);
  rm_retrace(&W->peer[i][0], i, input, option);
  h.set_clock_gap(0);
  const RmView after = view(i);
  g_cover.rollbacks += after.rollbacks - before.rollbacks;
  g_cover.stalls += after.skips - before.skips;
  g_cover.advances += after.advances - before.advances;
  g_cover.deepest = std::max(g_cover.deepest, after.max_depth);
  // S10, the seven-second rule: a wait for inputs ends the match after seven seconds and not
  // before, and after thirty while the missing player has not sent a first frame (still loading).
  if (B.stall_clock && !U.disc) {
    const int waited = W->waited[i];
    W->waited[i] = after.skips > before.skips ? waited + 1 : 0;
    bool started = true;
    for (int j = 0; j < B.players; ++j) started = started && (j == i || W->truth[j][B.delay + 1] >= 0);
    const int limit = 60 * (started ? 7 : 30);
    if (after.disconnected && !before.disconnected && waited < limit)
      violate("%s peer %c was told the match is over after waiting %d retraces for inputs; %d are allowed%s", kHostNames[W->kind],
              'A' + i, waited, limit, started ? "" : " while a player has not sent a first frame");
    // (For the host, a player has started once a first input of theirs has arrived.)
    if (W->waited[i] > 60 * ((W->heard[i] | 1 << i) + 1 == 1 << B.players ? 7 : 30) + 1)
      violate("%s peer %c still waits for inputs after %d retraces", kHostNames[W->kind], 'A' + i, W->waited[i]);
  }
  if (const char* v = rm_take_violation()) violate("%s peer %c: %s", kHostNames[W->kind], 'A' + i, v);
}

// One step, taken in every world. A packet step names a place in the receiver's sorted channel;
// where a world has no packet there (it was of no use to that host), the step does nothing.
static void apply(const Action& x) {
  if (x.kind == kTick) {
    if ((int)x.a != view(x.peer).last_input) ++U.press;
    if (x.clock != kInStep) ++U.sync;
    if (x.option) ++U.hitch;
  }
  U.dup += x.kind == kDup;
  U.drop += x.kind == kDrop;
  U.disc += x.kind == kDisconnect;
  U.corrupt += x.kind == kCorrupt;
  EACH_WORLD {
    auto& c = W->chan[x.peer];
    const std::string packet = x.kind >= kDeliver && x.kind <= kDrop && x.a < c.size() ? c[x.a] : std::string();
    if (x.kind == kTick) tick(x.peer, x.a, x.clock, x.option);
    else if (x.kind == kDisconnect) W->host[x.peer]->lose_connection();
    else if (x.kind == kCorrupt) { W->corrupted[x.peer] = 1; rm_corrupt(&W->peer[x.peer][0]); }
    else if (!packet.empty()) {
      if (x.kind != kDup) c.erase(c.begin() + x.a);
      if (x.kind != kDrop) deliver(x.peer, packet);
    }
  }
}

static bool faulty() { return U.disc || U.corrupt; }

static void actions(std::vector<Action>& out) {
  out.clear();
  for (int i = 0; i < B.players; ++i) {
    const RmView v = view(i);
    if (v.frame < g_peer_end[i] && !v.game_over && !v.rollback_load_failed) {
      const bool clock_read = v.frame % ONLINE_LOCKSTEP_INTERVAL == 0 && U.sync < B.syncs;
      for (int in = 0; in < B.inputs; ++in) {
        if (in != v.last_input && U.press >= B.presses) continue;
        for (int clock = 0; clock < (clock_read ? kClocks : 1); ++clock) out.push_back({kTick, (uint8_t)i, (uint8_t)in, (uint8_t)clock, 0});
        if (U.hitch < B.hitches) {
          out.push_back({kTick, (uint8_t)i, (uint8_t)in, kInStep, RM_OPT_DOUBLE_ALARM});
          out.push_back({kTick, (uint8_t)i, (uint8_t)in, kInStep, RM_OPT_LATE_ALARM});
        }
      }
    }
    size_t packets = 0;
    bool connected = false;
    for (int k = 0; k < g_world_count; ++k) {
      packets = std::max(packets, g_worlds[k].chan[i].size());
      connected = connected || !g_worlds[k].host[i]->gone();
    }
    for (size_t k = 0; k < packets; ++k) {
      out.push_back({kDeliver, (uint8_t)i, (uint8_t)k, 0, 0});
      if (U.dup < B.dups) out.push_back({kDup, (uint8_t)i, (uint8_t)k, 0, 0});
      if (U.drop < B.drops) out.push_back({kDrop, (uint8_t)i, (uint8_t)k, 0, 0});
    }
    if (U.disc < B.disconnects && connected) out.push_back({kDisconnect, (uint8_t)i, 0, 0, 0});
    if (U.corrupt < B.corrupts) out.push_back({kCorrupt, (uint8_t)i, 0, 0, 0});
  }
}

// ---------------------------------------------------------------- the safety rules
static void check_world() {
  const char* name = kHostNames[W->kind];
  for (int i = 0; i < B.players; ++i) {
    const RmView v = view(i);
    // S1, agreement: every frame a peer calls final ran with the pads every player really sent.
    // S3, no input lost or doubled: every body ran with the local pad sent for exactly that frame.
    for (int f = B.base; f < v.engine_frame && f < B.base + RM_HISTORY; ++f) {
      unsigned char pads[4];
      if (!rm_applied(W->peer[i].data(), f, pads)) continue;
      if (!v.disconnected && pads[i] != (unsigned char)W->truth[i][f])
        violate("%s peer %c ran frame %d with its own pad %d, but it sent %d for that frame", name, 'A' + i, f, pads[i], W->truth[i][f]);
      // (Before frame 76 a frame is final before the other pads exist: those pads are all zero by rule,
      // and the settle check compares what the peers ran once they do.)
      for (int j = 0; j < B.players; ++j)
        if (j != i && f < v.stable_finalized && !faulty() && W->truth[j][f] >= 0 && pads[j] != (unsigned char)W->truth[j][f])
          violate("%s peer %c calls frame %d final (finalized %d) but ran it with pad %d for player %c, who sent %d",
                  name, 'A' + i, f, v.stable_finalized, pads[j], 'A' + j, W->truth[j][f]);
    }
    if (v.stable_finalized > v.engine_frame)
      violate("%s peer %c calls frame %d final but has only run up to frame %d", name, 'A' + i, v.stable_finalized, v.engine_frame);
    // S5: without a fault, nobody may see a desync.
    if (!faulty() && (v.desync_displayed || v.desync_risk_displayed))
      violate("%s peer %c shows a desync in a run without faults (frame %d)", name, 'A' + i, v.engine_frame);
    if (!U.disc && !B.stall_clock && (v.disconnected || v.disconnect_displayed))
      violate("%s peer %c shows a disconnect nobody caused (frame %d)", name, 'A' + i, v.engine_frame);
  }
}
// The two hosts side by side: after the same steps both games must have run the same frames, sent
// the same pads and say the same about the match. With --strict they must also call the same
// frames final and hold the same guesses (the two reply windows differ by one frame after a burst).
static void compare_worlds() {
  World& s = g_worlds[0];
  World& d = g_worlds[1];
  for (int i = 0; i < B.players; ++i) {
    RmView a, b;
    rm_view(s.peer[i].data(), &a);
    rm_view(d.peer[i].data(), &b);
#define SAME(field) if (a.field != b.field) violate("the two hosts differ: peer %c has " #field " %d on %s and %d on %s", 'A' + i, (int)a.field, kHostNames[s.kind], (int)b.field, kHostNames[d.kind])
    SAME(frame); SAME(engine_frame); SAME(disconnected); SAME(game_over); SAME(desync_displayed);
    if (B.strict) { SAME(stable_finalized); SAME(rollback_active); SAME(savestate_predicting); SAME(toy); }
#undef SAME
    if (std::memcmp(s.truth[i], d.truth[i], sizeof s.truth[i]) != 0) violate("the two hosts differ: peer %c sent other pads", 'A' + i);
  }
}
static void check_state() {
  EACH_WORLD check_world();
  if (g_world_count == 2) compare_worlds();
  if (!faulty() && g_host_desync_logged) violate("a host logged a checksum mismatch in a run without faults");
}

// ---------------------------------------------------------------- liveness under fair delivery
// From any state: stop all faults, deliver every packet, let each peer tick in turn. Every peer
// must then reach the end of the explored frames with every frame up to it final, and all with the
// same game state at that frame.
static bool settled_peer(const RmView& v, int end) {
  return v.game_over || (v.stable_finalized >= end && !v.rollback_active);
}
static void drain_channels() {
  for (int guard = 0; guard < 200; ++guard) {
    bool any = false;
    for (int i = 0; i < B.players; ++i)
      while (!W->chan[i].empty()) {
        const std::string p = W->chan[i].front();
        W->chan[i].erase(W->chan[i].begin());
        deliver(i, p);
        any = true;
      }
    if (!any) break;
  }
}
// What must hold once every peer has settled. Returns the failure, or nothing.
static std::string settled_wrong(int end) {
  std::string why;
  EACH_WORLD {
    const char* name = kHostNames[W->kind];
    bool differ = false, all_show = true;
    unsigned first = 0, state = 0;
    const bool known = rm_state_before(W->peer[0].data(), g_end + 4, &first) != 0;
    for (int i = 0; i < B.players; ++i) {
      // S6, detection: games that differ on a frame all call final must all say so.
      differ = differ || (known && rm_state_before(W->peer[i].data(), g_end + 4, &state) && state != first);
      all_show = all_show && view(i).desync_displayed;
      unsigned char mine[4], theirs[4];
      for (int f = B.base; f < end && !faulty() && i > 0; ++f)
        if (rm_applied(W->peer[0].data(), f, theirs) && rm_applied(W->peer[i].data(), f, mine) && std::memcmp(mine, theirs, 4) != 0)
          why = std::string(name) + ": peers A and " + char('A' + i) + " settled on different pads for frame " + std::to_string(f);
    }
    if (U.corrupt && !U.disc && differ && !all_show)
      why = std::string(name) + ": the games differ at frame " + std::to_string(g_end + 4) + " and not all of them show a desync";
  }
  // The two hosts: the same game state once every frame of the window is final.
  unsigned ends[2] = {};
  if (g_world_count == 2 && !faulty() && rm_state_before(g_worlds[0].peer[0].data(), end, &ends[0]) &&
      rm_state_before(g_worlds[1].peer[0].data(), end, &ends[1]) && ends[0] != ends[1])
    why = "the two hosts settled on different games at frame " + std::to_string(end);
  return why;
}
static std::unordered_map<Key, uint8_t, KeyHash> g_fair_memo;
static bool fair_run(std::string* why) {
  // After a state fault the games run twelve frames on, so the checksums have time to cross.
  const int end = g_end + (U.corrupt ? 12 : 0);
  std::vector<Key> seen;
  const int rounds = 6 * B.frames + 120 + (B.stall_clock ? 2000 : 0);
  for (int round = 0; round < rounds; ++round) {
    bool settled = true;
    EACH_WORLD for (int i = 0; i < B.players; ++i) settled = settled && settled_peer(view(i), end);
    const std::string wrong = settled ? settled_wrong(end) : "";
    if (!settled) {
      const Key k = key_of(save_all());
      auto memo = g_fair_memo.find(k);
      settled = memo != g_fair_memo.end() && memo->second;
      if (!settled) seen.push_back(k);
    }
    if (settled) {
      if (why) *why = wrong;
      if (wrong.empty()) for (const Key& s : seen) g_fair_memo[s] = 1;
      return wrong.empty();
    }
    EACH_WORLD {
      // A lost connection ends for every side (ENet tells the others, or their seven-second wait runs out).
      bool lost = false;
      for (int i = 0; i < B.players; ++i) lost = lost || W->host[i]->gone();
      for (int i = 0; i < B.players && lost; ++i) if (!W->host[i]->gone()) { W->host[i]->lose_connection(); U.disc |= 1; }
      drain_channels();
      for (int i = 0; i < B.players; ++i) {
        // A game that is over keeps running and sending pads until its scene ends: the others need them.
        if (!settled_peer(view(i), end) || view(i).game_over) tick(i, 0, kInStep, 0);
        drain_channels();
      }
    }
    if (g_violation.empty()) check_state();
    if (!g_violation.empty()) { if (why) *why = "while settling: " + g_violation; return false; }
  }
  if (why) {
    char s[300];
    const RmView a = view(0), b = view(1);
    snprintf(s, sizeof s, "with every packet delivered and no faults, the peers did not settle in %d rounds "
             "(%s: A frame %d final %d, B frame %d final %d, end %d)", rounds, kHostNames[W->kind], a.frame, a.stable_finalized, b.frame, b.stable_finalized, end);
    *why = s;
  }
  return false;
}

// ---------------------------------------------------------------- start, warm-up, search
static void initial_world() {
  U = Used{};
  g_end = 0;
  g_host_desync_logged = false;
  EACH_WORLD {
    const int kind = W->kind;
    *W = World{};
    W->kind = kind;
    std::memset(W->truth, -1, sizeof W->truth);
    for (int i = 0; i < B.players; ++i) {
      W->peer[i].assign(rm_peer_size(), '\0');
      rm_peer_init(&W->peer[i][0], i, B.players, B.delay, B.base);
      rm_set_slots(B.plant == 2 ? RM_SLOTS - 1 : RM_SLOTS);
      W->host[i] = make_host(kind, i);
      std::memset(&W->truth[i][1], 0, (size_t)B.delay);   // the first `delay` frames have no pad of their own: zero by rule
    }
    // The frames before the base: every game in step, every packet delivered at once.
    for (int guard = 0; guard < 4 * B.base + 100; ++guard) {
      bool done = true;
      for (int i = 0; i < B.players; ++i) {
        if (view(i).frame < B.base) { tick(i, 0, kInStep, 0); done = false; }
        drain_channels();
      }
      if (done) break;
    }
  }
  if (g_prefix)
    for (const Action& x : *g_prefix) {
      apply(x);
      restore_all(save_all());
    }
  U = Used{};   // the budgets count from the search's start
  for (int i = 0; i < B.players; ++i) g_end = std::max(g_end, g_peer_end[i] = view(i).frame + B.frames);
  check_state();
}

static void print_state() {
  EACH_WORLD {
    for (int i = 0; i < B.players; ++i) {
      const RmView v = view(i);
      std::printf("      %s %c: online frame %d, engine frame %d, final %d, predicting %d from %d, rollback %d, pending %d%s\n",
                  kHostNames[W->kind], 'A' + i, v.frame, v.engine_frame, v.stable_finalized, v.savestate_predicting, v.savestate_frame,
                  v.rollback_active, v.predicted_pending[0], v.disconnected ? ", disconnected" : "");
    }
    for (int i = 0; i < B.players; ++i)
      for (size_t k = 0; k < W->chan[i].size(); ++k) {
        const Wire w = W->host[i]->wire(W->chan[i][k]);
        if (w.kind == kAck) std::printf("      to %c #%zu: ack %d from %c\n", 'A' + i, k, w.hi, 'A' + w.from);
        else std::printf("      to %c #%zu: pads %d..%d from %c\n", 'A' + i, k, w.lo, w.hi, 'A' + w.from);
      }
  }
}

// One step as the search takes it: the step, then the safety rules.
static void step(const Action& x) {
  g_host_desync_logged = false;
  apply(x);
  if (g_violation.empty()) check_state();
}

// Runs a list of actions from the start, printing each step. Returns the violation, if any.
static std::string replay(const std::vector<Action>& trace, bool print, bool settle) {
  g_violation.clear();
  initial_world();
  if (print) { std::printf("  start (frames before %d ran in step, then the scripted steps)\n", B.base); print_state(); }
  size_t count = 0;
  for (const Action& x : trace) {
    g_verbose = print;
    if (print) std::printf("  %zu. %s\n", ++count, describe(x).c_str());
    step(x);
    g_verbose = false;
    if (print) print_state();
    if (!g_violation.empty()) return g_violation;
    restore_all(save_all());   // as the search does: only the listed state carries over
  }
  std::string why;
  if (settle) {
    g_verbose = print;
    if (print) std::printf("  then: every packet delivered, no more faults\n");
    fair_run(&why);
    g_verbose = false;
    if (print) print_state();
  }
  return why;
}

struct Node { uint32_t parent; Action via; };

static int search() {
  const auto started = std::chrono::steady_clock::now();
  g_violation.clear();
  g_fair_memo.clear();
  g_cover = {};
  initial_world();
  if (!g_violation.empty()) { std::printf("FAIL in the frames before the search: %s\n", g_violation.c_str()); return 1; }
  std::unordered_map<Key, uint32_t, KeyHash> seen;
  std::vector<Node> nodes;
  std::deque<std::pair<uint32_t, std::string>> frontier;
  const std::string first = save_all();
  seen[key_of(first)] = 0;
  nodes.push_back({0, {}});
  frontier.emplace_back(0, squeeze(first));
  uint64_t transitions = 0;
  size_t waiting = frontier.front().second.size(), peak = 0;   // bytes of states not yet expanded
  double last_progress = 0;
  std::vector<Action> acts;
  std::string failure;
  uint32_t failed_at = 0;
  Action failed_via{};
  bool failed_in_settle = false;
  if (B.liveness && !fair_run(&failure)) failed_in_settle = true;
  while (failure.empty() && !frontier.empty()) {
    const uint32_t id = frontier.front().first;
    const std::string state = unsqueeze(frontier.front().second);
    waiting -= frontier.front().second.size();
    frontier.pop_front();
    restore_all(state);
    actions(acts);
    const std::vector<Action> todo = acts;
    for (const Action& x : todo) {
      restore_all(state);
      step(x);
      ++transitions;
      if (!g_violation.empty()) { failure = g_violation; failed_at = id; failed_via = x; break; }
      const std::string next = save_all();
      const Key k = key_of(next);
      if (seen.find(k) != seen.end()) continue;
      const uint32_t nid = (uint32_t)nodes.size();
      seen[k] = nid;
      nodes.push_back({id, x});
      frontier.emplace_back(nid, squeeze(next));
      peak = std::max(peak, waiting += frontier.back().second.size());
      if (B.liveness) {
        restore_all(next);
        if (!fair_run(&failure)) { failed_at = nid; failed_in_settle = true; break; }
      }
    }
    if (B.max_states && (long)nodes.size() >= B.max_states) break;
    if (g_progress && (nodes.size() & 0xFFF) < 8) {
      const double t = std::chrono::duration<double>(std::chrono::steady_clock::now() - started).count();
      if (t - last_progress > 5) {
        last_progress = t;
        std::fprintf(stderr, "  ... %zu states, %zu waiting, %.0f s%c", nodes.size(), frontier.size(), t, 10);
      }
    }
  }
  const double seconds = std::chrono::duration<double>(std::chrono::steady_clock::now() - started).count();
  std::printf("%s: %zu states, %llu steps, %.1f s; seen along the way: %llu rollbacks (deepest %u frames), %llu stalled retraces, %llu advances; %zu MB of states waiting at most\n",
              failure.empty() ? (frontier.empty() ? "complete" : "stopped at the state limit") : "FAIL",
              nodes.size(), (unsigned long long)transitions, seconds, (unsigned long long)g_cover.rollbacks,
              g_cover.deepest, (unsigned long long)g_cover.stalls, (unsigned long long)g_cover.advances, peak >> 20);
  // The number of distinct states pins the behavior of both halves inside the bounds: any change to
  // what the code does there changes it. A test that passes --states is told when that happens.
  if (failure.empty() && frontier.empty() && B.states && (long)nodes.size() != B.states) {
    std::printf("FAIL: %ld states were expected. No rule is broken, but the code behaves differently inside these bounds: "
                "if that is intended, put the new number in the test.%c", B.states, 10);
    return 1;
  }
  if (failure.empty()) return frontier.empty() ? 0 : 2;
  std::vector<Action> t;
  for (uint32_t id = failed_at; id != 0; id = nodes[id].parent) t.push_back(nodes[id].via);
  std::reverse(t.begin(), t.end());
  if (!failed_in_settle) t.push_back(failed_via);
  std::printf("violated: %s\n", failure.c_str());
  std::printf("the schedule (%zu steps%s):\n", t.size(), failed_in_settle ? ", then fair delivery" : "");
  const std::string again = replay(t, true, failed_in_settle);
  std::printf("replayed: %s\n", again.empty() ? "(no violation on replay: the checker is at fault)" : again.c_str());
  g_violation = failure;
  std::string code;
  for (const Action& x : t) code += (code.empty() ? "" : " ") + encode(x);
  std::printf("to run it again: --trace \"%s\"%s\n", code.c_str(), failed_in_settle ? " --settle" : "");
  return 1;
}

// Steps as text. A to D is a tick of that peer with its controller as it was, a to d the same with
// the controller changed, > and < deliver the first packet to B and to A, and a number before a
// letter repeats it. Anything with a dot is a step in the search's own notation.
static std::vector<Action> decode(const char* text) {
  std::vector<Action> t;
  std::istringstream in(text);
  std::string word;
  int level[kMaxPlayers] = {};
  while (in >> word) {
    int k, p, a, c, o;
    if (std::sscanf(word.c_str(), "%d.%d.%d.%d.%d", &k, &p, &a, &c, &o) == 5) {
      t.push_back({(uint8_t)k, (uint8_t)p, (uint8_t)a, (uint8_t)c, (uint8_t)o});
      continue;
    }
    int repeat = 0;
    for (char ch : word) {
      if (ch >= '0' && ch <= '9') { repeat = repeat * 10 + (ch - '0'); continue; }
      const int peer = ch == '<' ? 0 : ch == '>' ? 1 : (ch | 0x20) - 'a';
      if (peer < 0 || peer >= kMaxPlayers) { std::printf("bad step %s\n", word.c_str()); std::exit(2); }
      if (ch >= 'a') level[peer] ^= 1;
      for (int n = 0; n < (repeat ? repeat : 1); ++n)
        t.push_back(ch == '<' || ch == '>' ? Action{kDeliver, (uint8_t)peer, 0, 0, 0} : Action{kTick, (uint8_t)peer, (uint8_t)level[peer], 0, 0});
      repeat = 0;
    }
  }
  return t;
}

int main(int argc, char** argv) {
  std::setvbuf(stdout, nullptr, _IONBF, 0);
  const char* trace = nullptr;
  std::string hosts = "slippi";
  const char* expect = nullptr;   // the run must end in a violation that says this
  bool settle = false, quiet = false;
  const std::map<std::string, int*> numbers = {
      {"--players", &B.players}, {"--base", &B.base}, {"--frames", &B.frames}, {"--delay", &B.delay}, {"--capacity", &B.capacity},
      {"--acks", &B.acks}, {"--presses", &B.presses}, {"--drops", &B.drops}, {"--dups", &B.dups}, {"--syncs", &B.syncs},
      {"--hitches", &B.hitches}, {"--disconnects", &B.disconnects}, {"--corrupts", &B.corrupts}, {"--inputs", &B.inputs},
      {"--plant", &B.plant}};
  for (int i = 1; i < argc; ++i) {
    const std::string a = argv[i];
    const char* value = i + 1 < argc ? argv[i + 1] : "";
    if (numbers.count(a)) { *numbers.at(a) = std::atoi(value); ++i; }
    else if (a == "--max-states") { B.max_states = std::atol(value); ++i; }
    else if (a == "--states") { B.states = std::atol(value); ++i; }
    else if (a == "--host") { hosts = value; ++i; }
    else if (a == "--trace") { trace = value; ++i; }
    else if (a == "--prefix") { static std::vector<Action> prefix; prefix = decode(value); g_prefix = &prefix; ++i; }
    else if (a == "--stall-clock") B.stall_clock = true;
    else if (a == "--strict") B.strict = true;
    else if (a == "--no-liveness") B.liveness = false;
    else if (a == "--settle") settle = true;
    else if (a == "--expect") { expect = value; ++i; }
    else if (a == "--quiet") quiet = true;
    else if (a == "--progress") g_progress = true;
    else { std::printf("unknown option %s\n", a.c_str()); return 2; }
  }
  g_world_count = hosts == "both" ? 2 : 1;
  g_worlds[0].kind = hosts == "direct" ? kDirect : kSlippi;
  g_worlds[1].kind = kDirect;
  const bool direct = hosts != "slippi";
  if (B.base + B.frames + 40 > kMaxFrame || B.frames + 30 > RM_HISTORY || rm_peer_size() > RM_PEER_BYTES || B.players < 2 || B.players > kMaxPlayers) {
    std::printf("bounds too large for this build\n");
    return 2;
  }
  if ((hosts != "slippi" && hosts != "direct" && hosts != "both") || (direct && B.players != 2) || (B.players != 2 && B.disconnects)) {
    std::printf("--host is slippi, direct or both; the direct session and a lost connection need two players\n");
    return 2;
  }
  std::printf("rollback model check: host %s, players %d, base %d, frames %d, delay %d, in flight %d+%d, presses %d, drops %d, dups %d, "
              "clock gaps %d, timer hitches %d, disconnects %d, corruptions %d%s\n", hosts.c_str(), B.players, B.base, B.frames, B.delay,
              B.capacity, B.acks, B.presses, B.drops, B.dups, B.syncs, B.hitches, B.disconnects, B.corrupts, B.stall_clock ? ", stall clock" : "");
  int result;
  if (trace) {
    g_violation = replay(decode(trace), !quiet, settle);
    std::printf("%s\n", g_violation.empty() ? "no violation" : ("violated: " + g_violation).c_str());
    result = !g_violation.empty();
  } else result = search();
  if (!expect) return result;
  const bool as_expected = result == 1 && g_violation.find(expect) != std::string::npos;
  std::printf("expected a violation that says '%s': %s\n", expect, as_expected ? "yes" : "NO");
  return as_expected ? 0 : 1;
}
