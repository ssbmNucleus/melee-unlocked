#include <dolphin/mtx.h>
#include <melee/ft/ftanim.h>
#include <melee/ft/kinds/ftGameWatch/forward.h>
#include <melee/ft/types.h>
#include <melee/gm/gm_1A3F.h>
#include <melee/gm/gmvsmode.h>
#include <sysdolphin/baselib/jobj.h>

#include "mu_color_overlay_draw.h"
#include "mu_color_overlays.h"
#include "mu_gxpipe.h"

unsigned long long mu_color_overlay_settings(void);

static float landing_lag(const Fighter* fp)
{
    switch (fp->motion_id) {
    case ftCo_MS_LandingAirN: return fp->co_attrs.landingairn_lag;
    case ftCo_MS_LandingAirF: return fp->co_attrs.landingairf_lag;
    case ftCo_MS_LandingAirB: return fp->co_attrs.landingairb_lag;
    case ftCo_MS_LandingAirHi: return fp->co_attrs.landingairhi_lag;
    case ftCo_MS_LandingAirLw: return fp->co_attrs.landingairlw_lag;
    }
    if (fp->kind == Ft_Kind_GameWatch) {
        switch (fp->motion_id) {
        case ftGw_MS_LandingAirN: return fp->co_attrs.landingairn_lag;
        case ftGw_MS_LandingAirB:
        case ftGw_MS_LandingAirHi: return fp->co_attrs.landingairb_lag;
        }
    }
    return 0;
}

static bool aerial_attack(const Fighter* fp)
{
    const int motion = fp->motion_id;
    return (motion >= ftCo_MS_AttackAirN && motion <= ftCo_MS_AttackAirLw) ||
           (fp->kind == Ft_Kind_GameWatch && motion >= ftGw_MS_AttackAirN && motion <= ftGw_MS_AttackAirHi);
}

static bool actionable(const Fighter* fp)
{
    const int motion = fp->motion_id;
    if (fp->x2219_b5 || fp->x221C_b6) return false;
    if (motion == ftCo_MS_Landing)
        return fp->mv.co.landing.allow_interrupt && fp->cur_anim_frame >= fp->co_attrs.normal_landing_lag;
    return (motion >= ftCo_MS_Wait && motion <= ftCo_MS_WalkFast) ||
           (motion >= ftCo_MS_Dash && motion <= ftCo_MS_RunDirect) ||
           (motion >= ftCo_MS_JumpF && motion <= ftCo_MS_FallAerialB) ||
           motion == ftCo_MS_SquatWait ||
           (fp->allow_interrupt && (aerial_attack(fp) ||
            (motion >= ftCo_MS_Attack11 && motion < ftCo_MS_Attack100Start) ||
            (motion >= ftCo_MS_AttackDash && motion < ftCo_MS_AttackAirN)));
}

static bool overlay_matches(const Fighter* fp, enum MuColorOverlay id,
                            float aerial_lag, float anim_end)
{
    const int motion = fp->motion_id;
    const bool intangible = fp->x1988 == 2 || fp->x198C == 2;
    switch (id) {
    case MU_OVERLAY_LCANCEL_SUCCESS:
    case MU_OVERLAY_LCANCEL_MISS: {
        /* LandingAir uses the same animation with two rates. The chosen rate survives
         * savestates and replay, even after the trigger timer changes during landing. */
        const bool shortened = aerial_lag > 0 &&
                               fp->frame_speed_mul > (anim_end + 0.1f) / aerial_lag;
        return aerial_lag > 0 && (id == MU_OVERLAY_LCANCEL_SUCCESS) == shortened;
    }
    case MU_OVERLAY_LEDGE:
        return (motion == ftCo_MS_CliffCatch || motion == ftCo_MS_CliffWait) && fp->x1990 > 0;
    case MU_OVERLAY_HITLAG:
        return fp->allow_sdi && fp->dmg.x195c_hitlag_frames > 0;
    case MU_OVERLAY_SHIELDSTUN:
        return motion == ftCo_MS_GuardSetOff && !fp->x2219_b5;
    case MU_OVERLAY_HITSTUN:
        return fp->x221C_b6 && !fp->x2219_b5;
    case MU_OVERLAY_INVINCIBLE:
        return !intangible && (fp->x1988 == 1 || fp->x198C == 1 || fp->x221D_b6);
    case MU_OVERLAY_INTANGIBLE:
        return intangible;
    case MU_OVERLAY_AUTOCANCEL:
        return fp->cmd_vars[0] == 0 && aerial_attack(fp);
    case MU_OVERLAY_FASTFALL:
        return fp->ground_or_air == GA_Air && fp->fall_fast;
    case MU_OVERLAY_ACTIONABLE:
        return actionable(fp);
    default:
        return false;
    }
}

static bool overlays_allowed(void)
{
    if (mu_online_active() || mu_online_pending()) return false;
    const u8 scene = gm_GetCurrentSceneIndex();
    switch (gm_GetCurrentGameMode()) {
    case GM_VS:
        return scene == gmVsMode_State_Vs || scene == gmVsMode_State_SuddenDeath;
    case GM_TRAINING:
        return scene == 2;  /* GS_TRAINING in gm_Mode_Training_States */
    case GM_DEBUG_VS:
        return scene == 1;  /* state_debug_vs, used by replay playback */
    default:
        return false;
    }
}

static unsigned overlay_color(const Fighter* fp, unsigned long long settings,
                              float aerial_lag, float anim_end)
{
    static const unsigned palette[] = {
#define MU_OVERLAY_RGB(name, argb) argb,
        MU_COLOR_OVERLAY_PALETTE(MU_OVERLAY_RGB)
#undef MU_OVERLAY_RGB
    };
    for (int id = 0; settings != 0 && id < MU_OVERLAY_COUNT; ++id, settings >>= 3) {
        const unsigned color = settings & 7;
        if (color != 0 && color < MU_OVERLAY_COLOR_COUNT &&
            overlay_matches(fp, id, aerial_lag, anim_end))
            return palette[color];
    }
    return 0;
}

void mu_color_overlay_draw_model(const Fighter* fp, HSD_GObj* gobj, HSD_JObj* model,
                                 MtxPtr view, unsigned flags)
{
    unsigned color = 0;
    if (overlays_allowed()) {
        const unsigned long long settings = mu_color_overlay_settings();
        if (settings != 0) {
            const float lag = (settings & 63) ? landing_lag(fp) : 0;
            color = overlay_color(fp, settings, lag, lag > 0 ? ftAnim_8006F484(gobj) : 0);
        }
    }
    /* Renderer-only FIFO scope. Do not edit the fighter, HSD materials or color animation. */
    if (color != 0) {
        GXW_u8(0xF8);
        GXW_u32(color);
    }
    HSD_JObjDispAll(model, view, flags, 0);
    if (color != 0) {
        GXW_u8(0xF8);
        GXW_u32(0);
    }
}
