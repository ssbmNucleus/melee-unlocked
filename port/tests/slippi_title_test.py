"""The native Slippi menu uses the game's built-in row labels and help text."""
import unittest
import online_menu_test as menu


class TitleTest(unittest.TestCase):
    def test_online_play_rows_match_netlee_next(self):
        # Exercise the actual menu-table installation in the game's mnmain.c.
        mnmain = (menu.ROOT / "sourceport/extern/melee/src/melee/mn/mnmain.c").read_text(
            encoding="utf-8", errors="surrogateescape")
        install = menu.fixture.extract(mnmain, "mu_mnmain_install_online_menu")
        # The menu table mn_803EB6B0 and AnimLoopSettings come from menu.STUBS (one shared shape).
        menu.OnlineMenuTest().compile_fixture("slippi-row-labels", menu.STUBS + r"""
AnimLoopSettings mn_803EB57C[] = {{0},{1},{2}}, mn_803EB5A0[] = {{3},{4},{5}},
                 mn_803EB5C4[] = {{6},{7}}, mn_803EB444[3]{};
u16 mn_803EB66C[3];
void mu_slippi_log_online_rows() {}
void mu_slippi_online_menu_think(HSD_GObj*) {}
""" + menu.menu_functions("mu_slippi_menu_count", "mu_slippi_option_unlocked") + install + r"""
int main() {
  // netlee-next's description IDs in display order: Ranked, Unranked, Direct, Teams, Party,
  // Log In, Log Out, and Update. Each app state opens the matching subset of those rows.
  const u16 help[] = {0x645, 0x646, 0x647, 0x64b, 0x64c, 0x648, 0x649, 0x64a};
  const unsigned visible_rows[] = {0x20, 0x1f, 0x80};
  mu_mnmain_install_online_menu();
  auto& online = mn_803EB6B0[MENU_KIND_8];
  assert(online.selection_count == 8 && online.selection_count == mu_slippi_menu_count());
  assert(online.start_frame == 140 && online.think == mu_slippi_online_menu_think);
  for (int row = 0; row < online.selection_count; ++row) {
    assert(online.anim_loop[row].row == row);
    assert(online.description_indices[row] == help[row]);
  }
  for (int state : {MU_SLP_APP_LOGGED_OUT, MU_SLP_APP_LOGGED_IN, MU_SLP_APP_UPDATE}) {
    slp.app_state = state;
    unsigned rows = 0;
    for (int row = 0; row < online.selection_count; ++row) {
      if (mu_slippi_option_unlocked(row)) rows |= 1u << row;
    }
    assert(rows == visible_rows[state]);
  }
}
""")


if __name__ == "__main__":
    unittest.main()
