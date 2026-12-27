"""Small production-path fixtures for historical menu and diagnostics fixes."""
import argparse
import re
from pathlib import Path

from priority_regressions_test import Regressions
from online_menu_test import fixture
from source_test_helpers import body


class HistoryFixtures(Regressions):
    def legacy_mod_browser_refuses_install(self):
        # A cached card in the retired browser must never enqueue an unchecked install.
        source = self.read("port/runtime/host/mod_browser.cpp")
        toggle = re.search(r"constexpr bool kOldBrowserInstalls = .*?;", source)
        self.run("legacy-browser-refusal", r'''
#include <atomic>
#include <condition_variable>
#include <deque>
#include <map>
#include <mutex>
#include <string>
#include <vector>
namespace host { void log(const char*, ...) {} }
enum { kIdle, kQueued, kDownloading };
struct Card { std::vector<int> files; int state; std::string note; };
std::map<int, Card> g_mods{{17, {{4}, kIdle, "unchanged"}}};
std::mutex g_mutex;
std::condition_variable g_wake;
std::atomic<bool> g_blocked{false};
std::deque<int> g_download_jobs;
int worker_starts;
void start_worker_locked() { ++worker_starts; }
''' + (toggle[0] if toggle else "") + fixture.extract(source, "download") + r'''
int main() {
  assert(!download(17));
  assert(worker_starts == 0 && g_download_jobs.empty());
  assert(g_mods.at(17).state == kIdle && g_mods.at(17).note == "unchanged");
}
''')

    def training_queue_notice_baselines(self):
        # Training Mode's three search notice lines used to overlap above the drill timer.
        source = self.read("sourceport/game/shim/mu_training_queue.c")
        self.run("training-queue-baselines", r'''
#include <cstdio>
#include <cstring>
#include <string>
#include <vector>
struct Text {
  struct { float x, y; } font_size;
  int default_kerning, default_alignment;
  float pos_x, pos_y;
};
struct GXColor { int r, g, b, a; };
Text storage, *text;
char lines[3][96];
const int GM_MENU = 1, GM_EVENT = 2;
int gm_GetCurrentGameMode() { return GM_EVENT; }
int gm_GetCurrentSceneIndex() { return 1; }
int HSD_SisLib_804D1124[1];
void HSD_SisLib_803A62A0(int, const char*, const char*) { HSD_SisLib_804D1124[0] = 1; }
int HSD_SisLib_803A611C(int, void*, int, int, int, int, int, int) { return 3; }
Text* HSD_SisLib_803A6754(int, int canvas) { assert(canvas == 3); return &storage; }
std::vector<float> xs, ys;
void HSD_SisLib_803A6B98(Text* t, float x, float y, const char*) {
  assert(t == &storage);
  xs.push_back(x);
  ys.push_back(y);
}
void HSD_SisLib_803A74F0(Text*, int row, const GXColor*) { assert(row % 2 == 0); }
std::string shown[6];
int updates;
struct { int connected; } queue;
float chat_top;
void mu_slippi_training_chat_begin(int canvas, float, float y) { assert(canvas == 3); chat_top = y; }
void HSD_SisLib_803A70A0(Text*, int i, const char*, const char* text) {
  shown[i] = text;
  ++updates;
}
''' + fixture.extract(source, "set_lines") + r'''
int main() {
  set_lines("", "", "");
  assert(!text && ys.empty());
  set_lines("Searching", "Direct", "Press B to cancel");
  assert(text == &storage && storage.pos_x == 320 && storage.pos_y == 4);
  assert(storage.font_size.y == .40f);
  assert((xs == std::vector<float>{2, 0, 2, 0, 2, 0}));
  assert((ys == std::vector<float>{2, 0, 34, 32, 66, 64}));
  assert(shown[1] == "Searching" && shown[3] == "Direct" && shown[5] == "Press B to cancel");
  set_lines("Match found", "", "");
  assert(ys.size() == 6 && shown[1] == "Match found" && shown[3].empty() && shown[5].empty());
  assert(updates == 12 && chat_top == 0);
  // A drill with an opponent connected also has chat lines, under these and the timer.
  text = nullptr;
  queue.connected = 1;
  set_lines("Connected to Ben", "L+R+Z", "");
  assert(chat_top == 88);
}
''')

    def item_switch_uses_css_names(self):
        # Main-menu Item Switch used the wrong text archive, so its names overlapped the icons.
        source = self.read("sourceport/extern/melee/src/melee/mn/mnitemsw.c")
        declarations = re.search(r"enum \{ MNITEMSW_NAMES_FONT.*?static bool mnItemSw_names_loaded;",
                                 source, re.S)
        if declarations:
            loaders = declarations[0] + fixture.extract(source, "mnItemSw_OnMenuScene")
            loaders += fixture.extract(source, "mnItemSw_LoadNames")
        else:
            # The original menu had no scene or open callback for item names.
            loaders = "void mnItemSw_OnMenuScene(HSD_GObj*) {} void mnItemSw_LoadNames() {}"
        self.run("item-switch-css-font", r'''
#include <string>
#define MU_NATIVE 1
struct HSD_GObj {};
HSD_GObj menu, camera;
bool japanese;
bool lbLang_IsSavedLanguageJP() { return japanese; }
int canvas_calls, loads, update_font = -1, update_canvas = -1;
int mn_804D6BB5 = 3;
std::string file, symbol;
int HSD_SisLib_803A611C(int font, HSD_GObj* cam, int, int, int, int, int, int) {
  assert(cam == &camera && font == 4);
  return 11 + ++canvas_calls;
}
void HSD_SisLib_803A62A0(int font, const char* name, const char* sym) {
  assert(font == 4);
  ++loads;
  file = name;
  symbol = sym;
}
void update_item_switch(HSD_GObj* object, int font, int canvas, bool css) {
  assert(object == &menu && !css);
  update_font = font;
  update_canvas = canvas;
}
''' + loaders + fixture.extract(source, "fn_80234C24") + r'''
int main() {
  fn_80234C24(&menu);
  assert(update_font == 0 && update_canvas == 3);
  mnItemSw_OnMenuScene(&camera);
  mnItemSw_LoadNames();
  mnItemSw_LoadNames();
  fn_80234C24(&menu);
  assert(update_font == 4 && update_canvas == 12);
  assert(loads == 1 && file == "SdSlChr.usd" && symbol == "SIS_SelCharData");
  japanese = true;
  mnItemSw_OnMenuScene(&camera);
  mnItemSw_LoadNames();
  fn_80234C24(&menu);
  assert(loads == 2 && file == "SdSlChr.dat" && update_font == 4 && update_canvas == 13);
}
''')

    def ordinary_online_picks_stay_hidden(self):
        # Direct and Teams displayed an opponent's live pick and lock before the match.
        source = self.read("sourceport/game/shim/mu_slippi_css.c")
        names = re.search(r"static const char\* const pick_names\[\d+\].*?};", source, re.S)[0]
        production = names + fixture.extract(source, "pick_name")
        if re.search(r"static void pick_words\(", source):
            production += fixture.extract(source, "pick_words")
        production += fixture.extract(source, "playing_lines")
        self.run("css-hides-ordinary-picks", r'''
#include <cstdio>
#include <cstring>
using u8 = unsigned char;
enum { PLAYING_LINES = 3, PLAYING_LINE_SIZE = 96 };
struct MuOpponentPick { u8 valid, port, char_id, locked, squad_count, kinds[3]; };
struct MuMatchState { int local_index; char names[4][32]; MuOpponentPick opp_picks[3]; };
''' + production + r'''
int main() {
  MuMatchState state{};
  state.local_index = 1;
  strcpy(state.names[0], "Fixture Opponent");
  strcpy(state.names[1], "Fixture Local");
  state.opp_picks[0] = {1, 0, 2, 1, 0, {}};
  state.opp_picks[1] = {1, 2, 13, 1, 0, {}};
  char rows[PLAYING_LINES][PLAYING_LINE_SIZE];
  playing_lines(&state, 0, rows);
  assert(!rows[0][0] && !rows[1][0] && !rows[2][0]);
  playing_lines(&state, 1, rows);
  assert(strcmp(rows[0], "Fixture Opponent") == 0 && strcmp(rows[1], "P3") == 0 && !rows[2][0]);
  state.opp_picks[0].squad_count = 2;
  state.opp_picks[0].kinds[0] = 9;
  state.opp_picks[0].kinds[1] = 20;
  playing_lines(&state, 0, rows);
  assert(strcmp(rows[0], "Fox, Marth, Falco") == 0 && !rows[1][0]);
}
''')

    def hud_keeps_roster_snapshot(self):
        # Returning a per-frame copy created new strings for the same roster every frame.
        source = self.read("port/runtime/host/p2p_state.h")
        detail = source.split("namespace detail {", 1)[1].split("}  // namespace detail", 1)[0]
        self.run("hud-roster-shared", r'''
#include <array>
#include <memory>
#include <mutex>
#include <string>
bool in_match = true;
bool is_online_match() { return in_match; }
namespace detail {''' + detail + '}\n' + fixture.extract(source, "set_player_names") +
                 re.search(r"(?m)^inline (?:std::[^\n]+) player_names\(\) \{", source)[0] +
                 body(source, "player_names") + '}\n' + r'''
template<class T> bool same_roster(const T&, const T&) { return false; }
template<class T> bool same_roster(const std::shared_ptr<T>& a, const std::shared_ptr<T>& b) {
  return a && a == b;
}
template<class T> const auto& names(const T& copy) { return copy; }
template<class T> const auto& names(const std::shared_ptr<T>& snapshot) { return *snapshot; }
template<class T> bool empty_roster(const T& copy) { return copy[0].empty(); }
template<class T> bool empty_roster(const std::shared_ptr<T>& snapshot) { return !snapshot; }
int main() {
  set_player_names({"Fixture Alpha", "Fixture Bravo", "", ""});
  auto frame_a = player_names();
  auto frame_b = player_names();
  assert(same_roster(frame_a, frame_b));
  assert(names(frame_a)[0] == "Fixture Alpha" && names(frame_b)[1] == "Fixture Bravo");
  in_match = false;
  assert(empty_roster(player_names()));
  in_match = true;
  set_player_names({"Fixture Charlie", "", "Fixture Delta", ""});
  const auto rematch = player_names();
  assert(!same_roster(frame_a, rematch));
  assert(names(frame_a)[0] == "Fixture Alpha" && names(rematch)[2] == "Fixture Delta");
}
''')

    def ranked_setup_move_sound(self):
        # The setup selector played the move sound for presses that left the view unchanged.
        source = self.read("sourceport/game/shim/mu_ranked_setup.c")
        self.run("ranked-setup-move-sound", r'''
#include <cstring>
struct MuRankedSetupStep { unsigned player, type; int seconds; };
struct MuRankedSetupModel { unsigned local_player, step, status, frames; };
struct MuRankedSetupView { unsigned step, draft, dialog, cursor; };
enum { MU_SETUP_ACTIVE, MU_SETUP_DISCONNECTED, MU_SETUP_STAGE, MU_SETUP_STRIKE, MU_SETUP_B = 0x10 };
MuRankedSetupModel model{};
MuRankedSetupStep action{0, MU_SETUP_STAGE, 20};
MuRankedSetupView view{};
void* widgets = &view;
unsigned panic_step = 255, previous_status, triggered, repeating;
int moves, confirms;
const MuRankedSetupModel* mu_ranked_setup_model() { return &model; }
const MuRankedSetupStep* mu_ranked_setup_current(const MuRankedSetupModel*) { return &action; }
int gm_801677F0() { return 0; }
unsigned gm_GetButtonsTriggered(int) { return triggered; }
unsigned gm_801A36C0(int) { return repeating; }
unsigned mu_ranked_pad_buttons(unsigned word) { return word; }
void mu_ranked_view_sync(MuRankedSetupView*, const MuRankedSetupModel*) {}
int mu_ranked_view_input(MuRankedSetupView* v, const MuRankedSetupModel*, unsigned d, unsigned r) {
  if (r == 2) ++v->cursor;
  return d == 1;
}
bool mu_ranked_setup_submit(unsigned*, int) { return true; }
void mu_ranked_setup_set_draft(unsigned*) {}
void mu_ranked_setup_frame() {}
void disconnect_display(const MuRankedSetupModel*, unsigned) {}
void* mu_ranked_widgets_create(const MuRankedSetupModel*) { return widgets; }
void mu_ranked_widgets_keys(void*, int) {}
void mu_ranked_widgets_draw(void*, const MuRankedSetupModel*, const MuRankedSetupView*) {}
void OSReport(const char*, ...) {}
void lbAudioAx_80024030(int id) { moves += id == 2; confirms += id == 1; }
''' + fixture.extract(source, "mu_ranked_setup_think") + r'''
int main() {
  mu_ranked_setup_think();
  triggered = 4;
  mu_ranked_setup_think();
  assert(moves == 0 && confirms == 0);
  triggered = 0;
  repeating = 2;
  mu_ranked_setup_think();
  assert(moves == 1 && confirms == 0);
  repeating = 0;
  triggered = MU_SETUP_B;
  mu_ranked_setup_think();
  assert(moves == 2 && confirms == 0);
  triggered = 1;
  mu_ranked_setup_think();
  assert(moves == 2 && confirms == 1);
}
''')

    def ranked_setup_dome_loops(self):
        # The dome stopped moving at the end of its first animation cycle.
        source = self.read("sourceport/game/shim/mu_ranked_widgets.c")
        create = body(source, "mu_ranked_widgets_create")
        shared = fixture.extract(source, "dome") if "static void dome(" in source else ""
        start = create.index("dome(w," if shared else "part_init(w,&w->background")
        end = create.index("    for (i=0; i<2; ++i)", start)
        loop = fixture.extract(source, "loop_anim") if re.search(r"static void loop_anim\(", source) else ""
        self.run("ranked-dome-loop", r'''
struct HSD_AObj { unsigned flags, frame; };
struct Part { HSD_AObj* root; };
struct Widgets { Part background, panels; };
using MuRankedWidgets = Widgets;
enum { BG, PANELS, JOBJ_TYPE, ALL_TYPE_MASK, AOBJ_ARG_A, AOBJ_LOOP = 1 };
HSD_AObj background{}, panel{};
void part_init(Widgets*, Part* p, int kind, int) { p->root = kind == BG ? &background : &panel; }
void HSD_AObjSetFlags(HSD_AObj* a, unsigned flags) { a->flags |= flags; }
void HSD_ForeachAnim(HSD_AObj* a, int, int, void (*callback)(HSD_AObj*), int) { callback(a); }
''' + loop + shared + '''
void init(Widgets* w) {
''' + create[start:end] + r'''
}
int main() {
  Widgets widgets{};
  init(&widgets);
  assert((background.flags & AOBJ_LOOP) && !(panel.flags & AOBJ_LOOP));
}
''')

    def online_nameplate_fits_the_name(self):
        # Narrow and wide names used to get the same short plate and spill outside it.
        source = self.read("sourceport/game/shim/mu_slippi_splash.c")
        defs = "\n".join(re.findall(r"^#define (?:NAME_FONT|NAME_SCALE|NAME_BOX|PLATE_MARGIN|PLATE_WORLD).*",
                                   source, re.M))
        if defs:
            production = "\n" + defs + "\n" + fixture.extract(source, "name_units")
            production += fixture.extract(source, "plate_scale")
            production += "float width(HSD_Text* t) { return plate_scale(name_units(t)) * 5.55f; }\n"
        else:
            production = fixture.extract(source, "tag_width")
            production += "float width(HSD_Text* t) { return tag_width(t) * 0.0146f * 5.55f; }\n"
        self.run("online-nameplate-width", r'''
#include <cmath>
using s32 = int;
using u8 = unsigned char;
struct HSD_Text { u8* sis_buffer; int font_idx; };
struct TextGlyphMetrics { u8 left, right; };
TextGlyphMetrics HSD_SisLib_8040CB00[288];
const u8* empty_fonts[2];
const u8** HSD_SisLib_804D1124[1] = {empty_fonts};
#define DP(p) (p)
u8* fn_803A6FEC(u8* text, int, s32*) { return text; }
''' + production + r'''
int main() {
  HSD_SisLib_8040CB00[1] = {10, 11};
  HSD_SisLib_8040CB00[2] = {1, 2};
  u8 narrow[45]{}, wide[45]{};
  for (unsigned i = 14; i < 44; i += 2) {
    narrow[i] = wide[i] = 0x20;
    narrow[i + 1] = 1;
    wide[i + 1] = 2;
  }
  narrow[16] = wide[16] = 0x0F;
  HSD_Text label{narrow, 0};
  const float n = width(&label);
  label.sis_buffer = wide;
  const float w = width(&label);
  wide[16] = 0x20;
  const float long_width = width(&label);
  assert(std::fabs(n - (13 * .54f * .06f + .8f)) < .001f);
  assert(std::fabs(w - (31 * .54f * .06f + .8f)) < .001f && w > n);
  assert(std::fabs(long_width - 9.8f) < .001f && long_width < 14);
  wide[14] = 0x0F;
  assert(width(&label) == 0);
}
''')

    def slow_frame_reports_are_throttled(self):
        # Slow sim and D3D12 frames flooded the log and had no suppressed-frame count.
        sim = self.read("port/runtime/host/host.cpp")
        start = sim.index("      if (g_last_sim_ms > 20.0)" if "const bool slow =" not in sim
                          else "      const bool slow =")
        end = sim.index("      // MELEE_SIM_TIMES=", start)
        d3d = self.read("port/runtime/gx/gx_d3d12.cpp")
        self.run("slow-frame-report-interval", r'''
#include <algorithm>
#include <cstdarg>
#include <cstdint>
#include <cstdio>
#include <string>
#include <vector>
std::vector<std::string> messages;
void log(const char* format, ...) {
  char text[768];
  va_list args;
  va_start(args, format);
  vsnprintf(text, sizeof text, format, args);
  va_end(args);
  messages.emplace_back(text);
}
using ULONG64 = unsigned long long;
int GetCurrentThread() { return 0; }
void QueryThreadCycleTime(int, ULONG64*) {}
static uint64_t g_slow_sim_logs_suppressed, g_slow_frame_cycles;
static double tsc_seconds, g_next_slow_sim_log, g_last_sim_ms;
static std::vector<unsigned> g_slow_sim_frames;
enum { SIM_COST_COUNT = 1 };
const char* g_sim_cost_names[] = {"fixture"};
double g_sim_costs[1];
unsigned g_retraces;
struct CPU { uint32_t trace_pos, trace[64]; };
CPU* cpu;
const char* symbol_name(unsigned) { return ""; }
namespace perf { enum class Stage { Decode, Submit, Step, Wait }; }
struct Work { double get(perf::Stage) { return 0; } } work_frame;
void sim_report(double now, double duration) {
  g_last_sim_ms = duration;
  const uint32_t completed_frame = ++g_retraces;
''' + sim[start:end] + r'''
}
namespace host {
using ::log;
double now;
double now_seconds() { return now; }
}
struct Frame { uint64_t sequence = 0; };
struct D3D12Backend {
  bool in_match_ = true;
  unsigned slow_logged_ = 0;
  double next_slow_log_ = 0;
  uint64_t slow_logs_suppressed_ = 0;
  struct SlowFrameCost {
    unsigned textures, pso_queued, pso_built, gpu_waits, rollovers;
    double texture_bytes, create_ms, decode_ms, copy_ms, pso_build_ms, pso_wait_ms, gpu_wait_ms;
  } slow_{};
  void log_slow_frame(const Frame&, double);
};
''' + fixture.extract(d3d, "D3D12Backend::log_slow_frame") + r'''
int main() {
  sim_report(4, 21);
  sim_report(4.25, 40);
  sim_report(4.75, 70);
  sim_report(4.95, 19);
  assert(messages.size() == 1 && g_slow_sim_frames.size() == 3);
  sim_report(5, 22);
  assert(messages.size() == 2 && messages.back().find("2 slow frames suppressed") != std::string::npos);
  messages.clear();
  D3D12Backend backend;
  for (double now : {8.0, 8.25, 8.75}) {
    host::now = now;
    backend.log_slow_frame({}, 0.02);
  }
  assert(messages.size() == 1);
  host::now = 9;
  backend.log_slow_frame({}, 0.02);
  assert(messages.size() == 2 && messages.back().find("2 slow frames suppressed") != std::string::npos);
}
''')


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("case")
    parser.add_argument("--override", type=Path)
    args = parser.parse_args()
    getattr(HistoryFixtures(args.override), args.case)()
