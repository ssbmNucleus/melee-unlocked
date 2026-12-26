/* Training Mode CE, native build: the "Additional Codes".
 *
 * On the console these are the PowerPC patches under ASM/Additional Codes (ledger:
 * run-source/tmce-port/ledger_T4.md, one row per file). Natively each one is the C below, called
 * from the decomp statement its address lands on (mu_tmce_codes.h lists the sites). Every call
 * site checks mu_tmce_active() first, or the hook checks it and returns the vanilla value, so with
 * TM-CE off (always online, and in replays recorded without it) nothing here runs.
 *
 * Several Additional Codes are also Slippi General Codes, which the port already runs natively
 * whenever TM-CE can be active (TM-CE requires a non-vanilla base, see mu_tmce_enabled); those are
 * not repeated here, the ledger names the existing site.
 *
 * TM-CE: Training Mode - Community Edition, by UnclePunch and the TM-CE contributors. */
#include <mu_native.h>
#include <mu_tmce_codes.h>

#include <dolphin/gx/GXStruct.h>
#include <melee/ft/fighter.h>
#include <melee/ft/ftlib.h>
#include <melee/ft/kinds/ftLink/types.h>
#include <melee/ft/kinds/ftPopo/types.h>
#include <melee/ft/types.h>
#include <melee/it/inlines.h>
#include <melee/it/types.h>
#include <melee/lb/lbcollision.h>

/* ======================================================================================== */
/* Hitbox Visualizer                                                                       */
/* ======================================================================================== */

/* Reverse Hitbox ID Order.asm (ftDrawCommon_800805C8+0x4c): hitbox 3 is drawn first, 0 last, so
 * the lowest ID ends up on top. */
HitCapsule* mu_tmce_code_hitbox_order(HitCapsule* hitboxes, int i)
{
    return &hitboxes[3 - i];
}

/* Main.asm DrawBubble: a sphere through lbColl_80008FC8 with the code's own two colors. */
static void draw_bubble(Vec3* pos, float radius)
{
    static GXColor colors[2] = { { 255, 255, 255, 128 }, { 128, 0, 0, 128 } };
    lbColl_80008FC8(*pos, *pos, &colors[0], &colors[1], radius);
}

/* Hitbox Visualizer/Main.asm (ftDrawCommon_800805C8+0x70, after the hitbox loop, inside the
 * "hitboxes shown" block, every render pass). */
void mu_tmce_code_hitbox_extras(Fighter* fp)
{
    if (fp->kind == Ft_Kind_Link) {
        /* the boomerang on its way back: its catch radius around Link */
        Item_GObj* boomerang = fp->u.lk.boomerang_gobj;
        if (boomerang != NULL) {
            Item* ip = GET_ITEM(boomerang);
            if (ip->msid == 3) {
                Vec3 pos;
                be_f32* attrs = DP(ip->xC4_article_data->x4_specialAttributes);
                pos.x = fp->cur_pos.x;
                pos.y = fp->cur_pos.y + ((struct ftLk_DatAttrs*) fp->dat_attrs)->specialhi_pos_y_offset;
                pos.z = fp->cur_pos.z;
                draw_bubble(&pos, BEV(attrs[0x2C / 4]));
            }
        }
        /* the hookshot hang check (state 8) is commented out in the console code */
    } else if (fp->kind == Ft_Kind_Popo) {
        /* up-B: the partner search radius on frame 4 */
        if ((fp->motion_id == 0x160 || fp->motion_id == 0x15B) && fp->cur_anim_frame == 4.0F) {
            draw_bubble(&fp->cur_pos, ((ftIceClimberAttributes*) fp->dat_attrs)->x7C);
        }
    }
    /* the Pikachu thunder block is commented out in the console code */
}

/* ======================================================================================== */
/* Display Ungrabbable Hurtboxes                                                           */
/* ======================================================================================== */

void mu_tmce_code_fighter_hurt_pass(int on)
{
    (void) on;
}

/* ======================================================================================== */
/* Fighters                                                                                */
/* ======================================================================================== */

/* Disable FoD Reflection.asm (ftDrawCommon_80081140+0xc): no reflection with 4 or more fighters. */
void* mu_tmce_code_fod_reflection(void* render_cb)
{
    return ftLib_800860C4() >= 4 ? NULL : render_cb;
}
