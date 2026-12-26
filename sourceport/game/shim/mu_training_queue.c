/* Training Mode CE shares the ordinary Slippi search and hands back to the online CSS. */
#include "mu_slippi_stage_select.h"
#include <dolphin/os.h>
#include <dolphin/vi.h>
#include <melee/gm/gm_1601.h>
#include <melee/gm/gm_1A3F.h>
#include <melee/gm/gmmain_lib.h>
#include <melee/gm/gmvs.h>
#include <melee/lb/lbaudio_ax.h>
#include <melee/mn/mnmain.h>
#include <melee/mn/types.h>
#include <sysdolphin/baselib/controller.h>
#include <sysdolphin/baselib/sislib.h>
#include <mu_commands.h>
#include <mu_native.h>
#include <mu_lobby_list.h>
#include <mu_training_queue.h>
#include <mu_tmce_ess.h>
#include <string.h>
int snprintf(char*, __SIZE_TYPE__, const char*, ...);

enum { CODE_LIMIT = 8, NOTICE_FRAMES = 75, SEARCH_ERROR_FRAMES = 180, SEARCH_REASON_SIZE = 241 };
enum { CLOSED, PICK_MODE, PICK_CODE };

static const char* const modes[] = { "Ranked", "Unranked", "Direct", "Teams", "Party" };

/* Scene-independent search state. The actual ticket and connection always belong to the host. */
static struct {
    int active, handoff, mode, port, kept_pick, fighter, color, nametag;
    unsigned found_at, failed_at;
    char reason[SEARCH_REASON_SIZE];
    int menu, mode_row, glyph, length;
    unsigned char code[CODE_LIMIT * 2];
} queue;

/* SIS handles live only for the current minor, including the event list in the main menu. */
static HSD_Text* text;
static char lines[3][96];
static char chord_label[52];
static int chord_label_port, chord_label_list;
static struct {
    int masked;
    u32 button, trigger, repeat;
} pad_backup[4];
static u32 held_by_menu;

static int training_command(const unsigned char* payload, unsigned length,
                            char* reason, unsigned reason_size)
{
    unsigned char result[1 + SEARCH_REASON_SIZE];
    unsigned int size = 0;
    if (reason_size) reason[0] = 0;
    if (mu_slippi_cmd(MU_CMD_TRAINING_QUEUE, payload, length, result, sizeof result, &size) != 0 ||
        size == 0 || size > sizeof result)
        return -1;
    if (reason_size && size > 1) {
        unsigned copied = size - 1 < reason_size - 1 ? size - 1 : reason_size - 1;
        memcpy(reason, result + 1, copied);
        reason[copied] = 0;
    }
    return result[0];
}

static int ask(int op, char* reason, unsigned reason_size)
{
    const unsigned char payload = op;
    return training_command(&payload, 1, reason, reason_size);
}

static int mode_supported(int mode)
{
    return mode >= MU_SLP_MODE_UNRANKED && mode <= MU_SLP_MODE_PARTY;
}

static int takes_code(int mode)
{
    return mode == MU_SLP_MODE_DIRECT || mode == MU_SLP_MODE_TEAMS;
}

int mu_training_queue_can_keep(int mode, int connection)
{
    if (!mu_tmce_available() || mu_online_p2p_menus() || !mode_supported(mode) ||
        connection < MU_SLP_MM_INITIALIZING || connection > MU_SLP_MM_OPPONENT_CONNECTING)
        return 0;
    return 1;
}

int mu_training_queue_keep(int mode, char* reason, unsigned reason_size)
{
    if (ask(MU_TRAINING_QUEUE_KEEP, reason, reason_size) != 1) return 0;
    queue.active = 1;
    queue.mode = mode;
    queue.port = gm_801677F0();
    queue.failed_at = 0;
    mu_practice_request_major(GM_MENU);
    return 1;
}

int mu_training_queue_away(void) { return queue.active; }

void mu_training_queue_save_pick(int fighter, int color, int nametag)
{
    queue.kept_pick = 1;
    queue.fighter = fighter;
    queue.color = color;
    queue.nametag = nametag;
}

static void clear_search(void)
{
    queue.active = queue.handoff = queue.kept_pick = 0;
    queue.found_at = 0;
}

static void cancel_search(void)
{
    ask(MU_TRAINING_QUEUE_CANCEL, NULL, 0);
    if (queue.kept_pick && queue.mode == MU_SLP_MODE_TEAMS) mu_lobby_css_cancel();
    clear_search();
}

void mu_training_queue_begin_major(int mode)
{
    if (!queue.active) return;
    if (mode == GM_HANYU_CSS && queue.handoff) {
        MuSlippiMenuState* slp = mu_slippi_state();
        slp->mode = queue.mode;
        slp->is_winner = MU_SLP_WINNER_NULL;
        slp->chose_stage = MU_SLP_STAGE_UNSET;
        slp->callback = 0;
        slp->code_entry = 0;
        gm_801677E8(queue.port);
        if (queue.kept_pick) {
            struct EventData* ev = &gmMainLib_804D3EE0->vs.unk_530;
            ev->x2 = queue.fighter;
            ev->x3 = queue.color;
            ev->nametag = queue.nametag;
        }
        clear_search();
    } else if (mode != GM_EVENT && mode != GM_MENU) {
        cancel_search();
    }
}

void mu_training_queue_begin_scene(void)
{
    text = NULL;  /* the SIS scene teardown owns the old canvas and text */
    memset(lines, 0, sizeof lines);
    chord_label_port = -1;
    queue.menu = CLOSED;
    held_by_menu = 0;
}

static void mask_pad(HSD_PadStatus* pad, u32 buttons)
{
    int port = pad - HSD_PadMasterStatus;
    if (!pad_backup[port].masked) {
        pad_backup[port].masked = 1;
        pad_backup[port].button = pad->button;
        pad_backup[port].trigger = pad->trigger;
        pad_backup[port].repeat = pad->repeat;
    }
    pad->button &= ~buttons;
    pad->trigger &= ~buttons;
    pad->repeat &= ~buttons;
}

static void consume_pad(HSD_PadStatus* pad, u32 buttons)
{
    held_by_menu |= pad->button & buttons;
    mask_pad(pad, buttons);
}

void mu_training_queue_restore_pad(void)
{
    /* The next master-pad update calculates button edges from these original held buttons. */
    int port;
    for (port = 0; port < 4; ++port) {
        HSD_PadStatus* pad = &HSD_PadMasterStatus[port];
        if (!pad_backup[port].masked) continue;
        pad->button = pad_backup[port].button;
        pad->trigger = pad_backup[port].trigger;
        pad->repeat = pad_backup[port].repeat;
        pad_backup[port].masked = 0;
    }
}

static void set_lines(const char* title, const char* detail, const char* help)
{
    const char* words[] = { title, detail, help };
    int row;
    if (text == NULL) {
        const int major = gm_GetCurrentGameMode();
        const int above_header = major == GM_MENU || gm_GetCurrentSceneIndex() == 1;
        const float x = above_header ? 0.0f : 500.0f;
        int canvas;
        if (!title[0]) return;
        if (!HSD_SisLib_804D1124[0]) HSD_SisLib_803A62A0(0, "SdMenu.usd", "SIS_MenuData");
        canvas = HSD_SisLib_803A611C(0, NULL, 9, 0x14, 0, 0xF, 0, 0x13);
        text = HSD_SisLib_803A6754(0, canvas);
        if (!text) return;
        text->font_size.x = text->font_size.y = above_header ? 0.40f : 0.64f;
        text->default_kerning = text->default_alignment = 1;
        if (above_header) {
            /* Reserve the top margin above the CE menu heading or the drill timer. */
            text->pos_x = 320.0f;
            text->pos_y = 4.0f;
        }
        for (row = 0; row < 3; ++row) {
            GXColor shadow = { 0, 0, 0, 255 };
            /* SIS advances an unscaled line by its 32-unit glyph height. */
            const float y = above_header ? row * 32.0f : 54.0f + row * 27.0f;
            HSD_SisLib_803A6B98(text, x + 2.0f, y + 2.0f, " ");
            HSD_SisLib_803A74F0(text, row * 2, &shadow);
            HSD_SisLib_803A6B98(text, x, y, " ");
        }
    }
    for (row = 0; row < 3; ++row) {
        if (strcmp(lines[row], words[row]) == 0) continue;
        snprintf(lines[row], sizeof lines[row], "%s", words[row]);
        HSD_SisLib_803A70A0(text, row * 2, "%s", words[row]);
        HSD_SisLib_803A70A0(text, row * 2 + 1, "%s", words[row]);
    }
}

static void show_failure(void)
{
    char rows[3][81] = {{0}};
    const char* reason = queue.reason[0] ? queue.reason : "Matchmaking failed";
    int row;
    for (row = 0; row < 3 && *reason; ++row) {
        unsigned glyphs = 0, bytes = 0, space = 0;
        while (reason[bytes] && glyphs < 40) {
            const unsigned char c = reason[bytes];
            if (c == ' ') space = bytes;
            bytes += ((c >= 0x81 && c <= 0x9F) || (c >= 0xE0 && c <= 0xFC)) &&
                     reason[bytes + 1] ? 2 : 1;
            ++glyphs;
        }
        if (reason[bytes] && reason[bytes] != ' ' && space) bytes = space;
        memcpy(rows[row], reason, bytes);
        reason += bytes;
        while (*reason == ' ') ++reason;
    }
    set_lines(rows[0], rows[1], rows[2]);
}

static const char* search_button_label(int port, int event_list)
{
    char l[16] = "L", r[16] = "R", z[16] = "Z";
    if (chord_label_port == port && chord_label_list == event_list) return chord_label;
    mu_host_button_label(port, HSD_PAD_Z, z, sizeof z);
    if (event_list) {
        snprintf(chord_label, sizeof chord_label, "%s", z);
    } else {
        mu_host_button_label(port, HSD_PAD_L, l, sizeof l);
        mu_host_button_label(port, HSD_PAD_R, r, sizeof r);
        snprintf(chord_label, sizeof chord_label, "%s+%s+%s", l, r, z);
    }
    chord_label_port = port;
    chord_label_list = event_list;
    return chord_label;
}

static void start_search(void)
{
    unsigned char payload[20] = { MU_TRAINING_QUEUE_START, queue.mode_row };
    if (takes_code(queue.mode_row)) {
        if (!queue.length && queue.mode_row == MU_SLP_MODE_DIRECT) {
            lbAudioAx_80024030(3);
            return;
        }
        memcpy(payload + 2, queue.code, queue.length * 2);
    }
    if (training_command(payload, sizeof payload, queue.reason, sizeof queue.reason) == 1) {
        queue.active = 1;
        queue.mode = queue.mode_row;
        queue.menu = CLOSED;
        queue.failed_at = 0;
        mu_online_reset_game_index();
        lbAudioAx_80024030(1);
    } else {
        if (queue.reason[0]) {
            queue.menu = CLOSED;
            queue.failed_at = VIGetRetraceCount();
            show_failure();
        }
        lbAudioAx_80024030(3);
    }
}

static int next_mode(int mode, int direction)
{
    int i;
    for (i = 0; i < MU_SLP_MODE_PARTY; ++i) {
        mode += direction;
        if (mode > MU_SLP_MODE_PARTY) mode = MU_SLP_MODE_UNRANKED;
        if (mode < MU_SLP_MODE_UNRANKED) mode = MU_SLP_MODE_PARTY;
        if (mu_slippi_option_unlocked(mode)) return mode;
    }
    return -1;
}

static int select_code_glyph(int index, u32 direction, unsigned char out[2])
{
    static const char alphabet[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZ#0123456789";
    const int count = sizeof alphabet - 1;
    const int step = !!(direction & HSD_PAD_DPADRIGHT) - !!(direction & HSD_PAD_DPADLEFT);
    index = (index + step + count) % count;
    const char c = alphabet[index];
    out[0] = c == '#' ? 0x81 : 0x82;
    out[1] = c == '#' ? 0x94 : c <= '9' ? 0x4F + (c - '0') : 0x60 + (c - 'A');
    return index;
}

static void code_history(void)
{
    MuCodeSuggestionReq req = { 0 };
    MuCodeSuggestion suggestion;
    int i;
    req.mode = queue.mode_row;
    for (i = 0; i < queue.length; ++i)
        memcpy(req.input + i * 3, queue.code + i * 2, 2);
    req.length = queue.length;
    mu_slippi_code_suggestion(&req, &suggestion);
    if (!suggestion.found || !suggestion.length || suggestion.length > CODE_LIMIT) {
        lbAudioAx_80024030(3);
        return;
    }
    queue.length = suggestion.length;
    for (i = 0; i < queue.length; ++i)
        memcpy(queue.code + i * 2, suggestion.text + i * 3, 2);
    lbAudioAx_80024030(1);
}

static void pick_search(u32 buttons, u32 direction)
{
    char title[64];
    if (queue.menu == PICK_MODE) {
        int next = queue.mode_row;
        if (direction & HSD_PAD_DPADUP) next = next_mode(next, -1);
        if (direction & HSD_PAD_DPADDOWN) next = next_mode(next, 1);
        if (next >= 0 && next != queue.mode_row) {
            queue.mode_row = next;
            lbAudioAx_80024030(2);
        }
        if (buttons & HSD_PAD_B) queue.menu = CLOSED;
        else if (buttons & (HSD_PAD_A | HSD_PAD_START)) {
            if (takes_code(queue.mode_row)) {
                queue.menu = PICK_CODE;
                queue.glyph = queue.length = 0;
                lbAudioAx_80024030(1);
            } else {
                start_search();
            }
        }
        snprintf(title, sizeof title, "< %s >", modes[queue.mode_row]);
        set_lines("Online Queue", title, "D-Pad Select   A Confirm   B Back");
    } else {
        unsigned char glyph[3] = { 0 };
        char field[CODE_LIMIT * 2 + 1] = { 0 }, detail[64];
        const int next = select_code_glyph(queue.glyph, direction, glyph);
        if (next != queue.glyph) lbAudioAx_80024030(2);
        queue.glyph = next;
        if (buttons & HSD_PAD_START) {
            start_search();
            if (queue.menu == CLOSED) return;
        }
        else if (buttons & HSD_PAD_Y) code_history();
        else if (buttons & HSD_PAD_B) {
            if (queue.length) --queue.length;
            else queue.menu = PICK_MODE;
            lbAudioAx_80024030(0);
        } else if ((buttons & HSD_PAD_A) && queue.length < CODE_LIMIT) {
            memcpy(queue.code + 2 * queue.length++, glyph, 2);
            lbAudioAx_80024030(1);
        }
        memcpy(field, queue.code, 2 * queue.length);
        snprintf(title, sizeof title, "%s Connect Code", modes[queue.mode_row]);
        snprintf(detail, sizeof detail, "%s   < %s >", field, (const char*) glyph);
        set_lines(title, detail, "Left/Right Choose   A Add   B Erase   Y Recent   START Search");
    }
}

/* The list reads Back from any pad. On the frame a match first arrives, a Back already pressed
 * still belongs to the list. In later frames consume it before the retail menu reads the pads. */
static int list_back_before_notice(void)
{
    int i, back = 0;
    for (i = 0; i < 4; ++i) {
        HSD_PadStatus* pad = &HSD_PadMasterStatus[i];
        if (queue.found_at) mask_pad(pad, HSD_PAD_B);
        else if (!pad->err && (pad->button & ~HSD_PadCopyStatus[i].button & HSD_PAD_B))
            back = 1;
    }
    return back;
}

static int queue_shortcut(const HSD_PadStatus* pad, int event_list)
{
    if (pad->err || !(pad->trigger & HSD_PAD_Z)) return 0;
    if (event_list) return 1;
    return ((pad->button & HSD_PAD_L) || pad->analogL >= TMCE_ANALOG_TRIGGER_THRESHOLD) &&
           ((pad->button & HSD_PAD_R) || pad->analogR >= TMCE_ANALOG_TRIGGER_THRESHOLD);
}

/* After the master pads refresh, before menus and fighters read them. This also runs while
 * paused. Use retraces for the match notice so a batch of input frames cannot rush it offscreen. */
void mu_training_queue_frame(void)
{
    const int major = gm_GetCurrentGameMode();
    const int event_list = major == GM_MENU && mn_804A04F0.cur_menu == MENU_KIND_EVENT;
    HSD_PadStatus* pad;
    int port, chord;
    unsigned now;
    char help[96];

    if (major != GM_MENU && major != GM_EVENT) return;
    if ((!event_list && major != GM_EVENT) || !mu_tmce_active()) {
        if (queue.active) cancel_search();
        if (text) set_lines("", "", "");
        return;
    }
    now = VIGetRetraceCount();
    if (queue.active || queue.menu != CLOSED || held_by_menu) port = queue.port;
    else port = gm_801677F0();
    if (port < 0 || port >= 4) port = 0;
    pad = &HSD_PadMasterStatus[port];
    held_by_menu &= pad->button;
    if (queue.menu == CLOSED && held_by_menu) consume_pad(pad, held_by_menu);
    chord = queue_shortcut(pad, event_list);

    if (queue.active) {
        int state;
        if (!queue.found_at && chord) {
            consume_pad(pad, HSD_PAD_Z);
            cancel_search();
            lbAudioAx_80024030(0);
            set_lines("", "", "");
            return;
        }
        if (event_list && list_back_before_notice()) return;
        state = ask(MU_TRAINING_QUEUE_POLL, queue.reason, sizeof queue.reason);
        if (state == MU_SLP_MM_CONNECTION_SUCCESS && queue.found_at &&
            now - queue.found_at >= NOTICE_FRAMES) {
            /* Claim the connection before ending the drill or committing a major change. */
            state = ask(MU_TRAINING_QUEUE_RESUME, queue.reason, sizeof queue.reason);
            if (state == MU_SLP_MM_CONNECTION_SUCCESS) {
                queue.handoff = 1;
                if (major == GM_EVENT && gm_GetCurrentSceneIndex() == 1)
                    fn_8016CF4C(-1, OUTCOME_NO_CONTEST);
                mu_practice_request_major(GM_HANYU_CSS);
                return;
            }
        }
        if (queue.kept_pick && queue.mode == MU_SLP_MODE_TEAMS) mu_lobby_css_frame(state);
        if (state == MU_SLP_MM_CONNECTION_SUCCESS) {
            if (!queue.found_at) {
                queue.found_at = now;
                lbAudioAx_80024030(1);
                OSReport("training queue: match found in major %d, scene %d\n",
                         major, gm_GetCurrentSceneIndex());
            }
            set_lines("Match found!", "Returning to Character Select", "");
        } else if (state <= MU_SLP_MM_IDLE || state == MU_SLP_MM_ERROR) {
            cancel_search();
            queue.failed_at = now;
            lbAudioAx_80024030(3);
            show_failure();
        } else {
            char status[64];
            snprintf(status, sizeof status, "Searching for a %s match", modes[queue.mode]);
            snprintf(help, sizeof help, "%s  Cancel Search", search_button_label(port, event_list));
            set_lines(status, help, "");
        }
        return;
    }
    if (queue.failed_at && now - queue.failed_at < SEARCH_ERROR_FRAMES) {
        show_failure();
        return;
    }
    if (mu_online_p2p_menus() || !mu_slippi_menus_enabled()) return;
    if (chord && queue.menu == CLOSED) {
        int first;
        mu_slippi_fetch_app_state();
        first = next_mode(MU_SLP_MODE_RANKED, 1);
        if (first >= 0) {
            queue.port = port;
            queue.mode_row = first;
            queue.menu = PICK_MODE;
            consume_pad(pad, HSD_PAD_Z);
            lbAudioAx_80024030(1);
        } else {
            set_lines("Log in with the Slippi Launcher to search", "", "");
            return;
        }
    }
    if (queue.menu != CLOSED) {
        const u32 direction = HSD_PAD_DPADUP | HSD_PAD_DPADDOWN | HSD_PAD_DPADLEFT | HSD_PAD_DPADRIGHT;
        const u32 reserved = direction | HSD_PAD_A | HSD_PAD_B | HSD_PAD_Y | HSD_PAD_START;
        pick_search(pad->trigger, (pad->trigger | pad->repeat) & direction);
        consume_pad(pad, reserved);
        return;
    }
    snprintf(help, sizeof help, "%s  Online Queue", search_button_label(port, event_list));
    set_lines(help, "", "");
}
