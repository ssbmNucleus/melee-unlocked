/* Native Slippi online connect-code entry and stage-select support (shared B4/B5 senders,
 * lock-in callback enum, frozen Stadium toggle, and `slpCSS` symbol). Gated on
 * `mu_slippi_menus_enabled()`. */
#include "mu_slippi_stage_select.h"
#include <melee/gm/gm_1601.h>
#include <melee/gm/gmscdata.h>
#include <melee/gm/types.h>
#include <melee/mn/types.h>
#include <mu_native.h>
#include "mu_rotation.h"
#include <mu_ranked.h>
/* Based on Squad Strike by Chris (x9x9x9x9x9), https://github.com/x9x9x9x9x9/squad-strike v1.0.0, used with the author's permission (11-03-2026) */
#include "mu_squad.h"
#include <mu_commands.h>
extern char mnNameNew_CurrentNameText[];

static void* slpcss_root;
static int latest_stage_pick;

int mu_slippi_sss_latest_stage(void)
{
    return latest_stage_pick;
}

void mu_slippi_sss_set_slpcss(void* root)
{
    slpcss_root = root;
}

void* mu_slippi_sss_slpcss(void)
{
    return mu_slippi_menus_enabled() ? slpcss_root : NULL;
}

int mu_slippi_sss_frozen(void)
{
    return mu_slippi_state()->frozen_toggle;
}

/* CursorOnHoverStadium: xori 1 on the cave byte. */
void mu_slippi_sss_frozen_flip(void)
{
    MuSlippiMenuState* s = mu_slippi_state();
    s->frozen_toggle ^= 1;
}

/* Slippi reads the CSS data through the CSS's own pointer (r13-0x49F0, mnCharSel_804D6CB0), which
 * is the online major's CSS enter data; reach it through the major's state table. */
static CSSData* online_css_data(void)
{
    GameMode* mode;
    for (mode = gm_GetAllGameModes(); mode->kind != GM_COUNT; mode++) {
        if (mode->kind == GM_HANYU_CSS) {
            return mode->states != NULL ? (CSSData*) mode->states[0].info.enter_data : NULL;
        }
    }
    return NULL;
}

/* FN_TX_LOCK_IN. stage_behavior: -2 random, -1 unset (use the opponent's), 0+ that stage id.
 * Returns 1 once the selections went to the host, 0 when Squad Strike refused the lock-in (its
 * reason is on screen): then there is nothing to search with. -1: a friend room's lock-in held
 * until the friend's game is heard from (nonzero, so whatever follows runs as it always did). */
int mu_slippi_sss_lock_in(int stage_behavior)
{
    MuSlippiMenuState* s = mu_slippi_state();
    MuSlippiSelections sel;
    CSSData* css = online_css_data();
    u8 port = gm_801677F0();   /* lbl_804D6598, r13-0x5108 */

    sel.char_id = 0;
    sel.char_color = 0;
    if (css != NULL && port < 4) {
        sel.char_id = (u8) css->vs.start.players[port].ckind;
#ifdef MU_FIGHTER_PLUGINS
        {
            const int ext = mu_ak_mex_external(css->vs.start.players[port].ckind);
            sel.char_id = ext >= 0 ? (u8) ext : ChKind_None;
        }
#endif
        sel.char_color = css->vs.start.players[port].color;
    }
    sel.char_opt = 1;   /* merge character */
    sel.team_id = s->mode == MU_SLP_MODE_TEAMS ? (u8) (s->team_idx - 1) : 0;
    if (stage_behavior == -1) {
        sel.stage_id = 0;
        sel.stage_opt = MU_SLP_STAGE_UNSET;
    } else if (stage_behavior >= 0) {
        sel.stage_id = (u16) stage_behavior;
        sel.stage_opt = MU_SLP_STAGE_PICK;
    } else {
        sel.stage_id = 0;
        sel.stage_opt = MU_SLP_STAGE_RANDOM;
    }
    sel.alt_stage_mode = s->frozen_toggle;
    sel.online_mode = s->mode;
    /* Based on Squad Strike by Chris (x9x9x9x9x9), https://github.com/x9x9x9x9x9/squad-strike v1.0.0, used with the author's permission (11-03-2026) */
    /* A friend room: never locked in before the friend's game said whether it plays Squad Strike. */
    if (s->mode == MU_SLP_MODE_DIRECT && !gmSquad_OnlineFriendLockIn())
        return gmSquad_OnlineFriendHeld() ? -1 : 0;
    if (gmSquad_OnlineLive(s->mode)) {
        if (!gmSquad_OnlineSelect(sel.char_id, sel.char_color)) return 0;
        /* A friend room has no search to check the memory floors and disc identity: lock-in does. */
        if (gmSquad_OnlineFriend() && !gmSquad_OnlineBudget()) return 0;
    }
    /* Squad Strike in Direct: the lineup that goes with this pick reaches the host before it does (the
     * host sends it to the peer just before the selection, on the same ordered queue). */
    if (s->mode == MU_SLP_MODE_DIRECT) {
        if (!gmSquad_CssDirectLockIn(sel.char_id)) return 0;
        gmSquad_DirectLineup(sel.char_id, sel.char_color);
    }
    mu_slippi_set_selections(&sel);
    if (mu_rotation_round) mu_rotation_pick(sel.char_id);
    return 1;
}

/* FN_TX_FIND_MATCH: 2 of every 3 bytes of the typed name, 9 slots (the ninth reads past the eighth
 * letter, as on the console). asm HandleInputsOnCSS.asm:334-343 resets prep. */
void mu_slippi_sss_find_match(void)
{
    unsigned char code[18];
    int i;
    for (i = 0; i < 9; i++) {
        code[i * 2] = (unsigned char) mnNameNew_CurrentNameText[i * 3];
        code[i * 2 + 1] = (unsigned char) mnNameNew_CurrentNameText[i * 3 + 1];
    }
    mu_ranked_set_reset();
    mu_slippi_find_opponent(mu_slippi_state()->mode, code);
}

/* bctrl on r13-0x5018: FN_LOCK_IN_AND_SEARCH for the connect code, FN_TX_LOCK_IN for the SSS. */
void mu_slippi_sss_run_callback(int stage_behavior)
{
    switch (mu_slippi_state()->callback) {
    case MU_SLP_CB_CODE_LOCK_IN:
        if (mu_slippi_sss_lock_in(stage_behavior)) mu_slippi_sss_find_match();
        break;
    case MU_SLP_CB_SSS_LOCK_IN:
        latest_stage_pick = stage_behavior;
        mu_slippi_sss_lock_in(stage_behavior);
        break;
    default:
        break;
    }
}
