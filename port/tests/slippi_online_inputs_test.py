"""Slippi's local frame decisions, native reply, and match-boundary behavior."""
from pathlib import Path
import subprocess
import sys

from online_menu_test import ROOT, compiler_command, fixture, fixture_compiler


def main():
    online = (ROOT / "port/runtime/hle/slippi_online.cpp").read_text(encoding="utf-8")
    source = "".join(fixture.extract(online, function) for function in
                     ("be32", "append_u32", "should_advance_online_frame", "effective_delay",
                      "prepare_opponent_inputs", "handle_online_inputs", "setup_block_hash"))
    helpers = online.index("const std::vector<uint8_t>& shipped_match_info() {")
    source += online[helpers:online.index("void prepare_online_match_state", helpers)]
    match = fixture.extract(online, "prepare_online_match_state")
    # Run the actual serializer around a synthetic matchmaking ticket. The setup negotiation
    # between these two fragments is covered by item_switch_readiness_test.py.
    fixed_start = match.index("  q.assign(MUW_MATCH_STATE_RX_SIZE, 0);")
    ready = match.index("  muw_match_state_rx_set_local_ready")
    tail = match.index("  muw_match_state_rx_set_rng_offset")
    state = match.index("  muw_match_state_rx_set_connection_state(b, mm_state);")
    match_body = (match[fixed_start:match.index("  Matchmaking::ProcessState", fixed_start)] +
                  match[state:match.index("\n", state) + 1] +
                  match[ready:match.index("  if (g_netplay) {", ready)] +
                  match[tail:match.rindex("}")])
    flags = ["-std=c++17", *("-I" + str(ROOT / path) for path in
             ("port/runtime/host", "port/runtime/abi", "port/runtime/hle", "port/third_party"))]
    with fixture_compiler.executable("slippi-online-frame-policy",
                                     STUBS + source + B3_FIXTURE + match_body + CHECKS,
                                     compiler_command(), flags) as exe:
        if exe is None:
            return
        run = subprocess.run([str(exe)], check=True, timeout=10, capture_output=True, text=True)
        if "--capture-wire" in sys.argv:
            print(run.stdout, end="")
        else:
            expected = Path(__file__).with_name("fixtures") / "slippi-replies.hex"
            assert run.stdout == expected.read_text(encoding="ascii"), "Slippi reply bytes changed"


STUBS = r'''
#include <algorithm>
#include <array>
#include <cassert>
#include <cstdio>
#include <cstring>
#include <map>
#include <memory>
#include <optional>
#include <random>
#include <string>
#include <vector>
#define NetplayClient FixtureUnusedRealClient
#include "slippi_net.h"
#undef NetplayClient
#include "slippi_time_sync.h"
#include "slippi_gone_port.h"
#include "slippi_input_suggestions.h"
#include "early_input.h"
#include "mu_wire.gen.h"

using namespace slippi;
namespace content_wire = slippi::content_wire;
namespace host {
int speed_changes;
double speed;
void set_emulation_speed(double value) { speed = value; ++speed_changes; }
void log(const char*, ...) {}
struct { std::string replay_dir; } options;
double now_seconds() { return 42; }
unsigned retrace_count() { return 31; }
void input_mark_match_start() {}
void input_note_pad_frame(int) {}
int window_take_trace_mark() { return 0; }
namespace test_env { const char* getenv(const char*) { return nullptr; } }
namespace early_input {
void reset_stats() {}
template<class T, class U> void start(T, U) {}
void note_skipped() {}
void note_sent_pad(int, const uint8_t*) {}
void note_frame_done(bool, bool, const uint8_t*) {}
}
}

struct NetplayClient {
  using ChoiceVerdict = FixtureUnusedRealClient::ChoiceVerdict;
  enum class ConnectStatus { CONNECTED, FAILED };
  enum class DisconnectReason { NORMAL, POOR_PERFORMANCE };
  ConnectStatus status = ConnectStatus::CONNECTED;
  DisconnectReason reason = DisconnectReason::NORMAL;
  int offset_us = 0, match_ms = 0, forced = 0, dropped = 0, sent = 0;
  RemotePadOutput remotes[3];
  int LastPingMs() { return match_ms; }
  int CalcTimeOffsetUs() { return offset_us; }
  ConnectStatus GetSlippiConnectStatus() { return status; }
  DisconnectReason GetDisconnectReason() { return reason; }
  void ForceDisconnect(DisconnectReason why = DisconnectReason::NORMAL) {
    reason = why;
    status = ConnectStatus::FAILED;
    ++forced;
  }
  void FillDroppedPlayerInputs(int) {}
  std::unique_ptr<RemotePadOutput> GetSlippiRemotePad(int i, int, int = 0) {
    return std::make_unique<RemotePadOutput>(remotes[i]);
  }
  void EarlyPads(int, int, std::vector<host::early_input::Entry>&) {}
  void DropOldRemoteInputs(int) { ++dropped; }
  void SendSlippiPad(std::unique_ptr<Pad>) { ++sent; }
  void StartSlippiGame() {}
  int GetAndResetAvgPingMs() { return 0; }
} net;
NetplayClient* g_netplay = &net;
struct Matchmaker {
  struct Row { int port; std::string display_name; bool is_bot; };
  std::vector<Row> rows;
  std::vector<Row> GetPlayerInfo() { return rows; }
  unsigned RemotePlayerCount() { return 1; }
} mm;
Matchmaker* g_matchmaking = &mm;
struct UserFixture {
  struct Row { std::string uid, play_key, display_name; };
  Row GetUserInfo() { return {"fixture-id", "fixture-only", "Local Fixture"}; }
  void ResetOnlineCompatibility() {}
} user;
UserFixture* g_user = &user;
struct { int mode = Matchmaking::DIRECT; } g_last_search;
struct { int delay = 2; } g_config;

int g_trace_offset_us, g_fall_behind, g_fall_far_behind, g_frames_to_advance;
bool g_poor_performance_logged, g_currently_advancing;
int g_match_advances, g_gone_ports, g_checksums_compared, g_checksums_mismatched;
bool g_trace_desync_pending;
std::map<int, uint32_t> g_local_checksums;
int g_last_checksum_frame[3]{};
int remote_count = 3;
uint8_t bounded_remote_port_count() { return remote_count; }
bool opponent_runahead() { return false; }
bool early_inputs_accept() { return false; }
bool early_inputs_enabled() { return false; }
bool is_disconnected() { return net.status != NetplayClient::ConnectStatus::CONNECTED; }
bool should_skip_online_frame(int, int) { return true; }
bool official_matchmaking() { return true; }

struct Quality {
  bool should_terminate(int, int, int, bool, int64_t) { ++quality_calls; return poor; }
  static int quality_calls;
  static bool poor;
} g_quality;
int Quality::quality_calls;
bool Quality::poor;
struct {
  bool active = false;
  unsigned frames = 0;
  struct { void add(uint64_t) {} } ping;
  void begin(int) { active = true; }
} g_summary;
int g_stall_frame_counts[3]{};
int g_frames_to_skip, g_match_rollbacks_start, g_rollbacks, g_match_stalls, g_match_delay;
int g_match_input_waits, g_input_wait_frames, g_gone_own_frames, g_gone_last_frame[4];
bool g_currently_skipping, g_trace_open, g_match_auto_lcancel, g_ready_auto_lcancel, g_in_online_match;
struct { void Reset() {} } g_local_selections;
namespace net_trace {
enum { kWait = 1, kShed = 2, kAdvance = 4, kDesync = 8, kMark = 16,
       kMarkVisual = 32, kMarkInput = 64, kMarkAudio = 128 };
void take_presents() {}
void begin_match() {}
void file_begin(const char*, const char*) {}
}
struct {
  double wall;
  int frame, offset_us;
  uint16_t wait_frames, ping_ms;
  uint8_t flags, pad[PAD_DATA_SIZE];
} g_trace_record;
unsigned g_local_player_index;
std::shared_ptr<const std::array<std::string, 4>> g_hud_names;
namespace gecko_session { void match_started() {} }
void send_early_pad() {}
void send_suggestion() {}
void trace_close_tick() {}
std::string g_forced_error;
void finish_summary(const char*) {}
struct { int frames; } g_game_facts;
struct { const char* id = "fixture-match"; } g_recent_mm_result;
namespace report { void match_status(const std::string&, const std::string&, const char*, const char*, bool) {} }
'''


B3_FIXTURE = r'''
static void emit_reply(const char* label, const std::vector<uint8_t>& reply) {
  std::printf("%s ", label);
  for (uint8_t b : reply) std::printf("%02x", b);
  std::puts("");
}

namespace b3 {
struct Matchmaker {
  std::vector<UserInfo> rows;
  std::vector<UserInfo> GetPlayerInfo() const { return rows; }
  std::string GetPlayerName(int port) const {
    for (const auto& row : rows) if (row.port == port + 1) return row.display_name;
    return {};
  }
  std::string GetErrorMessage() const { return {}; }
  int LocalPlayerIndex() const { return 0; }
} mm;
Matchmaker* g_matchmaking = &mm;
int g_remote_player_index = 1;
namespace report {
uint8_t decide_rank(float, uint16_t placement, uint16_t, uint32_t) {
  return static_cast<uint8_t>(placement);
}
}
// These ASCII-only stubs keep text encoding outside the placement test.
std::string truncate_length_char(const std::string& s, int chars) { return s.substr(0, chars); }
std::string convert_string_for_game(const std::string& s, int chars) {
  auto out = truncate_length_char(s, chars);
  out.resize(2 * chars + 1);
  return out;
}
std::string convert_connect_code_for_game(const std::string& s) {
  auto out = s;
  out.resize(10);
  return out;
}

static void golden(const char* label, Matchmaking::ProcessState mm_state) {
  std::vector<uint8_t> q;
  std::vector<uint8_t> block(312, 0);
  block[0x61] = block[0x61 + 0x24] = 0;
  block[0x61 + 0x48] = block[0x61 + 0x6c] = 3;
  block[0xF] = 31;
  const bool ranked = mm_state == Matchmaking::CONNECTION_SUCCESS;
  const bool failed = mm_state == Matchmaking::ERROR_ENCOUNTERED;
  g_config.delay = 4;
  g_local_player_index = 0;
  g_last_search.mode = ranked ? Matchmaking::RANKED : Matchmaking::DIRECT;
  g_forced_error = failed ? "Fixture error" : "";
  mm.rows.clear();
  if (!failed) {
    UserInfo one;
    one.port = 1;
    one.display_name = "Local";
    one.connect_code = "LOC#1";
    one.uid = "fixture-local";
    one.ranked_rating = 1265.5f;
    one.ranked_mmr = 1300.25f;
    one.ranked_update_count = 260;
    one.ranked_global_placement = 15;
    one.ranked_regional_placement = 4;
    UserInfo two = one;
    two.port = 2;
    two.display_name = "Remote";
    two.connect_code = "REM#2";
    two.uid = "fixture-remote";
    two.ranked_global_placement = 23;
    two.is_bot = true;
    mm.rows = {two, one}; // the ticket order differs from the wire's port order
  }
  const uint8_t local_ready = !failed, remote_ready = ranked;
  const uint32_t rng_offset = ranked ? 0xdeadbeef : 0;
  const uint8_t sent_chat_message_id = ranked ? 23 : 0;
  const uint8_t chat_message_id = ranked ? 0 : 42, chat_message_player_idx = 1;
  const uint16_t alt_stage_mode = ranked ? 1 : 0;
  const std::string local_name = failed ? "" : "Local";
  std::string opp_name;
'''

CHECKS = r'''
  emit_reply(label, q);
}
} // namespace b3

static void golden_inputs(const char* label, std::vector<uint8_t> response) {
  // The random pad byte is the sole unpredictable part of these replies.
  assert(response.size() >= 559);
  response[558] = 0;
  emit_reply(label, response);
}

static void frame_clock_and_delay() {
  const int pulse = ONLINE_LOCKSTEP_INTERVAL;
  assert(!should_advance_online_frame(pulse - 1) && host::speed_changes == 0);
  assert(!should_advance_online_frame(pulse) && host::speed_changes == 1);
  assert(host::speed > .99 && host::speed < 1);
  assert(!should_advance_online_frame(pulse * 5) && g_match_advances == 0);
  g_config.delay = 5;
  assert(effective_delay() == 5);
  net.match_ms = 200;
  assert(effective_delay() == 5);
  g_config.delay = 0;
  assert(effective_delay() == 1);
}

static void reply_keeps_oldest_pad_and_checksum() {
  net.remotes[0] = {20, 18, 100, 1, false, 0, std::vector<uint8_t>(8 * PAD_FULL_SIZE, 11)};
  net.remotes[1] = {20, 19, 200, 2, false, 0, std::vector<uint8_t>(7 * PAD_FULL_SIZE, 22)};
  net.remotes[2] = {17, 0, 0, 3, true, 33, std::vector<uint8_t>(7 * PAD_FULL_SIZE, 33)};
  net.remotes[0].data[7 * PAD_FULL_SIZE] = 0xA7;
  g_local_checksums[18] = 100;
  g_local_checksums[19] = 201;
  std::vector<uint8_t> response;
  prepare_opponent_inputs(20, false, response);
  golden_inputs("inputs-connected", response);
  assert(response[0] == 1 && response[1] == 3);
  assert(g_checksums_compared == 2 && g_checksums_mismatched == 1 && g_trace_desync_pending);
  assert(be32(response.data() + 18) == 18 && be32(response.data() + 22) == 100);
  assert(response.at(response.size() - 1 - 3 * PAD_FULL_SIZE) == 1);
  assert(response.at(response.size() - 3 * PAD_FULL_SIZE) == 0xA7);
  net.status = NetplayClient::ConnectStatus::FAILED;
  prepare_opponent_inputs(20, false, response);
  golden_inputs("inputs-disconnected", response);
  assert(response[0] == 3);
  prepare_opponent_inputs(20, true, response);
  golden_inputs("inputs-skip", response);
  assert(response[0] == 2);
  net.status = NetplayClient::ConnectStatus::CONNECTED;
}

static void native_frame_command_and_roster_lifetime() {
  std::vector<uint8_t> reply;
  uint8_t request[27]{};
  const auto drive = [&](uint8_t frame, uint8_t leaving = 0) {
    request[3] = frame;
    request[26] = leaving;
    handle_online_inputs(request, sizeof request, reply);
  };
  mm.rows = {{1, "Remote One", false}, {1, "Duplicate", false}, {4, "Remote Four", false},
             {5, "Out of Range", false}, {0, "No Port", false}};
  g_local_player_index = 1;
  drive(1);
  assert(net.forced == 0 && g_hud_names);
  auto first = g_hud_names;
  assert((*first == std::array<std::string, 4>{"Remote One", "Local Fixture", "", "Remote Four"}));
  assert(g_trace_record.flags == net_trace::kShed);
  g_input_wait_frames = 1;
  drive(2);
  assert(g_trace_record.flags == net_trace::kWait);
  drive(1);
  assert(first == g_hud_names);
  assert(Quality::quality_calls == 0);
  g_last_search.mode = Matchmaking::RANKED;
  drive(2);
  assert(Quality::quality_calls == 1 && net.forced == 0);
  drive(3, 1);
  assert(reply.size() == 1 && reply[0] == 3 && net.forced == 1 && g_forced_error.empty());
  g_hud_names.reset();
  mm.rows[0].display_name = "New Roster";
  net.status = NetplayClient::ConnectStatus::CONNECTED;
  drive(1);
  assert(first != g_hud_names && (*g_hud_names)[0] == "New Roster" && (*first)[0] == "Remote One");
  Quality::poor = true;
  drive(2);
  drive(3);
  assert(net.reason == NetplayClient::DisconnectReason::POOR_PERFORMANCE);
  assert(g_forced_error.find("poor network quality") != std::string::npos);
}

static void match_info_starts_fresh() {
  std::vector<uint8_t> before, after, other;
  auto& setup_a = match_info_for_poll(true, before);
  assert(setup_a.size() == MUW_MATCH_STATE_RX_GAME_INFO_BYTES);
  // A prior Item Switch mask, remote costume and recovery percent left untouched by the next poll.
  setup_a[0x20] = 0;
  setup_a[0x63] = 5;
  setup_a[0x71] = 77;
  auto& setup_b = match_info_for_poll(true, after);
  auto& setup_b_fresh = match_info_for_poll(true, other);
  assert(setup_b == shipped_match_info() && setup_b == setup_b_fresh);
  assert(setup_a != setup_b && setup_b[0x20] == 0xff);
  const auto setup_hash = [](const auto& block) {
    return setup_block_hash(block, 2, 99, 5, {}, "", {}, 0);
  };
  assert(setup_hash(setup_b) == setup_hash(setup_b_fresh));

  // A lobby containing an older build deliberately keeps the legacy setup-hash input.
  auto& legacy = match_info_for_poll(false, before);
  legacy[0x20] = 0;
  assert(match_info_for_poll(false, after)[0x20] == 0);
  assert(match_info_for_poll(true, after)[0x20] == 0xff);
}

static void installed_fighters_hash_by_content() {
  std::vector<uint8_t> a(0x100, 0);
  auto b = a;
  a[0x60] = 0x23;
  b[0x60] = 0x24;
  std::array<slippi::content_wire::Sha256, PLAYER_COUNT_MAX> files{};
  files[0][0] = 9;
  const auto hash = [&](const auto& bytes) {
    return setup_block_hash(bytes, 2, 99, 5, {}, "", {}, 0, &files);
  };
  const auto expected = hash(a);
  assert(expected == hash(b));
  files[0][0] = 10;
  assert(expected != hash(b));
  files[0].fill(0);
  assert(hash(a) != hash(b));
}

int main() {
  frame_clock_and_delay();
  reply_keeps_oldest_pad_and_checksum();
  native_frame_command_and_roster_lifetime();
  installed_fighters_hash_by_content();
  match_info_starts_fresh();
  b3::golden("match-error", Matchmaking::ERROR_ENCOUNTERED);
  b3::golden("match-connecting", Matchmaking::OPPONENT_CONNECTING);
  b3::golden("match-ranked", Matchmaking::CONNECTION_SUCCESS);
}
'''


if __name__ == "__main__":
    main()
