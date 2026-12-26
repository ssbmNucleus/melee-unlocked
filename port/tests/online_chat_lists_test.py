"""Run the production chat phrase reply and the Ranked character-select rank panel with stubs.

ticket: the character select's phrase table (what each seat's D-pad messages read as) is each seat's
        list from the match ticket; before a ticket, seat 1 is the profile's list, or Slippi's defaults
        without a profile. Each new ticket replaces the table.
rank:   the rank panel follows each of the four Rank Display choices (Off, Your rank, Opponent, Both).
        It is Slippi's (ticket 70) and shows only the player's own rank, so only that half applies.

--source runs the checks on another checkout's production files (the stubs stay this checkout's).
"""
import argparse
from pathlib import Path
import re

from online_menu_test import OnlineMenuTest, ROOT, fixture


def chat_functions(source):
    online = (source / "port/runtime/hle/slippi_online.cpp").read_text(encoding="utf-8")
    alias = re.search(r"^using ChatPhrases = [^\n]*\n", online, re.MULTILINE)
    helpers = [fixture.extract(online, name) for name in ("chat_phrases_by_seat", "append_chat_phrases")
               if re.search(r"\b" + name + r"\(", online)]
    return (alias.group() if alias else "") + "".join(helpers) + fixture.extract(online, "handle_get_player_settings")


TICKET_STUBS = r"""
#include <array>
#include <cassert>
#include <cstdint>
#include <cstdio>
#include <string>
#include <vector>
#include <mu_chat_settings.h>

using Phrases = std::vector<std::string>;
struct User {
    static Phrases GetDefaultChatMessages() { return Phrases(MU_CHAT_SLOTS, "default"); }
    Phrases profile = GetDefaultChatMessages();
    Phrases GetUserChatMessages() const { return profile; }
} user;
struct UserInfo { int port; Phrases chat_messages; };
struct Matchmaking {
    std::vector<UserInfo> players;
    int local = 0;   // the local player's seat, port - 1
    std::vector<UserInfo> GetPlayerInfo(int* local_index = nullptr) const {
        if (local_index) *local_index = local;
        return players;
    }
    int LocalPlayerIndex() const { return local; }
} matchmaking;
static User* g_user = &user;
static Matchmaking* g_matchmaking = &matchmaking;
static std::string convert_string_for_game(const std::string& value, int length) {
    std::string text = value;
    text.resize(2 * length + 1);
    return text;
}
"""

TICKET_CHECKS = r"""
static std::string at(const std::vector<uint8_t>& reply, size_t offset) {
    return reinterpret_cast<const char*>(reply.data() + offset);
}
static std::string received(unsigned seat, unsigned index) {
    std::vector<uint8_t> reply;
    handle_get_player_settings(reply);
    assert(reply.size() == 4 * MU_CHAT_SLOTS * MU_CHAT_TEXT_BYTES);
    return at(reply, (seat * MU_CHAT_SLOTS + index) * MU_CHAT_TEXT_BYTES);
}
#define EXPECT(value, expected) do { const std::string got = (value); if (got != (expected)) { \
    std::printf("FAIL %s: got \"%s\", expected \"%s\"\n", #value, got.c_str(), expected); return 1; } } while (0)
int main() {
    // Before a ticket, seat 1 is this player: Slippi's defaults without a profile, then the profile's.
    g_user = nullptr;
    EXPECT(received(0, 4), "default");
    g_user = &user;
    user.profile[4] = "profile phrase";
    EXPECT(received(0, 4), "profile phrase");
    EXPECT(received(1, 4), "default");

    // A ticket that differs from the profile at index 4, with this player in seat 2 and listed first.
    Phrases mine = User::GetDefaultChatMessages(), theirs = User::GetDefaultChatMessages();
    mine[4] = "ticket phrase";
    theirs[4] = "other seat";
    matchmaking.players = {{2, mine}, {1, theirs}};
    matchmaking.local = 1;
    EXPECT(received(1, 4), "ticket phrase");
    EXPECT(received(0, 4), "other seat");

    // The next ticket replaces both lists; seat 1 this time.
    mine[4] = "next ticket";
    matchmaking.players = {{1, mine}, {2, theirs}};
    matchmaking.local = 0;
    EXPECT(received(0, 4), "next ticket");
    EXPECT(received(1, 4), "other seat");

    matchmaking.players.clear();
    EXPECT(received(0, 4), "profile phrase");
    std::puts("Receive table: defaults, then the profile, then each seat's ticket list, replaced by each ticket");
}
"""


def check_ticket(source):
    compile_fixture("chat-ticket", TICKET_STUBS + chat_functions(source) + TICKET_CHECKS)


RANK_STUBS = r"""
#include "ranked_ui_renderer.h"
#include <mu_chat_settings.h>
#include <mu_commands.h>
struct MuRankBadge { MuPlayerRank rank; bool art_only; };
static unsigned badge_count;
MuRankBadge* mu_rank_badge_create(HSD_GObj*, float, float, float, const MuPlayerRank* rank) {
    ++badge_count;
    return new MuRankBadge{*rank, false};
}
void mu_rank_badge_art_only(MuRankBadge* badge) { badge->art_only = true; }
void mu_rank_badge_set(MuRankBadge* badge, const MuPlayerRank* rank) { badge->rank = *rank; }
void mu_rank_badge_free(MuRankBadge* badge) { if (badge) { --badge_count; delete badge; } }
void mu_rank_badge_pose(MuRankBadge*, float, float, float, float) {}
MuRankedSet* mu_ranked_set_mut() { return &set; }
int mu_ranked_fetch_status() { return 1; }   // fetched
int mu_ranked_fetch_result() { return 0; }
void mu_ranked_test_enter() {}
"""

RANK_CHECKS = r"""
int main() {
    ranks.self.known = ranks.self.placed = ranks.opponent.known = ranks.opponent.placed = 1;
    ranks.self.order = 7; ranks.self.matches = 40; ranks.self.placement_total = 5;
    ranks.opponent.order = 5; ranks.opponent.matches = 40; ranks.opponent.placement_total = 5;
    std::strcpy(ranks.self.label, "Gold I");
    std::strcpy(ranks.opponent.label, "Silver II");
    ranks.self.rating = 16060;
    ranks.opponent.rating = 12941;
    // Slippi's CSS panel (ticket 70) has no opponent rank: the Opponent half of the setting governs
    // the setup screen's badge, and here only the player's own rank comes and goes.
    const struct { u8 setting; const char* name; bool self; } cases[] = {
        {MU_RANK_SHOW_BOTH, "Both", true}, {MU_RANK_SHOW_SELF, "Your rank", true},
        {MU_RANK_SHOW_OPPONENT, "Opponent", false}, {0, "Off", false},
        {MU_RANK_SHOW_BOTH, "Both again", true},
    };
    rank_visibility = cases[0].setting;
    mu_ranked_rank_enter();
    CHECK(panel.text);
    for (const auto& c : cases) {
        rank_visibility = c.setting;
        for (int frame = 0; frame < 15; ++frame) mu_ranked_rank_frame();   // the panel polls at 4 Hz
        const auto& rows = panel.text->rows;
        std::printf("%-10s \"%s\" \"%s\" \"%s\" \"%s\"\n", c.name, rows[LABEL].value.c_str(),
                    rows[NAME].value.c_str(), rows[RATING].value.c_str(), rows[NOTE].value.c_str());
        CHECK(rows[LABEL].value == (c.self ? "Rank" : ""));
        CHECK(rows[NAME].value == (c.self ? "GOLD 1" : ""));
        CHECK(rows[RATING].value == (c.self ? "1606.0" : ""));
        CHECK(rows[NOTE].value.empty());
        for (const auto& row : rows)
            CHECK(row.value.find("SILVER") == std::string::npos && row.value.find("1294") == std::string::npos);
        CHECK(bool(panel.badge) == c.self);
        CHECK(badge_count == unsigned(c.self));
    }
    free_panel(nullptr);
    CHECK(text_count == 0 && badge_count == 0);
    std::puts("Off and Opponent hide the player's rank, rating and art; Your rank and Both show them");
}
"""


def check_rank(source):
    shim = source / "sourceport/game/shim"
    rank_set = (shim / "mu_ranked_set.c").read_text(encoding="utf-8")
    # The production setting read, where the checkout has one (the panel calls it every refresh).
    visibility = (fixture.extract(rank_set, "mu_ranked_rank_visibility")
                  if "mu_ranked_rank_visibility(void)" in rank_set else "")
    production = "\n".join(((shim / "mu_rank_text.h").read_text(encoding="utf-8"), visibility,
                            (shim / "mu_ranked_rank.c").read_text(encoding="utf-8")))
    # The facade stands in for the disc, SIS and host headers.
    production = re.sub(r"^#include .*\n", "", production, flags=re.MULTILINE)
    compile_fixture("rank-visibility", RANK_STUBS + production + RANK_CHECKS)


def compile_fixture(name, program):
    OnlineMenuTest().compile_fixture(name, program, "-I", str(ROOT / "port/tests"),
                                     "-I", str(ROOT / "port/runtime/abi"),
                                     "-I", str(ROOT / "sourceport/game/include"))


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("check", choices=("ticket", "rank"))
    parser.add_argument("--source", type=Path, default=ROOT, help="checkout whose production files are run")
    args = parser.parse_args()
    (check_ticket if args.check == "ticket" else check_rank)(args.source.resolve())
