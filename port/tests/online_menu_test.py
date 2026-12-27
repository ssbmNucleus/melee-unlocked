"""Execute the production menu input/entry functions with offline scene stubs."""
from pathlib import Path
import importlib.util
import subprocess
import unittest

import fixture_compiler

ROOT = Path(__file__).resolve().parents[2]
# Every test here, and every test that imports this module, compiles a C++ fixture: without a
# compiler the whole test is skipped (CTest SKIP, exit 77) instead of failing.
_CXX = fixture_compiler.require_cxx()


def compiler_command():
    # On Windows the command force-includes posix_fixture_compat.h (setenv/unsetenv).
    return list(_CXX)
spec = importlib.util.spec_from_file_location('fixture', ROOT / 'tools/native_major_fixture.py')
fixture = importlib.util.module_from_spec(spec)
spec.loader.exec_module(fixture)


def menu_functions(*names):
    """Extract function bodies lazily so unrelated fixtures can reuse the compiler helper."""
    source = (ROOT / "sourceport/game/shim/mu_slippi_menu.c").read_text()
    functions = "\n".join(fixture.extract(source, name) for name in names)
    if "mu_slippi_online_menu_think" in names:
        functions = navigation_functions("mu_mn_move_selection") + functions
    return functions


def navigation_functions(*names):
    source = (ROOT / "sourceport/extern/melee/src/melee/mn/mnmain.c").read_text()
    return "\n".join(fixture.extract(source, name) for name in names)


STUBS = r"""
#include <cassert>
#include <initializer_list>
#include <cstdint>
#include <cstdio>
using u8 = unsigned char;
using u16 = unsigned short;
using s8 = signed char;
using s32 = int;
using u32 = unsigned;
using MenuKind = int;
enum { MU_SLP_MODE_RANKED, MU_SLP_MODE_UNRANKED, MU_SLP_MODE_DIRECT,
       MU_SLP_MODE_TEAMS, MU_SLP_MODE_PARTY };
enum { MU_SLP_OPT_LOGIN=5, MU_SLP_OPT_LOGOUT, MU_SLP_OPT_UPDATE };
enum { MU_SLP_APP_LOGGED_OUT, MU_SLP_APP_LOGGED_IN, MU_SLP_APP_UPDATE };
enum { MENU_KIND_8 = 8, MENU_KIND_1P = 1, SEL_1P_2 = 2, GM_HANYU_CSS = 8,
       MU_SLP_WINNER_NULL = -1, MenuInput_Confirm = 1, MenuInput_Back = 2,
       MenuInput_Up = 4, MenuInput_Down = 8, MU_CMD_OPEN_LOGIN = 0xb6, MU_CMD_UPDATE_APP = 0xb8 };
struct HSD_GObj {};
struct MenuExitData { int pending_mode; } exit_data;
struct { int app_state, mode, is_winner, chose_stage; } slp;
struct { int cooldown; } mn_804D6BC8;
struct { int cur_menu, hovered_selection, entering_menu, buttons; } mn_804A04F0;
// The menu table, declared once here in the shape of mn/types.h so every fixture that imports
// these stubs (slippi_title_test too) shares it instead of declaring a second, clashing copy.
struct AnimLoopSettings { int row; };
struct MenuKindData { AnimLoopSettings* anim_loop; float start_frame; u16* description_indices;
                      u8 selection_count; void (*think)(HSD_GObj*); } mn_803EB6B0[9];
static unsigned network_policy, pressed, command;
static bool ranked_css_preview, unranked_css_preview, teams_css_preview, party_css_preview;
static int p2p_auto_direct, entered, back;
static int row_count = 8, unlocked_mask = -1, lock_checks;
int mu_slippi_option_unlocked(int);
int mn_80229624(int) { lock_checks = 0; return pressed; }
int mn_80229938(int, int row) {
    assert(row >= 0 && row < row_count);
    assert(++lock_checks <= row_count);
    return unlocked_mask < 0 ? mu_slippi_option_unlocked(row) : (unlocked_mask >> row) & 1;
}
void mn_80229894(int, int, int) { ++back; }
int mu_rotation_input() { return 0; }
static int rotations, hosted;
void mu_rotation_open(int mode) { ++rotations; hosted = mode; }
int mu_online_p2p_menus() { return 0; }
int mu_lobby_menu_enter() { return 0; }   // the lobbies submenu off: Teams enters as retail (shim/mu_lobby_list.c)
int mu_online_p2p_port() { return 0; }
int confirm_port() { return 0; }
void gm_801677E8(s8) {}
void gm_801A4B60() { ++entered; }
MenuExitData* gm_GetCurrentSceneExitData() { return &exit_data; }
void mu_slippi_cmd(int cmd, void*, int, void*, int, void*) { command = cmd; }
void sfxForward() {} void sfxBack() {} void sfxMove() {}
#define OSReport(...) ((void)0)
"""


class OnlineMenuTest(unittest.TestCase):
    def compile_fixture(self, name, body, *defines):
        args = ["-std=c++17", *defines, "-I", str(ROOT / "port/runtime/hle"),
                "-I", str(ROOT / "port/third_party")]
        with fixture_compiler.executable(name, body, compiler_command(), args) as exe:
            if exe is not None:
                subprocess.run([str(exe)], check=True, timeout=10)

    def test_locked_entry_and_repeated_navigation(self):
        production = menu_functions(
            "mu_slippi_menu_count", "mu_slippi_option_unlocked",
            "mu_slippi_first_unlocked", "mu_slippi_online_menu_think")
        self.compile_fixture("locked-online-menu", STUBS + production + r"""
int main() {
  mn_803EB6B0[MENU_KIND_8].selection_count = 8;
  for (int policy : {0, 8, 24}) {
    network_policy = policy;
    for (int state : {MU_SLP_APP_LOGGED_OUT, MU_SLP_APP_LOGGED_IN, MU_SLP_APP_UPDATE}) {
      slp.app_state = state;
      lock_checks = 0;
      const int first = mu_slippi_first_unlocked();
      // An agent copy (8) has no open row, except Direct with local peering (16) when it is not signed in.
      const bool empty = policy & 8 && !(policy & 16);
      if (policy == 24 && state != MU_SLP_APP_LOGGED_IN)
        for (int row = 0; row < 8; ++row) assert(bool(mu_slippi_option_unlocked(row)) == (row == MU_SLP_MODE_DIRECT));
      assert(first >= 0 && first < 8);
      assert(empty ? first == MU_SLP_MODE_RANKED : mu_slippi_option_unlocked(first));
      for (int start = 0; start < 8; ++start) {
        mn_804A04F0.hovered_selection = start;
        for (int press = 0; press < 100; ++press) {
          pressed = press % 2 ? MenuInput_Up : MenuInput_Down;
          mu_slippi_online_menu_think(nullptr);
          const int row = mn_804A04F0.hovered_selection;
          assert(empty ? row == start : mu_slippi_option_unlocked(row));
        }
      }
      if (empty) {
        command = entered = 0;
        pressed = MenuInput_Confirm;
        mu_slippi_online_menu_think(nullptr);
        assert(command == 0 && entered == 0);
        back = 0;
        pressed = MenuInput_Back;
        mu_slippi_online_menu_think(nullptr);
        assert(back == 1);
      }
    }
  }
}
""")

    def test_public_build_has_no_direct_exception(self):
        # NUCLEUS_PUBLIC_BUILD (docs/client-release.md): the agent copy's Direct row without a sign-in is
        # left out, so local peering opens nothing the sign-in would not; signed in, the modes still open.
        production = menu_functions("mu_slippi_menu_count", "mu_slippi_option_unlocked")
        self.compile_fixture("public-online-menu", STUBS + production + r"""
int main() {
  mn_803EB6B0[MENU_KIND_8].selection_count = 8;
  network_policy = 24;
  for (int state : {MU_SLP_APP_LOGGED_OUT, MU_SLP_APP_UPDATE}) {
    slp.app_state = state;
    for (int row = 0; row < 8; ++row) assert(!mu_slippi_option_unlocked(row));
  }
  slp.app_state = MU_SLP_APP_LOGGED_IN;
  for (int row = 0; row < 8; ++row)
    assert(bool(mu_slippi_option_unlocked(row)) == (row >= MU_SLP_MODE_RANKED && row <= MU_SLP_MODE_PARTY));
}
""", "-DNUCLEUS_PUBLIC_BUILD=1")

    def test_shared_navigation_preserves_selection_and_wraps(self):
        production = menu_functions("mu_slippi_menu_count", "mu_slippi_option_unlocked")
        production += navigation_functions("mu_mn_move_selection", "x2_dec", "x2_inc",
                                           "decrement_selection", "increment_selection")
        self.compile_fixture("menu-navigation", STUBS + production + r"""
int main() {
  for (int count : {0, 1, 3, 8}) {
    row_count = count;
    for (int mask = 0; mask < (1 << count); ++mask) {
      unlocked_mask = mask;
      for (int start = 0; start <= count; ++start) {
        for (int direction : {-1, 1}) {
          int expected = start < count ? start : 0;
          if (mask) {
            do { expected = (expected + count + direction) % count; }
            while (!(mask & (1 << expected)));
          }
          for (int wrapper = 0; wrapper < 3; ++wrapper) {
            mn_804A04F0.hovered_selection = start;
            mn_804A04F0.cur_menu = 8;
            lock_checks = 0;
            if (wrapper == 0) mu_mn_move_selection(8, count, direction);
            else if (wrapper == 1) {
              if (direction < 0) x2_dec(count); else x2_inc(count);
            } else {
              if (direction < 0) decrement_selection(count, 8); else increment_selection(count, 8);
            }
            assert(mn_804A04F0.hovered_selection == expected);
          }
        }
      }
    }
  }
}
""", "-DMU_NATIVE=1")

    def test_rotation_only_with_the_local_room_switch(self):
        production = menu_functions("mu_slippi_menu_count", "mu_slippi_option_unlocked",
                                    "mu_slippi_online_menu_think")
        self.compile_fixture("rotation-entry", STUBS + production + r"""
int main() {
  mn_804A04F0.hovered_selection = MU_SLP_OPT_LOGOUT;
  pressed = MenuInput_Confirm;
  network_policy = 24;
  mu_slippi_online_menu_think(nullptr);
  assert(!entered && !rotations && !command);
  network_policy |= 32;
  mu_slippi_online_menu_think(nullptr);
  assert(!entered && rotations == 1 && !command && !hosted);
  network_policy |= 64;
  mu_slippi_online_menu_think(nullptr);
  assert(!entered && rotations == 2 && !command && hosted);
}
""")

    def test_slippi_mode_selection_account_states_and_navigation(self):
        production = menu_functions(
            "mu_slippi_menu_count", "mu_slippi_option_unlocked",
            "mu_slippi_ranked_available", "mu_slippi_online_menu_think")
        self.compile_fixture("online-menu", STUBS + production + r"""
int main() {
  assert(mu_slippi_menu_count() == 8);
  assert(!mu_slippi_option_unlocked(-1) && !mu_slippi_option_unlocked(8));
  pressed = MenuInput_Confirm;
  for (int state : {MU_SLP_APP_LOGGED_OUT, MU_SLP_APP_UPDATE}) {
    slp.app_state = state;
    int allowed = state == MU_SLP_APP_UPDATE ? MU_SLP_OPT_UPDATE : MU_SLP_OPT_LOGIN;
    assert(!mu_slippi_ranked_available());
    for (int row = 0; row < 8; ++row) {
      assert(bool(mu_slippi_option_unlocked(row)) == (row == allowed));
      command = 0; mn_804A04F0.hovered_selection = row;
      mu_slippi_online_menu_think(nullptr);
      assert(entered == 0);
      assert(command == (row != allowed ? 0 : state == MU_SLP_APP_UPDATE ? MU_CMD_UPDATE_APP : MU_CMD_OPEN_LOGIN));
    }
  }
  slp.app_state = MU_SLP_APP_LOGGED_IN;
  assert(mu_slippi_ranked_available());
  for (int row = 0; row <= MU_SLP_MODE_PARTY; ++row) {
    assert(mu_slippi_option_unlocked(row));
    mn_804A04F0.hovered_selection = row;
    mu_slippi_online_menu_think(nullptr);
    assert(slp.mode == row && entered == row + 1);
    assert(exit_data.pending_mode == GM_HANYU_CSS);
  }
  pressed = MenuInput_Down; mu_slippi_online_menu_think(nullptr);
  assert(mn_804A04F0.hovered_selection == MU_SLP_MODE_RANKED);
  pressed = MenuInput_Up; mu_slippi_online_menu_think(nullptr);
  assert(mn_804A04F0.hovered_selection == MU_SLP_MODE_PARTY);
  pressed = MenuInput_Back; mu_slippi_online_menu_think(nullptr);
  assert(back == 1);
}
""")

    def test_css_preview_only_opens_the_requested_row_with_local_peering(self):
        production = menu_functions("mu_slippi_menu_count", "mu_slippi_option_unlocked")
        body = STUBS + production + r"""
int main() {
  slp.app_state = MU_SLP_APP_LOGGED_OUT;
  for (int preview : {MU_SLP_MODE_RANKED, MU_SLP_MODE_UNRANKED, MU_SLP_MODE_TEAMS, MU_SLP_MODE_PARTY}) {
    ranked_css_preview = preview == MU_SLP_MODE_RANKED;
    unranked_css_preview = preview == MU_SLP_MODE_UNRANKED;
    teams_css_preview = preview == MU_SLP_MODE_TEAMS;
    party_css_preview = preview == MU_SLP_MODE_PARTY;
    network_policy = 8;
    assert(!mu_slippi_option_unlocked(preview));
    network_policy = 24;
    for (int row = 0; row < mu_slippi_menu_count(); ++row) {
#ifdef NUCLEUS_PUBLIC_BUILD
      assert(!mu_slippi_option_unlocked(row));
#else
      assert(bool(mu_slippi_option_unlocked(row)) == (row == preview || row == MU_SLP_MODE_DIRECT));
#endif
    }
  }
}
"""
        self.compile_fixture("ranked-css-preview", body)
        self.compile_fixture("public-ranked-css-preview", body, "-DNUCLEUS_PUBLIC_BUILD=1")

    def test_ranked_day_uses_idle_search_status_slot(self):
        shim = ROOT / "sourceport/game/shim"
        css = (shim / "mu_slippi_css.c").read_text(encoding="utf-8")
        day = (shim / "mu_ranked_day.c").read_text(encoding="utf-8")
        indices_start = css.rindex("enum {", 0, css.index("ST_HEADER = 0"))
        indices = css[indices_start:css.index("static void set_header", indices_start)]
        production = "\n".join(fixture.extract(day, name) for name in
                               ("mu_ranked_day_schedule", "format_line", "mu_ranked_day_css_line"))
        production += "\n".join(fixture.extract(css, name) for name in
                                ("set_text", "set_text_fmt", "set_text_fit", "set_header", "set_ranked_day_status", "text_think"))
        stubs = r"""
#include <cassert>
#include <cstdarg>
#include <cstdio>
#include <cstring>
#include <ctime>
#include <initializer_list>
#include <string>
using u8 = unsigned char;
using f32 = float;
enum { MU_SLP_MODE_RANKED, MU_SLP_MODE_UNRANKED, MU_SLP_MODE_DIRECT, MU_SLP_MODE_TEAMS, MU_SLP_MODE_PARTY };
enum { MU_SLP_MM_IDLE, MU_SLP_MM_INITIALIZING, MU_SLP_MM_MATCHMAKING, MU_SLP_MM_OPPONENT_CONNECTING,
       MU_SLP_MM_CONNECTION_SUCCESS, MU_SLP_MM_ERROR };
enum { MU_SLP_WINNER_LOST = 0 };
enum { HSD_PAD_Z, HSD_PAD_B, HSD_PAD_START, HSD_PAD_DPADUP, HSD_PAD_DPADLEFT, HSD_PAD_DPADRIGHT,
       HSD_PAD_DPADDOWN, HSD_PAD_Y, PLAYING_LINES = 3, PLAYING_LINE_SIZE = 80, PLAYING_FIT = 34, PROMPT_FIT = 34,
       SPINNER_TRANSITION_FRAMES = 15, FRAME_MAX = 30 };
const f32 PLAYING_SIZE = 0.35f, PROMPT_SIZE = 0.4f, PLAYING_Y = 172.0f, FOUND_NAME_X = 122.0f, PLAYING_NAME_X = 134.0f;
struct HSD_GObj {};
struct HSD_JObj {};
struct HSD_Text { std::string lines[24]; } text;
struct GXColor {} spinner_wait_color, spinner_done_color;
struct MuSlippiMenuState { int mode, is_winner, chose_stage; } state;
struct MuMatchState { int connection_state, local_ready; char opp_name[32], error[241]; };
struct SlpCss { void* mode; };
static struct {
  MuMatchState msrb;
  SlpCss* slpcss;
  HSD_Text* text;
  int spinner[3], frame_counter;
  u8 training_refusal_frames;
  char training_refusal[64];
  long long ranked_day_checked_at;
  char ranked_day_line[MU_RANKED_DAY_LINE_SIZE];
} dt;
HSD_JObj** single_menu;
int* ctrl_port;
int st_opp_picks = -1, chosen, *char_chosen = &chosen;
const char* spinner_str[] = {"wait1", "wait2"};
const char* spinner_done_str = "done";
long long now = 1713513540;
long long mu_ranked_day_wall_time() { return now; }
MuSlippiMenuState* mu_slippi_state() { return &state; }
int mu_online_p2p_menus() { return 0; }
int can_train;
int mu_training_queue_can_keep(int, int) { return can_train; }
int mu_slippi_chat_enabled() { return 1; }
int mu_slippi_ranked_available() { return 1; }
int mu_lobby_css_staged() { return 0; }
const char* mu_lobby_css_frame(int) { return nullptr; }
const char* content_line(int, int*) { return ""; }
const char* gmSquad_CssNotice() { return nullptr; }
void pick_preview_frame() {}
bool mu_host_button_label(...) { return false; }
void code_sjis18(u8*) {}
void playing_lines(...) {}
void lb_80011E24(...) {}
void HSD_JObjRemoveAnim(...) {}
void HSD_JObjAddAnim(...) {}
void HSD_JObjReqAnim(...) {}
void HSD_JObjAnim(...) {}
#define DP(p) (p)
void HSD_SisLib_803A746C(...) {}
void HSD_SisLib_803A7548(...) {}
void HSD_SisLib_803A74F0(...) {}
void HSD_SisLib_803A70A0(HSD_Text* text, int index, const char* fmt, ...) {
  char buf[128];
  va_list args;
  va_start(args, fmt);
  vsnprintf(buf, sizeof buf, fmt, args);
  va_end(args);
  text->lines[index] = buf;
}
"""
        self.compile_fixture("ranked-css-status", (shim / "mu_ranked_day.h").read_text() + stubs +
                             indices + production + r"""
int main() {
  assert(setenv("TZ", "JST-9", 1) == 0);
#ifdef _WIN32
  _tzset();
#else
  tzset();
#endif
  dt.text = &text;
  const auto& status = text.lines[ST_LINE3];
  auto show = [](int mode, int conn, int ready) {
    state.mode = mode;
    dt.msrb.connection_state = conn;
    dt.msrb.local_ready = ready;
    text_think(nullptr);
  };
  show(MU_SLP_MODE_RANKED, MU_SLP_MM_IDLE, 0);
  assert(text.lines[ST_LINE1] == "Select your character");
  assert(status == "Free Ranked Apr 19, 5:00 PM");
  assert(text.lines[ST_LINE3 + 1].empty());
  chosen = 1;
  show(MU_SLP_MODE_RANKED, MU_SLP_MM_IDLE, 0);
  assert(text.lines[ST_LINE1 + 2] == "Press START to search");
  assert(status == "Free Ranked Apr 19, 5:00 PM");
  show(MU_SLP_MODE_RANKED, MU_SLP_MM_IDLE, 1);
  assert(status == "Searching for opponent");
  for (int conn : {MU_SLP_MM_INITIALIZING, MU_SLP_MM_MATCHMAKING, MU_SLP_MM_OPPONENT_CONNECTING,
                   MU_SLP_MM_CONNECTION_SUCCESS, MU_SLP_MM_ERROR}) {
    show(MU_SLP_MODE_RANKED, conn, 0);
    assert(status.empty());
    show(MU_SLP_MODE_RANKED, conn, 1);
    if (conn == MU_SLP_MM_OPPONENT_CONNECTING) assert(status == "Connecting to opponent");
    else if (conn == MU_SLP_MM_CONNECTION_SUCCESS) assert(status == "Waiting on opponent");
    else if (conn == MU_SLP_MM_ERROR) assert(status.empty());
    else assert(status == "Searching for opponent");
  }
  show(MU_SLP_MODE_RANKED, MU_SLP_MM_IDLE, 0);
  assert(status == "Free Ranked Apr 19, 5:00 PM");
  now = 1713513600;
  show(MU_SLP_MODE_RANKED, MU_SLP_MM_IDLE, 0);
  assert(status == "Free Ranked now");
  for (int mode : {MU_SLP_MODE_UNRANKED, MU_SLP_MODE_DIRECT, MU_SLP_MODE_TEAMS, MU_SLP_MODE_PARTY}) {
    show(mode, MU_SLP_MM_IDLE, 0);
    assert(status.empty());
  }
  // Connected, Y is offered once this player has locked in, as it is during a search.
  const auto& prompt = text.lines[ST_PRESS_Z];
  for (can_train = 0; can_train < 2; ++can_train)
    for (int ready = 0; ready < 2; ++ready) {
      show(MU_SLP_MODE_DIRECT, MU_SLP_MM_CONNECTION_SUCCESS, ready);
      assert(prompt == (can_train && ready ? "Hold Z Disconnect   Y Training Mode" : "Hold Z to disconnect"));
    }
}
""")


if __name__ == "__main__":
    unittest.main()
