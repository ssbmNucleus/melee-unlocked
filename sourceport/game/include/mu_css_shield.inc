/* Open the full screen from the last name row or the online name plate. */
#include <mu_test_env.h>
#include "mu_css_shield_test.inc"

static char mu_shield_label[] = "Shield Color";

static void mu_shield_open(int door, int port)
{
    const CSSDoor* pick = &mnCharSel_803F0DFC.doors[door];
    HSD_JObj *portrait = NULL, *emblem = NULL;
    if (pick->sel_icon < CSS_NONE) {
        const bool single = mnCharSel_804D6CF5 == 1;
        lb_80011E24(mnCharSel_804D6CC0, &portrait, single ? 0x2D : pick->costume_joint, -1);
        lb_80011E24(mnCharSel_804D6CC0, &emblem, single ? 0x2B : pick->emblem_joint, -1);
    }
    mu_shield_screen(port, mu_slippi_css_online() ? 4 : port, portrait, emblem);
}

static void mu_shield_test_aim(struct CSSCursorData* cursor, u32* trigger)
{
    const u32 aim = *trigger & (HSD_PAD_L | HSD_PAD_R);
    if (!aim || !(*trigger & HSD_PAD_A) || !mu_shield_test_enabled) {
        return;
    }
    const int port = cursor->x4;
    const CSSTagData* tag = mnCharSel_803F0E8C[port].data;
    Point3d origin;
    if (aim == HSD_PAD_L) {
        mnCharSel_TagPlateOrigin(port, &origin);
    } else {
        mnCharSel_TagOrigin(port, &origin);
        const int row = tag->next_tag + (tag->next_tag <= 0x78U);
        origin.y += 0.8f - ((row + 0.5f) * CSS_TAG_ROW_HEIGHT + tag->x8) *
                              tag->name_ls->font_size.y;
    }
    cursor->xC = origin.x;
    cursor->x10 = origin.y;
    *trigger &= ~(HSD_PAD_L | HSD_PAD_R);
}

static bool mu_shield_online_plate(struct CSSCursorData* hand, u32 trigger)
{
    if (hand->x4 != 0 || !mu_slippi_css_online() || hand->x5 == 1 || hand->x5 == 3 ||
        mnCharSel_SquadHolding(0) || mu_online_options_busy() || mu_slippi_css_chat_open() ||
        !mnCharSel_OverTagPlate(hand)) {
        return false;
    }
    CSSTagData* tag = mnCharSel_803F0E8C[0].data;
    if (!tag->state && mu_css_shield_color(4, ~0u) != ~0u) {
        hand->x8 = 1;
        if ((trigger & (HSD_PAD_A | HSD_PAD_START)) == HSD_PAD_A) {
            mu_shield_open(0, mnCharSel_804D6CF0);
            return true;
        }
    }
    return false;
}
