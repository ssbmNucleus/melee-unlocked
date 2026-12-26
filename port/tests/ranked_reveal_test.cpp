// The rank update's timeline (sourceport/game/shim/mu_ranked_reveal.c), a port of Slippi's
// Scenes/CSS/RankInfo/RankInfo.c:190-435 (slippi-ssbm-c d7174ca): what the CSS rank panel's local
// column shows, and which sound starts, on every frame after a set's result arrives.
// SPDX-License-Identifier: GPL-3.0-or-later
#define MU_RANKED_REVEAL_TEST
#include "mu_ranked_reveal.c"
#include <cstdlib>
#include <cstring>
#include <iostream>
#include <string>
#include <vector>

static unsigned checks;
#define CHECK(x) do { ++checks; if (!(x)) { std::cerr << __LINE__ << ": " << #x << '\n'; std::exit(1); } } while (0)

// The game's side of the update, recorded: every sound as it reaches the driver, and the select
// frame on which the self-update guard was first released.
struct Sound { int id, volume, pan, track, channel; };
static std::vector<Sound> sounds;
static unsigned select_frame;
static int first_release;
int HSD_AudioSFXStartParam(int sound_id, unsigned char volume, unsigned char pan, int track, int channel)
{
    sounds.push_back({sound_id, volume, pan, track, channel});
    return 0;
}
static unsigned reports, draws, ends;
static bool panel_drawn;   // the panel is showing the update (between a draw and its end)
void OSReport(const char*, ...) { ++reports; }
void mu_ranked_update_result_shown() { if (first_release < 0) first_release = (int)select_frame; }
void mu_ranked_rank_reveal(const MuPlayerRank*, const char*, unsigned, float) { ++draws; panel_drawn = true; }
void mu_ranked_rank_reveal_end() { ++ends; panel_drawn = false; }

// A fresh select with the same answer from the host on each of its frames, as
// mu_ranked_reveal_frame passes it on. owed: the set that came back has a winner. shown(frame):
// Rank Display shows the player's own rank on that frame (ticket 49).
static bool always(unsigned) { return true; }
static void run_select(const MuRankResult& r, unsigned frames, int owed = 1, bool (*shown)(unsigned) = always)
{
    std::memset(&reveal, 0, sizeof reveal);
    sounds.clear();
    first_release = -1;
    reports = draws = ends = 0;
    panel_drawn = false;
    for (select_frame = 0; select_frame < frames; ++select_frame)
        reveal_step(&r, owed, 0, shown(select_frame));
}

static MuPlayerRank rank(unsigned order, int rating, unsigned matches, const char* label)
{
    MuPlayerRank r;
    std::memset(&r, 0, sizeof r);
    r.known = 1; r.placed = order > 0; r.order = (MuRankU16)order; r.rating = rating;
    r.matches = (MuRankU16)matches; r.placement_total = 5;
    std::strncpy(r.label, label, sizeof r.label - 1);
    return r;
}

static MuRankResult result(const MuPlayerRank& before, const MuPlayerRank& after)
{
    MuRankResult r;
    std::memset(&r, 0, sizeof r);
    r.status = MU_RANK_RESULT_RECORDED;
    r.rank_before = before; r.rank_after = after;
    r.before = before.rating; r.after = after.rating;
    r.change = (float)(after.rating - before.rating) / 10;
    return r;
}

// Every frame of one update, from the result's arrival (frame 0) to the frame the change goes.
static std::vector<MuRevealView> play(const MuRankResult& r, int reduced = 0)
{
    MuReveal s;
    std::vector<MuRevealView> frames;
    if (!reveal_begin(&s, &r, reduced)) return frames;
    for (;;) {
        MuRevealView v;
        reveal_view(&s, &v);
        frames.push_back(v);
        if (v.done || frames.size() > 1000) break;
        ++s.frame;
    }
    return frames;
}

// The frame on which Slippi's timer reads t.
static const MuRevealView& at(const std::vector<MuRevealView>& f, unsigned t) { return f.at(t + 1); }

static unsigned count_sound(const std::vector<MuRevealView>& f, int sound, int volume)
{
    unsigned n = 0;
    for (const auto& v : f) n += v.sound == sound && v.volume == volume;
    return n;
}

static void gain()
{
    // Gold II 1575.8 -> 1590.4: a change of 14.6 counts over 70 frames.
    const auto f = play(result(rank(8, 15758, 39, "Gold II"), rank(8, 15904, 40, "Gold II")));
    CHECK(f.size() == 1 + 70 + 10 + 200);
    CHECK(f[0].shown.rating == 15758 && !f[0].note[0] && !f[0].sound && !f[0].release);
    CHECK(at(f, 0).shown.rating == 15758 && !at(f, 0).sound);
    CHECK(at(f, 1).shown.rating == 15758 + 2 && at(f, 1).sound == 0xBB && at(f, 1).volume == 150);
    CHECK(at(f, 2).shown.rating == at(f, 1).shown.rating && !at(f, 2).sound);   // odd frames only
    CHECK(at(f, 69).shown.rating == 15758 + (146 * 69 + 35) / 70);
    CHECK(at(f, 70).shown.rating == 15904 && !at(f, 70).sound);
    CHECK(count_sound(f, 0xBB, 150) == 35);
    for (unsigned t = 1; t < 70; ++t) CHECK(at(f, t).shown.rating >= at(f, t - 1).shown.rating);
    CHECK(!at(f, 75).note[0]);
    CHECK(std::string(at(f, 76).note) == "\x81\x7B" "14.6" && at(f, 76).note_rgb == 0x03FC1C);
    CHECK(at(f, 76).sound == 0x69 && at(f, 76).volume == 255 && count_sound(f, 0x69, 255) == 1);
    CHECK(!at(f, 79).release && at(f, 80).release);
    CHECK(at(f, 80).sound == 0xD0 && at(f, 80).volume == 255);   // the rank stays: Slippi's 0xD0
    CHECK(at(f, 278).note[0] && !at(f, 279).note[0] && at(f, 279).done);
    for (const auto& v : f) CHECK(v.lift == 0 && std::string(v.shown.label) == "Gold II");
}

static void loss()
{
    const auto f = play(result(rank(8, 15725, 39, "Gold II"), rank(8, 15602, 40, "Gold II")));
    CHECK(f.size() == 1 + 70 + 10 + 200);
    CHECK(at(f, 1).sound == 0xEA && at(f, 1).volume == 100 && count_sound(f, 0xEA, 100) == 35);
    for (unsigned t = 1; t < 70; ++t) CHECK(at(f, t).shown.rating <= at(f, t - 1).shown.rating);
    CHECK(at(f, 70).shown.rating == 15602);
    CHECK(std::string(at(f, 76).note) == "\x81\x7C" "12.3" && at(f, 76).note_rgb == 0xFF0000);
    CHECK(at(f, 76).sound == 0x19E && at(f, 80).sound == 0xD0);
}

static void rank_up()
{
    // Gold I 1537.4 -> Gold II 1556.3 (+18.9).
    const auto f = play(result(rank(7, 15374, 39, "Gold I"), rank(8, 15563, 40, "Gold II")));
    CHECK(std::string(f[0].shown.label) == "Gold I" && f[0].shown.order == 7);
    CHECK(std::string(at(f, 75).shown.label) == "Gold I" && at(f, 75).shown.rating == 15563);
    CHECK(std::string(at(f, 76).shown.label) == "Gold II" && at(f, 76).shown.order == 8);
    CHECK(at(f, 69).lift == 0 && at(f, 70).lift > 0 && at(f, 78).lift > 0 && at(f, 79).lift == 0);
    CHECK(at(f, 74).lift == 1.0f && at(f, 72).lift < at(f, 74).lift);
    CHECK(at(f, 80).sound == 0xAA && at(f, 80).volume == 255);
    const auto down = play(result(rank(8, 15620, 39, "Gold II"), rank(7, 15480, 40, "Gold I")));
    CHECK(at(down, 80).sound == 0xBE && std::string(at(down, 76).shown.label) == "Gold I");
}

static void lengths()
{
    CHECK(play(result(rank(8, 15000, 39, "Gold II"), rank(8, 15099, 40, "Gold II"))).size() == 1 + 35 + 210);
    CHECK(play(result(rank(8, 15000, 39, "Gold II"), rank(8, 15100, 40, "Gold II"))).size() == 1 + 70 + 210);
    CHECK(play(result(rank(8, 15000, 39, "Gold II"), rank(8, 14801, 40, "Gold II"))).size() == 1 + 70 + 210);
    CHECK(play(result(rank(8, 15000, 39, "Gold II"), rank(9, 15200, 40, "Gold III"))).size() == 1 + 140 + 210);
}

static void pending()
{
    // No change means the result did not go through (RankInfo.c:408-413).
    const auto f = play(result(rank(8, 15000, 40, "Gold II"), rank(8, 15000, 40, "Gold II")));
    CHECK(count_sound(f, 0xD0, 0) == 17 && at(f, 1).sound == 0xD0 && at(f, 1).volume == 0);
    CHECK(std::string(at(f, 41).note) == "result pending" && at(f, 41).note_rgb == 0xFFC800);
    CHECK(!at(f, 41).sound && at(f, 45).sound == 0xD0 && at(f, 45).volume == 255);
}

static void placement()
{
    // The fifth set places the player: the count runs from the placement rating, the rank swaps in.
    auto before = rank(0, 14448, 4, "Unranked"), after = rank(7, 14800, 5, "Gold I");
    const auto f = play(result(before, after));
    CHECK(f.size() == 1 + 140 + 210);
    // Unranked with the set count after the set (RankInfo.c:226-230): its rating line is the rating.
    CHECK(!f[0].shown.placed && f[0].shown.order == 0 && f[0].shown.matches == 5);
    CHECK(f[0].shown.rating == 14448 && at(f, 140).shown.rating == 14800 && at(f, 140).shown.order == 0);
    CHECK(at(f, 146).shown.placed && std::string(at(f, 146).shown.label) == "Gold I");
    CHECK(at(f, 150).sound == 0xAA);
    // Still placing after the set: no update; the panel shows the rank after it.
    MuReveal s;
    const MuRankResult placing = result(rank(0, 14000, 2, "Unranked"), rank(0, 14200, 3, "Unranked"));
    CHECK(!reveal_begin(&s, &placing, 0) && !s.running);
}

static void reduced()
{
    const auto f = play(result(rank(7, 15374, 39, "Gold I"), rank(8, 15563, 40, "Gold II")), 1);
    CHECK(f.size() == 1 + 210 && f[0].shown.rating == 15374 && at(f, 0).shown.rating == 15563);
    CHECK(count_sound(f, 0xBB, 150) == 0 && at(f, 6).sound == 0x69 && at(f, 10).sound == 0xAA);
    for (const auto& v : f) CHECK(v.lift == 0);
}

static void not_recorded()
{
    MuReveal s;
    MuRankResult r = result(rank(8, 15000, 39, "Gold II"), rank(8, 15100, 40, "Gold II"));
    for (MuRankU8 status : {MU_RANK_RESULT_NONE, MU_RANK_RESULT_RECORDING, MU_RANK_RESULT_ERROR}) {
        r.status = status;
        CHECK(!reveal_begin(&s, &r, 0) && !s.running);
    }
    char line[160];
    const MuRankResult up = result(rank(7, 15374, 39, "Gold I"), rank(8, 15563, 40, "Gold II"));
    reveal_shown_line(&up, line);
    CHECK(std::string(line) == "slippi: ranked reveal shown: Gold I 1537.4 -> Gold II 1556.3 (+18.9)\n");
}

static void playback()
{
    // Every cue reaches the sound driver as Slippi's SFX_PlayRaw sends it (RankInfo.c:368-371,
    // 381, 401, 406): its own volume, pan 64, track 0 and channel 0.
    run_select(result(rank(8, 15758, 39, "Gold II"), rank(8, 15904, 40, "Gold II")), 400);
    CHECK(sounds.size() == 35 + 2);
    for (const auto& s : sounds) CHECK(s.pan == 64 && s.track == 0 && s.channel == 0);
    for (unsigned i = 0; i < 35; ++i) CHECK(sounds[i].id == 0xBB && sounds[i].volume == 150);
    CHECK(sounds[35].id == 0x69 && sounds[35].volume == 255);
    CHECK(sounds[36].id == 0xD0 && sounds[36].volume == 255);
    CHECK(first_release == 1 + 80);
    run_select(result(rank(8, 15725, 39, "Gold II"), rank(8, 15602, 40, "Gold II")), 400);
    CHECK(sounds.size() == 35 + 2 && sounds[0].id == 0xEA && sounds[0].volume == 100);
    CHECK(sounds[35].id == 0x19E && sounds[35].volume == 255);
    run_select(result(rank(7, 15374, 39, "Gold I"), rank(8, 15563, 40, "Gold II")), 400);
    CHECK(sounds.back().id == 0xAA && sounds.back().volume == 255 && sounds.back().channel == 0);
    run_select(result(rank(8, 15000, 40, "Gold II"), rank(8, 15000, 40, "Gold II")), 400);
    CHECK(sounds.size() == 17 + 1 && sounds[0].id == 0xD0 && sounds[0].volume == 0 && sounds[0].pan == 64);
}

static void guard()
{
    MuRankResult r;
    std::memset(&r, 0, sizeof r);
    // A set that came back to select with no winner (a disconnect in game one at 0-0, a setup
    // abort before anyone won) asks for no result: the self-update guard goes on the first frame.
    r.status = MU_RANK_RESULT_NONE;
    run_select(r, 300, 0);
    CHECK(first_release == 0 && sounds.empty());
    // A won set whose request has not gone out yet, and one being recorded, wait 126 frames.
    run_select(r, 300, 1);
    CHECK(first_release == 125);
    r.status = MU_RANK_RESULT_RECORDING;
    run_select(r, 300, 1);
    CHECK(first_release == 125);
    // An error releases at once; so does a set still in placements, with nothing to play.
    r.status = MU_RANK_RESULT_ERROR;
    run_select(r, 3, 1);
    CHECK(first_release == 0);
    run_select(result(rank(0, 14000, 2, "Unranked"), rank(0, 14200, 3, "Unranked")), 3, 1);
    CHECK(first_release == 0 && sounds.empty());
}

static void host_change()
{
    // The count's length and the note come from the host's change, unrounded (RankInfo.c:215-222,
    // 387-391), not from the two ratings rounded to tenths.
    // 1600.0 +9.96: the ratings read 1600.0 and 1610.0, but it counts as under 10.
    MuRankResult r = result(rank(8, 16000, 39, "Gold II"), rank(8, 16100, 40, "Gold II"));
    r.change = 9.96f;
    auto f = play(r);
    CHECK(f.size() == 1 + 35 + 210 && at(f, 35).shown.rating == 16100);
    CHECK(std::string(at(f, 41).note) == "\x81\x7B" "10.0" && at(f, 41).sound == 0x69);
    // +19.96 counts as under 20.
    r = result(rank(8, 16000, 39, "Gold II"), rank(8, 16200, 40, "Gold II"));
    r.change = 19.96f;
    f = play(r);
    CHECK(f.size() == 1 + 70 + 210 && std::string(at(f, 76).note) == "\x81\x7B" "20.0");
    // 1599.98 -> 1600.04: both ratings read 1600.0, but the change is +0.06. It ticks up and shows
    // +0.1, not "result pending".
    r = result(rank(8, 16000, 39, "Gold II"), rank(8, 16000, 40, "Gold II"));
    r.change = .06f;
    f = play(r);
    CHECK(f.size() == 1 + 35 + 210 && count_sound(f, 0xBB, 150) == 17 && count_sound(f, 0xD0, 0) == 0);
    for (unsigned t = 0; t <= 35; ++t) CHECK(at(f, t).shown.rating == 16000);
    CHECK(std::string(at(f, 41).note) == "\x81\x7B" "0.1" && at(f, 41).note_rgb == 0x03FC1C);
    CHECK(at(f, 41).sound == 0x69 && at(f, 41).volume == 255);
    run_select(r, 400);
    CHECK(sounds.size() == 17 + 2 && sounds[0].id == 0xBB && sounds[0].volume == 150);
    char line[160];
    reveal_shown_line(&r, line);
    CHECK(std::string(line) == "slippi: ranked reveal shown: Gold II 1600.0 -> Gold II 1600.0 (+0.1)\n");
    // A loss the same way: -0.04 between two ratings that read the same.
    r.change = -.04f;
    f = play(r);
    CHECK(count_sound(f, 0xEA, 100) == 17 && std::string(at(f, 41).note) == "\x81\x7C" "0.0");
}

static bool never(unsigned) { return false; }
static bool from_40(unsigned frame) { return frame >= 40; }
static bool until_40(unsigned frame) { return frame < 40; }

static void rank_display()
{
    // Rank Display with the player's own rank off (ticket 49): nothing of the update is drawn and
    // no sound plays, but the guard still goes when the update would have released it.
    const MuRankResult up = result(rank(7, 15374, 39, "Gold I"), rank(8, 15563, 40, "Gold II"));
    run_select(up, 400, 1, never);
    CHECK(draws == 0 && ends == 0 && sounds.empty() && reports == 0 && !panel_drawn);
    CHECK(first_release == 1 + 80 && reveal.finished);
    // Shown throughout: one log line, the panel drawn to the end and then handed back.
    run_select(up, 400);
    CHECK(reports == 1 && draws == 1 + 70 + 210 && ends == 1 && !panel_drawn && sounds.size() == 35 + 2);
    // Turned on part way (select frame 40 is t = 39): the update picks up where its timeline is,
    // with the sounds from then on.
    run_select(up, 400, 1, from_40);
    CHECK(draws == 281 - 40 && !panel_drawn && first_release == 1 + 80);
    CHECK(sounds.size() == 16 + 2 && sounds[0].id == 0xBB);   // ticks at t = 39, 41, ... 69
    // Turned off part way: the panel is handed back at once and the sounds stop.
    run_select(up, 400, 1, until_40);
    CHECK(ends == 1 && !panel_drawn && sounds.size() == 19 && first_release == 1 + 80);   // t = 1 ... 37
}

int main()
{
    gain(); loss(); rank_up(); lengths(); pending(); placement(); reduced(); not_recorded(); playback();
    guard(); host_change(); rank_display();
    std::cout << "Ranked rank update: " << checks << " checks passed\n";
}
