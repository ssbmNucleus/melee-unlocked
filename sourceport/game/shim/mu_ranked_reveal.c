/* Rank update after a Ranked set. GPL-3.0-or-later.
 * Ported from project-slippi/slippi-ssbm-c d7174ca, Scenes/CSS/RankInfo/RankInfo.c:190-435 and
 * RankInfo.h:90-112 (GPL-3.0): the rank and rating from before the set first, then the rating
 * counting to the new one with a tick every other frame, the change in green or red with its sound,
 * the new rank with a bob of its art, and the rank sound. It plays in the CSS rank panel's own
 * local column (mu_ranked_rank.c), as Slippi's does; until 0.1.1 it was a panel of its own over
 * the CSS (client ticket 70).
 * Presentation only: Slippi's match result is the only rating authority. No E4, matchmaking,
 * scene changes, inputs or writes to the simulation/set state.
 * The timeline model and the per-frame step also compile without the game for
 * port/tests/ranked_reveal_test.cpp (MU_RANKED_REVEAL_TEST), which stands in for the panel, the
 * sound driver, the log and the self-update guard and records every call to them. */
#ifdef MU_NATIVE
#include "mu_slippi_character_select.h"
#include "mu_slippi_chat.h"
#endif
#include <mu_ranked_wire.h>
#include <stdio.h>
#include <string.h>
/* RankInfo.h:90-112. The count takes a quarter of RATING_CHANGE_LEN for a change under 10, half
 * for one under 20 and all of it otherwise. RANK_CHANGE_LEN is the art's bob: the change shows
 * halfway through it and the rank sound plays at its end. The change stays RATING_NOTIFICATION_LEN
 * frames less one. */
enum {
    REVEAL_CHANGE_LEN = 140, REVEAL_RANK_LEN = 10, REVEAL_NOTE_LEN = 200,
    REVEAL_NOTE_AT = REVEAL_RANK_LEN / 2 + 1,
    /* Not Slippi's: how long a result that is still being fetched holds the client's
     * self-update back (mu_ranked_update_result_shown), as the 0.1.1 reveal did. */
    REVEAL_WAIT_RELEASE = 126
};
/* RankInfo.h:96-107: the game's own sounds, played raw: a tick while counting (quieter down,
 * silent for no change), the change, and the rank (0xD0 when it stays). */
enum {
    REVEAL_TICK_UP = 0xBB, REVEAL_TICK_DOWN = 0xEA, REVEAL_SAME = 0xD0,
    REVEAL_RATING_UP = 0x69, REVEAL_RATING_DOWN = 0x19E,
    REVEAL_RANK_UP = 0xAA, REVEAL_RANK_DOWN = 0xBE,
    REVEAL_TICK_UP_VOL = 150, REVEAL_TICK_DOWN_VOL = 100, REVEAL_VOL = 255, REVEAL_PAN = 64
};
/* RankInfo.c:20-22: the change in green or red, "result pending" in yellow. */
#define REVEAL_GREEN 0x03FC1Cu
#define REVEAL_RED 0xFF0000u
#define REVEAL_YELLOW 0xFFC800u
/* RankInfo.c:390: the font's full-width plus and minus (the SIS encoder has no ASCII '+'). */
#define REVEAL_PLUS "\x81\x7B"
#define REVEAL_MINUS "\x81\x7C"
typedef struct MuReveal {
    MuRankResult result;
    unsigned frame;   /* frames since the result arrived; RankInfo.c's timer is frame - 1 */
    unsigned length;  /* the count's length (ratingChangeLen) */
    int running, reduced;
} MuReveal;
/* What the local column shows on one frame. */
typedef struct MuRevealView {
    MuPlayerRank shown;  /* the rank, with the counting rating */
    char note[24];       /* "+14.6", "-12.3", "result pending" or nothing */
    unsigned note_rgb;
    float lift;          /* the art's bob, 0 at rest and 1 at the top */
    int sound, volume;   /* a sound to start on this frame, 0 for none */
    int release, done;   /* the rank sound has played; the change has gone (the end) */
} MuRevealView;
static int reveal_rank_changed(const MuRankResult* r)
{
    return r->rank_before.order != r->rank_after.order;
}

/* RankInfo.h:93: the rated sets that place a player. */
static int reveal_placed(const MuPlayerRank* rank)
{
    return rank->matches >= (rank->placement_total ? rank->placement_total : 5u);
}

/* The host's change, unrounded, decides up, down or none (RankInfo.c:209, 317-324, 360-365, 387):
 * two ratings in tenths can round a change of +0.06 away. */
static int reveal_sign(const MuRankResult* r)
{
    return r->change > 0 ? 1 : r->change < 0 ? -1 : 0;
}

/* The change's size in tenths, rounded as RankInfo.c:391's "%0.1f" rounds it: ten times a float is
 * exact in a double, and an exact half goes to the even tenth. */
static unsigned long long reveal_change_tenths(const MuRankResult* r)
{
    double x = (r->change < 0 ? -(double)r->change : (double)r->change) * 10, whole, rest;
    if (!(x < 1e9)) x = 1e9;
    whole = (double)(unsigned long long)x;
    rest = x - whole;
    return (unsigned long long)whole + (rest > .5 || (rest == .5 && ((unsigned long long)whole & 1)));
}

/* RankInfo.c:207-243. A recorded result starts from the rank and rating before it. Only a player
 * placed by this set or earlier plays it (:210, 234), the first placement included: from the
 * unranked art and the rating before the set to the new rank. Still in placements, the panel
 * shows the rank after the set at once, with no change. */
static int reveal_begin(MuReveal* s, const MuRankResult* r, int reduced)
{
    const float size = r->change < 0 ? -r->change : r->change;
    memset(s, 0, sizeof *s);
    if (r->status != MU_RANK_RESULT_RECORDED || !r->rank_before.known || !r->rank_after.known ||
        !reveal_placed(&r->rank_after)) return 0;
    s->result = *r;
    s->running = 1;
    s->reduced = reduced;
    /* :215-222, on the host's change: +9.96 counts as under 10. (abs() of the float there
     * truncates it, which against these whole limits is the same.) Reduced motion lands on the
     * new rating at once. */
    s->length = reduced ? 0 : size < 10 ? REVEAL_CHANGE_LEN / 4 :
                size < 20 ? REVEAL_CHANGE_LEN / 2 : REVEAL_CHANGE_LEN;
    return 1;
}

/* RankInfo.c:310-314, 349-377: the rating at timer t. It moves on odd frames, in a straight line,
 * and lands exactly on the new rating at the end. Tenths, rounded as "%0.1f" rounds. */
static MuRankI32 reveal_rating(const MuReveal* s, unsigned t)
{
    const MuRankResult* r = &s->result;
    long long q;
    if (t >= s->length) return r->after;
    if (!(t & 1)) {
        if (!t) return r->before;
        --t;
    }
    q = ((long long)r->after - r->before) * (long long)t;
    q = q >= 0 ? (q + s->length / 2) / s->length : -((-q + s->length / 2) / s->length);
    return (MuRankI32)(r->before + q);
}

/* One frame of RankInfo.c:207-243 and 337-435. On frame 0 the column takes the rank and rating
 * from before the set; Slippi's timer counts from the next frame. */
static void reveal_view(const MuReveal* s, MuRevealView* v)
{
    const MuRankResult* r = &s->result;
    const int d = reveal_sign(r);
    const int changed = reveal_rank_changed(r);
    const unsigned len = s->length;
    unsigned t;
    memset(v, 0, sizeof *v);
    v->shown = changed ? r->rank_before : r->rank_after;
    v->shown.rating = r->before;
    /* :226-230: the rank before the set with the set count after it, so a first placement shows
     * its rating (not the sets still required) while it counts. */
    v->shown.matches = r->rank_after.matches;
    if (!s->running || !s->frame) return;
    t = s->frame - 1;
    v->shown.rating = reveal_rating(s, t);
    if (t >= len + REVEAL_NOTE_AT) {
        /* :415-424: the new rank with the change. */
        if (changed) { v->shown = r->rank_after; v->shown.rating = r->after; }
        if (t < len + REVEAL_RANK_LEN + REVEAL_NOTE_LEN - 1) {
            if (d) {
                const unsigned long long size = reveal_change_tenths(r);
                sprintf(v->note, "%s%llu.%u", d > 0 ? REVEAL_PLUS : REVEAL_MINUS, size / 10,
                        (unsigned)(size % 10));
                v->note_rgb = d > 0 ? REVEAL_GREEN : REVEAL_RED;
            } else {
                /* :408-413: no change means the result did not go through. */
                strcpy(v->note, "result pending");
                v->note_rgb = REVEAL_YELLOW;
            }
        }
    }
    /* :337-345: with a new rank the art bobs on frames 1-9 of its animation. Slippi's is a joint
     * animation in slpCSS.dat; this badge draws a hop of its own. */
    if (changed && !s->reduced && t >= len && t + 1 - len < REVEAL_RANK_LEN) {
        const float f = (float)(t + 1 - len) / REVEAL_RANK_LEN;
        v->lift = 4 * f * (1 - f);
    }
    if (t < len && (t & 1)) {
        /* :359-371 */
        v->sound = d > 0 ? REVEAL_TICK_UP : d < 0 ? REVEAL_TICK_DOWN : REVEAL_SAME;
        v->volume = d > 0 ? REVEAL_TICK_UP_VOL : d < 0 ? REVEAL_TICK_DOWN_VOL : 0;
    } else if (t == len + REVEAL_NOTE_AT && d) {
        /* :398-407 */
        v->sound = d > 0 ? REVEAL_RATING_UP : REVEAL_RATING_DOWN;
        v->volume = REVEAL_VOL;
    } else if (t == len + REVEAL_RANK_LEN) {
        /* :379-382 */
        const int rank = (int)r->rank_after.order - (int)r->rank_before.order;
        v->sound = rank > 0 ? REVEAL_RANK_UP : rank < 0 ? REVEAL_RANK_DOWN : REVEAL_SAME;
        v->volume = REVEAL_VOL;
    }
    v->release = t >= len + REVEAL_RANK_LEN;
    v->done = t >= len + REVEAL_RANK_LEN + REVEAL_NOTE_LEN - 1;
}

/* Tenths as the log shows them: "1534.7", "-25.0". */
static void reveal_tenths(char out[24], long long tenths)
{
    const unsigned long long v = tenths < 0 ? 0ULL - (unsigned long long)tenths : (unsigned long long)tenths;
    sprintf(out, "%s%llu.%u", tenths < 0 ? "-" : "", v / 10, (unsigned)(v % 10));
}

/* One plain log line when an update starts: ranks, ratings and the change, never a name or id. */
static void reveal_shown_line(const MuRankResult* r, char out[160])
{
    char before[24], after[24];
    const int d = reveal_sign(r);
    const unsigned long long change = reveal_change_tenths(r);
    reveal_tenths(before, r->before); reveal_tenths(after, r->after);
    sprintf(out, "slippi: ranked reveal shown: %.24s %s -> %.24s %s (%s%llu.%u)\n",
            r->rank_before.label, before, r->rank_after.label, after,
            d > 0 ? "+" : d < 0 ? "-" : "", change / 10, (unsigned)(change % 10));
}

/* The game's side of the update. */
#ifdef MU_RANKED_REVEAL_TEST
int HSD_AudioSFXStartParam(int sound_id, unsigned char volume, unsigned char pan, int track, int channel);
void OSReport(const char* msg, ...);
void mu_ranked_update_result_shown(void);
#else
#include <mu_ranked_setup_online.h>
#include <mu_native.h>
#include <mu_ranked.h>
#include <dolphin/os.h>
#include <sysdolphin/baselib/axdriver.h>
#include <mu_chat_settings.h>
#endif
/* shim/mu_ranked_rank.c: the panel's local column while the update runs. */
void mu_ranked_rank_reveal(const MuPlayerRank* shown, const char* note, unsigned rgb, float lift);
void mu_ranked_rank_reveal_end(void);

/* How far the art rises at the top of its bob, in world units (a third of the art's half-size). */
#define REVEAL_LIFT .45f

static struct {
    MuReveal model;
    unsigned waited;
    int finished, drawn;   /* drawn: the panel shows the update (mu_ranked_rank_reveal) */
} reveal;

/* The panel takes itself back; the update's timeline is untouched. */
static void reveal_undraw(void)
{
    if (reveal.drawn) mu_ranked_rank_reveal_end();
    reveal.drawn = 0;
}

static void reveal_stop(void)
{
    reveal_undraw();
    reveal.model.running = 0;
}

/* RankInfo.c:368-371, 381, 401, 406: SFX_PlayRaw(sound, volume, 64, 0, 0), which is
 * HSD_AudioSFXStartParam (m-ex melee.link:1108): the volume and pan as given, track 0 and
 * channel 0. lbAudioAx_800237A8 would double the volume and pan and play on channel 7. */
static void reveal_sound(const MuRevealView* v)
{
    if (v->sound) HSD_AudioSFXStartParam(v->sound, (unsigned char)v->volume, REVEAL_PAN, 0, 0);
}

/* One select frame of the update, from the host's answer about the set's result. owed: the set
 * that came back to this select has a winner, so its result is asked for (mu_ranked_rank_enter).
 * shown: Rank Display shows the player's own rank (ticket 49). Without it the update draws
 * nothing and plays no sound, but keeps its timeline, so the self-update guard goes when it would. */
static void reveal_step(const MuRankResult* result, int owed, int reduced, int shown)
{
    MuRevealView v;
    MuReveal* s = &reveal.model;
    switch (result->status) {
    case MU_RANK_RESULT_NONE:
        /* No result asked for. A set that ended with no winner (a disconnect in game one, a setup
         * abort before anyone won) never asks, so there is nothing to show and the self-update
         * may go on now. A won set whose request has not gone out yet waits as a result being
         * recorded does. */
        reveal_stop();
        if (!owed || ++reveal.waited >= REVEAL_WAIT_RELEASE) mu_ranked_update_result_shown();
        return;
    case MU_RANK_RESULT_RECORDING:
        /* RankInfo.c:266-307: the panel keeps the rank from before the set beside its loader. */
        reveal_stop();
        reveal.finished = 0;
        if (++reveal.waited >= REVEAL_WAIT_RELEASE) mu_ranked_update_result_shown();
        return;
    case MU_RANK_RESULT_RECORDED:
        break;
    default:
        /* RankInfo.c:244-265: the panel shows the error. */
        reveal_stop();
        reveal.finished = 0;
        mu_ranked_update_result_shown();
        return;
    }
    if (reveal.finished) return;
    if (!s->running) {
        char line[160];
        if (!reveal_begin(s, result, reduced)) {
            /* Placements: the panel's own refresh shows the rank after the set. */
            reveal.finished = 1;
            mu_ranked_update_result_shown();
            return;
        }
        if (shown) {
            reveal_shown_line(&s->result, line);
            OSReport("%s", line);
        }
    }
    reveal_view(s, &v);
    if (shown) {
        mu_ranked_rank_reveal(&v.shown, v.note, v.note_rgb, v.lift * REVEAL_LIFT);
        reveal.drawn = 1;
        reveal_sound(&v);
    } else {
        reveal_undraw();
    }
    if (v.release) mu_ranked_update_result_shown();
    if (v.done) { reveal_stop(); reveal.finished = 1; return; }
    ++s->frame;
}

#ifndef MU_RANKED_REVEAL_TEST
int mu_rank_badge_reduced_motion(void);
int mu_slippi_ranked_preview(void);   /* shim/mu_slippi_menu.c: the agent copy's Ranked select preview */

/* mu_ranked_rank_enter asks for a set's result only once someone has won it. */
static int reveal_owed(void)
{
    const MuRankedSet* set = mu_ranked_set();
    const unsigned need = (set->max_games + 1u) / 2u;
    return set->result_requested || (need && (set->score[0] >= need || set->score[1] >= need));
}

void mu_ranked_reveal_enter(void)
{
    /* The scene allocator has already destroyed the prior CSS's panel. */
    memset(&reveal, 0, sizeof reveal);
    mu_ranked_reveal_frame();
}

void mu_ranked_reveal_frame(void)
{
    MuPlayerRanks ranks;
    if (!mu_slippi_css_online() || mu_slippi_state()->mode != MU_SLP_MODE_RANKED ||
        (!mu_slippi_ranked_available() && !mu_slippi_ranked_preview())) {
        reveal_stop(); memset(&reveal, 0, sizeof reveal); return;
    }
    if (mu_slippi_css_scene_request()) return;
    /* A failed read is an error only for a set that asked for its result. */
    if (!mu_ranked_read_ranks(&ranks))
        ranks.result.status = mu_ranked_set()->result_requested ? MU_RANK_RESULT_ERROR : MU_RANK_RESULT_NONE;
    reveal_step(&ranks.result, reveal_owed(), mu_rank_badge_reduced_motion(),
                (mu_ranked_rank_visibility() & MU_RANK_SHOW_SELF) != 0);
}
#endif
