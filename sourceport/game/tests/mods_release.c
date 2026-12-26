/* The Mods menu's release switches, the game's half (shim/mu_mods_menu.c, the production functions): the
 * host hands over which categories are on (MU_CMD_MOD_BROWSER 8's second byte, release_scope.h mask()).
 * Both menus hide disabled Fighters. Browse says "Coming soon." for other disabled categories.
 * Check the visible rows, descriptions and return from the gallery. The host's half (the table, the
 * settings lines, the byte, the online bit): port/tests/release_scope_test.cpp. */
#include <assert.h>
#include <stddef.h>
#include <stdio.h>
#include <string.h>

typedef struct HSD_Text { int unused; } HSD_Text;
typedef struct MuModsCategory {
    const char* name;
    const char* browse_words;
    const char* manage_words;
} MuModsCategory;
enum { MU_MODS_CATEGORIES = 6 };
#define CATEGORY_ROWS MU_MODS_CATEGORIES
#define MODS_KIND 35

static const MuModsCategory characters = {"Characters", "Skins for the fighters.", "Character skins you installed."},
                            stages = {"Stages", "Skins for the stages.", "Stage skins you installed."},
                            effects = {"Effects", "Effects for the fighters.", "Effects you installed."},
                            mu_mods_category_fighters = {"Fighters", "New fighters to play offline.", "Fighters you installed."},
                            new_stages = {"New Stages", "New stages for versus.", "New stages you installed."},
                            menus = {"Menus", "Choose a menu post and pick its parts.", "Menu mods you installed."};
static const MuModsCategory* mu_mods_categories[MU_MODS_CATEGORIES] = {&characters, &stages, &effects,
                                                      &mu_mods_category_fighters, &new_stages, &menus};

static int enabled = 1, manage;
static unsigned char categories_on;
static const char* said;   /* the description line last written */
static void mu_slippi_menu_description(HSD_Text* text, const char* words)
{
    (void) text;
    said = words;
}

#include "category_on_body.h"
#include "category_visible_body.h"
#include "mu_mods_menu_category_body.h"
#include "category_row_body.h"
#include "mu_mods_menu_rows_body.h"
#include "mu_mods_menu_available_body.h"
#include "mu_mods_menu_describe_body.h"

static const char* words_of(int row)
{
    HSD_Text text;
    said = NULL;
    mu_mods_menu_describe(&text, MODS_KIND, row);
    return said ? said : "";
}

int main(void)
{
    int row;
    /* Release default: New Stages follows Particles in both menus. */
    categories_on = 0x37;
    for (manage = 0; manage <= 1; ++manage) {
        assert(mu_mods_menu_rows() == 5 && mu_mods_menu_category(5) == -1);
        for (row = 0; row < 5; ++row) {
            int id = row < 3 ? row : row + 1;
            const MuModsCategory* item = mu_mods_categories[id];
            assert(mu_mods_menu_category(row) == id && mu_mods_menu_available(row));
            assert(category_row(id) == row);
            assert(strcmp(words_of(row), manage ? item->manage_words : item->browse_words) == 0);
        }
    }

    /* "modsparticles 0" and "modsmenus 0" hide their rows in Manage. */
    categories_on = 0x13;
    manage = 0;
    assert(!mu_mods_menu_available(2) && strcmp(words_of(2), "Coming soon.") == 0);
    assert(mu_mods_menu_available(3) && strcmp(words_of(3), new_stages.browse_words) == 0);
    assert(!mu_mods_menu_available(4) && strcmp(words_of(4), "Coming soon.") == 0);
    manage = 1;
    assert(mu_mods_menu_rows() == 3 && mu_mods_menu_category(2) == 4);

    /* Enable Fighters and Menus, disable New Stages. Manage previews use categories 3 and 5. */
    categories_on = 0x2B;
    assert(mu_mods_menu_rows() == 4 && mu_mods_menu_category(2) == 3 && mu_mods_menu_category(3) == 5);
    assert(strcmp(words_of(2), "Fighters you installed.") == 0);

    /* "modsfighters 1" restores Fighters in both menus. */
    categories_on = 0x3F;
    for (manage = 0; manage <= 1; ++manage) {
        assert(mu_mods_menu_rows() == 6 && mu_mods_menu_category(3) == 3);
        assert(strcmp(words_of(3), manage ? "Fighters you installed." : "New fighters to play offline.") == 0);
        for (row = 0; row < 6; ++row) assert(mu_mods_menu_available(row) && strcmp(words_of(row), "Coming soon.") != 0);
    }
    for (int stages_on = 0; stages_on <= 1; ++stages_on) {
        for (int menus_on = 0; menus_on <= 1; ++menus_on) {
            mu_mods_categories[4] = stages_on ? &new_stages : NULL;
            mu_mods_categories[5] = menus_on ? &menus : NULL;
            for (manage = 0; manage <= 1; ++manage) {
                assert(mu_mods_menu_rows() == 4 + stages_on + menus_on);
                if (stages_on) assert(mu_mods_menu_category(4) == 4);
                if (menus_on) {
                    assert(mu_mods_menu_category(4 + stages_on) == 5);
                    assert(strcmp(words_of(4 + stages_on), manage ? menus.manage_words : menus.browse_words) == 0);
                }
            }
        }
    }
    printf("mods release switches (game): all checks passed\n");
    return 0;
}
