/* Menu parts use the gallery list and change commands. SPDX-License-Identifier: GPL-2.0-or-later */
#ifndef MU_MENU_PARTS_WIRE_H
#define MU_MENU_PARTS_WIRE_H

enum {
    MU_MENU_PARTS_CATEGORY = 5,
    MU_MENU_PARTS_OPEN = 12,
    MU_MENU_PARTS_PICK,
    MU_MENU_PARTS_BACK,
    MU_MENU_PARTS_LIST = 0x4d50,
};

#define MU_MENU_CURSOR_MATANIM "MenMainCursor_Top_matanim_joint"
#define MU_MENU_PANEL_MATANIM "MenMainPanel_Top_matanim_joint"
#define MU_MENU_PREVIEW_MATANIM "MenMainConTop_Top_matanim_joint"
#define MU_MENU_LETTERING_PREFIX "mu_lettering_"
#define MU_MENU_CURSOR_LETTERING MU_MENU_LETTERING_PREFIX MU_MENU_CURSOR_MATANIM
#define MU_MENU_PANEL_LETTERING MU_MENU_LETTERING_PREFIX MU_MENU_PANEL_MATANIM
#define MU_MENU_PREVIEW_LETTERING MU_MENU_LETTERING_PREFIX MU_MENU_PREVIEW_MATANIM

#ifdef MU_NATIVE
struct _HSD_TexAnim;
struct HSD_MatAnimJoint;
struct _HSD_TexAnim* mu_menu_letter_source(const char* symbol, struct HSD_MatAnimJoint* displayed, int joint);
#endif

#endif
