// Slippi Online commands for matchmaking and peer input exchange.
// The game calls these in the lobby and for each networked match frame.
// SPDX-License-Identifier: GPL-2.0-or-later
#include "slippi_agent_lock.h"
#include "test_env.h"
#include "slippi_online.h"
#include "slippi_rotation.h"
#include "slippi_stage_pool.h"
#include "../abi/mu_item_switch.h"
#include "../abi/mu_wire.gen.h"
#include "gecko_session.h"
#include "slippi_ranked_policy.h"
#include "slippi_match_quality.h"
#include "../host/test_env.h"
#include "../host/public_build.h"   // log_id: other players' codes in a public build's log
#include "../host/gameplay_policy.h"
#include <atomic>
#include <future>
#include "netplay_summary.h"
#include "native_slippi_bridge.h"
#include "slippi_net.h"
#include "slippi_gone_port.h"
#include "slippi_time_sync.h"
#include "slippi_input_suggestions.h"
#include "slippi_report.h"
#include "host.h"
#include <chrono>
#include <thread>
#include "window.h"
#include "discord_presence.h"
#include "cosmetic_mods.h"
#include "net_trace.h"
#include "p2p_state.h"
#include "early_input.h"
#include "render_options.h"
#include "online_fighters.h"   // custom fighters online (docs/online-custom-content.md)
#include "squad_test_spec.h"   // Squad Strike in Direct: MELEE_TEST_ONLINE_SQUAD, mu_squad_wire.h
#include <algorithm>
#include <array>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <map>
#include <memory>
#include <optional>
#include <random>
#include <thread>

namespace slippi::online {
namespace {

Config g_config;
StageContentBridge g_stage_content{};

const char* local_matchmaking_error(int mode) {
  return mode < Matchmaking::RANKED || mode > Matchmaking::PARTY
             ? "Unsupported matchmaking mode" : nullptr;
}

// Command ids live in native_slippi_bridge.h, shared with the native game's call path.

inline uint32_t be32(const uint8_t* p) { return ((uint32_t)p[0] << 24) | ((uint32_t)p[1] << 16) | ((uint32_t)p[2] << 8) | p[3]; }
inline uint16_t be16(const uint8_t* p) { return (uint16_t)((p[0] << 8) | p[1]); }
inline void append_u32(std::vector<uint8_t>& q, uint32_t v) { for (int i = 3; i >= 0; --i) q.push_back((uint8_t)(v >> (8 * i))); }

// ---------------------------------------------------------------- state
std::unique_ptr<User> g_user;
std::unique_ptr<Matchmaking> g_matchmaking;
std::unique_ptr<NetplayClient> g_netplay;
// Direct normally locks the character and searches together. A player can queue an
// Item Switch edit from that select before its first online match.
NetplayClient::ItemSwitchSettings g_item_switch_draft;
bool g_item_switch_draft_changed = false, g_item_switch_draft_open = false;
bool g_item_switch_live_open = false;
uint64_t g_item_switch_last_input_ms = 0;
std::optional<uint64_t> g_item_switch_snapshot_since_ms;
std::unique_ptr<DirectCodes> g_direct_codes, g_teams_codes;
std::string g_discord_join_code;
uint64_t g_discord_join_expires_ms = 0;
PlayerSelections g_local_selections;
bool g_local_random_stage = false;
Matchmaking::MatchSearchSettings g_last_search;
Matchmaking::MatchmakeResult g_recent_mm_result;
bool g_ranked_completed = false;
std::shared_ptr<report::ReplayData> g_report_replay;
bool official_matchmaking() {
  return !Matchmaking::local_peer.enabled && !matchmaking_stand_in();
}
MatchQuality g_quality;
uint8_t g_local_player_index = 0, g_remote_player_index = 1;
std::vector<uint16_t> g_allowed_stages = {0x2, 0x3, 0x8, 0x1C, 0x1F, 0x20};
std::vector<uint16_t> g_stage_pool;
const std::vector<uint16_t>& allowed_stages(int) { return g_allowed_stages; }
std::vector<PlayerSelections> g_overwrite_selections;
std::string g_forced_error;
// The match setup hash (mu_setup_hash.h) of the setup the game is offered now. Game thread only.
struct SetupHashState {
  bool have = false, agreed = false;
  MuSetupHash local{};
  std::optional<uint32_t> item_switch_revision;
  uint64_t since_ms = 0;   // when this setup was first built: the wait for every peer's hash
  int logged[REMOTE_PLAYER_MAX] = {-1, -1, -1};   // the last decision logged per peer
  uint64_t logged_setup[REMOTE_PLAYER_MAX] = {};
  MuSetupHashPending pending[REMOTE_PLAYER_MAX] = {};   // a mismatch that has not stood long enough yet
  MuSetupHashWait wait[REMOTE_PLAYER_MAX] = {};         // each peer's latest hash: the wait counts from it too
};
SetupHashState g_setup_hash;
bool g_play_session_active = false;
uint32_t g_stall_frame_counts[REMOTE_PLAYER_MAX] = {};
int g_frames_to_skip = 0, g_frames_to_advance = 0, g_fall_behind = 0, g_fall_far_behind = 0;
bool g_currently_skipping = false, g_currently_advancing = false;
static bool g_poor_performance_logged = false;
std::mt19937 g_rng((uint32_t)time_ms());
uint64_t g_rollbacks = 0;
static diagnostics::Summary g_summary;
static void finish_summary(const char* result);
// For the one-line summary at the end of an online game (delay, ping, rollbacks, stalls).
static uint64_t g_match_rollbacks_start = 0, g_match_stalls = 0, g_match_input_waits = 0, g_match_advances = 0;
static int g_input_wait_frames = 0;   // length of the wait for remote inputs that is running now
static int g_input_wait_latest = 0;   // the other player's newest frame when that wait began
// Early inputs: the sampler thread's way to the netplay client. It only queues a packet; the
// mutex keeps the client alive across the call, and the sampler is stopped before the client goes.
static std::mutex g_early_send_mutex;
static void send_early_pad(int32_t target, const uint8_t pad[host::early_input::kPadBytes]) {
  std::lock_guard<std::mutex> lk(g_early_send_mutex);
  if (g_netplay) g_netplay->SendEarlyPad(target, pad);
}
static void send_suggestion(int32_t target, uint32_t seq, const uint8_t pad[host::early_input::kPadBytes]) {
  std::lock_guard<std::mutex> lk(g_early_send_mutex);
  if (g_netplay) g_netplay->SendSlippiPadSuggestion(target, seq, pad);
}
static void stop_early_inputs() {
  host::early_input::stop();
  suggestions::end_game();
}
static int g_match_delay = 0;
bool g_in_online_match = false;
// The matchmaking worker, or the connection (g_netplay is set then), keeps running while the game is
// in a Training Mode scene.
std::atomic<bool> g_training_queue{false};
// Published by the simulation when a roster first plays, then shared by queued GX frames.
std::shared_ptr<const std::array<std::string, 4>> g_hud_names;
static bool g_match_auto_lcancel = false;
static bool g_ready_auto_lcancel = false;
GameFacts g_game_facts;   // the negotiated stage and characters, and the last online frame
// Session trace (net_trace.h): one record per online tick for the "Network and timing" overlay.
// A record stays open until the next tick asks for inputs, because its work time, its rollbacks
// and the frames presented during it are only known by then. Observation only.
static net_trace::Record g_trace_record;
static bool g_trace_desync_pending = false;   // a checksum disagreed: marked on the next traced tick
static bool g_trace_open = false;
static int32_t g_trace_offset_us = 0;   // the time sync offset as last measured (every 30 frames)
void trace_close_tick() {
  if (!g_trace_open) return;
  g_trace_open = false;
  g_trace_record.sim_ms = (float)host::last_sim_frame_ms();
  g_trace_record.presents = (uint16_t)std::min<uint32_t>(net_trace::take_presents(), 0xFFFFu);
  net_trace::push(g_trace_record);
}
// The match is over (game report) or the connection is gone: the last record goes out and the
// session trace file is closed. The file work is the trace's own thread's.
void trace_end_match() {
  trace_close_tick();
  net_trace::file_end();
}
// A savestate load in the open tick. `to_frame` is the frame loaded, or kRollbackFrameUnknown. The
// game asks for frame N's inputs first, finds the misprediction in that answer, and loads at the
// start of frame N: the depth is N minus the loaded frame, the game's own count of it.
void trace_rollback(int32_t to_frame) {
  if (!g_trace_open) return;
  if (g_trace_record.rollbacks < 0xFF) ++g_trace_record.rollbacks;
  if (to_frame == kRollbackFrameUnknown) return;
  const int depth = std::clamp(g_trace_record.frame - to_frame, 0, 0xFF);
  g_summary.max_rollback = std::max(g_summary.max_rollback, (uint32_t)depth);
  if (depth > g_trace_record.rollback_depth) g_trace_record.rollback_depth = (uint8_t)depth;
}
// Determinism oracle: the game hands us a checksum of its finalized state each frame and the
// opponent's client sends theirs; a mismatch is a desync between the two simulations.
std::map<int32_t, uint32_t> g_local_checksums;
uint32_t g_checksums_compared = 0, g_checksums_mismatched = 0;
int32_t g_last_checksum_frame[REMOTE_PLAYER_MAX] = {};   // per remote: every peer's checksums are compared, not only the first to report a frame
unsigned g_gone_ports = 0;
int g_gone_own_frames = -1;   // -1 until the match's first leave, then whether every peer reads a player who left by their own frames
static_assert(REMOTE_PLAYER_MAX == 3, "one entry each below");
int32_t g_gone_last_frame[REMOTE_PLAYER_MAX] = {slippi::kNoFrame, slippi::kNoFrame, slippi::kNoFrame};   // per remote: its last frame, the first time it is read after leaving

// Real remote machines, bounded before indexing connection-scoped build and setup-hash arrays.
uint8_t bounded_remote_machine_count() {
  const int n = g_netplay ? g_netplay->RemoteMachineCount() : g_matchmaking ? (int)g_matchmaking->RemotePlayerCount() : 0;
  return (uint8_t)std::min(n, REMOTE_PLAYER_MAX);
}

// Rollback has one entry per human port other than the main local port, including our partner.
uint8_t bounded_remote_port_count() {
  return uint8_t(g_netplay ? std::min(g_netplay->RemotePortCount(), REMOTE_PLAYER_MAX) : bounded_remote_machine_count());
}

bool is_disconnected() { return !g_netplay || g_netplay->GetSlippiConnectStatus() != NetplayClient::ConnectStatus::CONNECTED; }
bool chat_enabled() {
  const int chat = g_config.chat_settings.snapshot().chat;
  return mu_chat_allowed(chat, g_last_search.mode == Matchmaking::DIRECT);
}
// The next message from another player, once each; id 0 for none. With chat off here it is answered instead.
PlayerSelections next_remote_chat() {
  const bool single = g_matchmaking && g_matchmaking->RemotePlayerCount() == 1;
  PlayerSelections chat = g_netplay->GetSlippiRemoteChatMessage(chat_enabled());
  if (chat.message_id == CHAT_MSG_CHAT_DISABLED && !single) chat.message_id = chat.player_idx = 0;
  if (single || !g_matchmaking) chat.player_idx = g_remote_player_index;
  return chat;
}

uint16_t random_stage(int mode) {
  const auto& stages = g_allowed_stages;
  // Doubles: no Fountain of Dreams, also not one a singles game left in the bag.
  stage_pool::prepare(g_stage_pool, stages, mode == Matchmaking::TEAMS);
  int i = (int)(g_rng() % g_stage_pool.size());
  uint16_t s = g_stage_pool[i];
  g_stage_pool.erase(g_stage_pool.begin() + i);
  return s;
}

// ---------------------------------------------------------------- Discord presence
// Both of these return on a single atomic load when the player has not enabled Discord presence,
// and neither ever touches a socket, a pipe or the filesystem on this thread: the presence module
// owns one thread of its own and these only hand it a small struct.
const char* mode_name(Matchmaking::OnlinePlayMode mode) {
  switch (mode) {
    case Matchmaking::RANKED: return "Ranked";
    case Matchmaking::UNRANKED: return "Unranked";
    case Matchmaking::DIRECT: return "Direct match";
    case Matchmaking::TEAMS: return "Teams";
    case Matchmaking::PARTY: return "Party";
  }
  return "Online";
}

void update_discord_presence(bool force = false) {
  if (!host::discord::enabled()) return;
  // prepare_online_match_state runs this every frame the online menus are up. Rebuilding twice a
  // second is already far more often than Discord accepts an update. Every caller is on the
  // simulation thread (all of them are reached through handle()), so the static needs no guard.
  static uint64_t last_ms = 0;
  const uint64_t now = time_ms();
  if (!force && now - last_ms < 2000) return;
  last_ms = now;

  host::discord::Presence p;
  // The join secret is this player's own Slippi connect code and never anything else. A presence is
  // public, and a connect code carries no network location; an IP address must never end up here.
  const std::string my_code = g_user && g_user->IsLoggedIn() ? g_user->GetUserInfo().connect_code : std::string();
  const bool searching = g_matchmaking && g_matchmaking->IsSearching();
  const bool in_match = g_in_online_match && !is_disconnected();

  if (in_match) {
    p.details = mode_name(g_last_search.mode);
    std::string opponent;
    if (g_matchmaking)
      for (int i = 0; i < 4 && opponent.empty(); ++i)
        if (i != (int)g_local_player_index) opponent = g_matchmaking->GetPlayerName((uint8_t)i);
    p.state = opponent.empty() ? "In a match" : "vs " + opponent;
    p.party_size = 2; p.party_max = 2;
    // Keeps the Discord party id stable across the whole session. The party is full, so this only
    // names the party: no join secret is published while a match is running.
    p.join_code = my_code;
  } else if (searching) {
    const bool by_code = g_last_search.mode == Matchmaking::DIRECT || g_last_search.mode == Matchmaking::TEAMS;
    p.details = mode_name(g_last_search.mode);
    p.state = by_code ? "Waiting for a friend" : "Searching";
    p.party_size = 1; p.party_max = 2;
    if (by_code) p.join_code = my_code;   // a friend can join a code search, not a matchmaking queue
  } else {
    p.details = "In the menus";
    p.state = my_code;
    if (!my_code.empty()) { p.party_size = 1; p.party_max = 2; p.join_code = my_code; }
  }
  host::discord::publish(p);
}

void consume_discord_join() {
  if (!host::discord::enabled()) return;
  const std::string code = host::discord::take_join_code();
  if (code.empty() || !g_direct_codes) return;
  // Queue it for the Direct screen and remember it for the next Direct matchmaking command. The
  // latter makes the invite usable even if the player accepts the suggestion without typing it.
  g_direct_codes->AddOrUpdateCode(code);
  g_discord_join_code = code;
  g_discord_join_expires_ms = time_ms() + 5 * 60 * 1000;
  host::log("slippi: Discord invite from %s; it is now the first suggestion under Online > Direct",
            host::public_build::log_id(code).c_str());   // another player's code: a hash in a public build
}

bool discord_join_pending() {
  if (!g_discord_join_code.empty() && time_ms() >= g_discord_join_expires_ms) {
    g_discord_join_code.clear();
  }
  return !g_discord_join_code.empty();
}

// ---------------------------------------------------------------- custom fighters online
// docs/online-custom-content.md, host/online_fighters.h. The select screen's line after this player's
// own pick was unlocked (an added fighter not every player has), kept until a fighter is locked in again.
static std::string g_custom_refusal;
static void custom_fighters_session_ended() {
  g_custom_refusal.clear();
  host::online_fighters::reset();
}

// Teams and Direct may start a search with an added fighter this screen offered; whether every player
// has it is decided once they are connected.
static bool custom_fighter_offered(uint8_t id) {
  host::online_fighters::cw::Sha256 content{};
  return host::online_fighters::content_of(id, &content);
}

// Every frame the online select polls, once connected. Tells online_fighters who is connected, sends
// this side's list of added fighters to each player that has not had it, sends a held back pick once
// every player has that fighter, holds "opponent ready" while a pick waits on a list, and unlocks this
// player's pick of an added fighter not every player has (the player picks again).
static void custom_fighters_gate(uint8_t remote_count, const MatchInfo& mi, uint8_t& local_ready, uint8_t& remote_ready) {
  namespace of = host::online_fighters;
  std::vector<of::Peer> peers;
  for (int i = 0; i < remote_count && i < REMOTE_PLAYER_MAX; ++i) {
    const auto rb = g_netplay->GetRemoteBuild(i);
    of::Peer peer;
    peer.port = mi.remote[i].player_idx;
    peer.build_known = rb.received;
    peer.takes = rb.received && rb.custom_fighters;
    peers.push_back(peer);
  }
  const uint64_t since = g_netplay->ConnectedAtMs();
  of::update_session(peers, since ? time_ms() - since : 0);
  g_netplay->SendFighterListIfDue();
  const uint8_t id = g_local_selections.character_id;
  if (g_netplay->CustomPickMasked() && g_local_selections.is_character_selected && of::is_custom(id) &&
      g_netplay->EveryRemoteTakesCustomFighters() && of::verdict(id, nullptr) == of::kSelectable) {
    host::log("custom fighters: every player has id %u: the held back pick goes out", id);
    g_netplay->ResendSelections();
  }
  std::string line;
  bool spinner = false;
  // Another player's lock-in of an added fighter names that machine's id: it maps to this machine's
  // fighter with the same content hash through that player's list. While the list is on its way the
  // match waits; a lock-in it does not map is refused below as a foreign character.
  for (int i = 0; i < remote_count && i < REMOTE_PLAYER_MAX; ++i) {
    const PlayerSelections& r = mi.remote[i];
    uint8_t local = 0;
    if (!r.is_character_selected || r.character_id < 26 || !of::roster_usable()) continue;
    if (of::map_remote(r.player_idx, r.character_id, &local, nullptr)) {
      // With four seats, the sender can have everyone's list before this player does.
      if (of::verdict(local, nullptr) == of::kPending) remote_ready = 0;
    } else if (peers[i].takes && !of::peer_list_known(r.player_idx)) {
      remote_ready = 0;
    }
  }
  // This player's own pick of an added fighter: every player has it, or it is unlocked.
  if (g_local_selections.is_character_selected && of::is_custom(id)) {
    g_custom_refusal.clear();
    const bool by_code = g_last_search.mode == Matchmaking::DIRECT || g_last_search.mode == Matchmaking::TEAMS;
    std::string why;
    const of::Verdict v = by_code ? of::verdict(id, &why) : of::kRefused;
    if (!by_code) why = "Added fighters play in Direct and Teams only.";
    if (v == of::kRefused) {
      host::log("custom fighters: this player's pick (id %u) is unlocked: %s", id, why.c_str());
      g_netplay->UnlockLocalCharacter();
      g_local_selections.is_character_selected = false;
      local_ready = 0;
      g_custom_refusal = why;
      // Tests only: the harness has no player to pick again, so MELEE_TEST_REPICK=<id> does.
      const char* repick = Matchmaking::local_peer.enabled ? host::test_env::getenv("MELEE_TEST_REPICK") : nullptr;
      if (repick && *repick) {
        PlayerSelections s = g_local_selections;
        s.character_id = (uint8_t)std::atoi(repick);
        s.is_character_selected = true;
        g_local_selections.Merge(s);
        host::log("custom fighters: test pick again: id %u", s.character_id);
        g_netplay->SetMatchSelections(g_local_selections);
        local_ready = 1;
      }
    } else if (v == of::kPending) {
      remote_ready = 0;
      line = why;
      spinner = true;
    }
  }
  if (!g_local_selections.is_character_selected && !g_custom_refusal.empty()) { line = g_custom_refusal; spinner = false; }
  of::set_line(line, spinner);
}

enum class Leave { Lost, Quit, Next };
static std::shared_future<void> g_connection_cleanup;

static void retire_connection(bool include_netplay) {
  std::lock_guard<std::mutex> lk(g_early_send_mutex);
  auto previous = std::move(g_connection_cleanup);
  g_connection_cleanup = std::async(std::launch::async,
      [previous = std::move(previous), mm = std::move(g_matchmaking),
       nc = include_netplay ? std::move(g_netplay) : nullptr]() mutable {
        if (previous.valid()) previous.wait();
        mm.reset();
        nc.reset();
      }).share();
}

void cleanup_connection(Leave why = Leave::Lost) {
  finish_summary(why == Leave::Quit ? "quit" : why == Leave::Next ? "completed" : "disconnected");
  host::log("slippi: connection cleanup");
  g_training_queue = false;
  if (g_user) g_user->ResetOnlineCompatibility();
  host::cosmetics::thaw_after_online_session();
  stop_early_inputs();
  if (g_matchmaking || g_netplay) retire_connection(true);
  g_matchmaking = std::make_unique<Matchmaking>(g_user.get());
  g_netplay = nullptr;
  g_item_switch_draft = {};
  g_item_switch_draft_changed = g_item_switch_draft_open = false;
  g_item_switch_snapshot_since_ms.reset();
  g_local_selections.Reset();
  g_stage_pool.clear();
  g_forced_error.clear();
  g_overwrite_selections.clear();
  g_setup_hash = {};
  if (g_stage_content.reserve) g_stage_content.reserve(g_last_search.mode, 0, nullptr);
  g_last_search.pair = {};
  g_play_session_active = false;
  g_in_online_match = false;
  g_hud_names.reset();
  g_match_auto_lcancel = false;
  g_ready_auto_lcancel = false;
  custom_fighters_session_ended();
  gecko_session::disconnected();
  trace_end_match();
  host::set_emulation_speed(1.0);
  update_discord_presence(true);   // back to "In the menus" straight away, not two seconds later
}

// ---------------------------------------------------------------- per-frame online flow
// The remote player the current wait is for, and how far along they were when it began.
static int g_input_wait_player = 0;
bool should_skip_online_frame(int32_t frame, int32_t finalized_frame) {
  auto st = g_netplay->GetSlippiConnectStatus();
  if (st == NetplayClient::ConnectStatus::FAILED || st == NetplayClient::ConnectStatus::DISCONNECTED) return false;
  bool any_needs_inputs = false;
  int behind = -1;
  uint8_t remote_count = bounded_remote_port_count();
  for (uint8_t i = 0; i < remote_count; ++i) {
    auto pad = g_netplay->GetSlippiRemotePad(i, ROLLBACK_MAX_FRAMES);
    if (pad->is_disconnected && pad->despawn_frame != 0) { g_stall_frame_counts[i] = 0; continue; }
    int32_t latest = pad->latest_frame;
    bool enough = latest - finalized_frame >= (frame - finalized_frame - ROLLBACK_MAX_FRAMES);
    if (slippi::time_sync::HoldsForFirstFrame(frame, latest)) enough = false;   // start in step
    if (enough) { g_stall_frame_counts[i] = 0; continue; }
    g_stall_frame_counts[i]++;
    any_needs_inputs = true;
    if (behind < 0) behind = i;
    const int stall_limit = 60 * slippi::time_sync::InputWaitSeconds(latest);   // 7 s, 30 s before their first frame
    if (g_stall_frame_counts[i] > stall_limit) {
      host::log("slippi: force-disconnecting player %u after %d s stall (frame %d, latest %d)", pad->player_idx, stall_limit / 60, frame, latest);
      g_netplay->ForceDisconnectPlayer(pad->player_idx);
      g_stall_frame_counts[i] = 0;
      continue;
    }
  }
  // A report of "it froze, then felt delayed" cannot be judged without knowing which side stopped.
  // The start and the end of every wait for the other player's inputs are logged for that.
  if (any_needs_inputs) {
    if (g_input_wait_frames++ == 0) {
      ++g_match_input_waits;
      // The player who is behind, not always the first one: with three others in a doubles match
      // this line used to name the first player's frame whoever the wait was for.
      g_input_wait_player = behind < 0 ? 0 : behind;
      auto pad = g_netplay->GetSlippiRemotePad(g_input_wait_player, ROLLBACK_MAX_FRAMES);
      g_input_wait_latest = pad->latest_frame;
      // That player's own ping: the first player's was printed here whoever the wait was for, so a doubles
      // match held up by one far player read as a short connection stalling (upstream 17eeaf83).
      host::log("slippi: waiting for the other player's inputs on frame %d (player %d of %u others, their latest frame %d, their ping %u ms)",
                frame, g_input_wait_player + 1, (unsigned)remote_count, pad->latest_frame,
                (unsigned)g_netplay->RemotePingMs(g_input_wait_player));
    }
    return true;
  }
  if (g_input_wait_frames > 0) {
    // Which side stopped: while this side waited N frames, a game that kept running sent N or more
    // new frames, and they arrive together once the connection lets them through. A game that had
    // itself stopped comes back with few.
    auto pad = g_netplay->GetSlippiRemotePad(g_input_wait_player < (int)remote_count ? g_input_wait_player : 0, ROLLBACK_MAX_FRAMES);
    const int gained = pad->latest_frame - g_input_wait_latest;
    if (gained >= g_input_wait_frames) ++g_summary.held_up;
    else ++g_summary.fell_behind;
    host::log("slippi: inputs arrived on frame %d after waiting %d frames (%.2f s); their latest frame went %d to %d: %s", frame,
              g_input_wait_frames, g_input_wait_frames / 60.0, g_input_wait_latest, pad->latest_frame,
              gained >= g_input_wait_frames ? "their game kept running, the inputs were held up on the way"
                                            : "their game fell behind too");
    // A wait the player can feel (6 frames, 0.1 s, or more) marks the trace by itself, so the match
    // is kept and Send recent game logs carries it even when nobody pressed a mark button.
    if (g_input_wait_frames >= 6) g_trace_record.flags |= net_trace::kMark;
    g_input_wait_frames = 0;
  }
  // Every 30 frames for the whole match: a strict threshold while the match starts, then only for a
  // gap the other side's own catch-up cannot cover (slippi_time_sync.h). Checking only the first 120
  // frames left an instance that drifted ahead there for the rest of the match, predicting and
  // rolling back.
  if (frame % ONLINE_LOCKSTEP_INTERVAL == 0 && !g_currently_skipping) {
    int32_t offset = g_netplay->CalcTimeOffsetUs();
    g_trace_offset_us = offset;
    if (const int halt = slippi::time_sync::HaltFrames(offset, frame)) {
      g_currently_skipping = true;
      g_frames_to_skip = halt;
      host::log("slippi: halting on frame %d for time sync (offset %d us, %d frames)", frame, offset, g_frames_to_skip);
    } else if (offset > slippi::time_sync::kSlackUs || offset < -slippi::time_sync::kSlackUs) {
      host::log("slippi: time offset %d us on frame %d (no frame shed)", offset, frame);
    }
  }
  if (g_frames_to_skip > 0) { --g_frames_to_skip; return true; }
  g_currently_skipping = false;
  return false;
}

bool opponent_runahead() {
  return g_matchmaking->AllRemotesAreBots();
}

bool should_advance_online_frame(int32_t frame) {
  if (opponent_runahead()) return false;
  if (frame % ONLINE_LOCKSTEP_INTERVAL == 0) {
    int32_t offset = g_netplay->CalcTimeOffsetUs();
    g_trace_offset_us = offset;
    float deviation = 0;
    // MELEE_SYNC_SMOOTH=1 (measured against the default before it becomes a setting): start the
    // speed correction at 2 ms instead of 8 ms ahead, up to the same 1% Slippi allows, so the two
    // games meet again before a frame has to be halted or skipped. Only this side's own speed
    // changes; the other player's game, Slippi Dolphin included, runs its own sync unchanged.
    static const bool smooth = [] { const char* v = host::test_env::getenv("MELEE_SYNC_SMOOTH"); return v && *v == '1'; }();
    if (smooth) {
      if (offset > -2000 && offset < 2000) deviation = 0;
      else if (offset < 0) deviation = std::min(-offset / (2 * 16683.0f), 1.0f) * 0.01f;
      else deviation = std::min(offset / (2 * 16683.0f), 1.0f) * -0.01f;
    } else if (offset > -250 && offset < 8000) deviation = 0;
    else if (offset < 0) deviation = std::min(-offset / (3 * 16683.0f), 1.0f) * 0.01f;
    else deviation = std::min(offset / (3 * 16683.0f), 1.0f) * -0.005f;
    // Slippi Dolphin runs the console's 59.94 Hz (16683 us a frame) and its time sync is built on
    // that; the host ticks 16667 us, which left this side drifting ahead until the opponent sped up.
    host::set_emulation_speed(16667.0 / 16683.0 * (1.0 + deviation));
    const int32_t frame_time = 16683, t1 = 10000, t2 = frame_time + t1;
    g_fall_behind += offset < -t1 ? 1 : 0;
    g_fall_far_behind += offset < -t2 ? 1 : 0;
    bool slow = (offset < -t1 && g_fall_behind > 50) || (offset < -t2 && g_fall_far_behind > 15);
    // The counts add up over the whole match, as in Slippi Dolphin (where this is a 10 s notice), so
    // once past the mark every later check repeated the line: once a match is enough.
    if (slow && !g_poor_performance_logged && g_matchmaking->RemotePlayerCount() == 1) {
      g_poor_performance_logged = true;
      host::log("slippi: possible poor match performance detected on frame %d (offset %d us)", frame, offset);
    }
    if (offset < -t2 && !g_currently_advancing) {
      g_currently_advancing = true;
      g_frames_to_advance = slippi::time_sync::AdvanceFrames(offset, frame);
      host::log("slippi: advancing on frame %d for time sync (offset %d us, %d frames)", frame, offset, g_frames_to_advance);
    }
  }
  if (g_frames_to_advance > 0) {
    if (frame % 5 != 0) return false;
    --g_frames_to_advance; ++g_match_advances;
    return true;
  }
  g_currently_advancing = false;
  return false;
}

static int effective_delay() {
  // The automated offline bypass can request zero. Slippi requires at least one frame.
  return std::max(1, static_cast<int>(g_config.delay));
}

void prepare_opponent_inputs(int32_t frame, bool should_skip, std::vector<uint8_t>& q) {
  static_assert(REMOTE_PLAYER_MAX == MUW_ONLINE_INPUTS_RX_PADS_COUNT &&
                PAD_FULL_SIZE == MUW_ONLINE_INPUTS_RX_PADS_BYTES &&
                ROLLBACK_MAX_FRAMES == MUW_ONLINE_INPUTS_RX_PADS_COUNT2);
  static_assert(suggestions::kPredictedFrames == MUW_ONLINE_INPUTS_RX_PREDICTED_PADS_COUNT2 &&
                suggestions::kReportBytes == MUW_ONLINE_INPUTS_RX_PREDICTED_PADS_BYTES);
  q.assign(MUW_ONLINE_INPUTS_RX_SIZE, 0);
  uint8_t* b = q.data();
  uint8_t frame_result = 1;
  auto st = g_netplay->GetSlippiConnectStatus();
  if (should_skip) frame_result = 2;
  else if (st != NetplayClient::ConnectStatus::CONNECTED) frame_result = 3;
  else if (should_advance_online_frame(frame)) frame_result = 4;
  muw_online_inputs_rx_set_result(b, frame_result);
  uint8_t remote_count = bounded_remote_port_count();
  muw_online_inputs_rx_set_remote_count(b, remote_count);
  g_netplay->FillDroppedPlayerInputs(frame);
  std::unique_ptr<RemotePadOutput> results[REMOTE_PLAYER_MAX];
  int32_t latest_from_opps = -123 - 1;
  int32_t last_checksum_frame = 0;
  uint32_t last_checksum = 0;
  for (int i = 0; i < remote_count; ++i) {
    results[i] = g_netplay->GetSlippiRemotePad(i, ROLLBACK_MAX_FRAMES + 1, frame);
    if (results[i]->is_disconnected) continue;
    int32_t cf = results[i]->checksum_frame;
    if (cf > g_last_checksum_frame[i] && results[i]->checksum) {
      auto it = g_local_checksums.find(cf);
      if (it != g_local_checksums.end()) {
        g_last_checksum_frame[i] = cf; ++g_checksums_compared;
        if (it->second != results[i]->checksum) { ++g_checksums_mismatched; g_trace_desync_pending = true; host::log("slippi: DESYNC: checksum mismatch at frame %d (ours %08X, player %u %08X)", cf, it->second, results[i]->player_idx, results[i]->checksum); }
        else if (g_checksums_compared % 20 == 0) host::log("slippi: checksums agree through frame %d (%u compared, %u mismatched)", cf, g_checksums_compared, g_checksums_mismatched);
      }
    }
    if (results[i]->latest_frame > latest_from_opps) {
      last_checksum_frame = results[i]->checksum_frame;
      last_checksum = results[i]->checksum;
      latest_from_opps = results[i]->latest_frame;
    }
  }
  // Slippi 3.7.0's player drop protocol (despawn_frame, FillDroppedPlayerInputs) replaces our gone-port
  // remap; the host retains which ports left.
  for (int i = 0; i < remote_count; ++i)
    if (results[i]->is_disconnected && results[i]->player_idx < PLAYER_COUNT_MAX) g_gone_ports |= 1u << results[i]->player_idx;
  for (int i = 0; i < remote_count; ++i) {
    if (!results[i]->is_disconnected) {
      muw_online_inputs_rx_set_checksums_frame(b, i, results[i]->checksum_frame);
      muw_online_inputs_rx_set_checksums_value(b, i, results[i]->checksum);
      continue;
    }
    // A dropped player's checksums stop: the game gets someone else's current one to compare. Their
    // frames need no such trick, FillDroppedPlayerInputs keeps them current.
    muw_online_inputs_rx_set_checksums_frame(b, i, last_checksum_frame);
    muw_online_inputs_rx_set_checksums_value(b, i, last_checksum);
  }
  int offset[REMOTE_PLAYER_MAX] = {};
  int32_t latest_read[REMOTE_PLAYER_MAX] = {};
  for (int i = 0; i < remote_count; ++i) {
    offset[i] = std::max(0, (results[i]->latest_frame - frame) * PAD_FULL_SIZE);
    int32_t latest = std::min(results[i]->latest_frame, frame);
    latest_read[i] = latest;
    muw_online_inputs_rx_set_latest_frame(b, i, latest);
  }
  for (int i = remote_count; i < REMOTE_PLAYER_MAX; ++i) {
    latest_read[i] = frame;
    muw_online_inputs_rx_set_latest_frame(b, i, frame);
  }
  muw_online_inputs_rx_set_smallest_latest(b, *std::min_element(std::begin(latest_read), std::end(latest_read)));
  uint8_t latest_inputs[REMOTE_PLAYER_MAX][PAD_FULL_SIZE] = {};
  uint8_t oldest_inputs[REMOTE_PLAYER_MAX][PAD_FULL_SIZE] = {};
  uint8_t oldest_present = 0;
  for (int i = 0; i < REMOTE_PLAYER_MAX; ++i) {
    if (i >= remote_count || offset[i] >= (int)results[i]->data.size()) continue;
    const auto& data = results[i]->data;
    const size_t available = data.size() - offset[i];
    const uint8_t* pad = data.data() + offset[i];
    auto* fixed_pads = muw_online_inputs_rx_pads_mut(b, i, 0);
    constexpr size_t oldest = PAD_FULL_SIZE * ROLLBACK_MAX_FRAMES;
    if (available >= oldest + PAD_FULL_SIZE) {
      std::copy_n(pad + oldest, PAD_FULL_SIZE, oldest_inputs[i]);
      oldest_present |= 1u << i;
    }
    std::copy_n(pad, std::min(available, oldest), fixed_pads);
    std::copy_n(fixed_pads, PAD_FULL_SIZE, latest_inputs[i]);   // fallback when an input is missing
  }
  // Slippi 3.7.0. The frame each remote player's fighter despawns on, 0 if it does not: the game
  // compares it with the frame it is processing, so it lands on the same frame for everyone, also in
  // a rollback.
  for (int i = 0; i < remote_count; ++i) muw_online_inputs_rx_set_despawn_frame(b, i, results[i]->despawn_frame);
  // The input to predict with for each of the frames after each player's latest: the latest input,
  // or a newer input suggestion from that player. The game checks every prediction against the real
  // input and rolls back if they differ.
  for (int i = 0; i < REMOTE_PLAYER_MAX; ++i) {
    uint8_t predictions[suggestions::kPredictedFrames][suggestions::kReportBytes];
    for (auto& p : predictions) std::memcpy(p, latest_inputs[i], PAD_FULL_SIZE);
    if (i < remote_count) suggestions::fill_predictions((size_t)i, latest_read[i], results[i]->is_disconnected, latest_inputs[i], predictions);
    std::memcpy(muw_online_inputs_rx_predicted_pads_mut(b, i, 0), predictions, sizeof predictions);
  }
  // Random bits the game sends with its next pad and mixes into the RNG seed. Not from the match's
  // own generator: the opponent sees them and could work out that generator's state.
  { static std::random_device pad_rng_bits; muw_online_inputs_rx_set_next_pad_rng_bits(b, pad_rng_bits() & 0xFF); }
  // Append each remote's early inputs after Slippi's fixed reply. The game
  // predicts unconfirmed frames from the newest applicable early input.
  std::vector<host::early_input::Entry> entries;
  const bool accept_early = early_inputs_accept();
  for (int i = 0; i < REMOTE_PLAYER_MAX; ++i) {
    entries.clear();
    if (accept_early && i < remote_count && !results[i]->is_disconnected) g_netplay->EarlyPads(i, latest_read[i], entries);
    if (entries.size() > (size_t)host::early_input::kMaxEntries) entries.resize(host::early_input::kMaxEntries);
    q.push_back((uint8_t)entries.size());
    for (const auto& e : entries) {
      append_u32(q, (uint32_t)e.target);
      q.insert(q.end(), e.pad, e.pad + host::early_input::kPadBytes);
      for (int k = host::early_input::kPadBytes; k < PAD_FULL_SIZE; ++k) q.push_back(0);
    }
  }
  // The native game can replay frame N-7 when a burst confirms through N. Keep that
  // eighth pad per seat after the early-pad blocks, outside Slippi's fixed reply.
  q.push_back(oldest_present);
  for (const auto& pad : oldest_inputs) q.insert(q.end(), std::begin(pad), std::end(pad));
}

void handle_online_inputs(const uint8_t* payload, uint32_t size, std::vector<uint8_t>& q) {
  if (size != 27) { q.assign(1, 3); return; }
  q.clear();
  const int32_t frame = muw_online_inputs_tx_frame(payload), finalized = muw_online_inputs_tx_finalized_frame(payload);
  const uint32_t finalized_checksum = muw_online_inputs_tx_finalized_checksum(payload);
  const uint8_t delay = (uint8_t)muw_online_inputs_tx_delay(payload);
  const uint8_t* inputs = muw_online_inputs_tx_pad(payload);
  const bool is_leaving = muw_online_inputs_tx_is_leaving(payload) != 0;   // Slippi 3.7.0; the previous byte is the local port
  if (frame == 1) {
    g_quality = {};
    if (!g_summary.active && !is_disconnected()) {
      g_summary.begin((int)g_last_search.mode);
    }
    for (auto& c : g_stall_frame_counts) c = 0;
    g_frames_to_skip = 0; g_currently_skipping = false;
    g_frames_to_advance = 0; g_currently_advancing = false; g_fall_behind = 0; g_fall_far_behind = 0;
    g_poor_performance_logged = false;
    g_local_selections.Reset();
    g_match_rollbacks_start = g_rollbacks; g_match_stalls = 0; g_match_delay = delay;
    g_match_input_waits = 0; g_match_advances = 0; g_input_wait_frames = 0;
    // The game resends frame 1 while it waits for the opponent: the trace starts on the first one.
    if (!g_trace_open || g_trace_record.frame != 1) {
      g_trace_open = false; g_trace_offset_us = 0;
      net_trace::take_presents();
      net_trace::begin_match();
      // The session trace uses the replay name, which net_trace::replay_finished receives on save.
      net_trace::file_begin(host::options.replay_dir.c_str(), nullptr);
    }
    if (g_netplay) { g_netplay->GetAndResetAvgPingMs(); g_netplay->StartSlippiGame(); }
    host::log("slippi: online game starts, delay %d frames, direct peer to peer", (int)delay);
    g_match_auto_lcancel = g_ready_auto_lcancel;
    if (g_last_search.mode == Matchmaking::DIRECT || g_last_search.mode == Matchmaking::TEAMS)
      host::log("slippi: match Auto L-cancel %s", g_match_auto_lcancel ? "on" : "off");
    g_in_online_match = true;
    gecko_session::match_started();   // the agreed Gecko codes, decided from both locks
    if (g_user) g_user->ResetOnlineCompatibility();  // the next game needs its own fresh check
    host::input_mark_match_start();
    // Early inputs: watch the controller for the match. Sent only to peers whose build takes them.
    host::early_input::reset_stats();
    // Slippi input suggestions: on with the same setting, and off whenever a bot is in the game, on
    // either side (a bot is expected to make the connection feel good on its own).
    bool bot_in_game = false;
    if (g_matchmaking) {
      const auto players = g_matchmaking->GetPlayerInfo();
      for (const auto& player : players) bot_in_game |= player.is_bot;
      if (!g_hud_names) {
        std::array<std::string, 4> names{};
        std::array<bool, 4> assigned{};
        for (const auto& player : players) {
          if (player.port < 1 || player.port > 4 || assigned[player.port - 1]) continue;
          names[player.port - 1] = player.display_name;
          assigned[player.port - 1] = true;
        }
        // HUD nicknames stay plain; provider labels belong to the CSS summary only.
        if (g_user && g_local_player_index < 4 && names[g_local_player_index].empty())
          names[g_local_player_index] = g_user->GetUserInfo().display_name;
        g_hud_names = std::make_shared<const std::array<std::string, 4>>(std::move(names));
      }
    }
    const bool suggest = early_inputs_enabled() && !bot_in_game;
    suggestions::start_game(suggest, bounded_remote_port_count());
    if (early_inputs_enabled()) host::early_input::start(send_early_pad, suggest ? send_suggestion : nullptr);
    g_local_checksums.clear(); g_checksums_compared = 0; g_checksums_mismatched = 0; g_trace_desync_pending = false; std::fill(std::begin(g_last_checksum_frame), std::end(g_last_checksum_frame), 0);
    g_gone_ports = 0;
    g_gone_own_frames = -1;
    std::fill(std::begin(g_gone_last_frame), std::end(g_gone_last_frame), slippi::kNoFrame);
  }
  if (frame > 0 && (uint32_t)frame > g_summary.frames) {
    g_summary.frames = (uint32_t)frame;
    if (g_netplay) g_summary.ping.add((uint64_t)std::max(0, g_netplay->LastPingMs()));
  }
  // The local player chose to leave (party mode): that ends the game for this side as losing the
  // connection does, and the other players take it for a disconnect too.
  if (is_leaving && !is_disconnected() && g_netplay) g_netplay->ForceDisconnect();
  if (is_disconnected()) {
    if (g_netplay && g_netplay->GetDisconnectReason() == NetplayClient::DisconnectReason::POOR_PERFORMANCE)
      g_forced_error = "Ranked match ended due to poor network quality.";
    finish_summary("disconnected");
    q.push_back(3);
    return;
  }
  if (frame % 30 == 0) host::log("slippi: online frame %d wall %.3f s retrace %u rollbacks %llu", frame, host::now_seconds(), host::retrace_count(), (unsigned long long)g_rollbacks);
  g_game_facts.frames = frame;
  if (finalized > 0 && finalized_checksum) { g_local_checksums[finalized] = finalized_checksum; while (g_local_checksums.size() > 600) g_local_checksums.erase(g_local_checksums.begin()); }
  g_netplay->DropOldRemoteInputs(finalized);
  bool skip = should_skip_online_frame(frame, finalized);
  if (g_last_search.mode == Matchmaking::RANKED && official_matchmaking()) {
    const auto pad = g_netplay->GetSlippiRemotePad(0, ROLLBACK_MAX_FRAMES);
    const auto now_us = std::chrono::duration_cast<std::chrono::microseconds>(
        std::chrono::steady_clock::now().time_since_epoch()).count();
    if (g_quality.should_terminate(frame, pad->latest_frame, delay, skip && g_input_wait_frames > 0, now_us)) {
      const auto me = g_user->GetUserInfo();
      report::match_status(me.uid, me.play_key, g_recent_mm_result.id, "poor_performance", true);
      g_netplay->ForceDisconnect(NetplayClient::DisconnectReason::POOR_PERFORMANCE);
    }
  }
  if (skip) { ++g_match_stalls; g_netplay->SendSlippiPad(nullptr); host::early_input::note_skipped(); }
  else {
    if (frame == 1) for (int i = 1; i <= delay; ++i) g_netplay->SendSlippiPad(std::make_unique<Pad>(i));
    g_netplay->SendSlippiPad(std::make_unique<Pad>(frame + delay, finalized, finalized_checksum, inputs));
    host::early_input::note_sent_pad(frame + delay, inputs);
    host::input_note_pad_frame(frame);
  }
  prepare_opponent_inputs(frame, skip, q);
  host::early_input::note_frame_done(skip, !q.empty() && q[0] == 4, inputs);
  // Session trace: the tick before is complete now; open this one.
  trace_close_tick();
  g_trace_record = {};
  g_trace_record.wall = host::now_seconds();
  g_trace_record.frame = frame;
  g_trace_record.offset_us = g_trace_offset_us;
  g_trace_record.wait_frames = (uint16_t)std::min(g_input_wait_frames, 0xFFFF);
  g_trace_record.ping_ms = (uint16_t)std::clamp(g_netplay->LastPingMs(), 0, 0xFFFF);
  if (skip) g_trace_record.flags |= g_input_wait_frames > 0 ? net_trace::kWait : net_trace::kShed;
  else if (!q.empty() && q[0] == 4) g_trace_record.flags |= net_trace::kAdvance;
  if (g_trace_desync_pending) { g_trace_record.flags |= net_trace::kDesync; g_trace_desync_pending = false; }
  // F8: the player marks "that just felt wrong", so a report can point at the moment.
  static const char* const kMarkNames[] = {"", "", "looked wrong", "input wrong", "sounded wrong"};
  static const uint8_t kMarkFlags[] = {0, net_trace::kMark, net_trace::kMarkVisual, net_trace::kMarkInput, net_trace::kMarkAudio};
  auto mark = [&](int kind) {
    g_trace_record.flags |= kMarkFlags[kind];
    if (kind == 1) host::log("slippi: marked frame %d in the session trace", frame);
    else host::log("slippi: marked frame %d in the session trace (%s)", frame, kMarkNames[kind]);
  };
  if (const int kind = host::window_take_trace_mark()) mark(kind);
  // The same from the controller, and saying which kind: D-pad Left "that looked wrong", D-pad
  // Right "my input came out wrong or late", D-pad Down "that sounded wrong". None of the three does anything in a match, and the
  // press is read from the pad the game is given, so it works on every controller and binding.
  {
    static uint8_t held = 0;
    const uint8_t dpad = inputs[1] & 0x07;   // PAD_BUTTON_LEFT 1, PAD_BUTTON_RIGHT 2, PAD_BUTTON_DOWN 4
    const uint8_t pressed = (uint8_t)(dpad & ~held);
    held = dpad;
    if (pressed & 1) mark(2);
    if (pressed & 2) mark(3);
    if (pressed & 4) mark(4);
  }
  std::memcpy(g_trace_record.pad, inputs, PAD_DATA_SIZE);
  g_trace_open = true;
}

// ---------------------------------------------------------------- lobby
void start_find_match(const uint8_t* payload) {
  Matchmaking::MatchSearchSettings search;
  search.mode = (Matchmaking::OnlinePlayMode)payload[0];
  if (const char* reason = local_matchmaking_error((int)search.mode)) {
    g_forced_error = reason;
    return;
  }
  std::string sj((const char*)payload + 1, 18);
  sj.erase(std::find(sj.begin(), sj.end(), '\0'), sj.end());
  if (rotation::active()) {
    if (search.mode != Matchmaking::DIRECT || !rotation::take(search)) {
      g_forced_error = "Room setup expired";
      return;
    }
    host::log("rotation: Direct round %u", search.pair.round);
    sj = search.connect_code;
    if (g_netplay && g_last_search.pair.lineup == search.pair.lineup && !is_disconnected()) {
      g_netplay->ProveRematch(std::move(search.pair.room));
      g_last_search.pair.round = search.pair.round;
      g_setup_hash = {};
      g_local_selections.Reset();
      g_local_selections.stage_id = random_stage(search.mode);
      host::log("rotation: verifying rematch");
      return;
    }
  } else if (search.mode == Matchmaking::DIRECT) search.pair = rotation::pair();
  if (!search.pair.round && search.mode == Matchmaking::DIRECT && discord_join_pending()) {
    // Choosing Direct after accepting a Discord Join means join that sender. Use the queued code
    // even if the game's text field still contains its old value; the user need not retype/paste it.
    const std::string invite_sj = utf8_to_shiftjis(g_discord_join_code);
    sj.assign(invite_sj.begin(), invite_sj.begin() + std::min<size_t>(invite_sj.size(), 18));
    g_discord_join_code.clear();
  }
    if (search.mode == Matchmaking::DIRECT && !search.pair.round) g_direct_codes->AddOrUpdateCode(shiftjis_to_utf8(sj));
    else if (search.mode == Matchmaking::TEAMS) g_teams_codes->AddOrUpdateCode(shiftjis_to_utf8(sj));
  search.connect_code = sj;
  g_last_search = search;
  if (!search.pair.lineup.empty()) {
    g_last_search.connect_code.clear();
    g_last_search.pair.room = {};
  }
  if (Matchmaking::IsFixedRulesMode(search.mode)) {
    if (g_local_selections.character_id >= 26) { g_forced_error = "The character you selected is not allowed in this mode"; return; }
    const auto& stages = allowed_stages(search.mode);
    if (g_local_selections.is_stage_selected && std::find(stages.begin(), stages.end(), g_local_selections.stage_id) == stages.end()) {
      g_forced_error = "The stage being requested is not allowed in this mode"; return;
    }
  } else if (search.mode == Matchmaking::TEAMS && g_local_selections.character_id >= 26 &&
             !custom_fighter_offered(g_local_selections.character_id)) {
    g_forced_error = "The character you selected is not allowed in this mode"; return;
  }
  if (!enet_ready()) { g_forced_error = "Networking unavailable"; return; }
  host::cosmetics::freeze_for_online_session();
  // A client that already searched (it found a match, failed or ended) still holds its search
  // thread: starting another on it ends the process (std::thread assigned while joinable). The
  // character select cleans up before every search, but other paths can reach here without that
  // (a harness or launcher match), so replace it here too.
  if (g_matchmaking && g_matchmaking->GetMatchmakeState() != Matchmaking::IDLE) {
    host::log("slippi: a new search on a used client (state %d): replaced first", (int)g_matchmaking->GetMatchmakeState());
    retire_connection(false);
    g_matchmaking = std::make_unique<Matchmaking>(g_user.get());
  }
  g_hud_names.reset();
  g_matchmaking->FindMatch(search, g_connection_cleanup);
  update_discord_presence(true);
}

bool tag_matches_input(const uint8_t* input, uint8_t len, const std::string& tag) {
  std::string jis = history_code_for_name_entry(tag);
  for (int i = 0; i < len; ++i) {
    uint8_t a = i * 2 < (int)jis.size() ? (uint8_t)jis[i * 2] : 0, b = i * 2 + 1 < (int)jis.size() ? (uint8_t)jis[i * 2 + 1] : 0;
    if (input[i * 3] != a || input[i * 3 + 1] != b) return false;
  }
  return true;
}

void handle_name_entry_load(const uint8_t* payload, std::vector<uint8_t>& q) {
  // The field holds 8 characters (24 bytes of payload); a longer length from the game is cut to that.
  uint8_t len = std::min<uint8_t>(payload[24], 8);
  uint32_t initial = be32(payload + 25);
  uint8_t scroll = payload[29], mode = payload[30];
  DirectCodes* history = mode == Matchmaking::TEAMS ? g_teams_codes.get() : g_direct_codes.get();
  uint32_t cur = initial;
  if (scroll == 1) ++cur;
  else if (scroll == 2) cur = cur > 0 ? cur - 1 : cur;
  else if (scroll == 3) cur = 0;
  std::string tag = "1";
  if (mode == Matchmaking::DIRECT && discord_join_pending()) {
    // Return the invite as the active completion even with an empty field, so the code appears
    // immediately when Online > Direct opens. start_find_match also consumes it if the field was
    // not explicitly accepted by the user.
    tag = history->get(0);
    cur = 0;
  } else {
    while (cur < (uint32_t)history->length()) {
      tag = history->get((int)cur);
      if (tag_matches_input(payload, len, tag)) break;
      cur = scroll == 2 ? cur - 1 : cur + 1;
    }
    tag = history->get((int)cur);
  }
  if (tag == "1") {
    std::string init_tag = history->get((int)initial);
    if (tag_matches_input(payload, len, init_tag)) { tag = init_tag; cur = initial; }
  }
  q.clear();
  if (tag == "1") {
    q.push_back(0);
    q.insert(q.end(), payload, payload + 3 * len);
    q.insert(q.end(), 3 * (8 - len), 0);
    q.push_back(len);
    append_u32(q, initial);
    return;
  }
  q.push_back(1);
  std::string jis = history_code_for_name_entry(tag);
  for (int i = 0; i < 8; ++i) {
    for (int j = i * 2; j < i * 2 + 2; ++j) q.push_back(j < (int)jis.size() ? (uint8_t)jis[j] : 0);
    q.push_back(0);
  }
  q.push_back((uint8_t)(jis.size() / 2));
  append_u32(q, cur);
}


void set_match_selections(const uint8_t* payload) {
  PlayerSelections s;
  s.team_id = payload[0];
  s.character_id = payload[1];
  s.character_color = payload[2];
  s.is_character_selected = payload[3] != 0;
  s.stage_id = be16(payload + 4);
  uint8_t stage_option = payload[6];
  s.alt_stage_mode = payload[8];
  s.is_stage_selected = stage_option == 1 || stage_option == 3;
  if (stage_option == 3) s.stage_id = random_stage(payload[7]);
  s.rng_offset = g_rng() % 0xFFFF;
  const auto& local_peer = Matchmaking::local_peer;
  // Compare the same simulation across independent local regression matches.
  if (local_peer.enabled) {
    if (const char* text = host::test_env::automated_getenv("MELEE_TEST_ONLINE_RNG_OFFSET")) {
      char* end = nullptr;
      const unsigned long offset = std::strtoul(text, &end, 0);
      if (end != text && !*end && offset < 0xFFFF) s.rng_offset = static_cast<uint32_t>(offset);
    }
  }
  if (local_peer.enabled && local_peer.test_stage >= 0) {
    s.stage_id = static_cast<uint16_t>(local_peer.test_stage);
    s.is_stage_selected = true;
    host::log("slippi: local regression stage forced to %u", s.stage_id);
  }
  g_local_selections.Merge(s);
  if (s.is_stage_selected) g_local_random_stage = stage_option == 3 && !(local_peer.enabled && local_peer.test_stage >= 0);
  if (g_netplay) g_netplay->SetMatchSelections(g_local_selections);
}

void prepare_online_match_state(std::vector<uint8_t>& q);

// Slippi Dolphin does not send this message. A peer declaring incompatible
// gameplay content cannot use the retail selection IDs with this client.
bool incompatible_build(uint8_t remote_count) {
  if (!g_netplay) return false;
  for (int i = 0; i < remote_count; ++i) {
    const auto build = g_netplay->GetRemoteBuild(i);
    if (build.received && build.incompatible_content) return true;
  }
  return false;
}

// Squad Strike in Direct (mu_squad_wire.h version 4): the setup the last match both sides were ready
// for was built with, empty for a normal match. The game reads it at the match's setup
// (MU_SQUAD_OP_MATCH_SETUP, port/app/source_host.cpp); the setup hash covers it.
static std::mutex g_squad_match_mutex;
static std::vector<uint8_t> g_squad_match;

// The exchanged lineups when both players agreed on Squad Strike (NetplayClient::SquadLineups), for the
// inputs hash: {1, count P1, pairs, count P2, pairs}; empty when squads are off.
static std::vector<uint8_t> squad_exchanged_lineups() {
  uint8_t counts[2] = {}, lineups[2][8] = {};
  if (g_last_search.mode != Matchmaking::DIRECT || !g_netplay || !g_netplay->SquadLineups(counts, lineups)) return {};
  std::vector<uint8_t> bytes{1};
  for (int p = 0; p < 2; ++p) {
    bytes.push_back(counts[p]);
    bytes.insert(bytes.end(), lineups[p], lineups[p] + 2 * (counts[p] <= 4 ? counts[p] : 0));
  }
  return bytes;
}

// This match's squad setup bytes from the finished block (Direct 1v1), or empty for a normal match.
// Returns an error message when the squad match cannot start. Tests (local peering):
// MELEE_TEST_ONLINE_SQUAD="<P1>;<P2>" (squad_test_spec.h) forces both lineups on this side alone, so a
// side given other lineups shows as a setup mismatch, never as a match that drifts apart.
static const char* squad_setup_bytes(const std::vector<uint8_t>& block, uint32_t rng, std::vector<uint8_t>& out) {
  out.clear();
  if (g_last_search.mode != Matchmaking::DIRECT || bounded_remote_port_count() != 1 || block.size() < 0x63 + 0x24)
    return nullptr;
  MuSquadSetup setup{};
  bool have = false;
  if (Matchmaking::local_peer.enabled && squad_offered()) {   // never in a Vanilla run
    if (const char* forced = host::test_env::automated_getenv("MELEE_TEST_ONLINE_SQUAD")) {
      have = squad_test::parse_direct(forced, &setup.sides[0], &setup.sides[1]);
      static bool told = false;
      if (!have && !told) { told = true; host::log("slippi: MELEE_TEST_ONLINE_SQUAD \"%s\" is not two lineups; no squads", forced); }
    }
  }
  if (!have) {
    // Both players chose Squad Strike (the online select's row): the lineups they sent.
    uint8_t counts[2] = {}, lineups[2][8] = {};
    if (!g_netplay || !g_netplay->SquadLineups(counts, lineups)) return nullptr;
    for (int p = 0; p < 2; ++p) {
      setup.sides[p].count = counts[p] <= 4 ? counts[p] : 0;
      for (unsigned i = 0; i < setup.sides[p].count; ++i) setup.sides[p].members[i] = {lineups[p][2 * i], lineups[p][2 * i + 1]};
    }
    if (!mu_squad_lineup_valid(&setup.sides[0]) || !mu_squad_lineup_valid(&setup.sides[1])) {
      host::log("slippi: squad strike agreed but a lineup is missing (P1 %u, P2 %u fighters); match not started",
                (unsigned)counts[0], (unsigned)counts[1]);
      return "Squad Strike: a player has no lineup of retail fighters. Match not started.";
    }
  }
  setup.stocks = block[0x62] >= 1 && block[0x62] <= 99 ? block[0x62] : 4;
  std::vector<uint8_t>& bytes = out;
  bytes.resize(MU_SQUAD_MATCH_MAX);
  bytes.resize(mu_squad_match_encode(&setup, bytes.data(), bytes.size()));
  // Once per match setup (its rng offset) and lineups: this runs every frame both sides are ready.
  static std::vector<uint8_t> logged;
  static uint32_t logged_rng = 0;
  if (bytes != logged || rng != logged_rng) {
    logged = bytes;
    logged_rng = rng;
    std::string text;
    for (int p = 0; p < 2; ++p) {
      text += p ? " P2" : "P1";
      for (unsigned i = 0; i < setup.sides[p].count; ++i)
        text += (i ? "," : " ") + std::to_string(setup.sides[p].members[i].kind) + ":" + std::to_string(setup.sides[p].members[i].color);
    }
    host::log("slippi: squad strike on: %s (%u stocks)", text.c_str(), (unsigned)setup.stocks);
  }
  return nullptr;
}

// mu_setup_hash.h, inputs: what the setup is built from, in player order. Only what every machine
// holds the same once every message has arrived: the selections as sent (before the game's own
// overwrites; character fields only once picked, stage fields only once picked, as Merge keeps
// them), those overwrites, the room's teams and the Squad Strike lineups.
uint64_t setup_inputs_hash(const std::vector<PlayerSelections>& sent, const int* room_teams, bool room_teams_used,
                           const std::vector<uint8_t>& squad) {
  uint64_t h = mu_fnv64_bytes(MU_FNV64_OFFSET, "mu-setup-inputs-1", 17);
  h = mu_fnv64_u8(h, (unsigned)sent.size());
  for (const auto& s : sent) {
    h = mu_fnv64_u8(h, s.player_idx);
    h = mu_fnv64_u8(h, s.is_character_selected);
    if (s.is_character_selected) {
      h = mu_fnv64_u8(h, s.character_id);
      h = mu_fnv64_u8(h, s.character_color);
      h = mu_fnv64_u8(h, s.team_id);
    }
    h = mu_fnv64_u8(h, s.is_stage_selected);
    if (s.is_stage_selected) {
      h = mu_fnv64_u16(h, s.stage_id);
      h = mu_fnv64_u8(h, s.alt_stage_mode);
    }
    h = mu_fnv64_u32(h, s.rng_offset);
  }
  h = mu_fnv64_u8(h, (unsigned)g_overwrite_selections.size());
  for (const auto& o : g_overwrite_selections) {
    h = mu_fnv64_u8(h, o.player_idx);
    h = mu_fnv64_u8(h, o.character_id);
    h = mu_fnv64_u8(h, o.character_color);
    h = mu_fnv64_u16(h, o.stage_id);
  }
  h = mu_fnv64_u8(h, room_teams_used);
  if (room_teams_used)
    for (int i = 0; i < PLAYER_COUNT_MAX; ++i) h = mu_fnv64_u8(h, (unsigned)(room_teams[i] + 1));
  return mu_fnv64_bytes(h, squad.data(), squad.size());
}

// mu_setup_hash.h, setup: every byte that defines the match as this side will start it. The mode,
// the player count, each port's slot type, character, colour, costume index and team, the stage,
// the RNG offset, the stage variant, the whole game-info block (stocks, timer, rules and items
// included) and the Squad Strike setup bytes when Squad Strike is live (empty otherwise). With them,
// while Squad Strike is live, this side's budget identity (the 64-hex disc budget hash) and the
// online heap floors: each side admits and trims lineups against its own, so two sides that
// disagree would load different squads. They are setup, never inputs: the peer's identity never
// arrives in a message to wait for, so a difference is a mismatch that refuses the match. The block
// is kept between matches, so an empty port's record still holds whoever last played there: only
// its slot type defines this match, and the rest of that record is left out.
// A CPU's record (slot type 1: the Friends lobby's CPUs) is kept whole like a human's: its character,
// colour, team and level are this match's (mu_setup_record_hashed).
// A Friends lobby match folds in the frozen setup's own digest (`lobby`, 0 otherwise): two machines that
// hold different setups for one match refuse it.
uint64_t setup_block_hash(std::vector<uint8_t> block, unsigned players, uint32_t rng, uint16_t alt_stage,
                          const std::vector<uint8_t>& squad, const std::string& squad_budget,
                          const NetplayClient::ChoiceVerdict& auto_lcancel,
                          uint64_t lobby = 0,
                          const std::array<slippi::content_wire::Sha256, PLAYER_COUNT_MAX>* custom = nullptr,
                          const content_wire::Stage* added_stage = nullptr) {
  // Custom fighters online: a port's id is this machine's (each side has its own), so it is hashed as
  // 0xFE and the fighter's content hash is folded in after. No custom fighter: the bytes are today's.
  bool any_custom = false;
  for (int i = 0; custom && i < PLAYER_COUNT_MAX; ++i)
    if ((*custom)[i] != slippi::content_wire::Sha256{} && 0x60 + (size_t)i * 0x24 < block.size()) {
      block[0x60 + i * 0x24] = 0xFE;
      any_custom = true;
    }
  for (int i = 0; i < PLAYER_COUNT_MAX; ++i) {
    const size_t record = 0x60 + (size_t)i * 0x24;
    if (record + 0x24 > block.size() || mu_setup_record_hashed(block[record + 1])) continue;   // 0x61: 0 human, 1 CPU
    const uint8_t type = block[record + 1];
    std::fill(block.begin() + record, block.begin() + record + 0x24, 0);
    block[record + 1] = type;
  }
  uint64_t h = mu_fnv64_bytes(MU_FNV64_OFFSET, "mu-setup-1", 10);
  h = mu_fnv64_u8(h, (unsigned)g_last_search.mode);
  h = mu_fnv64_u8(h, players);
  for (int i = 0; i < PLAYER_COUNT_MAX; ++i) {
    h = mu_fnv64_u8(h, (unsigned)i);
    for (int field : {0x61, 0x60, 0x63, 0x67, 0x69}) h = mu_fnv64_u8(h, block[field + i * 0x24]);
  }
  h = mu_fnv64_u16(h, (unsigned)((block[0xE] << 8) | block[0xF]));
  h = mu_fnv64_u32(h, rng);
  h = mu_fnv64_u16(h, alt_stage);
  h = mu_fnv64_bytes(h, block.data(), block.size());
  h = mu_fnv64_bytes(h, squad.data(), squad.size());
  (void)squad_budget;
  if (lobby) { h = mu_fnv64_u32(h, (uint32_t)(lobby >> 32)); h = mu_fnv64_u32(h, (uint32_t)lobby); }
  if (any_custom) {
    h = mu_fnv64_bytes(h, "nucleus-fighters-1", 18);
    for (int i = 0; i < PLAYER_COUNT_MAX; ++i) {
      if ((*custom)[i] == slippi::content_wire::Sha256{}) continue;
      h = mu_fnv64_u8(h, (unsigned)i);
      h = mu_fnv64_bytes(h, (*custom)[i].data(), (*custom)[i].size());
    }
  }
  if (added_stage) {
    constexpr char tag[] = "nucleus-stage-1";
    h = mu_fnv64_bytes(h, tag, sizeof tag - 1);
    h = mu_fnv64_bytes(h, added_stage->content.data(), added_stage->content.size());
  }
  if ((g_last_search.mode == Matchmaking::DIRECT || g_last_search.mode == Matchmaking::TEAMS) &&
      !auto_lcancel.unsupported) {
    // Peers from before this option still get their original setup hash.
    constexpr char tag[] = "nucleus-auto-lcancel-1";
    h = mu_fnv64_bytes(h, tag, sizeof tag - 1);
    h = mu_fnv64_u8(h, auto_lcancel.on);
  }
  return h;
}

// Waits for every peer's setup hash before the game is told the opponent is ready. 1: start,
// 0: wait, -1: refused (*why holds the player's text, empty for a plain disconnect). The connect
// timeout for a missing hash still runs from sending our approval, after the cosmetic wait.
int setup_hash_gate(uint8_t remote_count, uint64_t inputs, uint64_t setup,
                    std::optional<uint32_t> item_switch_revision, std::string* why) {
  if (!g_netplay) return 1;
  if (g_netplay->WaitingForMatchFiles()) return 0;
  if (Matchmaking::local_peer.enabled) {
    // A scripted peer can postpone approval while driving the Item Switch menu.
    // Value: end time in ms since connecting, optionally followed by :start.
    if (const char* delay = host::test_env::getenv("MELEE_TEST_SETUP_APPROVAL_DELAY_MS")) {
      unsigned end = 0, start = 0;
      if (std::sscanf(delay, "%u:%u", &end, &start) > 0) {
        const uint64_t elapsed = time_ms() - g_netplay->ConnectedAtMs();
        if (elapsed >= start && elapsed < end) return 0;
      }
    }
  }
  // Tests only: this side builds a different setup, so a pair run shows the refusal end to end.
  if (const char* skew = host::test_env::getenv("MELEE_TEST_SETUP_HASH_SKEW"); skew && skew[0] == '1') setup ^= 1;
  if (!g_setup_hash.have || g_setup_hash.local.inputs != inputs || g_setup_hash.local.setup != setup) {
    g_setup_hash = {};
    g_setup_hash.have = true;
    g_setup_hash.local = {g_netplay->LocalPlayerPort(), inputs, setup};
    g_setup_hash.item_switch_revision = item_switch_revision;
    g_setup_hash.since_ms = time_ms();
    g_netplay->SendSetupHash(inputs, setup);
    host::log("setup hash %016llx local (inputs %016llx), sent", (unsigned long long)setup,
              (unsigned long long)inputs);
  }
  bool waiting = false, wait_over = false;
  const uint64_t now = time_ms();
  for (int i = 0; i < remote_count && i < REMOTE_PLAYER_MAX; ++i) {
    const auto build = g_netplay->GetRemoteBuild(i);
    const auto peer = g_netplay->GetSetupHash(i);
    const auto decision = mu_setup_hash_decide(build.setup_hash, peer.received, &g_setup_hash.local, &peer.value);
    // Direct has a fixed deadline for each setup. Other modes still count from the latest peer
    // hash too, so a ranked seat one strike step ahead is not treated as disconnected.
    const bool over = g_last_search.mode == Matchmaking::DIRECT ? now - g_setup_hash.since_ms >= kConnectTimeoutMs :
        mu_setup_hash_wait_over(&g_setup_hash.wait[i], g_setup_hash.since_ms, peer.received,
                                &peer.value, now, kConnectTimeoutMs);
    if (g_setup_hash.logged[i] != (int)decision || g_setup_hash.logged_setup[i] != peer.value.setup) {
      g_setup_hash.logged[i] = (int)decision;
      g_setup_hash.logged_setup[i] = peer.value.setup;
      if (decision == MU_SETUP_HASH_SKIP)
        host::log("setup hash: remote[%d] has no setup hash; not checked (another pool)", i);
      else if (peer.received)
        host::log("setup hash %016llx local, %016llx remote[%d] (inputs %016llx local, %016llx remote): %s",
                  (unsigned long long)g_setup_hash.local.setup, (unsigned long long)peer.value.setup, i,
                  (unsigned long long)g_setup_hash.local.inputs, (unsigned long long)peer.value.inputs,
                  decision == MU_SETUP_HASH_AGREE ? "agree"
                  : decision == MU_SETUP_HASH_MISMATCH ? "MISMATCH, waiting for a newer hash before refusing"
                                                       : "other inputs, waiting");
      else host::log("setup hash %016llx local, waiting for remote[%d]", (unsigned long long)g_setup_hash.local.setup, i);
    }
    if (decision != MU_SETUP_HASH_MISMATCH) g_setup_hash.pending[i].open = 0;
    else if (mu_setup_hash_mismatch_final(&g_setup_hash.pending[i], &g_setup_hash.local, &peer.value, time_ms())) {
      host::log("setup hash: setup differs from remote[%d] for %d ms; match not started", i, MU_SETUP_HASH_SETTLE_MS);
      *why = MU_SETUP_HASH_TEXT;
      return -1;
    }
    if (decision == MU_SETUP_HASH_WAIT || decision == MU_SETUP_HASH_MISMATCH) {
      waiting = true;
      wait_over = wait_over || over;
    }
  }
  if (!waiting) {
    if (!g_setup_hash.agreed) host::log("setup hash %016llx: every peer that checks agrees", (unsigned long long)g_setup_hash.local.setup);
    g_setup_hash.agreed = true;
    return 1;
  }
  if (wait_over) {
    bool differs = false;
    for (int i = 0; i < remote_count && i < REMOTE_PLAYER_MAX; ++i) differs = differs || g_setup_hash.pending[i].open;
    if (differs) {
      host::log("setup hash: setup still differs after %llu ms; match not started", (unsigned long long)kConnectTimeoutMs);
      *why = MU_SETUP_HASH_TEXT;
      return -1;
    }
    host::log("setup hash: no matching hash after %llu ms; treated as a disconnect", (unsigned long long)kConnectTimeoutMs);
    why->clear();
    return -1;
  }
  return 0;
}

bool item_switch_snapshot_timed_out(bool waiting) {
  if (!waiting) {
    g_item_switch_snapshot_since_ms.reset();
    return false;
  }
  const uint64_t now = time_ms();
  if (!g_item_switch_snapshot_since_ms) g_item_switch_snapshot_since_ms = now;
  return now - *g_item_switch_snapshot_since_ms >= kConnectTimeoutMs;
}

// Retrace of the last CMD_GET_MATCH_STATE. The game polls it every frame the online menus are up
// (mode select, the online character select, waiting for the opponent) and never during a match,
// so it is the signal for "the player is in the online menus right now".
uint32_t g_last_match_state_retrace = 0;
std::atomic<bool> g_online_menu_visible{false};

const std::vector<uint8_t>& shipped_match_info() {
  static const std::vector<uint8_t> shipped = {
      0x32, 0x01, 0x86, 0x4C, 0xC3, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0xFF, 0xFF, 0x6E, 0x00, 0x1F, 0x00, 0x00,
      0x01, 0xE0, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0xFF, 0xFF, 0xFF, 0xFF,
      0xFF, 0xFF, 0xFF, 0xFF, 0x00, 0x00, 0x00, 0x00, 0x3F, 0x80, 0x00, 0x00, 0x3F, 0x80, 0x00, 0x00, 0x3F, 0x80,
      0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
      0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
      0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x14, 0x00, 0x04, 0x01, 0x00, 0x00, 0x00, 0x00, 0x09, 0x00, 0x78, 0x00,
      0xC0, 0x00, 0x04, 0x01, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x3F, 0x80, 0x00, 0x00, 0x3F, 0x80,
      0x00, 0x00, 0x3F, 0x80, 0x00, 0x00, 0x05, 0x00, 0x04, 0x01, 0x00, 0x01, 0x00, 0x00, 0x09, 0x00, 0x78, 0x00,
      0xC0, 0x00, 0x04, 0x01, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x3F, 0x80, 0x00, 0x00, 0x3F, 0x80,
      0x00, 0x00, 0x3F, 0x80, 0x00, 0x00, 0x15, 0x03, 0x04, 0x00, 0x00, 0xFF, 0x00, 0x00, 0x09, 0x00, 0x78, 0x00,
      0xC0, 0x00, 0x04, 0x01, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x3F, 0x80, 0x00, 0x00, 0x3F, 0x80,
      0x00, 0x00, 0x3F, 0x80, 0x00, 0x00, 0x15, 0x03, 0x04, 0x00, 0x00, 0xFF, 0x00, 0x00, 0x09, 0x00, 0x78, 0x00,
      0xC0, 0x00, 0x04, 0x01, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x3F, 0x80, 0x00, 0x00, 0x3F, 0x80,
      0x00, 0x00, 0x3F, 0x80, 0x00, 0x00, 0x21, 0x03, 0x04, 0x00, 0x00, 0xFF, 0x00, 0x00, 0x09, 0x00, 0x78, 0x00,
      0x40, 0x00, 0x04, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x3F, 0x80, 0x00, 0x00, 0x3F, 0x80,
      0x00, 0x00, 0x3F, 0x80, 0x00, 0x00, 0x21, 0x03, 0x04, 0x00, 0x00, 0xFF, 0x00, 0x00, 0x09, 0x00, 0x78, 0x00,
      0x40, 0x00, 0x04, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x3F, 0x80, 0x00, 0x00, 0x3F, 0x80,
      0x00, 0x00, 0x3F, 0x80, 0x00, 0x00,
  };
  return shipped;
}

std::vector<uint8_t>& match_info_for_poll(bool fresh, std::vector<uint8_t>& storage) {
  if (fresh) {
    storage = shipped_match_info();
    return storage;
  }
  // Older setup-hash peers build from their previous poll. Keep that behavior in mixed lobbies.
  static std::vector<uint8_t> legacy_match_info = shipped_match_info();
  return legacy_match_info;
}

void prepare_online_match_state(std::vector<uint8_t>& q) {
  g_last_match_state_retrace = host::retrace_count();
  host::set_emulation_speed(1.0);
  update_discord_presence();   // rate limited internally; the game polls this every frame
  q.assign(MUW_MATCH_STATE_RX_SIZE, 0);
  uint8_t* b = q.data();
  Matchmaking::ProcessState mm_state = !g_forced_error.empty() ? Matchmaking::ERROR_ENCOUNTERED : g_matchmaking->GetMatchmakeState();
  {
    // What the game reads as the match state, once per change: a set abandoned at the results screen
    // because this was not CONNECTION_SUCCESS (11-01, game 1 of a Ranked set) must say so.
    static int reported = -1;
    if ((int)mm_state != reported) {
      static const char* const names[] = {"idle", "initializing", "matchmaking", "opponent connecting", "connection success", "error"};
      const int n = (int)mm_state;
      std::string why;
      if (!g_forced_error.empty()) why = " (forced error: " + g_forced_error + ")";
      else if (mm_state == Matchmaking::ERROR_ENCOUNTERED) why = " (" + g_matchmaking->GetErrorMessage() + ")";
      host::log("slippi: match state %s -> %s%s", reported < 0 || reported > 5 ? "start" : names[reported],
                n >= 0 && n <= 5 ? names[n] : "unknown", why.c_str());
      reported = n;
    }
  }
  if (mm_state == Matchmaking::CONNECTION_SUCCESS && g_netplay && !g_last_search.pair.lineup.empty()) {
    int verified = g_netplay->RoomVerified();
    if (verified <= 0) {
      muw_match_state_rx_set_connection_state(b, verified ? Matchmaking::ERROR_ENCOUNTERED : Matchmaking::OPPONENT_CONNECTING);
      return;
    }
  }
  muw_match_state_rx_set_connection_state(b, mm_state);
  uint8_t local_ready = g_local_selections.is_character_selected ? 1 : 0;
  uint8_t remote_ready = 0;
  NetplayClient::ChoiceVerdict auto_lcancel;
  NetplayClient::ChoiceVerdict items_choice;
  NetplayClient::ItemSwitchSettings item_settings;
  std::optional<uint32_t> item_switch_revision;
  bool waiting_for_item_switch_snapshot = false;
  UserInfo me = g_user->GetUserInfo();
  uint16_t alt_stage_mode = 0;
  if (mm_state == Matchmaking::CONNECTION_SUCCESS) {
    g_local_player_index = (uint8_t)std::clamp(g_matchmaking->LocalPlayerIndex(), 0, PLAYER_COUNT_MAX - 1);
    if (!g_netplay) {
      g_netplay = g_matchmaking->GetNetplayClient();
      g_recent_mm_result = g_matchmaking->GetMatchmakeResult();
      g_ranked_completed = false;
      g_allowed_stages = g_recent_mm_result.stages;
      if (g_allowed_stages.empty()) g_allowed_stages = {0x2, 0x3, 0x8, 0x1C, 0x1F, 0x20};
      g_stage_pool.clear();
      g_local_selections.stage_id = random_stage(g_last_search.mode);
      g_netplay->SetMatchSelections(g_local_selections);
    }
    bool connected = g_netplay->GetSlippiConnectStatus() == NetplayClient::ConnectStatus::CONNECTED;
    if (g_netplay->GetActivePlayerIndices().size() != bounded_remote_port_count()) connected = false;
    if (!connected) {
      // The opponent may have refused first and left: a build that was already received still
      // explains why, instead of a plain disconnect.
      if (incompatible_build(bounded_remote_machine_count())) {
        host::log("slippi: build check: incompatible content");
        cleanup_connection();
        g_forced_error = "Your opponent uses gameplay content this client does not support";
        prepare_online_match_state(q);
        return;
      }
    }
    if (connected) {
      const MatchInfo mi = g_netplay->GetMatchInfo();
      g_remote_player_index = mi.remote[0].player_idx;
      remote_ready = 1;
      uint8_t remote_count = bounded_remote_machine_count();
      for (int i = 0; i < remote_count; ++i) if (!mi.remote[i].is_character_selected) remote_ready = 0;
      if (incompatible_build(remote_count)) {
        host::log("slippi: build check: incompatible content");
        cleanup_connection();
        g_forced_error = "Your opponent uses gameplay content this client does not support";
        prepare_online_match_state(q);
        return;
      }
      // The choices precede the locks on the reliable control channel, or are sent on build
      // receipt if the opponent locked before seeing our build. Neither choice can be edited
      // while its selection is locked. Use this same verdict for readiness and hashing below.
      if ((g_last_search.mode == Matchmaking::DIRECT || g_last_search.mode == Matchmaking::TEAMS) && local_ready) {
        auto_lcancel = g_netplay->Choice(ChoiceRule::AutoLcancel);
      }
      if (auto_lcancel.pending) {
        remote_ready = 0;
        static uint64_t told_at = 0;
        if (g_netplay->ConnectedAtMs() != told_at) {
          told_at = g_netplay->ConnectedAtMs();
          host::log("slippi: waiting for a peer's build or Auto L-cancel choice");
        }
      }
      if (g_recent_mm_result.items == 0 &&
          (g_last_search.mode == Matchmaking::DIRECT || g_last_search.mode == Matchmaking::TEAMS)) {
        if (remote_ready && g_netplay->ItemsPending()) remote_ready = 0;
        items_choice = g_netplay->Choice(ChoiceRule::Items);
      }
      if (g_recent_mm_result.items == 0 && g_netplay->ItemSwitchSupported()) {
        if (g_item_switch_draft_changed || g_item_switch_draft_open) {
          g_netplay->SetItemSwitchEditor(true);
          if (g_item_switch_draft_changed) g_netplay->EditItemSwitch(g_item_switch_draft);
          if (!g_item_switch_draft_open) g_netplay->SetItemSwitchEditor(false);
          g_item_switch_live_open = g_item_switch_draft_open;
          g_item_switch_draft = {};
          g_item_switch_draft_changed = g_item_switch_draft_open = false;
        }
        if (items_choice.on) {
          const auto state = g_netplay->GetItemSwitchMatchState();
          waiting_for_item_switch_snapshot = local_ready && remote_ready && state.awaiting_snapshot;
          if (state.busy) remote_ready = 0;
          item_settings = state.settings;
          item_switch_revision = state.revision;
        }
      }
      // Squad Strike in Direct: with it on here, the peer's choice and lineup must be here before the
      // setup is (else both games could agree on a normal match before either heard the other).
      if (remote_ready && g_last_search.mode == Matchmaking::DIRECT && g_netplay->SquadPending()) remote_ready = 0;
      if (local_ready && remote_ready && !Matchmaking::local_peer.enabled) {
        std::string version_error;
        const int version = g_user->PollOnlineCompatibility(&version_error);
        if (version < 0) {
          cleanup_connection();
          g_forced_error = version_error;
          prepare_online_match_state(q);
          return;
        }
        if (version == 0) remote_ready = 0;  // fresh verification, including an existing connection's rematch
      }
      if (remote_count == 1) {
        bool decider = g_netplay->IsDecider();
        g_local_player_index = decider ? 0 : 1;
        g_remote_player_index = decider ? 1 : 0;
      }
      custom_fighters_gate(remote_count, mi, local_ready, remote_ready);
    } else {
      cleanup_connection();
      prepare_online_match_state(q);
      return;
    }
    if (!g_play_session_active) g_play_session_active = true;
  } else {
    stop_early_inputs();
    std::lock_guard<std::mutex> lk(g_early_send_mutex);
    g_netplay = nullptr;
  }
  uint32_t rng_offset = 0;
  std::string local_name, opp_name;
  uint8_t chat_message_id = 0, chat_message_player_idx = 0, sent_chat_message_id = 0;
  DesyncRecoveryResp recovery;
  if (g_netplay && g_last_search.mode == Matchmaking::RANKED) recovery = g_netplay->GetDesyncRecoveryState();
  if (recovery.is_error) { cleanup_connection(); prepare_online_match_state(q); return; }
  if (recovery.is_recovering && recovery.is_waiting) remote_ready = 0;
  muw_match_state_rx_set_local_ready(b, local_ready);
  muw_match_state_rx_set_remote_ready(b, remote_ready);
  muw_match_state_rx_set_local_player_index(b, g_local_player_index);
  muw_match_state_rx_set_remote_player_index(b, g_remote_player_index);
  if (g_netplay) {
    sent_chat_message_id = g_netplay->GetSlippiRemoteSentChatMessage(chat_enabled());
    if (sent_chat_message_id <= 0) {
      const PlayerSelections rm = next_remote_chat();
      chat_message_id = (uint8_t)rm.message_id;
      chat_message_player_idx = rm.player_idx;
      if (chat_message_id == 0) g_netplay->keep_every_chat = false;
    } else {
      chat_message_player_idx = g_local_player_index;
    }
    local_name = me.display_name;
    if (local_name.empty()) local_name = g_matchmaking->GetPlayerName(g_local_player_index);
  }
  const auto& shipped = shipped_match_info();
  std::vector<uint8_t> poll_match_info;
  auto& block = match_info_for_poll(g_netplay && g_netplay->UsesFreshMatchInfo(), poll_match_info);
  const bool setup_built = local_ready && remote_ready;
  uint64_t setup_lobby = 0;
  uint64_t setup_inputs = 0;
  std::vector<uint8_t> setup_squad;   // the Squad Strike setup bytes, empty when it is not live
  std::vector<uint8_t> squad_inputs;  // Squad Strike in Direct: the lineups as exchanged (inputs hash)
  std::string setup_budget;           // with them, this side's squad budget identity (setup hash only)
  std::array<slippi::content_wire::Sha256, PLAYER_COUNT_MAX> setup_custom{};   // custom fighters' content hashes by port
  std::array<uint8_t, PLAYER_COUNT_MAX> setup_custom_ids{};
  std::optional<content_wire::Stage> setup_stage;
  if (local_ready && remote_ready) {
    bool decider = g_netplay->IsDecider();
    uint8_t remote_count = bounded_remote_machine_count();
    const MatchInfo mi = g_netplay->GetMatchInfo();
    PlayerSelections lps = mi.local;
    PlayerSelections rps[REMOTE_PLAYER_MAX];
    for (int i = 0; i < REMOTE_PLAYER_MAX; ++i) rps[i] = mi.remote[i];
    bool local_char_ok = lps.character_id < 26, remote_char_ok = true;
    std::vector<PlayerSelections*> ordered(remote_count + 1, nullptr);
    if (lps.player_idx < ordered.size()) ordered[lps.player_idx] = &lps;
    for (int i = 0; i < remote_count; ++i) if (rps[i].player_idx < ordered.size()) ordered[rps[i].player_idx] = &rps[i];
    // A port with no selections is no match: refused, never filled with this player's own pick (that
    // played a fighter nobody picked, and in the Friends lobby a seat that is not this player's).
    if (std::find(ordered.begin(), ordered.end(), nullptr) != ordered.end()) {
      host::log("slippi: a port's selections are missing (%u remote); match not started", (unsigned)remote_count);
      cleanup_connection();
      g_forced_error = "A player's picks didn't arrive. Match not started.";
      prepare_online_match_state(q);
      return;
    }
    std::vector<PlayerSelections> sent_selections;   // as sent, before the game's overwrites (setup hash)
    for (auto* o : ordered) sent_selections.push_back(*o);
    // Custom fighters online: each remote sent its own machine's id; the block holds this machine's
    // fighter with the same content hash, through that remote's list (custom_fighters_gate).
    bool custom_port[PLAYER_COUNT_MAX] = {};
    const bool by_code = g_last_search.mode == Matchmaking::DIRECT || g_last_search.mode == Matchmaking::TEAMS;
    for (auto* o : ordered) {
      if (!by_code || !o->is_character_selected || o->character_id < 26 || o->player_idx >= PLAYER_COUNT_MAX ||
          !host::online_fighters::roster_usable())
        continue;
      slippi::content_wire::Sha256 content{};
      if (o == &lps) {
        if (host::online_fighters::verdict(o->character_id, nullptr) == host::online_fighters::kSelectable &&
            host::online_fighters::content_of(o->character_id, &content)) {
          custom_port[o->player_idx] = true;
          setup_custom[o->player_idx] = content;
          setup_custom_ids[o->player_idx] = o->character_id;
        }
        continue;
      }
      uint8_t local = 0;
      if (!host::online_fighters::map_remote(o->player_idx, o->character_id, &local, &content) ||
          host::online_fighters::verdict(local, nullptr) != host::online_fighters::kSelectable) continue;
      o->character_id = local;
      custom_port[o->player_idx] = true;
      setup_custom[o->player_idx] = content;
      setup_custom_ids[o->player_idx] = local;
    }
    // Direct and Teams: a custom fighter every machine has is allowed; Ranked and Unranked never.
    local_char_ok = lps.character_id < 26 || (lps.player_idx < PLAYER_COUNT_MAX && custom_port[lps.player_idx]);
    for (int i = 0; i < remote_count; ++i)
      if (rps[i].character_id >= 26 && !(rps[i].player_idx < PLAYER_COUNT_MAX && custom_port[rps[i].player_idx])) remote_char_ok = false;
    bool fixed_char_ok = lps.character_id < 26, fixed_remote_ok = true;
    for (int i = 0; i < remote_count; ++i) if (rps[i].character_id >= 26) fixed_remote_ok = false;
    for (size_t i = 0; i < g_overwrite_selections.size() && i < ordered.size(); ++i) {
      ordered[i]->character_id = g_overwrite_selections[i].character_id;
      ordered[i]->character_color = g_overwrite_selections[i].character_color;
      ordered[i]->stage_id = g_overwrite_selections[i].stage_id;
    }
    uint16_t stage_id = 0x1F;
    for (const auto* s : ordered) {
      if (!s->is_stage_selected) continue;
      if (content_wire::stage_token(s->stage_id)) {
        content_wire::Stage stage;
        if (!g_netplay->ResolveStage(s->player_idx, s->stage_id, &stage)) {
          g_netplay->ForceDisconnect();
          cleanup_connection();
          g_forced_error = "Everyone needs the same new stage file. Match not started.";
          prepare_online_match_state(q);
          return;
        }
        stage_id = stage.base;
        alt_stage_mode = 0;
        setup_stage = std::move(stage);
      } else {
        stage_id = s->stage_id;
        alt_stage_mode = s->alt_stage_mode;
      }
      break;
    }
    if (Matchmaking::local_peer.enabled && Matchmaking::local_peer.test_stage >= 0) {
      // Force the final host-built setup packet too: each test peer may have sent its menu choice
      // before the other peer finished connecting, so the earlier local selection override alone
      // is not sufficient to make a deterministic local regression match.
      stage_id = static_cast<uint16_t>(Matchmaking::local_peer.test_stage);
      host::log("slippi: local regression match stage %u", stage_id);
    }
    // A selection can arrive marked "stage picked" with stage 0, which is no stage (B-528: game 3 of a set; the stage
    // load found no music for it and stopped at ground.c). Both games then take the same legal stage, chosen by the
    // rng offset both sides already agree on, instead of starting a match on nothing.
    if (stage_id == 0) {
      const uint32_t agreed = decider ? lps.rng_offset : rps[0].rng_offset;
      stage_id = stage_pool::agreed_stage(agreed, remote_count > 1);
      host::log("slippi: the selections named no stage (0); both games take stage %u", (unsigned)stage_id);
    }
    if (Matchmaking::IsFixedRulesMode(g_last_search.mode)) {
      if (!fixed_char_ok) { cleanup_connection(Leave::Quit); g_forced_error = "The character you selected is not allowed in this mode"; prepare_online_match_state(q); return; }
      if (!fixed_remote_ok) { cleanup_connection(); prepare_online_match_state(q); return; }
      const auto& stages = allowed_stages(g_last_search.mode);
      if (
          std::find(stages.begin(), stages.end(), stage_id) == stages.end()) { cleanup_connection(); prepare_online_match_state(q); return; }
    } else if (g_last_search.mode == Matchmaking::TEAMS) {
      if (!local_char_ok) { cleanup_connection(); g_forced_error = "The character you selected is not allowed in this mode"; prepare_online_match_state(q); return; }
      if (!remote_char_ok) { cleanup_connection(); prepare_online_match_state(q); return; }
    } else if (g_last_search.mode == Matchmaking::DIRECT) {
      const auto missing = [&](const PlayerSelections& p) {
        return p.character_id >= 26 &&
               !(p.player_idx < PLAYER_COUNT_MAX && custom_port[p.player_idx]);
      };
      bool foreign = stage_id >= 0x56 || missing(lps);
      for (int i = 0; i < remote_count; ++i) foreign |= missing(rps[i]);
      if (foreign) {
        cleanup_connection();
        g_forced_error = "A selected fighter or stage is unavailable in this client";
        host::log("slippi: build check: %s", g_forced_error.c_str());
        prepare_online_match_state(q);
        return;
      }
    }
    rng_offset = decider ? lps.rng_offset : rps[0].rng_offset;
    uint8_t first_team = ordered[0]->team_id;
    bool all_same_team = true;
    for (auto* s : ordered) if (s->team_id != first_team) all_same_team = false;
    static const uint8_t perms[6][4] = {{0, 0, 1, 1}, {1, 1, 0, 0}, {0, 1, 1, 0}, {1, 0, 0, 1}, {0, 1, 0, 1}, {1, 0, 1, 0}};
    const uint8_t* team_assign = perms[rng_offset % 6];
    bool teams = g_last_search.mode == Matchmaking::TEAMS;
    std::array<int, PLAYER_COUNT_MAX> room_teams;
    room_teams.fill(-1);
    squad_inputs = squad_exchanged_lineups();   // Squad Strike in Direct: the lineups as exchanged
    setup_inputs = setup_inputs_hash(sent_selections, room_teams.data(), false, squad_inputs);
    // The coordinator's revision changes even when an editor closes without making an edit.
    // A setup approval from before that editor opened cannot release this match.
    if (item_switch_revision) setup_inputs = mu_fnv64_u32(setup_inputs, *item_switch_revision);
    // Reset these fields for the legacy block too. They are part of the setup hash.
    for (int i = 0; i < 4; ++i) {
      if (i < 2) block[0x61 + i * 0x24] = shipped[0x61 + i * 0x24];
      block[0x6E + i * 0x24] = shipped[0x6E + i * 0x24];
      block[0x6F + i * 0x24] = shipped[0x6F + i * 0x24];
    }
    block[1] = (uint8_t)((block[1] & ~0x01) | (shipped[1] & 0x01));
    for (auto* s : ordered) {
      if (!s->is_character_selected) continue;
      uint8_t team = teams ? s->team_id : 0;
      if (teams && all_same_team) team = team_assign[s->player_idx];
      block[0x60 + s->player_idx * 0x24] = s->character_id;
      block[0x63 + s->player_idx * 0x24] = s->character_color;
      block[0x67 + s->player_idx * 0x24] = 0;
      block[0x69 + s->player_idx * 0x24] = team;
    }
    // P3/P4's slot types, then the costume indices over this match's human ports (mu_setup_hash.h).
    mu_setup_ports(block.data(), block.size(), uint8_t(ordered.size() - 1), teams ? 1 : 0);
    block[0x8] = teams ? 1 : 0;
    block[0xE] = (uint8_t)(stage_id >> 8); block[0xF] = (uint8_t)stage_id;
    // Direct pauses (Slippi's rule) unless a player turned it off and every build reads that (PauseOff).
    const bool pause_off = g_last_search.mode == Matchmaking::DIRECT && g_netplay && g_netplay->PauseOff();
    {
      static int logged = -1;
      if (g_last_search.mode == Matchmaking::DIRECT && logged != (pause_off ? 1 : 0)) {
        logged = pause_off ? 1 : 0;
        host::log("slippi: Direct pause %s", pause_off ? "off (a player turned it off)" : "on");
      }
    }
    bool pause_allowed = g_last_search.mode == Matchmaking::DIRECT && !pause_off;
    block[2] = pause_allowed ? (block[2] & 0xF7) : (block[2] | 0x8);
    bool stage_selection_mode = g_last_search.mode == Matchmaking::DIRECT || g_last_search.mode == Matchmaking::TEAMS;
    if (!stage_selection_mode) alt_stage_mode = 0;
    // Every game starts at 4 stocks and 0%; the timer is written below.
    for (int i = 0; i < 4; ++i) {
      block[0x62 + i * 0x24] = recovery.state.fighters[i].stocks_remaining;
      const auto health = recovery.state.fighters[i].current_health;
      block[0x70 + i * 0x24] = static_cast<uint8_t>(health >> 8);
      block[0x71 + i * 0x24] = static_cast<uint8_t>(health);
    }
    // Tests only (an automated run on local peering): MELEE_ONLINE_TEST_STOCKS=<1-99> so a long test
    // match ends by its timer rather than by random inputs' self-destructs.
    if (Matchmaking::local_peer.enabled && !recovery.is_recovering) {
      if (const char* stocks = host::test_env::automated_getenv("MELEE_ONLINE_TEST_STOCKS")) {
        const int n = std::atoi(stocks);
        if (n >= 1 && n <= 99)
          for (int i = 0; i < 4; ++i) block[0x62 + i * 0x24] = (uint8_t)n;
      }
    }
    // One line per distinct match setup (this runs every frame both sides are ready), so multi-
    // instance test logs show the teams, characters and stage every peer agreed on.
    {
      char setup[160];
      int len = std::snprintf(setup, sizeof setup, "teams %d stage %u rng %08X:", teams ? 1 : 0, (unsigned)stage_id, rng_offset);
      for (int i = 0; i < PLAYER_COUNT_MAX && len > 0 && len < (int)sizeof setup; ++i)
        if (block[0x61 + i * 0x24] == 0) {
          // A custom fighter by its content hash: the ids differ between machines, the fighter does not.
          char who[24];
          if (setup_custom[i] != slippi::content_wire::Sha256{})
            std::snprintf(who, sizeof who, "C:%s", slippi::content_wire::hex(setup_custom[i]).substr(0, 8).c_str());
          else std::snprintf(who, sizeof who, "%u", block[0x60 + i * 0x24]);
          len += std::snprintf(setup + len, sizeof setup - len, " P%d char %s color %u team %u", i + 1, who,
                               block[0x63 + i * 0x24], block[0x69 + i * 0x24]);
        }
      static std::string last_setup;
      if (last_setup != setup) { last_setup = setup; host::log("slippi: match setup %s", setup); }
      for (int i = 0; i < 4; ++i) g_game_facts.teams[i] = teams ? block[0x69 + i * 0x24] : -1;
      g_game_facts.stage = stage_id;
      g_game_facts.rng = rng_offset;
      g_game_facts.characters[0] = block[0x60];
      g_game_facts.characters[1] = block[0x60 + 0x24];
    }
  }
  {
    block[0x0] = 0x32; block[0x3] = 0x4C;
    uint32_t t = recovery.is_recovering && setup_built ? recovery.state.seconds_remaining : 8 * 60;
    // Tests only: MELEE_ONLINE_TEST_TIMER=<seconds> ends a match quickly so the
    // result reporting can be exercised.
    if (Matchmaking::local_peer.enabled) {
      if (const char* test_timer = host::test_env::getenv("MELEE_ONLINE_TEST_TIMER")) t = (uint32_t)std::atoi(test_timer);
    }
    block[0x10] = (uint8_t)(t >> 24); block[0x11] = (uint8_t)(t >> 16); block[0x12] = (uint8_t)(t >> 8); block[0x13] = (uint8_t)t;
  }
  block[0xB] = 0xFF;
  uint64_t items = 0xF80000000F000000ull;
  if (g_recent_mm_result.items != 0) { items |= (uint64_t)g_recent_mm_result.items << 28; block[0xB] = 3; }
  for (int i = 0; i < 8; ++i) block[0x23 + i] = (uint8_t)(items >> (56 - 8 * i));
  // Items in Direct and Teams (items_option): only when every player's game reads the rule and every
  // player has it on. Item Switch uses these same start-block fields and the same setup hash as
  // the existing Items rule. An unedited or mixed-version lobby has the shipped Medium/all setup.
  if (setup_built && g_recent_mm_result.items == 0 && g_netplay &&
      (g_last_search.mode == Matchmaking::DIRECT || g_last_search.mode == Matchmaking::TEAMS)) {
    const auto& verdict = items_choice;
    const auto& settings = item_settings;
    const uint64_t mask = mu_item_switch_match_mask(settings.mask);
    if (verdict.on) {
      block[0xB] = settings.frequency;
      for (int i = 0; i < 8; ++i) block[0x20 + i] = (uint8_t)(mask >> (56 - 8 * i));
    }
    // Once per match setup (its rng offset) and verdict: this runs every frame both sides are ready.
    static uint64_t logged = ~0ull;
    const uint64_t key = ((uint64_t)rng_offset << 8) | (uint64_t)((verdict.on ? 1 : verdict.unsupported ? 2 : 0) << 4) |
                         (uint64_t)(verdict.blocker + 1);
    if (key != logged) {
      logged = key;
      if (verdict.on) host::log("slippi: items on (every player has Items on): frequency %d, mask %016llx",
                               settings.frequency == MU_ITEM_SWITCH_NONE ? -1 : settings.frequency,
                               (unsigned long long)mask);
      else if (verdict.unsupported) host::log("slippi: items off (P%d's game has no items rule)", verdict.blocker + 1);
      else if (verdict.blocker >= 0) host::log("slippi: items off (P%d has Items off)", verdict.blocker + 1);
      else host::log("slippi: items off (this player has Items off)");
    }
  }
  // Tests only (an automated run on local peering): MELEE_TEST_ONLINE_ITEMS=<frequency>[:<mask hex>]
  // writes an item rule into this side's block before the setup hash is made from it: frequency 0-4
  // (Very Low to Very High) and the game's 64-bit item switch at 0x20 (default: every item).
  if (Matchmaking::local_peer.enabled) {
    if (const char* forced = host::test_env::automated_getenv("MELEE_TEST_ONLINE_ITEMS")) {
      char* end = nullptr;
      const long frequency = std::strtol(forced, &end, 10);
      uint64_t mask = ~0ull;
      if (end && *end == ':') mask = std::strtoull(end + 1, nullptr, 16);
      if (frequency >= 0 && frequency <= 4) {
        block[0xB] = (uint8_t)frequency;
        for (int i = 0; i < 8; ++i) block[0x20 + i] = (uint8_t)(mask >> (56 - 8 * i));
        static bool logged = false;
        if (!logged) {
          logged = true;
          host::log("slippi: test item rule: frequency %ld, mask %016llX (MELEE_TEST_ONLINE_ITEMS)", frequency,
                    (unsigned long long)mask);
        }
      }
    }
  }
  // Squad Strike in Direct: the squad setup from the finished block (its stocks), kept for the game's
  // MU_SQUAD_OP_MATCH_SETUP and hashed with the block below. Empty (a normal match) otherwise.
  if (setup_built) {
    const char* squad_error = squad_setup_bytes(block, rng_offset, setup_squad);
    {
      std::lock_guard<std::mutex> lk(g_squad_match_mutex);
      g_squad_match = setup_squad;
    }
    if (squad_error) {
      if (g_netplay) g_netplay->ForceDisconnect();
      cleanup_connection();
      g_forced_error = squad_error;
      prepare_online_match_state(q);
      return;
    }
  }
  // The block is final here. Both sides ready: hold "opponent ready" until every peer that sends a
  // setup hash has sent the same one; a different one refuses the match, before any frame runs.
  g_ready_auto_lcancel = false;
  const bool snapshot_timed_out = item_switch_snapshot_timed_out(waiting_for_item_switch_snapshot);
  std::string why;
  int gate = 0;
  if (g_stage_content.reserve) {
    if (!setup_built || !setup_stage) {
      g_stage_content.reserve(g_last_search.mode, 0, nullptr);
    } else {
      const uint16_t base = (uint16_t(block[0xE]) << 8) | block[0xF];
      const MuStageIdentity identity = content_wire::from_wire_stage(*setup_stage);
      if (!g_stage_content.reserve(g_last_search.mode, base, &identity)) {
        g_netplay->ForceDisconnect();
        cleanup_connection();
        g_forced_error = "Everyone needs the same new stage file. Match not started.";
        prepare_online_match_state(q);
        return;
      }
    }
  }
  if (setup_built) {
    const auto setup = setup_block_hash(block, bounded_remote_port_count() + 1u, rng_offset, alt_stage_mode,
                                        setup_squad, setup_budget, auto_lcancel, setup_lobby, &setup_custom,
                                        setup_stage ? &*setup_stage : nullptr);
    if (!host::online_fighters::reserve_match(setup, setup_custom_ids, setup_custom)) {
      why = "An added fighter changed or could not be read. Restart and try again.";
      gate = -1;
    } else {
      gate = setup_hash_gate(bounded_remote_machine_count(), setup_inputs, setup, item_switch_revision, &why);
    }
  } else if (snapshot_timed_out) {
    host::log("slippi: no initial Item Switch snapshot after %llu ms; treated as a disconnect",
              (unsigned long long)kConnectTimeoutMs);
    gate = -1;
  }
  if (gate < 0) {
    g_netplay->ForceDisconnect();
    cleanup_connection();
    g_forced_error = why;
    prepare_online_match_state(q);
    return;
  }
  if (setup_built) {
    if (gate == 0 || (!g_last_search.pair.lineup.empty() && !rotation::synchronized(g_last_search.pair.round)))
      muw_match_state_rx_set_remote_ready(b, 0);   // MSRB_REMOTE_READY: the game keeps waiting for the opponent
    else g_ready_auto_lcancel = auto_lcancel.on;
  } else {
    if (g_setup_hash.have) g_setup_hash = {};   // a changed pick or rematch starts a new wait
    host::online_fighters::clear_match();
  }
  muw_match_state_rx_set_rng_offset(b, rng_offset);
  muw_match_state_rx_set_delay_frames(b, effective_delay());
  muw_match_state_rx_set_sent_chat_id(b, sent_chat_message_id);
  muw_match_state_rx_set_chat_id(b, chat_message_id);
  muw_match_state_rx_set_chat_player_index(b, chat_message_player_idx);
  std::array<uint8_t, 2> ranks{};
  if (g_last_search.mode == Matchmaking::RANKED) {
    for (const auto& player : g_matchmaking->GetPlayerInfo())
      if (player.port == 1 || player.port == 2)
        ranks[player.port - 1] = report::decide_rank(player.ranked_rating, player.ranked_global_placement, player.ranked_regional_placement, player.ranked_update_count);
  }
  muw_match_state_rx_set_rank(b, 0, ranks[0]);
  muw_match_state_rx_set_rank(b, 1, ranks[1]);
  std::string ln = convert_string_for_game(local_name, 15);
  std::memcpy(muw_match_state_rx_local_name_mut(b), ln.data(), MUW_MATCH_STATE_RX_LOCAL_NAME_BYTES);
  for (int i = 0; i < MUW_MATCH_STATE_RX_PLAYER_NAME_COUNT; ++i) {
    const auto name = convert_string_for_game(g_matchmaking->GetPlayerName((uint8_t)i), 15);
    std::memcpy(muw_match_state_rx_player_name_mut(b, i), name.data(), MUW_MATCH_STATE_RX_PLAYER_NAME_BYTES);
  }
  std::vector<std::string> opponent_names;
  auto players = g_matchmaking->GetPlayerInfo();
  int team_idx = block[0x69 + g_local_player_index * 0x24];
  for (int i = 0; i < 4; ++i) {
    bool teams = g_last_search.mode == Matchmaking::TEAMS;
    bool same_team = block[0x69 + i * 0x24] == team_idx;
    bool human = block[0x61 + i * 0x24] == 0;
    if (g_local_player_index == i || !human || (same_team && teams)) continue;
    std::string n = g_matchmaking->GetPlayerName((uint8_t)i);
    if (!n.empty()) opponent_names.push_back(n);
  }
  if (mm_state == Matchmaking::OPPONENT_CONNECTING) {
    // Before selections arrive, the ticket owns the local port; the game block and
    // g_local_player_index may still describe the previous match.
    opponent_names.clear();
    const int local = g_matchmaking->LocalPlayerIndex();
    for (const auto& p : players)
      if (p.port - 1 != local && !p.display_name.empty()) opponent_names.push_back(p.display_name);
  }
  size_t num_opp = opponent_names.empty() ? 1 : opponent_names.size();
  int chars_per_name = (int)((15 - (num_opp - 1)) / num_opp);
  std::string opp_text;
  for (auto& n : opponent_names) { if (!opp_text.empty()) opp_text += "/"; opp_text += truncate_length_char(n, chars_per_name); }
  // MSRB_OPP_NAME is only the CSS summary. Keep the four player names/codes above/below
  // raw: the native HUD and replay metadata consume those identity fields.
  opp_name = convert_string_for_game(opp_text, 15);
  std::memcpy(muw_match_state_rx_opponent_name_mut(b), opp_name.data(), MUW_MATCH_STATE_RX_OPPONENT_NAME_BYTES);
  std::array<UserInfo, PLAYER_COUNT_MAX> identities;
  for (const auto& player : players) if (player.port >= 1 && player.port <= PLAYER_COUNT_MAX) identities[player.port - 1] = player;
  for (int i = 0; i < PLAYER_COUNT_MAX; ++i) {
    const auto& player = identities[i];
    const auto code = convert_connect_code_for_game(player.connect_code);
    std::memcpy(muw_match_state_rx_connect_code_mut(b, i), code.data(), MUW_MATCH_STATE_RX_CONNECT_CODE_BYTES);
    std::memcpy(muw_match_state_rx_uid_mut(b, i), player.uid.data(),
                std::min<size_t>(player.uid.size(), MUW_MATCH_STATE_RX_UID_BYTES));
  }
  std::string err = convert_string_for_game(!g_forced_error.empty() ? g_forced_error : g_matchmaking->GetErrorMessage(), 120);
  std::memcpy(muw_match_state_rx_error_text_mut(b), err.data(), MUW_MATCH_STATE_RX_ERROR_TEXT_BYTES);
  std::memcpy(muw_match_state_rx_game_info_mut(b), block.data(), MUW_MATCH_STATE_RX_GAME_INFO_BYTES);
  std::string match_id = g_recent_mm_result.id;
  std::memcpy(muw_match_state_rx_match_id_mut(b), match_id.data(),
              std::min<size_t>(match_id.size(), MUW_MATCH_STATE_RX_MATCH_ID_BYTES));
  muw_match_state_rx_set_alt_stage_mode(b, alt_stage_mode);
  // Slippi 3.7.0: what decides each player's rank, and their ranked MMR, by port, then whether each
  // is a bot account. The game records them in the replay.
  for (int i = 0; i < 4; ++i) {
    const auto& info = identities[i];
    uint32_t rating, mmr;
    std::memcpy(&rating, &info.ranked_rating, 4); std::memcpy(&mmr, &info.ranked_mmr, 4);
    muw_match_state_rx_set_ranked_rating(b, i, rating);
    muw_match_state_rx_set_ranked_update_count(b, i, info.ranked_update_count);
    muw_match_state_rx_set_ranked_global_placement(b, i, info.ranked_global_placement);
    muw_match_state_rx_set_ranked_regional_placement(b, i, info.ranked_regional_placement);
    muw_match_state_rx_set_ranked_mmr(b, i, mmr);
  }
  for (int i = 0; i < 4; ++i) muw_match_state_rx_set_is_bot(b, i, identities[i].is_bot);
}

std::string g_rank_account;

void update_rank_account() {
  const auto uid = g_user->IsLoggedIn() ? g_user->GetUserInfo().uid : std::string();
  if (uid == g_rank_account) return;
  g_rank_account = uid;
  report::clear_rank();
  if (!uid.empty() && official_matchmaking())
    report::fetch_user_rank(uid);
}

void prepare_online_status(std::vector<uint8_t>& q) {
  q.clear();
  g_user->AttemptLogin();
  update_rank_account();
  UserInfo me = g_user->GetUserInfo();
  uint8_t app_state = 0;
  if (g_user->IsLoggedIn()) app_state = 1;   // version check: this port speaks SLIPPI_SEMVER; the server enforces the rest
  q.push_back(app_state);
  std::string name = convert_string_for_game(me.display_name, 15);
  q.insert(q.end(), name.begin(), name.end());
  std::string code = convert_connect_code_for_game(me.connect_code);
  q.insert(q.end(), code.begin(), code.end());
}

static void finish_summary(const char* result) {
  if (!g_summary.active) return;
  g_summary.active = false;
  host::log("%s", g_summary.line(g_rollbacks - g_match_rollbacks_start, g_match_stalls,
                               g_checksums_mismatched, result).c_str());
}

void handle_report_game(const uint8_t* p) {
  // ReportGameQuery (packed, big-endian fields): mode, frameLength, gameIndex, tiebreakIndex, winnerIdx, gameEndMethod, lrasInitiator, syncedTimer, players[4], gameInfoBlock[312]
  uint8_t mode = muw_report_game_tx_online_mode(p);
  g_match_auto_lcancel = false;
  const uint32_t frames = muw_report_game_tx_frame_length(p);
  const uint32_t game_index = muw_report_game_tx_game_index(p);
  const uint32_t tiebreak = muw_report_game_tx_tiebreak_index(p);
  const int8_t winner = muw_report_game_tx_winner(p);
  const uint8_t end_method = muw_report_game_tx_end_method(p);
  const int8_t lras = muw_report_game_tx_lras_initiator(p);
  g_summary.frames = frames;
  finish_summary(end_method == 7 ? "no-contest" : end_method == 1 ? "timeout" : lras >= 0 ? "lras" : "completed");
  if (g_stage_content.reserve) g_stage_content.reserve(g_last_search.mode, 0, nullptr);
  if (mode == Matchmaking::RANKED && end_method == 7 && g_netplay) {
    SyncedGameState state;
    state.match_id = g_recent_mm_result.id;
    state.game_index = game_index;
    state.tiebreak_index = tiebreak;
    state.seconds_remaining = muw_report_game_tx_synced_timer(p);
    for (int i = 0; i < 4; ++i) {
      state.fighters[i].stocks_remaining = muw_report_game_tx_players_synced_stocks(p, i);
      state.fighters[i].current_health = muw_report_game_tx_players_synced_percent(p, i);
    }
    g_netplay->SendSyncedGameState(state);
  }
  const uint8_t* info_block = muw_report_game_tx_game_info(p);
  int stage = be16(info_block + 0xE);
  host::log("slippi: game report: mode %u, %u frames, game %u, tiebreak %u, winner %d, end %u, lras %d, stage %d",
            mode, frames, game_index, tiebreak, winner, end_method, lras, stage);
  host::log("slippi: online game summary: delay %d frames, average ping %.1f ms, %llu rollbacks, %llu stalled frames, %llu waits for the other player, %llu frames advanced, %u frames",
            g_match_delay, g_netplay ? g_netplay->GetAndResetAvgPingMs() : 0.0,
            (unsigned long long)(g_rollbacks - g_match_rollbacks_start), (unsigned long long)g_match_stalls,
            (unsigned long long)g_match_input_waits, (unsigned long long)g_match_advances, frames);
  {
    const host::early_input::Stats e = host::early_input::stats();
    host::log("slippi: early inputs %s: %llu changes, %llu packets, %llu guarded, %llu resent after a skip, %llu follow-ups, %llu received, %llu controller reads, local controller port %d",
              early_inputs_enabled() ? (early_inputs_accept() ? "on" : "sending only") : "off",
              (unsigned long long)e.changes, (unsigned long long)e.packets, (unsigned long long)e.guarded,
              (unsigned long long)e.resent_after_skip, (unsigned long long)e.follow_ups, (unsigned long long)e.received, (unsigned long long)e.samples, e.local_port + 1);
  }
  {
    const suggestions::Stats s = suggestions::stats();
    host::log("slippi: input suggestions %s: %llu sent, %llu received, %llu replies predicted from one, %d players ignored",
              s.enabled ? "on" : "off", (unsigned long long)host::early_input::stats().suggestions,
              (unsigned long long)s.received, (unsigned long long)s.predicted_frames, s.ignored_players);
  }
  stop_early_inputs();
  trace_end_match();
  {
    // Exactly CEXISlippi::handleReportGame: one report per game with every slot's result.
    UserInfo me = g_user->GetUserInfo();
    report::GameReport r;
    r.uid = me.uid; r.play_key = me.play_key; r.match_id = g_recent_mm_result.id; r.replay = g_report_replay;
    r.online_mode = mode; r.duration_frames = frames; r.game_index = game_index; r.tiebreak_index = tiebreak;
    r.winner_index = winner; r.game_end_method = end_method; r.lras_initiator = lras; r.stage_id = stage;
    for (int i = 0; i < 4; ++i) {
      report::PlayerReport pr;
      for (const auto& player : g_recent_mm_result.players) if (player.port == i + 1) pr.uid = player.uid;
      pr.slot_type = muw_report_game_tx_players_slot_type(p, i); pr.stocks_remaining = muw_report_game_tx_players_stocks(p, i);
      uint32_t dmg = muw_report_game_tx_players_damage_done(p, i); float dmg_f; std::memcpy(&dmg_f, &dmg, 4); pr.damage_done = dmg_f;
      pr.character_id = info_block[0x60 + 0x24 * i]; pr.color_id = info_block[0x63 + 0x24 * i];
      pr.starting_stocks = info_block[0x62 + 0x24 * i]; pr.starting_percent = be16(info_block + 0x70 + 0x24 * i);
      r.players.push_back(pr);
    }
    // A local two-instance test peering never went through Slippi's matchmaking, so there is no
    // server-side match: reporting it would file a fake game under the signed-in account.
    if (!official_matchmaking()) host::log("slippi: local test session, game report not sent");
    else report::log_game(r);
  }
}

// Each seat's phrase list from the match ticket. Before a ticket, seat 1 is this player with the
// profile's list. A missing or short list is Slippi's defaults.
using ChatPhrases = std::array<std::vector<std::string>, 4>;
ChatPhrases chat_phrases_by_seat() {
  ChatPhrases by_seat;
  const auto players = g_matchmaking ? g_matchmaking->GetPlayerInfo() : std::vector<UserInfo>{};
  if (g_user) by_seat[0] = g_user->GetUserChatMessages();
  for (const auto& p : players) if (p.port >= 1 && p.port <= 4) by_seat[p.port - 1] = p.chat_messages;
  for (auto& list : by_seat)
    if (list.size() != MU_CHAT_SLOTS) list = User::GetDefaultChatMessages();
  return by_seat;
}

void append_chat_phrases(std::vector<uint8_t>& q, const std::vector<std::string>& phrases) {
  for (const auto& message : phrases) {
    const auto s = convert_string_for_game(message, MU_CHAT_TEXT_LENGTH);
    q.insert(q.end(), s.begin(), s.end());
  }
}

void handle_get_player_settings(std::vector<uint8_t>& q) {
  q.clear();
  for (const auto& phrases : chat_phrases_by_seat()) append_chat_phrases(q, phrases);
}

}  // namespace

static bool training_queue_mode(int mode) {
  return mode == Matchmaking::DIRECT || mode == Matchmaking::TEAMS ||
         mode == Matchmaking::UNRANKED || mode == Matchmaking::PARTY;
}

static bool training_queue_error(std::vector<uint8_t>& reply, const std::string& reason) {
  host::log("training queue: %s", reason.c_str());
  const auto text = convert_string_for_game(reason, 120);
  reply.assign(1, Matchmaking::ERROR_ENCOUNTERED);
  reply.insert(reply.end(), text.begin(), text.end());
  return true;
}

// Connected before Training opened. The network thread answers pings and takes the other players'
// messages; everything a match is set up from waits for the select screen's own polling.
static bool training_connection_status(std::vector<uint8_t>& reply, bool resume) {
  if (resume) {
    g_training_queue = false;   // also when it just dropped: the select screen's next poll handles that
    host::log("training queue: back on character select with the same connection");
  }
  if (!g_netplay->HasAllRemotePlayers(bounded_remote_port_count())) return training_queue_error(reply, "Opponent disconnected");
  g_netplay->SendFighterListIfDue();   // another player's pick of an added fighter can wait on this list
  const MatchInfo match = g_netplay->GetMatchInfo();
  bool ready = true;
  for (int i = 0; i < bounded_remote_machine_count(); ++i) ready = ready && match.remote[i].is_character_selected;
  if (ready) {
    // Their match starts now and waits for this player. The select screen needs a fresh version check for
    // every game: ask while Training closes, and it finds the answer, or shows the refusal.
    std::string refusal;
    g_user->PollOnlineCompatibility(&refusal);
  }
  reply.assign(1, ready ? (uint8_t)MU_TRAINING_QUEUE_OPPONENT_READY : (uint8_t)Matchmaking::CONNECTION_SUCCESS);
  return true;
}

static bool training_queue_status(std::vector<uint8_t>& reply, bool resume) {
  if (g_training_queue && g_netplay) return training_connection_status(reply, resume);
  const auto state = !g_training_queue ? Matchmaking::IDLE
      : g_forced_error.empty() ? g_matchmaking->GetMatchmakeState() : Matchmaking::ERROR_ENCOUNTERED;
  if (state == Matchmaking::ERROR_ENCOUNTERED) {
    const auto reason = g_forced_error.empty() ? g_matchmaking->GetErrorMessage() : g_forced_error;
    return training_queue_error(reply, reason.empty() ? "Matchmaking failed" : reason);
  }
  if (state == Matchmaking::CONNECTION_SUCCESS) {
    if (!g_matchmaking->HasLiveConnection()) return training_queue_error(reply, "Opponent disconnected");
    if (resume) {
      g_training_queue = false;
      host::log("training queue: returning the same connection to character select");
    }
  }
  reply.assign(1, state);
  return true;
}

bool training_queue_command(const uint8_t* p, uint32_t size, std::vector<uint8_t>& q) {
  if (!size || rotation::active() || host::netplay::session_mode() >= 0) return false;
  if (!g_user) init();
  const auto state = [&] {
    return g_forced_error.empty() ? g_matchmaking->GetMatchmakeState() : Matchmaking::ERROR_ENCOUNTERED;
  };
  if (p[0] == MU_TRAINING_QUEUE_START && size == 20) {
    if (g_training_queue || session_mode() >= 0 || state() != Matchmaking::IDLE ||
        !training_queue_mode(p[1])) return false;
    if (p[1] == Matchmaking::DIRECT && squad_choice())
      return training_queue_error(q, "Turn off Squad Strike in Direct Options");
    g_training_queue = true;
    // Start without locking a fighter. The player chooses one on the normal online CSS.
    g_local_selections = {};
    start_find_match(p + 1);
    host::log("training queue: started mode %u in Training Mode", (unsigned)p[1]);
    q.assign(1, 1);
    return true;
  }
  if (size != 1) return false;
  switch (p[0]) {
    case MU_TRAINING_QUEUE_KEEP: {
      const bool searching = !g_netplay && !g_in_online_match && !g_play_session_active &&
          state() >= Matchmaking::INITIALIZING && state() <= Matchmaking::OPPONENT_CONNECTING;
      // Locked in, so nothing is left to choose: the match can start as soon as the others lock in too.
      const bool connected = !is_disconnected() && state() == Matchmaking::CONNECTION_SUCCESS && in_online_menus() &&
          g_local_selections.is_character_selected && g_last_search.pair.lineup.empty();
      if (g_training_queue || !training_queue_mode(g_last_search.mode) || !(searching || connected)) return false;
      if (g_last_search.mode == Matchmaking::DIRECT && squad_choice())
        return training_queue_error(q, "Turn off Squad Strike first");
      g_training_queue = true;
      if (connected) g_netplay->keep_every_chat = true;
      host::log("training queue: %s mode %d while in Training Mode", connected ? "staying connected in" : "keeping",
                (int)g_last_search.mode);
      q.assign(1, 1);
      return true;
    }
    case MU_TRAINING_QUEUE_POLL:
      // No match-state polling here. In particular it would apply online content/rules and
      // could start sending match inputs while the offline drill is still running.
      return training_queue_status(q, false);
    case MU_TRAINING_QUEUE_CANCEL:
      if (!g_training_queue) return false;
      cleanup_connection(Leave::Quit);
      host::log("training queue: canceled in Training Mode");
      q.assign(1, 1);
      return true;
    case MU_TRAINING_QUEUE_RESUME:
      return training_queue_status(q, true);
    case MU_TRAINING_QUEUE_CHAT: {
      if (!g_training_queue || !g_netplay) return false;
      const PlayerSelections chat = next_remote_chat();
      q = {(uint8_t)chat.message_id, chat.player_idx};
      return true;
    }
    default:
      return false;
  }
}


Config& config() { return g_config; }
uint32_t chat_ticket_revision() { return g_matchmaking ? g_matchmaking->ChatTicketRevision() : 0; }
static std::atomic<bool> g_boot_online{false};
void request_boot_online() { g_boot_online = true; }
void note_rollback(int32_t to_frame) { ++g_rollbacks; trace_rollback(to_frame); }
bool early_inputs_enabled() { return host::early_input::enabled(); }
// MELEE_TEST_NO_EARLY_PADS=1 (tests only): this side does not take this build's early pads, as a Slippi
// Dolphin player does not, so the other side sends it Slippi input suggestions instead.
bool early_inputs_accept() {
  static const bool no_early_pads = [] { const char* v = host::test_env::getenv("MELEE_TEST_NO_EARLY_PADS"); return v && *v == '1'; }();
  return host::early_input::enabled() && host::game_image != nullptr && !no_early_pads;
}
// The project's own peer-to-peer session (app/source_p2p.cpp) publishes its state in
// host::netplay::session(). Everything in the host that asks "is a network match running" asks the
// functions below, so when Slippi has no session of its own they answer from that state: offline-only
// features (the player's Gecko codes, 20XX options, skin changes, automatic L-cancel) then stay off
// in a peer-to-peer match exactly as in a Slippi one. With a Slippi session, Slippi's answer stands.
static bool slippi_session_up() {
  return g_in_online_match || g_play_session_active || (g_matchmaking && g_matchmaking->IsSearching());
}
static bool p2p_session_up() { return !slippi_session_up() && host::netplay::session_mode() >= 0; }
// Gecko codes for the match (gecko_session.h), every character select frame: the exchange starts when
// a connection to one opponent is up and its build message came (or did not, within the wait), and
// its messages move both ways; when the codes are agreed, this side's selection goes again with the
// new lock.
void gecko_pump() {
  static const NetplayClient* started = nullptr;
  const bool up = g_netplay && g_netplay->GetSlippiConnectStatus() == NetplayClient::ConnectStatus::CONNECTED;
  if (!up) {
    if (started) { gecko_session::disconnected(); started = nullptr; }
    return;
  }
  if (started != g_netplay.get()) {
    const auto rb = g_netplay->GetRemoteBuild(0);
    const uint64_t since = g_netplay->ConnectedAtMs();
    const uint64_t now = (uint64_t)std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now().time_since_epoch()).count();
    if (!rb.received && (since == 0 || now - since < kBuildWaitMs)) return;   // its build message may still come
    const bool direct = g_last_search.mode == Matchmaking::DIRECT;
    gecko_session::connected(direct && rb.received && rb.gecko && g_netplay->RemoteCount() == 1);
    started = g_netplay.get();
  }
  std::vector<uint8_t> message;
  while (g_netplay->PopGecko(message)) gecko_session::receive(message.data(), message.size());
  for (const auto& out : gecko_session::take_outgoing()) g_netplay->SendGecko(out);
  if (gecko_session::take_resend()) g_netplay->ResendSelections();
}
// g_in_online_match stays set between a pair's games. A drill in between is an offline match.
bool is_online_match() {
  return (g_in_online_match && !g_training_queue) || (p2p_session_up() && host::netplay::is_online_match());
}
int local_player_slot() { return p2p_session_up() ? host::netplay::local_player_slot() : (int)g_local_player_index; }
std::shared_ptr<const std::array<std::string, 4>> player_names_for_overlay() {
  if (p2p_session_up()) return host::netplay::player_names();
  return is_online_match() ? g_hud_names : nullptr;
}
std::array<RecordingName, 4> recording_names() {
  std::array<RecordingName, 4> names{};
  if (p2p_session_up() || !g_matchmaking) return names;
  // The same per-port lookup as prepare_online_match_state's names (GetPlayerName) and codes.
  for (const auto& player : g_matchmaking->GetPlayerInfo())
    if (player.port >= 1 && player.port <= 4) names[player.port - 1] = {player.display_name, player.connect_code};
  return names;
}
int remote_ping_count() { return p2p_session_up() || !g_netplay ? 0 : g_netplay->RemoteCount(); }
std::vector<int> remote_pings_ms() {
  std::vector<int> out;
  if (p2p_session_up() || !g_netplay) return out;
  for (int i = 0; i < g_netplay->RemoteCount(); ++i) out.push_back(g_netplay->RemotePingMs(i));
  return out;
}
int ping_ms() { return p2p_session_up() ? host::netplay::ping_ms() : (g_netplay ? g_netplay->LastPingMs() : 0); }

// g_last_search keeps the mode of the last search for the whole session, so it only means anything
// while an online session is actually up: searching, set up (the online character select screen),
// or in the match. Everywhere else this is offline and the answer is -1.
// Port colours (Game > Online, owner 11-22 from a player's request): in an online 1v1 each player shows in
// their first choice; a colour both picked goes to one of them by the match's agreed seed and the other gets
// their second choice; a player with no choice keeps their own port's colour. Both games know both choices
// (the build message), so both draw the same. Display only (mu_port_colour in the game).
uint32_t port_colour_bits() {
  // Whole online session, not only once the match runs: the tags and damage displays take their colour as
  // the match scene builds them, before is_online_match() turns true.
  if (!g_netplay || session_mode() < 0 || bounded_remote_machine_count() != 1) return 0;
  int8_t mine[2], theirs[2];
  if (!g_netplay->PortColours(mine, theirs) || (mine[0] < 0 && theirs[0] < 0)) return 0;
  const int me = local_player_index();
  if (me < 0 || me > 1) return 0;
  const int8_t* pref[2] = {me == 0 ? mine : theirs, me == 0 ? theirs : mine};
  int colour[2] = {-1, -1};
  bool taken[4] = {};
  for (int p = 0; p < 2; ++p)
    if (pref[p][0] < 0) { colour[p] = p; taken[p] = true; }
  const int first = (int)((g_game_facts.rng >> 3) & 1u);
  for (int k = 0; k < 2; ++k) {
    const int p = k == 0 ? first : 1 - first;
    if (colour[p] >= 0) continue;
    for (const int c : {(int)pref[p][0], (int)pref[p][1], p})
      if (c >= 0 && c < 4 && !taken[c]) { colour[p] = c; break; }
    for (int c = 0; colour[p] < 0 && c < 4; ++c) if (!taken[c]) colour[p] = c;
    taken[colour[p]] = true;
  }
  static uint32_t logged = 0xFFFFFFFFu;
  const uint32_t bits = ((uint32_t)colour[0] | ((uint32_t)colour[1] << 2)) << 28;
  if (bits != logged) { logged = bits; host::log("slippi: port colours P1 %d, P2 %d (0 red, 1 blue, 2 yellow, 3 green)", colour[0], colour[1]); }
  return bits;
}

bool opponent_auto_lcancel() {
  if (!g_netplay || g_last_search.mode != Matchmaking::DIRECT) return false;
  if (g_netplay->GetSlippiConnectStatus() != NetplayClient::ConnectStatus::CONNECTED) return false;
  const int n = std::min<int>(bounded_remote_machine_count(), REMOTE_PLAYER_MAX);
  for (int i = 0; i < n; ++i) if (g_netplay->GetRemoteBuild(i).auto_lcancel) return true;
  return false;
}

void record_report_event(const uint8_t* data, uint32_t size, const std::string& nucleus_stage) {
  if (!data || !size) return;
  if (data[0] == 0x35) {
    g_report_replay.reset();
    if (g_netplay && official_matchmaking() && !g_recent_mm_result.id.empty())
      g_report_replay = report::start_replay(nucleus_stage);
  }
  if (g_report_replay) report::append_replay(*g_report_replay, data, size);
}

int session_mode() {
  if (g_training_queue) return -1;
  const bool session = g_in_online_match || g_play_session_active || (g_matchmaking && g_matchmaking->IsSearching());
  if (!session) return host::netplay::session_mode();   // a peer-to-peer session, or -1
  return (int)g_last_search.mode;
}
int connection_mode() { return g_training_queue && g_play_session_active ? (int)g_last_search.mode : session_mode(); }
bool stage_content_enabled(int mode) {
  return g_stage_content.enabled && g_stage_content.enabled(mode);
}
void set_stage_content_bridge(const StageContentBridge& bridge) { g_stage_content = bridge; }
uint32_t stage_content_catalog(MuStageIdentity* out, uint32_t capacity) {
  return g_stage_content.list ? g_stage_content.list(out, capacity) : 0;
}
std::vector<content_wire::StageChoice> new_stage_choices() {
  if (!g_netplay) return {};
  return g_netplay->StageChoices();
}
void refresh_new_stages() {
  if (g_netplay) g_netplay->RefreshStages();
}
content_wire::StageChoice::Status new_stage_status(const content_wire::Stage& stage, bool pick) {
  if (!g_netplay) return content_wire::StageChoice::SeatLeft;
  return pick ? g_netplay->SelectStage(stage) : g_netplay->StageStatus(stage);
}
bool items_offered() {
  // A Vanilla run plays the retail rules only; a peer-to-peer session (--p2p-*, its own protocol) has
  // no items rule; Ranked and Unranked never have items.
  if (host::gameplay::vanilla_only() || host::options.vanilla_game || p2p_session_up()) return false;
  const int mode = session_mode();
  return mode < 0 || mode == Matchmaking::DIRECT || mode == Matchmaking::TEAMS;
}
bool items_choice() {
  const bool saved = config().items.load();
  if (items_offered()) return saved;
  static std::atomic<bool> told{false};
  if (saved && !told.exchange(true))
    host::log("online options: Items is saved on but not offered in this session (a Vanilla run, peer-to-peer, or "
              "not Direct or Teams): Off");
  return false;
}
bool auto_lcancel_offered(int mode) {
  return (mode == Matchmaking::DIRECT || mode == Matchmaking::TEAMS) && !host::gameplay::vanilla_only() &&
         !host::options.vanilla_game && !p2p_session_up();
}

bool auto_lcancel_choice(int mode) {
  return auto_lcancel_offered(mode) && config().auto_lcancel.load();
}

bool match_auto_lcancel() { return g_match_auto_lcancel; }

static ItemsOption choice_option(ChoiceRule rule, bool offered, bool choice) {
  ItemsOption o;
  if (!offered) {
    o.status = ITEMS_OTHER_MODE;
    return o;
  }
  o.choice = choice;
  if (!g_netplay || g_netplay->GetSlippiConnectStatus() != NetplayClient::ConnectStatus::CONNECTED) return o;
  o.locked = g_netplay->LocalLocked();
  const NetplayClient::ChoiceVerdict v = g_netplay->Choice(rule);
  o.blocker = v.blocker;
  o.status = v.pending ? ITEMS_WAITING : v.unsupported ? ITEMS_UNSUPPORTED : v.on ? ITEMS_ON :
             v.blocker >= 0 ? ITEMS_OFF_THEIRS : ITEMS_OFF_MINE;
  return o;
}

ItemsOption items_option() { return choice_option(ChoiceRule::Items, items_offered(), items_choice()); }

bool item_switch_command(const uint8_t* p, uint32_t size, std::vector<uint8_t>& reply) {
  if (size == 0 || p[0] > MU_ITEM_SWITCH_POLL) return false;
  const uint8_t op = p[0];
  if (op == MU_ITEM_SWITCH_EDIT ? size != 6 || !mu_item_switch_frequency_valid(p[1]) :
      op == MU_ITEM_SWITCH_POLL ? size != 2 || p[1] > 1 : size != 1)
    return false;
  if (op == MU_ITEM_SWITCH_CLOSE) {
    if (g_item_switch_live_open) {
      if (g_netplay) g_netplay->SetItemSwitchEditor(false);
      g_setup_hash = {};
    }
    g_item_switch_live_open = g_item_switch_draft_open = false;
    return true;
  }
  if (!items_offered() || !in_online_menus()) return true;
  const bool connected = g_netplay && g_recent_mm_result.items == 0 && g_netplay->ItemSwitchSupported();
  if (g_netplay && !connected) return true;
  if (op == MU_ITEM_SWITCH_OPEN) {
    if (connected) {
      const bool items_on = g_netplay->Choice(ChoiceRule::Items).on;
      // This revision's approval can already be in use. An intervening editor advances the
      // revision, giving this player a chance to open before approving the new state.
      if (items_on && g_setup_hash.have &&
          g_setup_hash.item_switch_revision == g_netplay->GetItemSwitchMatchState().revision) return true;
      g_netplay->SetItemSwitchEditor(true);
      if (items_on) g_setup_hash = {};
    } else {
      g_item_switch_draft_open = true;
    }
    g_item_switch_live_open = connected;
    g_item_switch_last_input_ms = time_ms();
  } else if (!connected && g_item_switch_live_open) {
    return true;   // the live lobby ended while the editor was open
  } else if (op == MU_ITEM_SWITCH_POLL) {
    const uint64_t now = time_ms();
    if (p[1]) g_item_switch_last_input_ms = now;
    if (now - g_item_switch_last_input_ms >= 60000) {
      host::log("slippi: Item Switch closed after 60 seconds without input");
      return true;   // the select closes the editor and sends CLOSE on an empty reply
    }
  } else if (op == MU_ITEM_SWITCH_EDIT) {
    uint32_t mask = 0;
    for (int i = 2; i < 6; ++i) mask = mask << 8 | p[i];
    if (connected) {
      g_netplay->EditItemSwitch({p[1], mask});
    } else if (g_item_switch_draft_open) {
      g_item_switch_draft = {p[1], mask};
      g_item_switch_draft_changed = true;
    }
  }
  const auto settings = connected ? g_netplay->GetItemSwitchEditorSettings() : g_item_switch_draft;
  reply.push_back(settings.frequency);
  for (int shift = 24; shift >= 0; shift -= 8) reply.push_back((uint8_t)(settings.mask >> shift));
  return true;
}

ItemsOption auto_lcancel_option(int mode) {
  ItemsOption o = choice_option(ChoiceRule::AutoLcancel, auto_lcancel_offered(mode), auto_lcancel_choice(mode));
  o.locked = o.locked || g_local_selections.is_character_selected;
  return o;
}

static bool set_rule_choice(const ItemsOption& now, std::atomic<bool>& saved, const char* name, bool on) {
  if (now.choice == on) return true;
  if (now.locked || now.status == ITEMS_UNSUPPORTED || now.status == ITEMS_OTHER_MODE) {
    host::log("online options: %s %s refused (%s)", name, on ? "on" : "off",
              now.locked ? "locked in" : now.status == ITEMS_UNSUPPORTED ? "a player's game lacks the rule" : "not offered here");
    return false;
  }
  saved.store(on);
  host::log("online options: %s %s (from the character select)", name, on ? "on" : "off");
  if (g_netplay && g_netplay->GetSlippiConnectStatus() == NetplayClient::ConnectStatus::CONNECTED) g_netplay->SendItemsChoice();
  return true;
}

bool set_items_choice(bool on) { return set_rule_choice(items_option(), config().items, "Items", on); }
bool set_auto_lcancel_choice(int mode, bool on) {
  return set_rule_choice(auto_lcancel_option(mode), config().auto_lcancel, "Auto L-cancel", on);
}

std::vector<uint8_t> squad_match_setup() {
  std::lock_guard<std::mutex> lk(g_squad_match_mutex);
  return g_squad_match;
}

bool squad_offered() {
  // As items_offered: a Vanilla run plays the retail rules only and a peer-to-peer session has no squad
  // rule; Squad Strike is Direct only (never Teams, Ranked or Unranked).
  if (host::gameplay::vanilla_only() || host::options.vanilla_game || p2p_session_up()) return false;
  const int mode = session_mode();
  return mode < 0 || mode == Matchmaking::DIRECT;
}
bool squad_choice() {
  const bool saved = config().squad.load();
  if (squad_offered()) return saved;
  static std::atomic<bool> told{false};
  if (saved && !told.exchange(true))
    host::log("online options: Squad Strike is saved on but not offered in this session (a Vanilla run, peer-to-peer, "
              "not Direct, or a build without it): Off");
  return false;
}

ItemsOption squad_option() {
  ItemsOption o;
  if (!squad_offered()) {   // the row is not shown and the choice in effect is Off (squad_choice)
    o.status = ITEMS_OTHER_MODE;
    return o;
  }
  o.choice = squad_choice();
  if (!g_netplay || g_netplay->GetSlippiConnectStatus() != NetplayClient::ConnectStatus::CONNECTED) return o;
  o.locked = g_netplay->LocalLocked();
  const NetplayClient::SquadVerdict v = g_netplay->Squad();
  o.blocker = v.blocker;
  o.status = v.unsupported ? ITEMS_UNSUPPORTED : v.on ? ITEMS_ON : v.blocker >= 0 ? ITEMS_OFF_THEIRS : ITEMS_OFF_MINE;
  return o;
}

bool squad_repeats_allowed() {
  return squad_choice() && g_netplay &&
         g_netplay->GetSlippiConnectStatus() == NetplayClient::ConnectStatus::CONNECTED &&
         g_netplay->SquadRepeatsAllowed();
}

bool set_squad_choice(bool on) {
  const ItemsOption now = squad_option();
  if (now.choice == on) return true;
  if (now.locked || now.status == ITEMS_UNSUPPORTED || now.status == ITEMS_OTHER_MODE) {
    host::log("online options: Squad Strike %s refused (%s)", on ? "on" : "off",
              now.locked ? "locked in" : now.status == ITEMS_UNSUPPORTED ? "a player's game has no Squad Strike option" : "not offered here");
    return false;
  }
  config().squad.store(on);
  host::log("online options: Squad Strike %s (from the character select)", on ? "on" : "off");
  if (g_netplay && g_netplay->GetSlippiConnectStatus() == NetplayClient::ConnectStatus::CONNECTED) g_netplay->SendSquad();
  return true;
}

// This player's lineup from the online select (set_squad_lineup), {kind, color} pairs.
static std::mutex g_squad_lineup_mutex;
static uint8_t g_squad_lineup[8] = {}, g_squad_lineup_count = 0;

void set_squad_lineup(const uint8_t* pairs, uint8_t count) {
  bool changed;
  {
    std::lock_guard<std::mutex> lk(g_squad_lineup_mutex);
    uint8_t next[8] = {};
    if (count > 4) count = 0;
    if (pairs && count) std::memcpy(next, pairs, 2u * count);
    changed = count != g_squad_lineup_count || std::memcmp(next, g_squad_lineup, sizeof next) != 0;
    g_squad_lineup_count = count;
    std::memcpy(g_squad_lineup, next, sizeof next);
  }
  if (changed && g_netplay && g_netplay->GetSlippiConnectStatus() == NetplayClient::ConnectStatus::CONNECTED)
    g_netplay->SendSquad();
}

uint8_t squad_local_lineup(uint8_t pairs[8]) {
  // Tests only (local peering): MELEE_TEST_SQUAD_LINEUP="kind/color,..." is this player's lineup instead
  // of the select's (the harness has no select), sent to the peer like a picked one.
  if (Matchmaking::local_peer.enabled) {
    if (const char* forced = host::test_env::automated_getenv("MELEE_TEST_SQUAD_LINEUP")) {
      MuSquadSide a{}, b{};
      const std::string both = std::string(forced) + ";0/0";
      if (squad_test::parse_direct(both.c_str(), &a, &b)) {
        for (unsigned i = 0; i < a.count; ++i) pairs[2 * i] = a.members[i].kind, pairs[2 * i + 1] = a.members[i].color;
        return a.count;
      }
    }
  }
  std::lock_guard<std::mutex> lk(g_squad_lineup_mutex);
  std::memcpy(pairs, g_squad_lineup, sizeof g_squad_lineup);
  return g_squad_lineup_count;
}

uint32_t remote_shield_color(int slot) { return g_netplay ? g_netplay->RemoteShieldColor(slot) : 0u; }
int local_player_index() { return p2p_session_up() ? host::netplay::local_player_slot() : (int)g_local_player_index; }
bool in_online_menus() {
  if (g_training_queue) return false;
  if (p2p_session_up()) return host::netplay::in_online_menus();
  const uint32_t now = host::retrace_count();
  return g_last_match_state_retrace && now - g_last_match_state_retrace < 10;
}

bool native_start_match(int mode, const std::string& connect_code, uint8_t character,
                        uint8_t color, std::string* error) {
  if (!g_user) init();
  if (rotation::active() || session_mode() >= 0) {
    if (error) *error = "An online session is already active";
    return false;
  }
  if (const char* reason = local_matchmaking_error(mode)) {
    if (error) *error = reason;
    return false;
  }

  // Same payloads the game sends from the Slippi online menus: a random legal stage, and the
  // launcher's or harness's character and costume into the normal online flow.
  uint8_t selections[9] = {0, character, color, 1, 0, 0, 3, (uint8_t)mode, 0};
  set_match_selections(selections);
  uint8_t find[19] = {};
  find[0] = (uint8_t)mode;
  const std::string sjis = utf8_to_shiftjis(connect_code);
  std::memcpy(find + 1, sjis.data(), std::min<size_t>(18, sjis.size()));
  start_find_match(find);
  if (!g_forced_error.empty()) {
    if (error) *error = g_forced_error;
    return false;
  }
  if (error) error->clear();
  return g_matchmaking && g_matchmaking->IsSearching();
}

bool native_ranked_next_game(uint8_t character, uint8_t color) {
  if (!g_user || !g_matchmaking || !g_netplay || g_last_search.mode != Matchmaking::RANKED) return false;
  if (g_matchmaking->GetMatchmakeState() != Matchmaking::CONNECTION_SUCCESS || g_local_selections.is_character_selected) return false;
  uint8_t selections[9] = {0, character, color, 1, 0, 0, 3, (uint8_t)Matchmaking::RANKED, 0};   // a random legal stage
  set_match_selections(selections);
  return true;
}

std::string local_nickname() {
  return g_user ? g_user->GetUserInfo().display_name : std::string();
}

bool local_identity(std::string* code, std::string* name) {
  if (!g_user) init();
  if (!g_user || !g_user->IsLoggedIn()) return false;
  const UserInfo info = g_user->GetUserInfo();
  if (code) *code = info.connect_code;
  if (name) *name = info.display_name.empty() ? info.connect_code : info.display_name;
  return !info.connect_code.empty();
}

void init() {
  report::init(host::options.iso, g_config.user_dir);
  g_user = std::make_unique<User>(g_config.user_dir);
  g_rank_account.clear();
  update_rank_account();
  g_matchmaking = std::make_unique<Matchmaking>(g_user.get());
  std::error_code ec;
  std::filesystem::create_directories(g_config.user_dir, ec);
  g_direct_codes = std::make_unique<DirectCodes>(g_config.user_dir + "/direct-codes.json");
  g_teams_codes = std::make_unique<DirectCodes>(g_config.user_dir + "/teams-codes.json");
  g_local_selections.Reset();
  if (!g_user->IsLoggedIn()) host::log("slippi: not logged in; sign in with Slippi Launcher, then choose Log In in the game");
  update_discord_presence(true);   // the connect code is only known once user.json has been read
}

void shutdown() {
  rotation::shutdown();
  host::cosmetics::thaw_after_online_session();
  if (g_user && !Matchmaking::local_peer.enabled && g_matchmaking && g_matchmaking->GetMatchmakeState() == Matchmaking::CONNECTION_SUCCESS) {
    const auto me = g_user->GetUserInfo();
    if (official_matchmaking() && !g_ranked_completed) report::match_status(me.uid, me.play_key, g_recent_mm_result.id, "abandoned", true);
  }
  report::shutdown();
  g_netplay.reset();
  g_matchmaking.reset();
  if (g_connection_cleanup.valid()) g_connection_cleanup.wait();
  host::discord::clear();   // no stale "In a match" left on the profile
}

// Live pick previews (mu_pick_preview.h), private native ABI. Display only: nothing here reaches
// match setup. Without a connected netplay client a send is dropped and a read answers no slots.
static bool pick_preview_command(const uint8_t* p, uint32_t n, std::vector<uint8_t>& q) {
  if (!command_payload_valid(MU_PICK_PREVIEW_COMMAND, p, n)) return false;
  if (p[0] == MU_PICK_PREVIEW_OP_SEND) {
    MuPickPreview pick{};
    if (!mu_pick_preview_decode(p + 1, n - 1, &pick)) return false;
    if (g_netplay) g_netplay->SendPickPreview(pick, host::retrace_count());
    return true;
  }
  MuPickPreviewSlot slots[MU_PICK_PREVIEW_REMOTES] = {};
  for (int i = 0; g_netplay && i < MU_PICK_PREVIEW_REMOTES; ++i)
    slots[i].valid = g_netplay->RemotePickPreview(i, &slots[i].pick, &slots[i].port);
  q.resize(MU_PICK_PREVIEW_REPLY);
  return mu_pick_preview_reply_encode(slots, q.data(), q.size()) == MU_PICK_PREVIEW_REPLY;
}

bool valid_command_payload(uint8_t cmd, const uint8_t* payload, uint32_t payload_len) {
  return command_payload_valid(cmd, payload, payload_len);
}

bool handle_command(uint8_t cmd, const uint8_t* payload, uint32_t payload_len, std::vector<uint8_t>& q);

bool handle(uint8_t cmd, const uint8_t* payload, uint32_t payload_len, std::vector<uint8_t>& q) {
  return handle_command(cmd, payload, payload_len, q);
}

bool handle_command(uint8_t cmd, const uint8_t* payload, uint32_t payload_len, std::vector<uint8_t>& q) {
  if (cmd == MU_PICK_PREVIEW_COMMAND) return pick_preview_command(payload, payload_len, q);
  if (!valid_command_payload(cmd, payload, payload_len)) {
    host::log("slippi: invalid payload for command %02X (%u bytes)", cmd, payload_len);
    return false;
  }
  if (!g_user) init();
  if (!g_config.rotation_hosted || !rotation::active()) consume_discord_join();   // one atomic load unless a friend's Discord invite is actually waiting
  switch (cmd) {
    case CMD_ONLINE_INPUTS: handle_online_inputs(payload, payload_len, q); return true;
    case CMD_GET_MATCH_STATE:
      if (!g_training_queue) prepare_online_match_state(q);
      return true;
    case CMD_FIND_OPPONENT:
      start_find_match(payload); return true;
    case CMD_SET_MATCH_SELECTIONS: set_match_selections(payload); return true;
    case CMD_OPEN_LOGIN:
      if (g_user->AttemptLogin(true)) g_user->RefreshFromServer();
      else host::log("slippi: login requested: sign in with Slippi Launcher, then choose Log In again");
      return true;
    case CMD_LOGOUT: g_user->LogOut(); update_rank_account(); return true;
    case CMD_UPDATE: host::log("slippi: update requested by the game (ignored)"); return true;
    case CMD_GET_ONLINE_STATUS: prepare_online_status(q); return true;
    case CMD_CLEANUP_CONNECTION:
      cleanup_connection(Leave::Quit); return true;
    case CMD_SEND_CHAT_MESSAGE: if (chat_enabled() && g_netplay) g_netplay->SendChatMessage(payload[0]); return true;
    case CMD_GET_NEW_SEED: q.clear(); append_u32(q, g_rng() % 0xFFFFFFFFu); return true;
    case CMD_REPORT_GAME: handle_report_game(payload); return true;
    case CMD_FETCH_CODE_SUGGESTION: handle_name_entry_load(payload, q); return true;
    case CMD_OVERWRITE_SELECTIONS: {
      g_overwrite_selections.clear();
      uint16_t stage = be16(payload);
      for (int i = 0; i < 4; ++i) {
        const uint8_t* c = payload + 2 + i * 3;
        if (!c[0]) continue;
        PlayerSelections s;
        s.is_character_selected = true; s.character_id = c[1]; s.character_color = c[2];
        s.is_stage_selected = true; s.stage_id = stage; s.player_idx = (uint8_t)i;
        g_overwrite_selections.push_back(s);
      }
      return true;
    }
    case CMD_GP_COMPLETE_STEP:
      if (g_netplay) {
        GamePrepStep step{};
        std::copy_n(payload, step.size(), step.begin());
        g_netplay->SendGamePrepStep(step);
      }
      return true;
    case CMD_GP_FETCH_STEP: {
      q.assign(6, 0);
      if (g_netplay) {
        const auto reply = g_netplay->FetchGamePrepStep(payload[0]);
        q.assign(reply.begin(), reply.end());
      }
      return true;
    }
    case CMD_REPORT_SET_COMPLETE:
    case CMD_REPORT_MATCH_STATUS_UPDATE: {
      if (!official_matchmaking() || g_recent_mm_result.id.find("mode.ranked") == std::string::npos || g_ranked_completed) return true;
      const char* status = cmd == CMD_REPORT_SET_COMPLETE ? (payload[0] == 0 ? "normal_completion" : "abnormal_completion") : ranked_status(payload[0]);
      if (status) {
        const auto me = g_user->GetUserInfo();
        report::match_status(me.uid, me.play_key, g_recent_mm_result.id, status, true);
        g_ranked_completed = std::strcmp(status, "normal_completion") == 0 || std::strcmp(status, "abnormal_completion") == 0 || std::strcmp(status, "abandoned") == 0;
      }
      return true;
    }
    case CMD_GET_PLAYER_SETTINGS: handle_get_player_settings(q); return true;
    // Offline input now passes through the same host queue on both engines.
    // Disable the console's second offline queue so inputs are delayed once.
    case CMD_GET_DELAY: q.clear(); q.push_back(session_mode() >= 0 ? 1 : 0);
      q.push_back(session_mode() >= 0 ? (uint8_t)effective_delay() : 0); return true;
    case MU_CMD_ROTATION:
      if (!g_last_search.pair.lineup.empty()) {
        const auto op = muw_rotation_tx_op(payload);
        if (op == MU_ROT_RESULT) {
          stop_early_inputs();
          g_in_online_match = g_play_session_active = false;
          trace_end_match();
        }
        if (op == MU_ROT_LEAVE || op == MU_ROT_CANCEL ||
            (!g_in_online_match && op != MU_ROT_START && op != MU_ROT_RESULT &&
             (!rotation::keep(g_last_search.pair.lineup) || (g_netplay && is_disconnected()))))
          cleanup_connection(Leave::Quit);
      }
      rotation::command(payload, q, !g_connection_cleanup.valid() ||
          g_connection_cleanup.wait_for(std::chrono::seconds(0)) == std::future_status::ready);
      return true;
    case CMD_NATIVE_MENU_FLAGS:
      if (payload_len) return false; // Replay control shares this byte with a five-byte payload.
      q.assign(1, (host::test_env::agent_copy() ? 8 : 0) | (Matchmaking::local_peer.enabled ? 16 : 0) |
                  (rotation::enabled() ? 32 : 0) | (rotation::hosted() ? 64 : 0));
      return true;
    case CMD_GET_RANK: {
      q.clear();
      report::RankInfo rank;
      q.push_back(3);
      q.push_back(static_cast<uint8_t>(report::rank_info(&rank)));
      q.push_back(static_cast<uint8_t>(rank.rank));
      uint32_t ordinal, change;
      std::memcpy(&ordinal, &rank.rating_ordinal, sizeof ordinal);
      std::memcpy(&change, &rank.rating_change, sizeof change);
      append_u32(q, ordinal); append_u32(q, rank.rating_update_count); append_u32(q, change);
      q.push_back(static_cast<uint8_t>(rank.rank_change));
      return true;
    }
    case CMD_FETCH_RANK: {
      if (official_matchmaking()) {
        const auto me = g_user->GetUserInfo();
        report::fetch_match_result(g_recent_mm_result.id, me.uid, me.play_key);
      }
      return true;
    }
    case CMD_GET_RANK_VISIBILITY: q.assign(1, g_config.chat_settings.snapshot().rank_display); return true;
    default: return false;
  }
}

}  // namespace slippi::online
