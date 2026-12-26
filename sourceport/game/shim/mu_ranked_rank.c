/* Online CSS RankInfo, adapted from project-slippi/slippi-ssbm-c d7174ca
 * Scenes/CSS/RankInfo/RankInfo.c:18-308, RankInfo.h:55-93 and Scenes/CSS/Main.c (GPL-3.0).
 * Laid out as Slippi's: a gray "Rank" label, the rank art under it, and beside the art the rank's
 * name with the rating (or the sets still required) under it. Like Slippi's CSS it shows only the
 * player's own rank; the opponent's is on the setup screen (mu_ranked_widgets.c). Until client
 * ticket 70 an opponent column of its own appeared here once matched, over Slippi's "Playing" line.
 * This panel only reads UI state. The rank update after a set (mu_ranked_reveal.c) draws it through
 * mu_ranked_rank_reveal while it runs. The Rank Display setting (client ticket 49) governs it: with
 * the player's own rank off, nothing of the rank shows here, the update included.
 * SPDX-License-Identifier: GPL-3.0-or-later */
#include "mu_slippi_character_select.h"
#include "mu_slippi_chat.h"
#include <mu_native.h>
#include <mu_rank_badge.h>
#include "mu_rank_text.h"
#include <stdio.h>
#include <string.h>
#include <sysdolphin/baselib/gobj.h>
#include <sysdolphin/baselib/gobjuserdata.h>
#include <sysdolphin/baselib/sislib.h>
#include <mu_commands.h>
#include <mu_chat_settings.h>
/* The panel draws its own rank names; the badge draws only the art. */
void mu_rank_badge_art_only(MuRankBadge*);
/* mu_rank_badge.c: the art's offset for the rank update's bob. */
void mu_rank_badge_pose(MuRankBadge*, float y, float scale, float alpha, float glow);
/* NOTE follows the rating: the loader's dots while the rank is fetched, then the set's change
 * (RankInfo.c:184-187, 276-301, 394-412). SET_SCORE is Unlocked's own line beside the panel. */
enum { LABEL, NAME, RATING, NOTE, SET_SCORE, LINE_COUNT };
/* RankInfo.c:18-23. */
enum { WHITE = 0xFFFFFF, GRAY = 0x8E9196, LIGHT_GRAY = 0xAAADB2, RED = 0xFF0000, YELLOW = 0xFFC800 };

/* CSS subtexts are relative to (0,0), in tenths of a world unit, y down: Slippi's positions
 * (RankInfo.c:171-187, 276, 394, text scale 0.01) divided by ten, and its subtext scales likewise. */
static const float line_x[LINE_COUNT] = { -111, -64, -64, -64, 70 };
static const float line_y[LINE_COUNT] = { 85, 110, 125, 122.4f, 115 };
static const float line_scale[LINE_COUNT] = { .4f, .4f, .35f, .425f, .4f };
static const unsigned line_rgb[LINE_COUNT] = { GRAY, WHITE, LIGHT_GRAY, YELLOW, WHITE };
/* RankInfo.c:394-395: the set's change, after the rating. */
#define NOTE_X -22.5f
#define NOTE_Y 126.0f
#define NOTE_SCALE .3f
/* The rank art: its top left corner in tenths and its size (the badge draws 24 * size world units
 * square; the art fills about 70% of that). Slippi's icon (RankInfo.c:136-144) sits under the label,
 * level with its left edge, and spans the name and the rating beside it; these place the badge's
 * art there (measured on the t70 pictures: the badge maps about 8.1 pixels a world unit at 640x480,
 * the text 0.83 pixels a tenth). */
#define ART_X -119.7f
#define ART_Y 116.5f
#define ART_SIZE .235f

/* RankInfo.h:55-76, indexed by SlippiRank (MuPlayerRank.order). */
static const char* const rank_names[20] = {
    "PENDING", "BRONZE 1", "BRONZE 2", "BRONZE 3", "SILVER 1", "SILVER 2", "SILVER 3",
    "GOLD 1", "GOLD 2", "GOLD 3", "PLATINUM 1", "PLATINUM 2", "PLATINUM 3",
    "DIAMOND 1", "DIAMOND 2", "DIAMOND 3", "MASTER 1", "MASTER 2", "MASTER 3", "GRANDMASTER"
};
/* RankInfo.c:107: "????" in the font's full-width question mark; the loader takes it as six
 * characters wide (:114). */
#define QUESTION_MARKS "\x81\x48\x81\x48\x81\x48\x81\x48"

static struct {
    HSD_Text* text;
    MuRankBadge* badge;
    float note_x, note_y, note_scale;
    MuPlayerRank shown;
    char lines[LINE_COUNT][64];
    unsigned rgb[LINE_COUNT];
    unsigned frames, loader, rating_len;
    int matched, status, revealing, hidden;
} panel;

static float panel_x(float x) { return x * 0.1f; }
static float panel_y(float y) { return y * 0.1f; }

static int active(void)
{
    return mu_slippi_css_online() && mu_slippi_state()->mode == MU_SLP_MODE_RANKED;
}

static void line(int id, const char* value)
{
    if (strcmp(panel.lines[id], value) == 0) return;
    /* All callers supply bounded local strings, never a host format string. */
    strcpy(panel.lines[id], value);
    HSD_SisLib_803A70A0(panel.text, id, "%s", value);
}

static void color(int id, unsigned rgb)
{
    GXColor c = { (unsigned char)(rgb >> 16), (unsigned char)(rgb >> 8), (unsigned char)rgb, 255 };
    if (panel.rgb[id] == (rgb | 0xFF000000u)) return;
    panel.rgb[id] = rgb | 0xFF000000u;
    HSD_SisLib_803A74F0(panel.text, id, &c);
}

/* A long note shrinks to stay inside the screen. */
static void score_line(const char* value)
{
    float width = (float) strlen(value) * 20.5f, scale = 0.4f;
    if (strcmp(panel.lines[SET_SCORE], value) == 0) return;
    if (width * scale > 180.0f) scale = 180.0f / width;
    HSD_SisLib_803A7548(panel.text, SET_SCORE, scale, scale);
    line(SET_SCORE, value);
}

/* A rating as RankInfo.c:124 prints it, always with its tenth: "1590.4", "1480.0". */
static void rating_text(char out[24], MuRankI32 tenths)
{
    unsigned v = tenths < 0 ? 0u - (unsigned)tenths : (unsigned)tenths;
    sprintf(out, "%s%u.%u", tenths < 0 ? "-" : "", v / 10, v % 10);
}

static void free_panel(void* unused)
{
    (void) unused;
    mu_rank_badge_free(panel.badge);
    if (panel.text) HSD_SisLib_803A5CC4(panel.text);
    memset(&panel, 0, sizeof panel);
}

static void art(const MuPlayerRank* rank)
{
    if (!panel.badge) {
        panel.badge = mu_rank_badge_create(NULL, panel_x(ART_X), panel_y(ART_Y), ART_SIZE, rank);
        mu_rank_badge_art_only(panel.badge);
        panel.shown = *rank;
    } else if (memcmp(&panel.shown, rank, sizeof *rank) != 0) {
        mu_rank_badge_set(panel.badge, rank);
        panel.shown = *rank;
    }
}

/* RankInfo.c:92-134 and 250-261: the rank's name, the rating line and the art. status: 0 fetching,
 * 1 fetched, 2 error. */
static void rank_panel(const MuPlayerRank* rank, int status)
{
    char rating[24];
    const char* name;
    unsigned rating_rgb = LIGHT_GRAY;
    MuPlayerRank shown = *rank;
    if (status == 2) {
        /* :250-261: "Error" for the rank and the reason in red. */
        name = "Error";
        strcpy(rating, "Failed to get rank");
        rating_rgb = RED;
        shown.known = 0;
    } else if (!rank->known || (status == 0 && rank->order == 0)) {
        /* :102-116: no rank yet while it is fetched shows question marks in gray, beside the
         * unranked art. */
        name = rank_names[0];
        strcpy(rating, QUESTION_MARKS);
        rating_rgb = GRAY;
        memset(&shown, 0, sizeof shown);
        shown.known = 1;
    } else {
        const unsigned total = rank->placement_total ? rank->placement_total : 5;
        name = rank_names[rank->order < 20 ? rank->order : 0];
        if (rank->matches >= total) {
            rating_text(rating, rank->rating);
        } else {
            /* :125-128 ("1 SETS REQUIRED" there). */
            const unsigned left = total - rank->matches;
            sprintf(rating, "%u SET%s REQUIRED", left, left == 1 ? "" : "S");
        }
    }
    line(NAME, name);
    line(RATING, rating);
    color(RATING, rating_rgb);
    panel.rating_len = rating_rgb == GRAY ? 6 : (unsigned) strlen(rating);
    art(&shown);
}

static void note(const char* value, unsigned rgb, float x, float y, float scale)
{
    if (x != panel.note_x || y != panel.note_y) {
        HSD_SisLib_803A746C(panel.text, NOTE, x, y);
        panel.note_x = x; panel.note_y = y;
    }
    if (scale != panel.note_scale) {
        HSD_SisLib_803A7548(panel.text, NOTE, scale, scale);
        panel.note_scale = scale;
    }
    line(NOTE, value);
    color(NOTE, rgb);
}

/* RankInfo.c:275-301: ".", "..", "..." in turn, a step every 15 frames, while the rank is fetched,
 * just after the rating (six tenths a character of it). */
static void loader(void)
{
    static const char* const dots[3] = { ".", "..", "..." };
    note(panel.status == 0 ? dots[(panel.loader / 15) % 3] : "", YELLOW,
         -64.0f + (float) panel.rating_len * 6.0f, 122.4f, .425f);
}

/* Rank Display without the player's own rank (ticket 49): the panel's lines and art go. The set
 * score beside it is not a rank and stays. */
static void hide_rank(void)
{
    line(LABEL, "");
    line(NAME, "");
    line(RATING, "");
    line(NOTE, "");
    mu_rank_badge_free(panel.badge);
    panel.badge = NULL;
    memset(&panel.shown, 0, sizeof panel.shown);
}

static void refresh(void)
{
    MuPlayerRanks ranks;
    int ok = mu_ranked_read_ranks(&ranks);
    int status = ok ? mu_ranked_fetch_status() : 2;
    const MuMatchState* ms = mu_slippi_css_msrb();
    if (status != 0) panel.loader = 0;
    panel.status = status;
    /* Slippi's CSS has no opponent rank, so only the own-rank half of the setting applies here;
     * the setup screen's opponent badge follows the other half (mu_ranked_widgets.c). */
    panel.hidden = !(mu_ranked_rank_visibility() & MU_RANK_SHOW_SELF);
    if (panel.hidden) {
        hide_rank();
    } else if (!panel.revealing) {
        line(LABEL, "Rank");
        rank_panel(&ranks.self, status);
        loader();
    }
    panel.matched = ms->connection_state == MU_SLP_MM_OPPONENT_CONNECTING ||
                    ms->connection_state == MU_SLP_MM_CONNECTION_SUCCESS;
}

/* The rank update (mu_ranked_reveal.c) draws the panel every frame while it runs: the rank and
 * rating it shows, the change after the rating and the art's lift (world units, up). It asks Rank
 * Display itself and does not call this while the player's own rank is off. */
void mu_ranked_rank_reveal(const MuPlayerRank* shown, const char* change, unsigned rgb, float lift)
{
    if (!panel.text) return;
    panel.revealing = 1;
    panel.hidden = 0;
    line(LABEL, "Rank");
    rank_panel(shown, 1);
    note(change, rgb, NOTE_X, NOTE_Y, NOTE_SCALE);
    if (panel.badge) mu_rank_badge_pose(panel.badge, -lift, 1, 1, 0);
}

/* The update is over: the panel's own refresh takes it back on the next frame. */
void mu_ranked_rank_reveal_end(void)
{
    if (!panel.revealing) return;
    panel.revealing = 0;
    panel.frames = 15;
    if (panel.badge) mu_rank_badge_pose(panel.badge, 0, 1, 1, 0);
}

void mu_ranked_rank_enter(void)
{
    HSD_GObj* owner;
    int i;
    /* Like SlippiCSS's chat hooks: the scene arena is discarded on transition,
     * even when destructors aren't run. Never free last scene's stale pointers. */
    memset(&panel, 0, sizeof panel);
    if (!active()) return;
#ifndef NUCLEUS_PUBLIC_BUILD
    mu_ranked_test_enter();
#endif
    panel.text = mu_rank_text_create();
    if (!panel.text) return;
    panel.text->default_kerning = 1;
    panel.text->pos_x = 0;
    panel.text->pos_y = 0;
    panel.text->font_size.x = panel.text->font_size.y = 0.1f;
    for (i = 0; i < LINE_COUNT; ++i) {
        int id = HSD_SisLib_803A6B98(panel.text, line_x[i], line_y[i], "%s", "");
        HSD_SisLib_803A7548(panel.text, id, line_scale[i], line_scale[i]);
        color(id, line_rgb[i]);
    }
    panel.note_x = line_x[NOTE]; panel.note_y = line_y[NOTE]; panel.note_scale = line_scale[NOTE];
    owner = GObj_Create(4, 5, 0x80);
    if (!owner) { free_panel(NULL); return; }
    GObj_InitUserData(owner, 4, free_panel, NULL);
    /* The match result request is issued once per finished set. */
    const unsigned need = (mu_ranked_set()->max_games + 1u) / 2u;
    if (!mu_ranked_set()->result_requested && need &&
        (mu_ranked_set()->score[0] >= need || mu_ranked_set()->score[1] >= need)) {
        mu_ranked_set_mut()->result_requested = mu_ranked_fetch_result() == 0;
    }
    refresh();
}

void mu_ranked_rank_frame(void)
{
    char score[64] = "";
    const MuRankedSet* set;
    const MuMatchState* ms;
    int matched;
    if (!active() || mu_slippi_css_scene_request()) return;
    /* Scene assets can become ready after OnEnter. The badge retries in refresh(). */
    if (!panel.text) mu_ranked_rank_enter();
    if (!panel.text) return;
    ms = mu_slippi_css_msrb();
    matched = ms->connection_state == MU_SLP_MM_OPPONENT_CONNECTING ||
              ms->connection_state == MU_SLP_MM_CONNECTION_SUCCESS;
    /* Cheap cached commands; poll at 4 Hz and immediately on match/disconnect. */
    if (matched != panel.matched || ++panel.frames >= 15) {
        panel.frames = 0;
        refresh();
    }
    if (!panel.revealing && !panel.hidden) {
        loader();
        if (panel.status == 0) ++panel.loader;
    }
    set = mu_ranked_set();
    if (set->cur_game > 1 && set->max_games &&
        (ms->connection_state == MU_SLP_MM_IDLE || matched)) {
        /* By port in the set; the local player's count first, as on the setup screen. */
        const unsigned me = (ms->local_index & 3) == 1, need = (set->max_games + 1u) / 2u;
        const unsigned mine = set->score[me], theirs = set->score[!me];
        /* Build 30 (11-01): a finished set read "Game 2 - 2:0", as if game 2 were next.
         * START resets the set, so this shows only on the CSS the set returned to. */
        if (mine >= need || theirs >= need)
            sprintf(score, "Set %s %u:%u", mine >= need ? "won" : "lost", mine, theirs);
        else if (ms->connection_state == MU_SLP_MM_IDLE)
            /* CTO 11-01: between games a set goes to the setup scene, never this CSS, so an
             * idle CSS below the win count means a player left or the link dropped. */
            sprintf(score, "Set ended early %u:%u", mine, theirs);
        else
            sprintf(score, "Game %u - %u:%u", (unsigned) set->cur_game, mine, theirs);
    }
    score_line(score);
}
