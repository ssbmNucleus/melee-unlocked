"""Character select skin picks, labels, readiness, and Zelda/Sheik forms.
Direct and Teams use the one-player input path. Teams must route X/Y through the skin
ring because the retail costume change is locked. See docs/guide/areas/character-skins.md
for the scripted checks of the full screen."""
from pathlib import Path
import importlib.util
import re
import unittest

import online_menu_test as menu

ROOT = Path(__file__).resolve().parents[2]
SOURCE = ROOT / "sourceport/extern/melee/src/melee/mn/mncharsel.c"
spec = importlib.util.spec_from_file_location("fixture", ROOT / "tools/native_major_fixture.py")
fixture = importlib.util.module_from_spec(spec)
spec.loader.exec_module(fixture)

STUBS = r"""
#include <cstdio>
#include <cstdlib>
#define CHECK(x) do { if (!(x)) { std::fprintf(stderr, "line %d: %s\n", __LINE__, #x); std::abort(); } } while (0)
using u8 = unsigned char;
using s8 = signed char;
using s32 = int;
using u32 = unsigned;
enum { HSD_PAD_R = 0x20, HSD_PAD_L = 0x40, HSD_PAD_A = 0x100, HSD_PAD_X = 0x400, HSD_PAD_Y = 0x800,
       HSD_PAD_START = 0x1000, CSS_NONE = 26, MU_CSS_MAX_SKINS = 255 };
struct CSSDoor { u8 p_kind, sel_icon, costume; };
struct { CSSDoor doors[4]; } mnCharSel_803F0DFC;
struct { int char_kind; } icons[CSS_NONE];
struct CSSData { struct { struct { struct { u8 is_teams; } rules; struct { u8 color; } players[4]; } start; } vs; };
CSSData css_data;
CSSData* mnCharSel_804D6CB0 = &css_data;
u8 mnCharSel_804D6CF5;   // 1: the one-player layout (the online select), 4: the VS screen
struct MuDoorSlot { s8 ckind; u8 skin, costume; unsigned int generation; s8 sent_port, sent_ckind; u8 sent_skin; } mu_door_slot[4];
int online, teams_mode, local_ready, skinnable = 1, skin_count = 2;
int skin_made_for[3] = { -1, 0, 4 };   // skin 1 for costume 0, skin 2 for costume 4
int ring_calls, ring_teams, change_calls, change_door;
u32 change_input;
int mu_slippi_css_online(void) { return online; }
int mu_slippi_css_teams(void) { return online && teams_mode; }
int mu_slippi_css_local_ready(void) { return local_ready; }
static int mu_css_door_skinnable(int door) { return skinnable && mnCharSel_803F0DFC.doors[door].sel_icon < CSS_NONE; }
int mu_css_skins_count(int) { return skin_count; }
unsigned int mu_css_skins_read_generation(int) { return 0; }
int mu_css_skins_costume(int, int k) { return k >= 1 && k <= 2 ? skin_made_for[k] : -1; }
static int mu_css_form_kind(int door) { return icons[mnCharSel_803F0DFC.doors[door].sel_icon].char_kind; }
static int mu_css_skins_teams(void);
static u32 mu_skin_ready_input;
static int mu_css_skins_ring(int, u32) { ++ring_calls; ring_teams = mu_css_skins_teams(); return 1; }
// The retail change, which refuses everything in online Teams (mu_slippi_css_block_costume_change).
void mnCharSel_CostumeChange(int door, u32 input) { ++change_calls; change_door = door; change_input = input; }
"""

MAIN = r"""
static void screen(int layout, int is_online, int teams, int is_teams)
{
    mnCharSel_804D6CF5 = (u8) layout;
    online = is_online;
    teams_mode = teams;
    css_data.vs.start.rules.is_teams = (u8) is_teams;
    local_ready = 0;
    skin_count = 2;
    ring_calls = ring_teams = change_calls = 0;
    change_door = -1;
    change_input = 0;
    for (int i = 0; i < 4; i++) {
        mnCharSel_803F0DFC.doors[i] = CSSDoor{ 0, 2, 0 };
    }
    icons[2].char_kind = 2;
}

int main()
{
    // Online Teams select: Y and X step the skin ring as Teams; the retail change is never called.
    screen(1, 1, 1, 0);
    mu_css_one_player_costume_press(HSD_PAD_Y);
    CHECK(ring_calls == 1 && ring_teams == 1 && change_calls == 0);
    screen(1, 1, 1, 0);
    mu_css_one_player_costume_press(HSD_PAD_X);
    CHECK(ring_calls == 1 && ring_teams == 1 && change_calls == 0);
    // ... A, L, R or nothing pressed: nothing; locked in: nothing; a fighter without skins: nothing.
    const u32 others[] = { 0u, (u32) HSD_PAD_A, (u32) HSD_PAD_L, (u32) HSD_PAD_R };
    for (u32 other : others) {
        screen(1, 1, 1, 0);
        mu_css_one_player_costume_press(other);
        CHECK(ring_calls == 0 && change_calls == 0);
    }
    screen(1, 1, 1, 0);
    local_ready = 1;
    mu_css_one_player_costume_press(HSD_PAD_Y);
    CHECK(ring_calls == 0 && change_calls == 0);
    screen(1, 1, 1, 0);
    skin_count = 0;
    mu_css_one_player_costume_press(HSD_PAD_Y);
    CHECK(ring_calls == 0 && change_calls == 0);
    // A later game's select, rules.is_teams left at 1 by the stage pick: still the Teams ring.
    screen(1, 1, 1, 1);
    mu_css_one_player_costume_press(HSD_PAD_Y);
    CHECK(ring_calls == 1 && ring_teams == 1 && change_calls == 0);
    // Online Direct: the retail change of door 0 with the press as it came (it reaches the ring itself).
    screen(1, 1, 0, 0);
    mu_css_one_player_costume_press(HSD_PAD_Y);
    CHECK(change_calls == 1 && change_door == 0 && change_input == HSD_PAD_Y && ring_calls == 0);
    CHECK(mu_css_skins_teams() == 0);
    // An offline one-player select (Classic, Training ...): the retail change, as before.
    screen(1, 0, 0, 0);
    mu_css_one_player_costume_press(HSD_PAD_X);
    CHECK(change_calls == 1 && change_door == 0 && change_input == HSD_PAD_X && ring_calls == 0);
    CHECK(mu_css_skins_teams() == 0);

    // The VS screen's Teams press is unchanged: a skin made for the team's color goes through the
    // costume change, none: nothing.
    screen(4, 0, 0, 1);
    css_data.vs.start.players[1].color = 4;
    mu_css_skins_team_press(1, HSD_PAD_Y);
    CHECK(change_calls == 1 && ring_calls == 0 && mu_css_skins_teams() == 1);
    screen(4, 0, 0, 1);
    css_data.vs.start.players[1].color = 2;
    mu_css_skins_team_press(1, HSD_PAD_Y);
    CHECK(change_calls == 0 && ring_calls == 0);

    // The door keeps a skin made for another color on the online Teams select (worn in the team's
    // color), but not on the online Direct select, and never on another fighter.
    screen(1, 1, 1, 0);
    mnCharSel_803F0DFC.doors[0].costume = 4;   // the team's costume
    mu_door_slot[0].ckind = 2;
    mu_door_slot[0].skin = 1;
    mu_door_slot[0].costume = 0;               // skin 1 was made for costume 0
    CHECK(mu_css_door_skin(0) == 1);
    screen(1, 1, 0, 0);
    mnCharSel_803F0DFC.doors[0].costume = 4;
    CHECK(mu_css_door_skin(0) == 0);
    mnCharSel_803F0DFC.doors[0].costume = 0;
    CHECK(mu_css_door_skin(0) == 1);
    screen(1, 1, 1, 0);
    icons[2].char_kind = 5;
    CHECK(mu_css_door_skin(0) == 0);
    std::puts("css teams skins: ok");
    return 0;
}
"""


def function_body(source, name):
    """The text of function `name`'s definition in `source`, through its closing brace."""
    start = re.search(r"^void %s\(" % re.escape(name), source, re.M)
    assert start, name
    end = re.search(r"^}", source[start.start():], re.M)
    return source[start.start():start.start() + end.end()]


class CssTeamsSkinsTest(unittest.TestCase):
    def test_ready_waits_for_the_door(self):
        source = SOURCE.read_text(encoding="utf-8")
        press = source[source.index("static struct MuSkinPress"):source.index("static void mu_css_cancel_skin_press")]
        online_css = (ROOT / "sourceport/game/shim/mu_slippi_css.c").read_text(encoding="utf-8")
        online_inputs = "".join(
            fixture.extract(online_css, name) for name in ("mu_slippi_css_poll", "open_training", "mu_slippi_css_inputs"))
        production = "".join(fixture.extract(source, name) for name in (
            "mu_css_costume_port", "mu_css_skins_teams", "mu_css_door_skin", "mu_css_skins_ring",
            "mu_css_project_fix_color", "mu_css_random_color", "mu_css_door_slots_frame"))
        stubs = STUBS[:STUBS.index("static int mu_css_skins_teams(void);")] + r"""
#define OSReport(...) ((void)0)
static int worker_done, queued, host_skin, displayed_skin, cancels;
static int controller_port;
static unsigned int removed;
static int random_index;
int HSD_Randi(int choices) { CHECK(choices > 0); return random_index++ % choices; }
unsigned int mu_css_project_removed(int, int) { return removed; }
int mu_css_door_port(int door)
{
    if (mnCharSel_804D6CF5 != 1) return door;
    return door == 0 ? controller_port : (controller_port == 0);
}
int gm_GetNumCostumesForCKind(int) { return 5; }
int mu_css_skin_taken(int, int, int) { return 0; }
int isDuplicateCostume(int) { return 0; }
unsigned int mu_css_skins_generation(int) { return 0; }
static void mu_css_door_send(int) {}
static void mu_css_door_portrait(int door) { if (door == 0) displayed_skin = mu_door_slot[0].skin; }
void mnCharSel_8025DB34(u8) {}
void sfxMove() {}
#include <string>
static std::string label[4];
static int mu_skin_pack_frames[4];
static int squad_door = -1;
void mu_skin_label(int door, const char* name) { label[door] = name; }
const char* mu_css_skins_name(int, int skin) { return skin == 2 ? "Star Fox '64" : "Midnight"; }
bool mnCharSel_SquadDoorBusy(int door) { return door == squad_door; }
int mu_css_skins_cycle(int port, int, int, int mode, const unsigned char* candidates, int, int* selected)
{
    CHECK(port == 0 && mode == online);
    if (!queued || !worker_done) {
        queued = 1;
        return 2;
    }
    host_skin = *selected = candidates[0];
    queued = 0;
    return 1;
}
void mu_css_skins_cancel_cycle(int port, int mode)
{
    CHECK(port == 0 && mode == online && queued);
    ++cancels;
    queued = 0;
}
"""
        ready = fixture.extract(source, "mu_css_cancel_skin_press") + fixture.extract(source, "mu_css_skins_ready")
        online_stubs = r"""
static unsigned mu_rotation_round;
int mu_rotation_connected() { return 1; }
enum { MU_SLP_MM_IDLE, MU_SLP_MM_INITIALIZING, MU_SLP_MM_MATCHMAKING, MU_SLP_MM_OPPONENT_CONNECTING,
       MU_SLP_MM_ERROR, MU_SLP_MM_CONNECTION_SUCCESS };
enum { MU_SLP_MODE_RANKED, MU_SLP_MODE_UNRANKED, MU_SLP_MODE_PARTY, MU_SLP_MODE_DIRECT, MU_SLP_MODE_TEAMS };
enum { MU_SLP_WINNER_NULL, MU_SLP_WINNER_LOST, MU_SLP_WINNER_WON, MU_SLP_CB_SSS_LOCK_IN,
       SB_RAND, SB_NOTSEL, HSD_PAD_B = 0x200, HSD_PAD_Z = 0x10, HOLD_DELAY = 48,
       MU_CMD_CLEANUP_CONNECTION };
struct MuMatchState { u8 local_ready, remote_ready, connection_state, local_index; const char* opp_name; u8 raw[2]; } polled;
u8 muw_match_state_rx_chat_id(const u8* raw) { return raw[0]; }
void muw_match_state_rx_set_chat_id(u8* raw, int id) { raw[0] = (u8) id; }
void muw_match_state_rx_set_chat_player_index(u8* raw, int port) { raw[1] = (u8) port; }
struct MuSlippiMenuState { int is_winner, chose_stage, mode, callback; };
static struct {
    MuMatchState msrb;
    u8 prev_lock_in, prev_connected, chat_window_opened;
    u8 training_refusal_frames;
    char training_refusal[64];
    int z_hold_timer, unread_chat, unread_chat_player;
} dt;
static MuSlippiMenuState slippi;
static CSSData** css_ptr = &mnCharSel_804D6CB0;
static u8 chosen = 1, port = 0, scene = 0;
static u8* char_chosen = &chosen;
static u8* ctrl_port = &port;
static u8* scene_request = &scene;
MuSlippiMenuState* mu_slippi_state() { return &slippi; }
void lbAudioAx_80024030(int) {}
int mu_online_p2p_menus() { return 0; }
int gm_801A4BB8() { return 1; }
int mu_lobby_css_search() { return 0; }
static int trainings, disconnects, options_open;
static u32 held_buttons;
void mu_slippi_load_match_state(void*) {}
const MuMatchState* mu_slippi_match_state() { return &polled; }
int mu_training_queue_can_keep(int, int connection) { return connection == MU_SLP_MM_CONNECTION_SUCCESS; }
int mu_training_queue_keep(int, const char* opponent, char*, unsigned) { CHECK(opponent); ++trainings; return 1; }
u32 mu_training_queue_new_holds(u32 held) { return held; }
void load_code_entry() {}
void lock_in_and_search(int) {}
void mu_lobby_css_cancel() {}
void mu_slippi_cleanup_connections() {}
int mu_online_options_busy() { return options_open; }
void mu_online_options_leave() {}
u32 gm_GetButtonsPressed(u8) { return held_buttons; }
void mu_slippi_cmd(int command, u8*, int, void*, int, void*) { disconnects += command == MU_CMD_CLEANUP_CONNECTION; }
int mu_slippi_ranked_available() { return 1; }
const char* gmSquad_CssNotice() { return nullptr; }
int gmSquad_CssPickCount() { return -1; }
int mu_slippi_sss_latest_stage() { return 0; }
void tx_lock_in(int) { CHECK(host_skin == displayed_skin); dt.msrb.local_ready = 1; }
"""
        offline_inputs = function_body(source, "fn_80262F44")
        self.assertIn("mu_css_skins_ready(trigger & ready_buttons", offline_inputs)
        self.assertIn("mu_slippi_css_inputs(trigger)", offline_inputs)
        menu.OnlineMenuTest().compile_fixture("css-skin-ready",
            stubs + press + ready + production + online_stubs + online_inputs + r"""
static u32 advance(u32 trigger)
{
    if (!online) return mu_css_skins_ready(trigger, 1);
    const int was_ready = dt.msrb.local_ready;
    mu_slippi_css_inputs(trigger);
    return !was_ready && dt.msrb.local_ready ? HSD_PAD_START : 0;
}

static void reset(int mode)
{
    online = mode;
    removed = 0;
    mnCharSel_804D6CF5 = (u8) (online ? 1 : 4);
    controller_port = 0;
    worker_done = queued = host_skin = displayed_skin = cancels = 0;
    mu_skin_ready_input = 0;
    dt.msrb = {0, 0, MU_SLP_MM_CONNECTION_SUCCESS, 0};
    slippi = {MU_SLP_WINNER_WON, 0, MU_SLP_MODE_DIRECT, 0};
    mu_door_slot[0] = {};
    mnCharSel_803F0DFC.doors[0] = {0, 2, 0};
    for (int door = 1; door < 4; ++door) mnCharSel_803F0DFC.doors[door].sel_icon = CSS_NONE;
    icons[2].char_kind = 2;
}

// Frames of the connected select screen, in the order its procs run. mnCharSel_CostumeChange ignores X and Y
// once locked in.
static void hold(u32 buttons, int frames)
{
    u32 pressed = buttons & ~held_buttons;
    polled = dt.msrb;
    held_buttons = buttons;
    for (; frames > 0; --frames, pressed = 0) {
        mu_slippi_css_poll();
        if ((pressed & (HSD_PAD_X | HSD_PAD_Y)) && !dt.msrb.local_ready) mu_css_skins_ring(0, pressed);
        mu_slippi_css_inputs(pressed);
        mu_css_door_slots_frame();
    }
}

static void train_once_locked_in()
{
    CSSDoor& door = mnCharSel_803F0DFC.doors[0];
    reset(1);
    skin_count = 2;
    dt = {};
    dt.msrb = {0, 0, MU_SLP_MM_CONNECTION_SUCCESS, 0, "Ben"};
    worker_done = 1;
    // A chat message read on the way in reaches the first poll, once.
    dt.unread_chat = 0x88;
    dt.unread_chat_player = 1;
    hold(0, 1);
    CHECK(dt.msrb.raw[0] == 0x88 && dt.msrb.raw[1] == 1);
    dt.msrb.raw[0] = 0;
    hold(0, 1);
    CHECK(dt.msrb.raw[0] == 0);
    // Before locking in, Y only steps the costume, once a press however long it is held: from the first
    // color back to the last skin, made for costume 4.
    hold(HSD_PAD_Y, 6);
    hold(0, 60);
    CHECK(trainings == 0 && mu_css_door_skin(0) == 2 && door.costume == 4);
    hold(HSD_PAD_Y, 200);
    CHECK(trainings == 0 && mu_css_door_skin(0) == 1 && door.costume == 0);
    // Locking in with Y still down opens nothing. The next press opens Training once.
    dt.msrb.local_ready = 1;
    hold(HSD_PAD_Y, 100);
    CHECK(trainings == 0);
    hold(0, 1);
    hold(HSD_PAD_Y, 100);
    CHECK(trainings == 1 && mu_css_door_skin(0) == 1 && door.costume == 0);
    // Not once both are ready, in chat or in Options, or with Z down, which still disconnects.
    for (int blocked = 0; blocked < 4; ++blocked) {
        hold(0, 1);
        dt.msrb.remote_ready = blocked == 0;
        dt.chat_window_opened = blocked == 1;
        options_open = blocked == 2;
        hold(HSD_PAD_Y | (blocked == 3 ? HSD_PAD_Z : 0), 49);
        CHECK(trainings == 1 && disconnects == (blocked == 3));
    }
    hold(0, 1);
}

static int select_and_ready(bool fast)
{
    // Same X/Y and Start inputs. Only the worker's completion frame differs.
    CHECK(mu_css_skins_ring(0, HSD_PAD_Y) && host_skin == 0);
    worker_done = fast;
    mu_css_door_slots_frame();
    u32 start = advance(HSD_PAD_START);
    if (!fast) {
        CHECK(start == 0 && displayed_skin == 0 && host_skin == 0 && label[0].empty());
        for (int frame = 0; frame < 5; ++frame) {
            mu_css_door_slots_frame();
            CHECK(advance(0) == 0);
        }
        worker_done = 1;
        mu_css_door_slots_frame();
        start = advance(0);
    }
    CHECK(start == HSD_PAD_START && host_skin == displayed_skin && cancels == 0);
    CHECK(label[0] == "Star Fox '64");
    CHECK(advance(0) == 0);
    return host_skin;
}

int main()
{
    for (int mode = 0; mode < 2; ++mode) {
        reset(mode);
        const int fast = select_and_ready(true);
        reset(mode);
        CHECK(select_and_ready(false) == fast && fast == 2);

        // Hold another pick through the whole Ready window, then finish too late.
        worker_done = 0;
        dt.msrb.local_ready = 0;
        CHECK(mu_css_skins_ring(0, HSD_PAD_Y));
        CHECK(advance(HSD_PAD_START) == 0);
        for (int frame = 0; frame < 119; ++frame) {
            mu_css_door_slots_frame();
            CHECK(advance(0) == 0);
        }
        worker_done = 1;
        CHECK(advance(0) == HSD_PAD_START && cancels == 1);
        mu_css_door_slots_frame();
        CHECK(!queued && host_skin == fast && displayed_skin == fast);
        CHECK(label[0] == "Star Fox '64"); // still selected after the Ready timeout
        squad_door = 0;
        mu_css_door_slots_frame();
        CHECK(label[0].empty());
        squad_door = -1;
        mu_css_door_slots_frame();
        CHECK(label[0] == "Star Fox '64");
        CHECK(mu_css_skins_ring(0, HSD_PAD_X)); // back to retail
        mu_css_door_slots_frame();
        CHECK(!displayed_skin && label[0].empty());
    }
    // A one-player match uses slots 0 and 1 even from controller port 3.
    reset(0);
    mnCharSel_804D6CF5 = 1;
    controller_port = 2;
    CHECK(mu_css_costume_port(1) == 1 && select_and_ready(false) == 2);

    reset(1);
    controller_port = 2;
    CHECK(mu_css_costume_port(0) == 2);

    reset(0);
    skin_count = 0;
    removed = 0b01011; // only retail slots 2 and 4 are available
    mu_css_door_slots_frame();
    CHECK(mnCharSel_803F0DFC.doors[0].costume == 2);
    CHECK(mu_css_skins_ring(0, HSD_PAD_X) && mnCharSel_803F0DFC.doors[0].costume == 4);
    CHECK(mu_css_skins_ring(0, HSD_PAD_Y) && mnCharSel_803F0DFC.doors[0].costume == 2);
    CHECK(mu_css_skins_ring(0, HSD_PAD_Y) && mnCharSel_803F0DFC.doors[0].costume == 4);
    random_index = 0;
    CHECK(mu_css_random_color(2, -1) == 2 && mu_css_random_color(2, -1) == 4);
    css_data.vs.start.rules.is_teams = 1;
    mnCharSel_803F0DFC.doors[0].costume = 1;
    mu_css_door_slots_frame();
    CHECK(mnCharSel_803F0DFC.doors[0].costume == 1);
    random_index = 0;
    CHECK(mu_css_random_color(2, -1) == 0 && mu_css_random_color(2, -1) == 1);
    train_once_locked_in();
    std::puts("css skin ready: fast and held workers agree offline and online; timeout keeps the previous pick");
}
""")

    def test_paging_and_stale_requests(self):
        shim = (ROOT / "sourceport/game/shim/mu_css_skins.c").read_text(encoding="utf-8")
        # Compile the actual command code, omitting only the unrelated game HUD rendering.
        commands = (ROOT / "port/runtime/abi/mu_css_skin_slots.h").read_text(encoding="utf-8")
        css = shim[shim.index("int mu_online_abi_command"):shim.index("/* ---- the stock icon")]
        menu.OnlineMenuTest().compile_fixture("css-skin-pages", r"""
#include <cassert>
#include <cstdio>
#include <cstring>
#include <mu_wire.gen.h>
#define OSReport(...) ((void)0)
""" + commands + css + r"""
static int total, generation, pages, change_during_page, change_during_picture, removed_mask, replacement, pending;
int mu_online_abi_command(unsigned int command, const unsigned char* p, unsigned int n,
                          unsigned char* response, unsigned int capacity, unsigned int* size)
{
    assert(command == MU_CMD_MOD_BROWSER && capacity >= 4096);
    *size = 1;
    response[0] = 1;
    if (p[0] == SUB_LIST) {
        if (n == 4) {
            response[1] = (unsigned char) removed_mask;
            *size = 2;
            return 0;
        }
        int start = n == 3 ? p[2] : 0;
        ++pages;
        if (start && change_during_page) {
            ++generation;
            change_during_page = 0;
        }
        response[1] = (unsigned char) total;
        std::memset(response + 2, 0, 3);
        response[5] = (unsigned char) generation;
        *size = MU_CSS_SKIN_LIST_HEAD;
        for (int i = start; i < total && i - start < MU_CSS_SKIN_LIST_PAGE; ++i) {
            auto* row = response + *size;
            row[0] = (unsigned char)(i % 4);
            row[1] = 1 | (replacement && i == 0 ? MU_CSS_SKIN_REPLACEMENT : 0);
            std::snprintf((char*) row + 2, MU_CSS_SKIN_NAME, "Skin %d", i + 1);
            *size += MU_CSS_SKIN_LIST_ENTRY;
        }
    } else if (p[0] == SUB_PICK && n != 2) {
        assert(n == 9);
        response[0] = p[8] == generation ? 1 : 2;
    } else if (p[0] == SUB_PICTURE) {
        assert(n == 11);
        const bool retail = p[3] == 3;
        if (retail) {
            assert(p[1] == 19 && p[2] < 5 && p[4] == 0 && p[5] == 0 && p[6] == 0 && p[7] == 0);
        }
        if (pending) {
            response[0] = 3;
        } else if (!retail && p[7] != generation) {
            response[0] = 2;
        } else {
            const unsigned int offset = (unsigned int)p[8] << 16 | (unsigned int)p[9] << 8 | p[10];
            const unsigned int remaining = PORTRAIT_BYTES - offset;
            const unsigned int part = remaining > 3840 ? 3840 : remaining;
            const unsigned char head[] = {1, 0, 136, 0, 188, PORTRAIT_BYTES >> 16,
                                          (PORTRAIT_BYTES >> 8) & 255, PORTRAIT_BYTES & 255};
            std::memcpy(response, head, sizeof head);
            std::memset(response + sizeof head, retail ? 0xA0 + p[2] : generation, part);
            *size = sizeof head + part;
            if (change_during_picture) {
                ++generation;
                change_during_picture = 0;
            }
        }
    }
    return 0;
}

int main()
{
    removed_mask = 0xFF;
    assert(mu_css_project_removed(8, 5) == 0x1E); // Always keep Default if every slot was removed.
    assert(mu_css_project_removed(26, 5) == 0);
    mu_css_skins_screen();
    removed_mask = 8;
    assert(mu_css_project_removed(8, 5) == 8);
    total = 2;
    replacement = 1;
    generation = 1;
    assert(mu_css_skins_costume(8, 1) == -1 && mu_css_skins_costume(8, 2) == 1);
    pending = 1;
    assert(!mu_css_project_portrait(8, 0));
    pending = 0;
    assert(mu_css_project_portrait(8, 0) && !mu_css_project_portrait(8, 1));
    replacement = 0;
    const int counts[] = {0, 128, 129, 255};
    for (int count : counts) {
        total = count;
        ++generation;
        pages = 0;
        mu_css_skins_screen();
        assert(mu_css_skins_count(8) == count);
        assert(pages == (count > 128 ? 2 : 1));
        if (count) {
            char name[16];
            std::snprintf(name, sizeof name, "Skin %d", count);
            assert(std::strcmp(mu_css_skins_name(8, count), name) == 0);
            assert(mu_css_skins_costume(8, count) == (count - 1) % 4);
        }
    }
    mu_css_skins_screen();
    change_during_page = 1;
    assert(mu_css_skins_count(8) == 0);
    assert(mu_css_skins_count(8) == 255);
    ++generation;
    assert(mu_css_skins_pick(0, 8, 255, 1) == -1);
    assert(mu_css_skins_count(8) == 255);
    assert(mu_css_skins_pick(0, 8, 255, 1) == 1);
    change_during_picture = 1;
    assert(mu_css_skins_portrait(8, 255) == nullptr);
    const auto* pixels = (const unsigned char*) mu_css_skins_portrait(8, 255);
    assert(pixels && pixels[0] == generation && pixels[PORTRAIT_BYTES - 1] == generation);
    const int pages_before_retail = pages;
    for (int color = 0; color < 5; ++color) {
        const auto* retail = (const unsigned char*) mu_css_sheik_portrait(color);
        assert(retail && retail[0] == 0xA0 + color && retail[PORTRAIT_BYTES - 1] == 0xA0 + color);
    }
    assert(mu_css_sheik_portrait(-1) == nullptr && mu_css_sheik_portrait(5) == nullptr);
    assert(pages == pages_before_retail);
    std::puts("css skin paging and generation: ok");
}
""", "-I", str(ROOT / "port/runtime/abi"))

    def test_shared_selector_and_online_input(self):
        """The actual model setup, alpha traversal and online update, without a network or renderer."""
        selector = (ROOT / "sourceport/game/shim/mu_css_selector.c").read_text()
        chat = (ROOT / "sourceport/game/shim/mu_slippi_chat.c").read_text()
        production = "".join(fixture.extract(selector, name) for name in (
            "set_all_alpha", "mu_css_selector_create", "mu_css_selector_visible",
            "mu_css_selector_alphas", "mu_css_selector_hit"))
        production += "".join(fixture.extract(chat, name) for name in (
            "init_sheik_selector", "update_sheik_selector"))
        stubs = r"""
#include <cassert>
#include <cstddef>
#include <vector>
using f32 = float; using u8 = unsigned char; using u32 = unsigned;
enum { CKIND_ZELDA=18, CKIND_SHEIK=19, HSD_PAD_A=256 };
struct Material { f32 alpha; } zm, sm, frame;
struct MObj { Material* mat; } zmo{&zm}, smo{&sm}, fmo{&frame};
struct HSD_DObj { HSD_DObj* next; MObj* mobj; } zd{nullptr,&zmo}, sd{nullptr,&smo}, fd{nullptr,&fmo};
struct HSD_JObj {
    HSD_JObj *child, *next;
    struct { HSD_DObj* dobj; } u;
    struct { f32 x,y,z; } translate;
} sj{nullptr,nullptr,{&sd}}, zj{nullptr,&sj,{&zd}}, root{&zj,nullptr,{&fd}};
struct HSD_Joint {} desc;
struct SlpCss { HSD_Joint* sheik_selector; } css{&desc};
struct HSD_GObj {} object;
int creates=0, loads=0, removed=0, draws=0;
HSD_JObj* selector_jobj;
u8 selector_in_name_entry;
unsigned request=0, down=0;
u8 selected=18, reply[2]{};
f32 hand_x, hand_y;
std::vector<int> picks;
#define DP(x) (x)
#define DISC_NULL(x) ((x)==nullptr)
HSD_JObj* HSD_JObjLoadJoint(HSD_Joint* j) { assert(j==&desc); ++loads; return &root; }
void HSD_JObjRemoveAll(HSD_JObj*) { ++removed; }
HSD_GObj* GObj_Create(int a,int b,int c) { assert(a==4 && b==5 && c==0x80); ++creates; return &object; }
void HSD_JObjSetMtxDirtySub(HSD_JObj*) {}
void HSD_GObjObject_80390A70(HSD_GObj* g,int kind,HSD_JObj* j) { assert(g==&object && kind==4 && j==&root); }
void HSD_GObj_JObjCallback() {}
void GObj_SetupGXLink(HSD_GObj*,void(*)(),int link,int priority) { assert(link==1 && priority==0x81); ++draws; }
SlpCss* slpcss() { return &css; }
int mu_slippi_css_scene_request() { return request; }
u8 selected_char() { return selected; }
u8* msrb() { return reply; }
int mu_slippi_css_port() { return 2; }
u32 fn_8018F640(int port) { assert(port==2); return down; }
void mu_css_sheik_cursor(f32* x, f32* y) { *x=hand_x; *y=hand_y; }
void mu_css_sheik_set_char(u8 kind) { selected=kind; picks.push_back(kind); }
"""
        main = r"""
int main() {
    assert(!mu_css_selector_create(nullptr,0) && !creates);
    css.sheik_selector=nullptr;
    assert(!mu_css_selector_create(&css,0) && !creates);
    css.sheik_selector=&desc;
    assert(mu_css_selector_create(&css,-15)==&root);
    assert(root.translate.x==-23 && root.translate.y==-22.5f && draws==1);
    // Each shifted target has the exact original bounds, including both at the shared edge.
    for (f32 shift : {-15.f,0.f,15.f,30.f}) {
        assert(mu_css_selector_hit(-16.5f+shift,-22.75f,shift)==1);
        assert(mu_css_selector_hit(-13+shift,-19.75f,shift)==3);
        assert(mu_css_selector_hit(-9.5f+shift,-21,shift)==2);
        assert(!mu_css_selector_hit(-16.51f+shift,-21,shift));
        assert(!mu_css_selector_hit(-9.49f+shift,-21,shift));
        assert(!mu_css_selector_hit(-13+shift,-22.76f,shift));
        assert(!mu_css_selector_hit(-13+shift,-19.74f,shift));
    }
    init_sheik_selector();
    assert(root.translate.x==-8 && !selector_in_name_entry);
    hand_x=-11; hand_y=-21;
    update_sheik_selector();
    assert(zm.alpha==1 && sm.alpha==.75f && frame.alpha==1 && picks.empty());
    down=HSD_PAD_A; update_sheik_selector();
    assert(selected==19 && picks.size()==1 && zm.alpha==.4f && sm.alpha==1);
    hand_x=-15; reply[1]=1; update_sheik_selector(); // locked: no input or hover
    assert(picks.size()==1 && selected==19 && zm.alpha==.4f);
    reply[1]=0; selected=2; update_sheik_selector();
    assert(zm.alpha==0 && sm.alpha==0 && frame.alpha==0 && picks.size()==1);
    selected=18; hand_x=-13; update_sheik_selector();
    assert(picks.size()==3 && picks[1]==18 && picks[2]==19 && sm.alpha==1);
    request=1; update_sheik_selector(); assert(picks.size()==3);
    request=0; down=0; int before=creates; update_sheik_selector();
    assert(creates==before+1); // name-entry return recreates the scene-owned model
}
"""
        menu.OnlineMenuTest().compile_fixture("css-selector-online", stubs + production + main)

    def test_offline_selector_owns_its_hand(self):
        source = (ROOT / "sourceport/game/include/mu_css_form.inc").read_text()
        selector = (ROOT / "sourceport/game/shim/mu_css_selector.c").read_text()
        production = fixture.extract(selector, "mu_css_selector_hit")
        production += "".join(fixture.extract(source, name) for name in (
            "mu_css_form_hits", "mu_css_form_hand"))
        stubs = r"""
#include <cassert>
#include <cstddef>
using f32=float; using u32=unsigned;
enum { HSD_PAD_A=256, Gm_PKind_Cpu=1 };
struct CSSCursorData { int x4,x5,x8; f32 xC,x10; };
struct { struct { int p_kind; } doors[4]; } mnCharSel_803F0DFC;
struct Tag { int state; } tag;
struct TagBox { Tag* data; } mnCharSel_803F0E8C[4] = {{&tag}, {&tag}, {&tag}, {&tag}};
struct { int enabled; void* selector[4]; f32 x_shift[4],y_shift; } mu_form;
int mnCharSel_804D6CF6=0, busy=-1, invisible=-1, changed=-1, form=-1, codes=0;
int mu_cpu_ai_hand_busy(int door) { return door==busy; }
bool mnCharSel_SquadHandBusy(int) { return false; }
int mu_css_codes_over_button(float,float) { return codes; }
int mu_css_form_visible(int door) { return door!=invisible; }
void mu_css_form_select(int door,int pick) { changed=door; form=pick; }
"""
        main = r"""
int main() {
    mu_form.enabled=1;
    mu_form.y_shift=19.0f;
    for(int i=0;i<4;i++) { mu_form.selector[i]=&mu_form; mu_form.x_shift[i]=15.f*(i-1); }
    CSSCursorData p1{0,0,0,-26,-2}, p2{1,0,0,-26,-2};
    assert(mu_css_form_hand(&p1,HSD_PAD_A) && changed==0 && form==1);
    changed=-1;
    assert(!mu_css_form_hand(&p2,HSD_PAD_A) && changed==-1); // P2 cannot use P1's selector
    mnCharSel_803F0DFC.doors[0].p_kind=Gm_PKind_Cpu;
    assert(mu_css_form_hand(&p2,HSD_PAD_A) && changed==0 && form==1);
    mnCharSel_803F0DFC.doors[0].p_kind=0;
    p2.xC=-15;
    assert(mu_css_form_hand(&p2,HSD_PAD_A) && changed==1 && form==0);
    mnCharSel_804D6CF6=1; assert(!mu_css_form_hand(&p2,HSD_PAD_A)); mnCharSel_804D6CF6=0;
    p2.x5=1; assert(!mu_css_form_hand(&p2,HSD_PAD_A)); p2.x5=0;
    busy=1; assert(!mu_css_form_hand(&p2,HSD_PAD_A)); busy=-1;
    invisible=1; assert(!mu_css_form_hand(&p2,HSD_PAD_A)); invisible=-1;
    codes=1; assert(!mu_css_form_hand(&p2,HSD_PAD_A)); codes=0;
    assert(!mu_css_form_hand(&p2,0) && p2.x8==1);
    mu_form.selector[1]=nullptr; assert(!mu_css_form_hand(&p2,HSD_PAD_A));
    mu_form.enabled=0; assert(!mu_css_form_hand(&p1,HSD_PAD_A));
}
"""
        menu.OnlineMenuTest().compile_fixture("css-selector-offline", stubs + production + main)

    def test_unit_one_player_press_and_teams_ring(self):
        """Unit test of the press routing and the ring's Teams test (stubs; not the select screen)."""
        source = SOURCE.read_text(encoding="utf-8")
        production = "".join(fixture.extract(source, name) for name in (
            "mu_css_skins_teams", "mu_css_door_skin", "mu_css_skins_team_press",
            "mu_css_one_player_costume_press"))
        menu.OnlineMenuTest().compile_fixture("css-teams-skins", STUBS + production + MAIN)

    def test_offline_form_scope_and_ports(self):
        source = (ROOT / "sourceport/game/include/mu_css_form.inc").read_text(encoding="utf-8")
        production = "".join(fixture.extract(source, name) for name in (
            "mu_css_form_offline", "mu_css_form_kind", "mu_css_start_sheik"))
        stubs = r"""
#include <cassert>
enum { CKind_Zelda = 18, CKind_Seak = 19, CSS_NONE = 26, MU_OPTION_VANILLA = 1 };
struct CSSDoor { int sel_icon; };
struct { CSSDoor doors[4]; } mnCharSel_803F0DFC;
struct { int char_kind; } icons[CSS_NONE];
struct { int enabled, mode, sheik[4], launch[4]; } mu_form;
int flags, replay, active, pending, slippi, mode = 2;
int mu_game_options() { return flags; }
int mu_replay_on() { return replay; }
int mu_online_active() { return active; }
int mu_online_pending() { return pending; }
int mu_slippi_in_online_mode() { return slippi; }
int mu_css_door_port(int door) { return door; }
int gm_GetCurrentGameMode() { return mode; }
int mnCharSel_SquadDrawingKind(int) { return -1; }
"""
        main = r"""
int main() {
    mu_form.enabled = 1; mu_form.mode = mode;
    icons[0].char_kind = CKind_Zelda;
    mu_form.sheik[0] = mu_form.launch[0] = 1;
    assert(mu_css_form_kind(0) == CKind_Seak && mu_css_form_kind(1) == CKind_Zelda);
    assert(mu_css_start_sheik(0, CKind_Zelda) && !mu_css_start_sheik(1, CKind_Zelda));
    assert(!mu_css_start_sheik(-1, CKind_Zelda) && !mu_css_start_sheik(4, CKind_Zelda));
    assert(!mu_css_start_sheik(0, 2));
    ++mode; assert(!mu_css_start_sheik(0, CKind_Zelda)); --mode;
    int* gates[] = { &flags, &replay, &active, &pending, &slippi };
    for (int* gate : gates) {
        *gate = 1;
        assert(!mu_css_form_offline() && !mu_css_start_sheik(0, CKind_Zelda));
        mu_form.enabled = mu_css_form_offline();
        assert(mu_css_form_kind(0) == CKind_Zelda);
        icons[0].char_kind = CKind_Seak;
        assert(mu_css_form_kind(0) == CKind_Seak); // online's own Sheik icon stays untouched
        icons[0].char_kind = CKind_Zelda;
        *gate = 0;
    }
    assert(mu_css_form_offline());
}
"""
        menu.OnlineMenuTest().compile_fixture("css-offline-form", stubs + production + main)

    def test_routing_cursor_think_one_player_branch(self):
        """The select screen's one-player branch is where the online select's X / Y arrive."""
        source = SOURCE.read_text(encoding="utf-8")
        think = function_body(source, "mnCharSel_CursorThink")
        self.assertRegex(
            think,
            r"if \(mnCharSel_804D6CF5 == 1\) \{\s+"
            r"if \(mnCharSel_804A0BD0\[cursor->x4\]->x5 == 0\) \{\s+"
            r"#ifdef MU_NATIVE\s+mu_css_one_player_costume_press\(trigger\);\s+"
            r"#else\s+mnCharSel_CostumeChange\(0, trigger\);\s+#endif\s+\}")
        # Under MU_NATIVE no other path of the select screen sends door 0's press to the retail change.
        native = re.sub(r"#else\s+mnCharSel_CostumeChange\(0, trigger\);\s+#endif", "#endif", think)
        self.assertNotIn("mnCharSel_CostumeChange(0, trigger)", native)
        # Called from there only, and every Teams test of the skin ring goes through the one helper.
        self.assertEqual(source.count("mu_css_one_player_costume_press(trigger);"), 1)
        self.assertIn("teams = mu_css_skins_teams();", source)
        self.assertIn("if (mu_css_skins_teams()) {", source)


if __name__ == "__main__":
    unittest.main()
