// Items and Squad Strike online are offered only where their rule exists (slippi_online.h
// items_offered, squad_offered), never in a Vanilla run (--vanilla-only, --vanilla-game). Where a rule
// is not offered, the choice in effect (items_choice, squad_choice: what SendItemsChoice and SendSquad
// send and the verdicts read) is Off whatever the saved "onlineitems"/"onlinesquad" says, the select's
// row is not shown (ITEMS_OTHER_MODE), turning it on is refused, and the saved setting is kept as it is.
// SPDX-License-Identifier: GPL-2.0-or-later
#include "hle/slippi_online.h"
#include "hle/slippi_net.h"
#include "host/host_options.h"
#include "host/gameplay_policy.h"
#include <cstdio>

namespace {
int g_failures = 0;
#define CHECK(cond) do { if (!(cond)) { std::printf("FAIL %s:%d  %s\n", __FILE__, __LINE__, #cond); ++g_failures; } } while (0)
}

int main() {
  namespace online = slippi::online;
  using slippi::Matchmaking;
  host::options.quiet = true;   // the refusals log; no log file from a test
  online::config().items = true;
  online::config().squad = true;

  // A normal run before any session (the online menus): both offered, the saved choices in effect.
  CHECK(online::items_offered() && online::items_choice());
  CHECK(online::items_option().status != online::ITEMS_OTHER_MODE && online::items_option().choice);
  CHECK(online::auto_lcancel_offered(Matchmaking::DIRECT) && !online::auto_lcancel_choice(Matchmaking::DIRECT));
  CHECK(online::set_auto_lcancel_choice(Matchmaking::DIRECT, true) && online::auto_lcancel_option(Matchmaking::DIRECT).choice);
  // Teams offers it too (the Codes menu, ticket 34) and reads the same saved choice.
  CHECK(online::auto_lcancel_offered(Matchmaking::TEAMS) && online::auto_lcancel_choice(Matchmaking::TEAMS));
  CHECK(online::auto_lcancel_option(Matchmaking::TEAMS).status != online::ITEMS_OTHER_MODE);
  for (int mode : {-1, int(Matchmaking::RANKED), int(Matchmaking::UNRANKED), int(Matchmaking::PARTY)}) {
    CHECK(!online::auto_lcancel_offered(mode) && !online::auto_lcancel_choice(mode));
    CHECK(online::auto_lcancel_option(mode).status == online::ITEMS_OTHER_MODE);
  }
  CHECK(online::squad_offered() && online::squad_choice());
  CHECK(online::squad_option().status != online::ITEMS_OTHER_MODE && online::squad_option().choice);

  // A Vanilla run, either way: neither is offered, both are Off in effect, and the saved settings stay on.
  for (int which = 0; which < 2; ++which) {
    if (which == 0) host::gameplay::vanilla_only_session = true;   // --vanilla-only
    else host::options.vanilla_game = true;                         // --vanilla-game
    CHECK(!online::items_offered() && !online::items_choice());
    CHECK(!online::auto_lcancel_offered(Matchmaking::DIRECT) && !online::auto_lcancel_choice(Matchmaking::DIRECT));
    CHECK(online::auto_lcancel_option(Matchmaking::DIRECT).status == online::ITEMS_OTHER_MODE);
    CHECK(!online::auto_lcancel_offered(Matchmaking::TEAMS) && !online::auto_lcancel_choice(Matchmaking::TEAMS));
    CHECK(!online::set_auto_lcancel_choice(Matchmaking::DIRECT, true) && online::config().auto_lcancel.load());
    CHECK(!online::squad_offered() && !online::squad_choice());
    const online::ItemsOption items = online::items_option(), squad = online::squad_option();
    CHECK(items.status == online::ITEMS_OTHER_MODE && !items.choice);
    CHECK(squad.status == online::ITEMS_OTHER_MODE && !squad.choice);
    CHECK(!online::set_items_choice(true) && !online::set_squad_choice(true));   // refused: not offered here
    CHECK(online::set_items_choice(false) && online::set_squad_choice(false));   // already Off in effect
    CHECK(online::config().items.load() && online::config().squad.load());
    host::gameplay::vanilla_only_session = false;
    host::options.vanilla_game = false;
  }

  // Back in a normal run the saved choices are in effect again.
  CHECK(online::items_choice());
  CHECK(online::squad_choice());
  CHECK(online::set_squad_choice(false) && !online::config().squad.load() && !online::squad_choice());
  CHECK(online::set_items_choice(false) && !online::config().items.load() && !online::items_choice());

  if (g_failures == 0) std::printf("online options: all checks passed\n");
  return g_failures == 0 ? 0 : 1;
}
