/* The Mods menu's labels and headings, cut from the disc's own lettering (shim/mu_mods_lettering.c):
 * what shim/mu_mods_menu.c puts in place, and what each category descriptor's label is made of.
 * SPDX-License-Identifier: GPL-2.0-or-later */
#ifndef MU_MODS_LETTERING_H
#define MU_MODS_LETTERING_H

#include <sysdolphin/baselib/jobj.h>
#include <sysdolphin/baselib/mobj.h>
#include <sysdolphin/baselib/tobj.h>

#include "mu_mods_categories.h"

enum { LW = 176, LH = 30, LBYTES = 176 * 32, HW = 168, HH = 28, HBYTES = 168 * 32 / 2 };
/* The labels: the main menu's three, then one a category in the table's order; the Effects
 * category's ("Particles") is also the one the categories' third row shows (mu_mods_menu_load). */
enum { MODS, BROWSE, MANAGE, DISPLAY_CODES, CHARACTERS, PARTICLES = CHARACTERS + 2, LABELS = CHARACTERS + MU_MODS_CATEGORIES };

#include "mu_mods_letter_parts.h"

/* mu_mods_walk()'s finds: the texture animations of one joint. */
typedef struct Tables { HSD_TexAnim* anim[4]; int count; } Tables;

extern HSD_ImageDesc mu_mods_label_desc[LABELS];
/* A category's label dimmed, for its row while the release has it off (as the menus dim a locked row,
 * shim/mu_mex_menu.c): each pixel at 2/5 of its intensity, its alpha kept. */
extern HSD_ImageDesc mu_mods_label_dim_desc[MU_MODS_CATEGORIES];
extern HSD_ImageDesc mu_mods_heading_desc;
extern int mu_mods_composed;       /* 1 built, -1 the disc's pictures are not the ones the letters come from */
extern HSD_ImageDesc mu_mods_preview_desc;
extern int mu_mods_more_composed;  /* 1 built, -1 not the 1.02 pictures (the preview and Gallery keep theirs) */
int mu_mods_walk(HSD_MatAnimJoint* joint, int index, int want, Tables* out, int depth);
int mu_mods_build(HSD_TexAnim* cursor, HSD_TexAnim* panel);
void mu_mods_put(HSD_TexAnim* anim, int k, HSD_ImageDesc* picture);
int mu_mods_build_more(HSD_TexAnim* panel84, HSD_TexAnim* panel85, HSD_TexAnim* contop22);
/* Toy_80307470's panel (mu_mods_gallery_panel): its headings and its list's side label. */
void mu_mods_swap_panel_pictures(HSD_JObj* jobj, int depth);

#endif
