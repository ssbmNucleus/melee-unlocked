/* Online-major Ranked UI data. GPL-3.0-or-later. */
#include <mu_native.h>
#include <mu_ranked.h>
#include <string.h>
#include <mu_wire.gen.h>
#include <mu_chat_settings.h>

static MuRankedSet ranked_set;
MuRankedSet* mu_ranked_set_mut(void) { return &ranked_set; }
const MuRankedSet* mu_ranked_set(void) { return &ranked_set; }
void mu_ranked_set_reset(void)
{
    memset(&ranked_set, 0, sizeof ranked_set);
    /* Practice vs CPU plays the same best of three as Ranked (striking, game 1, then bans and
     * counterpicks), so it teaches the real set (10-31: a one-game practice read as Ranked). */
    ranked_set.max_games = 3;
    ranked_set.cur_game = 1;
    ranked_set.prev_winner = 0xFF;
    memset(ranked_set.game_results, 0xFF, sizeof ranked_set.game_results);
    ranked_set.last_stage_win[0] = ranked_set.last_stage_win[1] = 0xFFFF;
}
static unsigned read_u32(const unsigned char* bytes)
{
    return ((unsigned)bytes[0] << 24) | ((unsigned)bytes[1] << 16) |
           ((unsigned)bytes[2] << 8) | bytes[3];
}

static float read_float(const unsigned char* bytes)
{
    unsigned bits = read_u32(bytes);
    float number;
    memcpy(&number, &bits, sizeof(number));
    return number;
}

static void describe_rank(MuPlayerRank* rank, int index, float ordinal, unsigned updates)
{
    static const char* labels[] = {
        "Unranked", "Bronze I", "Bronze II", "Bronze III",
        "Silver I", "Silver II", "Silver III", "Gold I", "Gold II", "Gold III",
        "Platinum I", "Platinum II", "Platinum III", "Diamond I", "Diamond II", "Diamond III",
        "Master I", "Master II", "Master III", "Grandmaster"
    };
    if (index < 0 || index > 19 || !(ordinal >= -1000000 && ordinal <= 1000000)) return;
    rank->known = 1;
    rank->placed = index > 0;
    rank->tier = index ? 1 + (index - 1) / 3 : 0;
    rank->division = index && index < 19 ? 1 + (index - 1) % 3 : 0;
    rank->order = index;
    rank->rating = (int)(ordinal * 10 + (ordinal < 0 ? -.5f : .5f));
    rank->placement_total = 5;
    rank->matches = updates > 65535 ? 65535 : updates;
    strcpy(rank->label, labels[index]);
}

#if !defined(NUCLEUS_PUBLIC_BUILD)
#include "mu_test_env.h"
long long strtoll(const char* text, char** end, int base);   /* the console's stdlib.h lacks it */
unsigned VIGetRetraceCount(void);
int mu_slippi_ranked_preview(void);   /* shim/mu_slippi_menu.c */
static void put_u32(unsigned char* bytes, unsigned value)
{
    bytes[0] = (unsigned char)(value >> 24); bytes[1] = (unsigned char)(value >> 16);
    bytes[2] = (unsigned char)(value >> 8); bytes[3] = (unsigned char)value;
}
static void put_float(unsigned char* bytes, float number)
{
    unsigned bits;
    memcpy(&bits, &number, sizeof bits);
    put_u32(bytes, bits);
}
/* Test hook for the rank update, in the Ranked character select preview only (an agent copy with
 * --local-peer and MELEE_TEST_RANKED_CSS). MELEE_TEST_RANKED_RESULT=<rank>,<rating>,<sets>,<change>,
 * <rank change>[,<wait>] makes the select one a won set returned to, and stands in for the host's two
 * rank commands as Slippi answers them: GET_RANK gives the rank from before the set until the CSS asks
 * for the set's result (FETCH_RANK), then "being recorded" for <wait> frames (default 60), then the
 * rank after it: rank index 0-19, rating in tenths and rated sets after the set, and the set's rating
 * change in tenths and rank change (slippi_report.cpp fetch_match_result). Presentation only. */
static struct { int read, fetched; unsigned fetch_frame; long long v[6]; } test;
static int test_spec(void)
{
    const char* spec = mu_slippi_ranked_preview() ? mu_test_getenv("MELEE_TEST_RANKED_RESULT") : NULL;
    char* end;
    int i;
    if (test.read) return test.read > 0;
    test.read = -1;
    test.v[5] = 60;
    if (!spec) return 0;
    for (i = 0; i < 6; ++i) {
        test.v[i] = strtoll(spec, &end, 10);
        if (end == spec) return 0;
        spec = end;
        if (*spec != ',') break;
        ++spec;
    }
    if (i < 4 || i > 5 || *spec || test.v[0] < 0 || test.v[0] > 19 || test.v[2] < 1 || test.v[5] < 0 ||
        test.v[0] - test.v[4] < 0 || test.v[0] - test.v[4] > 19) return 0;
    test.read = 1;
    return 1;
}
static int test_rank(unsigned char e3[16])
{
    const long long* v = test.v;
    int after;
    if (!test_spec()) return 0;
    after = test.fetched && VIGetRetraceCount() - test.fetch_frame >= (unsigned)v[5];
    memset(e3, 0, 16);
    e3[0] = 1;
    e3[1] = !test.fetched || after;
    /* Before the set: the rank index and rating without its change, one rated set fewer. */
    e3[2] = (unsigned char)(after ? v[0] : v[0] - v[4]);
    put_float(e3 + 3, (float)(after ? v[1] : v[1] - v[3]) / 10);
    put_u32(e3 + 7, (unsigned)(after ? v[2] : v[2] - 1));
    put_float(e3 + 11, after ? (float)v[3] / 10 : 0);
    e3[15] = (unsigned char)(signed char)(after ? v[4] : 0);
    return 1;
}
void mu_ranked_test_enter(void)
{
    if (!test_spec() || test.fetched) return;
    ranked_set.max_games = 3; ranked_set.cur_game = 3;
    ranked_set.score[0] = 2; ranked_set.score[1] = 0;
}
#endif

/* The host's rank answer (E3): 0 when it could be read. */
static int read_rank(unsigned char e3[16])
{
    unsigned got = 0;
#ifndef NUCLEUS_PUBLIC_BUILD
    if (test_rank(e3)) return 0;
#endif
    return mu_slippi_cmd(MU_CMD_GET_RANK, NULL, 0, e3, 16, &got) || got != 16 ? -1 : 0;
}

/* Ask the host for the finished set's rating change (FETCH_RANK): 0 when sent. */
int mu_ranked_fetch_result(void)
{
#ifndef NUCLEUS_PUBLIC_BUILD
    if (test_spec()) {
        if (!test.fetched) { test.fetched = 1; test.fetch_frame = VIGetRetraceCount(); }
        return 0;
    }
#endif
    return mu_slippi_cmd(MU_CMD_FETCH_RANK, NULL, 0, NULL, 0, NULL);
}

int mu_ranked_fetch_status(void)
{
    unsigned char e3[16];
    if (read_rank(e3) == 0) return e3[1] <= 2 ? e3[1] : 2;
    return 2;
}

unsigned mu_ranked_rank_visibility(void)
{
    unsigned char mask = MU_RANK_SHOW_BOTH;
    mu_slippi_cmd(MU_CMD_GET_RANK_VISIBILITY, NULL, 0, &mask, sizeof mask, NULL);
    return mask;
}

int mu_ranked_read_ranks(MuPlayerRanks* out)
{
    if (!out) return 0;
    memset(out, 0, sizeof *out);
    unsigned char e3[16];
    const MuMatchState* ms = mu_slippi_match_state();
    if (read_rank(e3)) return 0;
    if ((e3[0] & 2) && ms->connection_state == MU_SLP_MM_CONNECTION_SUCCESS && ms->remote_index < 2) {
        unsigned int rating_bits = muw_match_state_rx_ranked_rating(ms->raw, ms->remote_index);
        float rating;
        memcpy(&rating, &rating_bits, sizeof rating);
        describe_rank(&out->opponent, ms->remote_index ? ms->opp_rank : ms->user_rank,
                      rating, muw_match_state_rx_ranked_update_count(ms->raw, ms->remote_index));
    }
    if (!(e3[0] & 1)) return 1;
    /* While a set's result is fetched the host still holds the rank from before it, which the
     * panel shows beside its loader (RankInfo.c:266-278). Rank 0 then is no rank yet, as there. */
    if (e3[1] == 1 || (e3[1] == 0 && e3[2]))
        describe_rank(&out->self, e3[2], read_float(e3 + 3), read_u32(e3 + 7));
    if (ranked_set.result_requested) {
        MuRankResult* result = &out->result;
        result->status = e3[1] == 0 ? MU_RANK_RESULT_RECORDING : MU_RANK_RESULT_ERROR;
        if (e3[1] == 1 && out->self.known) {
            const unsigned updates = read_u32(e3 + 7);
            const float change = read_float(e3 + 11);
            describe_rank(&result->rank_before, (int)e3[2] - (signed char)e3[15],
                          read_float(e3 + 3) - change, updates ? updates - 1 : 0);
            result->rank_after = out->self;
            result->before = result->rank_before.rating;
            result->after = out->self.rating;
            /* The count's length and the note come from this, as RankInfo.c:215-222, 387-391
             * take them: the two ratings in tenths can round a change away. */
            result->change = change;
            result->status = MU_RANK_RESULT_RECORDED;
        }
    }
    return 1;
}

int mu_ranked_read_policy(MuRankedPolicy* out)
{
    if (!out) return 0;
    *out = mu_slippi_ranked_policy();
    return 1;
}
