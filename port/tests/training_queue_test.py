"""Training Mode's search and connection hand-offs: the host's command and the game's frame logic."""
from online_menu_test import OnlineMenuTest, ROOT, fixture


def cut(source, start, end):
    at = source.index(start)
    return source[at:source.index(end, at)]


def host():
    online = (ROOT / "port/runtime/hle/slippi_online.cpp").read_text(encoding="utf-8")
    net = (ROOT / "port/runtime/hle/slippi_net.cpp").read_text(encoding="utf-8")
    production = cut(net, "    case NP_MSG_SLIPPI_CHAT_MESSAGE: {", "    case NP_MSG_MU_BUILD: {").join(
        ("void NetplayClient::Receive(Packet& packet) {\n  switch (NP_MSG_SLIPPI_CHAT_MESSAGE) {\n", "  }\n}\n"))
    production += cut(net, "PlayerSelections NetplayClient::GetSlippiRemoteChatMessage(", "uint8_t NetplayClient::GetSlippiRemoteSent")
    production += "".join(cut(online, start, end) for start, end in (
        ("PlayerSelections next_remote_chat() {", "\nuint16_t random_stage("),
        ("int session_mode() {", "bool stage_content_enabled"),
        ("static bool training_queue_mode(", "\n\nConfig& config()"),
        ("// g_in_online_match stays set", "int local_player_slot()")))
    OnlineMenuTest().compile_fixture("training-queue-host", r"""
#include <atomic>
#include <cassert>
#include <cstdint>
#include <deque>
#include <memory>
#include <mutex>
#include <string>
#include <vector>
#include "../abi/mu_commands.h"
namespace host {
template<class... Args> void log(const char*, Args...) {}
namespace netplay { int session_mode() { return -1; } bool is_online_match() { return false; } }
}
namespace rotation { bool active() { return false; } }
struct Selections { bool is_character_selected = false; };
struct MatchInfo { Selections remote[3]; };
struct Matchmaking {
  enum OnlinePlayMode { RANKED, UNRANKED, DIRECT, TEAMS, PARTY };
  enum ProcessState { IDLE, INITIALIZING, MATCHMAKING, OPPONENT_CONNECTING, CONNECTION_SUCCESS, ERROR_ENCOUNTERED };
  ProcessState state = IDLE;
  bool live = false;
  ProcessState GetMatchmakeState() { return state; }
  std::string GetErrorMessage() { return ""; }
  bool HasLiveConnection() { return live; }
  bool IsSearching() { return state >= INITIALIZING && state <= OPPONENT_CONNECTING; }
  int RemotePlayerCount();
};
constexpr uint8_t CHAT_MSG_CHAT_DISABLED = 0x10;
enum { NP_MSG_SLIPPI_CHAT_MESSAGE = 0x84 };
struct PlayerSelections { int message_id = 0; uint8_t player_idx = 0; bool error = false; };
struct Packet {
  std::vector<int> values;
  Packet& operator<<(int value) { values.push_back(value); return *this; }
};
struct NetplayClient {
  std::atomic<bool> keep_every_chat{true};
  uint8_t remote_sent_chat_message_id = 0, player_idx_ = 0;
  static constexpr size_t REMOTE_CHAT_MAX = 16;
  std::deque<PlayerSelections> remote_chat_;
  std::mutex chat_mutex_;
  int refusals = 0;
  std::unique_ptr<PlayerSelections> ReadChatMessage(Packet& p) {
    return std::make_unique<PlayerSelections>(PlayerSelections{p.values[0], (uint8_t)p.values[1], false});
  }
  void SendAsync(std::unique_ptr<Packet> p) {
    assert((p->values == std::vector<int>{NP_MSG_SLIPPI_CHAT_MESSAGE, CHAT_MSG_CHAT_DISABLED, player_idx_}));
    ++refusals;
  }
  void Receive(Packet& packet);
  PlayerSelections GetSlippiRemoteChatMessage(bool chat_enabled);
  int remotes = 1, lists = 0;
  bool all_here = true;
  MatchInfo info;
  bool HasAllRemotePlayers(size_t required) { return all_here && required == (size_t)remotes; }
  void SendFighterListIfDue() { ++lists; }
  MatchInfo GetMatchInfo() { return info; }
};
std::unique_ptr<Matchmaking> g_matchmaking;
std::unique_ptr<NetplayClient> g_netplay;
int Matchmaking::RemotePlayerCount() { return g_netplay->remotes; }
bool chat_on = true;
bool chat_enabled() { return chat_on; }
uint8_t g_remote_player_index = 1;
std::atomic<bool> g_training_queue{false};
bool g_in_online_match, g_play_session_active, on_select = true, squads;
struct { int checks; int PollOnlineCompatibility(std::string*) { return ++checks; } } user, *g_user = &user;
Selections g_local_selections;
std::string g_forced_error;
struct { Matchmaking::OnlinePlayMode mode; struct { std::string lineup; } pair; } g_last_search;
enum class Leave { Quit };
void init() {}
void start_find_match(const uint8_t*) { g_matchmaking->state = Matchmaking::INITIALIZING; }
void cleanup_connection(Leave) {
  g_training_queue = g_in_online_match = g_play_session_active = false;
  g_netplay.reset();
  g_matchmaking = std::make_unique<Matchmaking>();
}
int bounded_remote_port_count() { return g_netplay ? g_netplay->remotes : 0; }
int bounded_remote_machine_count() { return bounded_remote_port_count(); }
bool is_disconnected() { return !g_netplay || !g_netplay->all_here; }
bool in_online_menus() { return !g_training_queue && on_select; }
bool squad_choice() { return squads; }
bool p2p_session_up() { return false; }
std::string convert_string_for_game(const std::string& text, int) { return text; }
""" + production + r"""
int ask(uint8_t op) {
  std::vector<uint8_t> reply;
  return training_queue_command(&op, 1, reply) ? reply.at(0) : -1;
}
void hear(int id, int player) { Packet p; p << id << player; g_netplay->Receive(p); }
// The next message in Training Mode as {id, player}.
std::vector<int> chat() {
  const uint8_t op = MU_TRAINING_QUEUE_CHAT;
  std::vector<uint8_t> reply;
  assert(training_queue_command(&op, 1, reply) && reply.size() == 2);
  return {reply[0], reply[1]};
}
void connect(Matchmaking::OnlinePlayMode mode, int remotes) {
  cleanup_connection(Leave::Quit);
  g_last_search.mode = mode;
  g_matchmaking->state = Matchmaking::CONNECTION_SUCCESS;
  g_netplay = std::make_unique<NetplayClient>();
  g_netplay->remotes = remotes;
  g_play_session_active = g_in_online_match = true;   // as between two games
  g_local_selections.is_character_selected = true;
}
int main() {
  using MM = Matchmaking;
  // A search is kept only while it still looks for someone, and its connection waits for RESUME.
  cleanup_connection(Leave::Quit);
  g_last_search.mode = MM::DIRECT;
  assert(ask(MU_TRAINING_QUEUE_KEEP) == -1);
  g_matchmaking->state = MM::MATCHMAKING;
  assert(ask(MU_TRAINING_QUEUE_KEEP) == 1 && session_mode() == -1 && connection_mode() == -1);
  assert(ask(MU_TRAINING_QUEUE_POLL) == MM::MATCHMAKING);
  g_matchmaking->state = MM::CONNECTION_SUCCESS;
  g_matchmaking->live = true;
  assert(ask(MU_TRAINING_QUEUE_RESUME) == MM::CONNECTION_SUCCESS && !g_training_queue);

  for (int remotes : {1, 3}) {
    const auto mode = remotes == 1 ? MM::DIRECT : MM::TEAMS;
    connect(mode, remotes);
    user.checks = 0;
    assert(is_online_match() && session_mode() == mode);
    assert(ask(MU_TRAINING_QUEUE_KEEP) == 1 && ask(MU_TRAINING_QUEUE_KEEP) == -1);
    // The drill is offline to everything that asks, and the connection still has its mode.
    assert(!is_online_match() && session_mode() == -1 && connection_mode() == mode);
    for (int i = 0; i < remotes; ++i) {
      assert(ask(MU_TRAINING_QUEUE_POLL) == MM::CONNECTION_SUCCESS && !user.checks);
      g_netplay->info.remote[i].is_character_selected = true;
    }
    assert(ask(MU_TRAINING_QUEUE_POLL) == MU_TRAINING_QUEUE_OPPONENT_READY && g_netplay->lists > 0);
    assert(user.checks);   // the next game's version check has started
    auto* same = g_netplay.get();
    assert(ask(MU_TRAINING_QUEUE_RESUME) == MU_TRAINING_QUEUE_OPPONENT_READY && g_netplay.get() == same);
    assert(g_local_selections.is_character_selected);   // still locked in, so the match starts
    assert(is_online_match() && session_mode() == mode);
    // Gone while away: an error, then nothing is left of the connection.
    assert(ask(MU_TRAINING_QUEUE_KEEP) == 1);
    g_netplay->all_here = false;
    assert(ask(MU_TRAINING_QUEUE_POLL) == MM::ERROR_ENCOUNTERED);
    assert(ask(MU_TRAINING_QUEUE_CANCEL) == 1 && !g_netplay && !is_online_match() && connection_mode() == -1);
  }

  // Chat. The select screen shows the newest message of those that came while it was away.
  connect(MM::TEAMS, 3);
  assert(ask(MU_TRAINING_QUEUE_CHAT) == -1);
  g_netplay->keep_every_chat = false;   // the select screen has read all there was
  hear(0x88, 2);
  hear(0x81, 3);
  assert(next_remote_chat().message_id == 0x81 && next_remote_chat().message_id == 0);
  // In Training Mode none is lost, each comes once and in order, with its sender.
  assert(ask(MU_TRAINING_QUEUE_KEEP) == 1);
  hear(0x88, 2);
  hear(0x88, 2);
  hear(0x22, 3);
  assert(chat() == (std::vector<int>{0x88, 2}) && chat() == (std::vector<int>{0x88, 2}));
  // The rest of them wait for the select screen when they come as Training ends.
  hear(0x24, 0);
  assert(ask(MU_TRAINING_QUEUE_RESUME) == MM::CONNECTION_SUCCESS);
  assert(next_remote_chat().message_id == 0x22 && next_remote_chat().message_id == 0x24 && next_remote_chat().message_id == 0);
  // A flood keeps the newest, and nobody is named for a refusal among several players.
  assert(ask(MU_TRAINING_QUEUE_KEEP) == 1);
  hear(CHAT_MSG_CHAT_DISABLED, 2);
  assert(chat()[0] == 0);
  for (int i = 1; i <= 20; ++i) hear(0x100 + i, 1);
  for (int i = 5; i <= 20; ++i) assert(chat()[0] == i);
  assert(chat()[0] == 0);
  // With chat off each message is answered as it is read, and none is shown.
  connect(MM::DIRECT, 1);
  assert(ask(MU_TRAINING_QUEUE_KEEP) == 1);
  hear(CHAT_MSG_CHAT_DISABLED, 0);
  assert(chat() == (std::vector<int>{CHAT_MSG_CHAT_DISABLED, 1}));
  chat_on = false;
  hear(0x88, 0);
  hear(0x81, 0);
  assert(chat()[0] == 0 && g_netplay->refusals == 1 && chat()[0] == 0 && g_netplay->refusals == 2);
  hear(CHAT_MSG_CHAT_DISABLED, 0);
  assert(chat()[0] == 0 && g_netplay->refusals == 2);
  chat_on = true;
  assert(chat()[0] == 0);

  // Not in Ranked, before locking in, during a game, with a room's lineup, or with Squad Strike on.
  connect(MM::RANKED, 1);
  assert(ask(MU_TRAINING_QUEUE_KEEP) == -1);
  connect(MM::DIRECT, 1);
  g_local_selections = {};
  assert(ask(MU_TRAINING_QUEUE_KEEP) == -1);
  g_local_selections.is_character_selected = true;
  on_select = false;
  assert(ask(MU_TRAINING_QUEUE_KEEP) == -1);
  on_select = true;
  g_last_search.pair.lineup = "room";
  assert(ask(MU_TRAINING_QUEUE_KEEP) == -1);
  g_last_search.pair.lineup.clear();
  squads = true;
  assert(ask(MU_TRAINING_QUEUE_KEEP) == MM::ERROR_ENCOUNTERED && !g_training_queue);
}
""")


def game():
    source = (ROOT / "sourceport/game/shim/mu_training_queue.c").read_text(encoding="utf-8")
    state = cut(source, "static struct {\n    int active,", "/* SIS handles live")
    names = ("mu_training_queue_can_keep", "mu_training_queue_keep", "clear_search", "cancel_search",
             "mu_training_queue_away",
             "mu_training_queue_begin_major", "mu_training_queue_new_holds", "mu_training_queue_took_zelda",
             "list_back_before_notice", "return_to_select", "search_failed", "connected_frame", "queue_shortcut",
             "mu_training_queue_frame")
    OnlineMenuTest().compile_fixture("training-queue-game", r"""
#include <cassert>
#include <cstdio>
#include <cstring>
#include <string>
#include <vector>
typedef unsigned u32;
enum { SEARCH_REASON_SIZE = 241, CODE_LIMIT = 8, NOTICE_FRAMES = 75, SEARCH_ERROR_FRAMES = 180 };
enum { CLOSED, PICK_MODE };
enum { MU_TRAINING_QUEUE_KEEP, MU_TRAINING_QUEUE_START, MU_TRAINING_QUEUE_POLL, MU_TRAINING_QUEUE_CANCEL,
       MU_TRAINING_QUEUE_RESUME, MU_TRAINING_QUEUE_OPPONENT_READY = 6 };
enum { MU_SLP_MM_IDLE, MU_SLP_MM_INITIALIZING, MU_SLP_MM_MATCHMAKING, MU_SLP_MM_OPPONENT_CONNECTING,
       MU_SLP_MM_CONNECTION_SUCCESS, MU_SLP_MM_ERROR };
enum { MU_SLP_MODE_RANKED, MU_SLP_MODE_UNRANKED, MU_SLP_MODE_DIRECT, MU_SLP_MODE_TEAMS, MU_SLP_MODE_PARTY };
enum { MU_SLP_WINNER_NULL = -1, MU_SLP_WINNER_LOST, MU_SLP_WINNER_WON, MU_SLP_STAGE_UNSET = 0 };
enum { GM_MENU = 1, GM_HANYU_CSS = 8, GM_EVENT = 0x2B, GM_TITLE = 0 };
enum { MENU_KIND_1P, MENU_KIND_EVENT = 7, MENU_KIND_RULES_STAGE = 17, OUTCOME_NO_CONTEST = 7, CKind_Zelda = 0x12 };
enum { HSD_PAD_DPADLEFT = 1, HSD_PAD_DPADRIGHT = 2, HSD_PAD_DPADDOWN = 4, HSD_PAD_DPADUP = 8, HSD_PAD_Z = 0x10,
       HSD_PAD_R = 0x20, HSD_PAD_L = 0x40, HSD_PAD_A = 0x100, HSD_PAD_B = 0x200, HSD_PAD_Y = 0x800,
       HSD_PAD_START = 0x1000, TMCE_ANALOG_TRIGGER_THRESHOLD = 43 };
struct HSD_PadStatus { u32 button, trigger, repeat; int analogL, analogR, err; } HSD_PadMasterStatus[4], HSD_PadCopyStatus[4];
struct MuSlippiMenuState { int mode, is_winner, chose_stage, callback, code_entry; } slippi;
struct EventData { int x2, x3, nametag; };
struct { struct { EventData unk_530; } vs; } card, *gmMainLib_804D3EE0 = &card;
struct { int cur_menu, entering_menu; } mn_804A04F0;
const char* const modes[] = {"Ranked", "Unranked", "Direct", "Teams", "Party"};
unsigned mu_rotation_round;
void* text;
u32 held_by_menu;
int game_major, scene, host_state, requested, ended, canceled, resumed, p2p, chat_reads, chat_frames;
std::vector<int> sounds;
std::string shown[3];
int ask(int op, char* reason, unsigned size) {
  if (reason && size) reason[0] = 0;
  if (op == MU_TRAINING_QUEUE_CANCEL) ++canceled;
  if (op == MU_TRAINING_QUEUE_RESUME) ++resumed;
  return op == MU_TRAINING_QUEUE_KEEP || op == MU_TRAINING_QUEUE_CANCEL ? 1 : host_state;
}
int mu_tmce_available() { return 1; }
int mu_tmce_active() { return 1; }
int mu_online_p2p_menus() { return p2p; }
int mu_slippi_menus_enabled() { return 0; }
void mu_slippi_fetch_app_state() {}
int next_mode(int, int) { return -1; }
void pick_search(u32, u32) {}
int mode_supported(int mode) { return mode >= MU_SLP_MODE_UNRANKED && mode <= MU_SLP_MODE_PARTY; }
MuSlippiMenuState* mu_slippi_state() { return &slippi; }
int gm_801677F0() { return 2; }
void gm_801677E8(int port) { assert(port == 2); }
int gm_GetCurrentGameMode() { return game_major; }
int gm_GetCurrentSceneIndex() { return scene; }
unsigned VIGetRetraceCount() { static unsigned now; return ++now; }
void mu_practice_request_major(int mode) { requested = mode; }
void fn_8016CF4C(int, int outcome) { assert(outcome == OUTCOME_NO_CONTEST); ++ended; }
void lbAudioAx_80024030(int id) { sounds.push_back(id); }
void OSReport(const char*, ...) {}
void mu_slippi_training_chat_frame() { ++chat_frames; }
void mu_slippi_training_chat_take() { ++chat_reads; }
void mu_lobby_css_cancel() {}
void mu_lobby_css_frame(int state) { assert(state <= MU_SLP_MM_ERROR); }
void mask_pad(HSD_PadStatus* pad, u32 buttons) { pad->button &= ~buttons; pad->trigger &= ~buttons; }
void consume_pad(HSD_PadStatus* pad, u32 buttons) { mask_pad(pad, buttons); }
const char* search_button_label(int, int list) { return list ? "Z" : "L+R+Z"; }
void set_lines(const char* a, const char* b, const char* c) { shown[0] = a; shown[1] = b; shown[2] = c; }
void show_failure() { shown[0] = "failed"; shown[1] = shown[2] = ""; }
""" + state + "".join(fixture.extract(source, name) for name in names) + r"""
void frame(u32 pressed = 0, int port = 2) {
  for (int i = 0; i < 4; ++i) HSD_PadMasterStatus[i] = {};
  HSD_PadMasterStatus[port].button = HSD_PadMasterStatus[port].trigger = pressed;
  requested = -1;
  chat_reads = chat_frames = 0;
  sounds.clear();
  mu_training_queue_frame();
  assert(chat_frames == 1);
}
// What L in the drill list does, and what B or START there does.
void osd_toggles(bool open) {
  mn_804A04F0.cur_menu = open ? MENU_KIND_RULES_STAGE : MENU_KIND_EVENT;
  mn_804A04F0.entering_menu = open ? 3 : 0;
}
void leave_select(const char* opponent, int state, int mode = MU_SLP_MODE_DIRECT) {
  queue = {};
  host_state = state;
  canceled = resumed = ended = 0;
  slippi = {mode, MU_SLP_WINNER_LOST, 0, 5, 1};
  assert(mu_training_queue_keep(mode, opponent, nullptr, 0) && requested == GM_MENU);
  queue.kept_pick = 1;
  queue.fighter = CKind_Zelda;
  queue.color = 3;
  game_major = GM_MENU;
  osd_toggles(false);
}
int main() {
  for (int state = MU_SLP_MM_IDLE; state <= MU_SLP_MM_ERROR; ++state) {
    const int wanted = state >= MU_SLP_MM_INITIALIZING && state <= MU_SLP_MM_CONNECTION_SUCCESS;
    assert(mu_training_queue_can_keep(MU_SLP_MODE_DIRECT, state) == wanted);
    assert(!mu_training_queue_can_keep(MU_SLP_MODE_RANKED, state));
  }
  mu_rotation_round = 1;
  assert(!mu_training_queue_can_keep(MU_SLP_MODE_DIRECT, MU_SLP_MM_CONNECTION_SUCCESS));
  mu_rotation_round = 0;

  // Connected and locked in: the player can go back sooner, still locked in.
  leave_select("Ben", MU_SLP_MM_CONNECTION_SUCCESS);
  frame();
  assert(shown[0] == "Connected to Ben" && shown[1] == "Z  Back to Ben" && sounds.empty() && requested < 0 && chat_reads == 1);
  game_major = GM_EVENT;
  scene = 1;
  for (int i = 0; i < 200; ++i) frame();
  assert(shown[1] == "L+R+Z  Back to Ben" && requested < 0 && chat_reads == 1);
  frame(HSD_PAD_Z);
  assert(sounds.empty() && requested < 0);
  frame(HSD_PAD_L | HSD_PAD_R | HSD_PAD_Z);
  // A message that comes now waits for the select screen.
  assert(requested == GM_HANYU_CSS && ended == 1 && !resumed && !canceled && !chat_reads);
  // Back on the select screen: the pick, who lost and the stage owed. The Z still down counts only
  // once it has come up.
  mu_training_queue_begin_major(GM_HANYU_CSS);
  assert(resumed == 1 && !canceled && !mu_training_queue_away());
  assert(slippi.is_winner == MU_SLP_WINNER_LOST && slippi.chose_stage == 0 && !slippi.callback && !slippi.code_entry);
  assert(card.vs.unk_530.x2 == CKind_Zelda && card.vs.unk_530.x3 == 3);
  assert(mu_training_queue_took_zelda() && !mu_training_queue_took_zelda());
  assert(!mu_training_queue_new_holds(HSD_PAD_Z) && mu_training_queue_new_holds(HSD_PAD_Z | HSD_PAD_Y) == HSD_PAD_Y);
  assert(!mu_training_queue_new_holds(0) && mu_training_queue_new_holds(HSD_PAD_Z) == HSD_PAD_Z);

  // Once the opponent locks in: one sound, the notice, and it returns by itself. Not when they have to
  // pick again before it ends. The match starts on the select screen, where both are locked in.
  for (int mode : {MU_SLP_MODE_DIRECT, MU_SLP_MODE_TEAMS}) {
    for (int drill = 0; drill < 2; ++drill) {
      leave_select("Ben", MU_SLP_MM_CONNECTION_SUCCESS, mode);
      if (drill) game_major = GM_EVENT;
      frame();
      for (int again = 0; again < 2; ++again) {
        host_state = MU_TRAINING_QUEUE_OPPONENT_READY;
        frame();
        assert(sounds.size() == 1 && shown[1] == "Starting the match");
        assert(shown[0] == (mode == MU_SLP_MODE_TEAMS ? "Everyone is ready" : "Ben is ready"));
        for (int i = 1; i < NOTICE_FRAMES; ++i) {
          frame(i == 5 ? HSD_PAD_B : 0);   // B in the list belongs to the notice
          assert(requested < 0 && sounds.empty());
        }
        if (!again) {
          host_state = MU_SLP_MM_CONNECTION_SUCCESS;
          frame();
          assert(requested < 0 && shown[0].rfind("Connected to ", 0) == 0);
        }
      }
      frame();
      assert(requested == GM_HANYU_CSS && ended == drill && !canceled);
      mu_training_queue_begin_major(GM_HANYU_CSS);
      assert(resumed == 1 && !canceled && slippi.is_winner == MU_SLP_WINNER_LOST && !mu_training_queue_away());
    }
  }
  // They were ready before Training opened: the notice starts at once.
  leave_select("Ben", MU_TRAINING_QUEUE_OPPONENT_READY);
  frame();
  assert(shown[0] == "Ben is ready" && sounds.size() == 1);
  frame(HSD_PAD_Z);
  assert(requested == GM_HANYU_CSS && !canceled);

  // The list: B from any pad goes back without disconnecting. B stays on the pad, or the select screen
  // would take it for a new press.
  leave_select("Ben", MU_SLP_MM_CONNECTION_SUCCESS);
  frame();
  frame(HSD_PAD_B, 0);
  assert(requested == GM_HANYU_CSS && HSD_PadMasterStatus[0].button == HSD_PAD_B && !canceled);
  // L opens the OSD toggles, which are part of the list: B there belongs to them, and Z goes back.
  leave_select("Ben", MU_SLP_MM_CONNECTION_SUCCESS);
  osd_toggles(true);
  frame();
  assert(shown[0] == "Connected to Ben" && shown[1] == "Z  Back to Ben" && requested < 0 && chat_reads == 1);
  frame(HSD_PAD_B);
  assert(requested < 0 && !canceled && HSD_PadMasterStatus[2].button == HSD_PAD_B);
  osd_toggles(false);
  frame();
  assert(shown[0] == "Connected to Ben" && requested < 0);
  osd_toggles(true);
  frame(HSD_PAD_L | HSD_PAD_R | HSD_PAD_Z);
  assert(requested == GM_HANYU_CSS && !canceled);
  mu_training_queue_begin_major(GM_HANYU_CSS);
  assert(!mu_training_queue_new_holds(HSD_PAD_Z));
  // Any other way out of the list goes back too. No button that was down then counts there.
  leave_select("Ana/Cal", MU_SLP_MM_CONNECTION_SUCCESS, MU_SLP_MODE_TEAMS);
  frame();
  assert(shown[0] == "Connected to your lobby");
  mn_804A04F0.cur_menu = MENU_KIND_1P;
  frame();
  assert(requested == GM_HANYU_CSS && !canceled);
  mu_training_queue_begin_major(GM_HANYU_CSS);
  assert(!mu_training_queue_new_holds(HSD_PAD_Z | HSD_PAD_Y) && mu_training_queue_new_holds(HSD_PAD_Z | HSD_PAD_L) == HSD_PAD_L);

  // The opponent leaves: the notice, the drill goes on, and a later Z is nobody's way back.
  leave_select("Ben", MU_SLP_MM_CONNECTION_SUCCESS);
  game_major = GM_EVENT;
  frame();
  host_state = MU_SLP_MM_ERROR;
  frame(HSD_PAD_L | HSD_PAD_R | HSD_PAD_Z);
  assert(shown[0] == "failed" && canceled == 1 && requested < 0 && !ended && !mu_training_queue_away());

  // A search still ends on Z or on leaving the list, returns by itself and starts a new set.
  leave_select(nullptr, MU_SLP_MM_MATCHMAKING);
  frame();
  assert(shown[0] == "Searching for a Direct match" && shown[1] == "Z  Cancel Search" && !chat_reads);
  // It goes on in the OSD toggles, where Z cancels it too and a failed one says so.
  osd_toggles(true);
  frame(HSD_PAD_B);
  assert(shown[0] == "Searching for a Direct match" && !canceled && requested < 0);
  host_state = MU_SLP_MM_ERROR;
  frame();
  frame();
  assert(shown[0] == "failed" && canceled == 1);
  leave_select(nullptr, MU_SLP_MM_MATCHMAKING);
  osd_toggles(true);
  frame(HSD_PAD_Z);
  assert(canceled == 1 && requested < 0 && shown[0].empty());
  leave_select(nullptr, MU_SLP_MM_MATCHMAKING);
  mn_804A04F0.cur_menu = MENU_KIND_1P;
  frame();
  assert(canceled == 1 && requested < 0);
  leave_select(nullptr, MU_SLP_MM_CONNECTION_SUCCESS);
  for (int i = 0; i < NOTICE_FRAMES; ++i) {
    frame();
    assert(requested < 0);
  }
  frame(HSD_PAD_Z);
  assert(requested == GM_HANYU_CSS && resumed == 1);
  mu_training_queue_begin_major(GM_HANYU_CSS);
  assert(!mu_training_queue_new_holds(HSD_PAD_Z));
  assert(slippi.is_winner == MU_SLP_WINNER_NULL && !mu_training_queue_took_zelda() && resumed == 1 && !canceled);
}
""", "-Wno-write-strings")


if __name__ == "__main__":
    host()
    game()
    print("Training Mode keeps a search or a connection, and hands each back its own way.")
