#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <melee/ft/ftanim.h>
#include <melee/ft/kinds/ftGameWatch/forward.h>
#include <melee/ft/types.h>
#include <melee/gm/forward.h>
#include <melee/gm/gmvsmode.h>
#include <sysdolphin/baselib/jobj.h>

#include "mu_color_overlay_draw.h"
#include "mu_color_overlays.h"

#define CHECK(x) do { if (!(x)) { printf("FAIL line %d: %s\n", __LINE__, #x); exit(1); } } while (0)

static Fighter fighter;
static unsigned char pipe[32];
unsigned char* mu_wg_cursor;
unsigned char* mu_wg_high_water = pipe + sizeof pipe;
static unsigned long long settings;
static unsigned char mode = GM_VS;
static unsigned char scene = gmVsMode_State_Vs;
static bool online, pending;
static int model_draws;
static unsigned tint;

void mu_wg_flush(void) { CHECK(0); }
int mu_online_active(void) { return online; }
int mu_online_pending(void) { return pending; }
unsigned char gm_GetCurrentGameMode(void) { return mode; }
unsigned char gm_GetCurrentSceneIndex(void) { return scene; }
unsigned long long mu_color_overlay_settings(void) { return settings; }
float ftAnim_8006F484(Fighter_GObj* gobj) { (void) gobj; return 39.9f; }

void HSD_JObjDispAll(HSD_JObj* model, Mtx view, u32 flags, u32 render_mode)
{
    (void) model;
    (void) view;
    (void) flags;
    (void) render_mode;
    ++model_draws;
    if (mu_wg_cursor == pipe) return;
    CHECK(mu_wg_cursor == pipe + 5 && pipe[0] == 0xF8);
    tint = ((unsigned) pipe[1] << 24) | ((unsigned) pipe[2] << 16) | ((unsigned) pipe[3] << 8) | pipe[4];
}

static unsigned draw(void)
{
    Fighter before;
    memcpy(&before, &fighter, sizeof before);
    mu_wg_cursor = pipe;
    model_draws = 0;
    tint = 0;
    mu_color_overlay_draw_model(&fighter, NULL, NULL, NULL, 0);
    CHECK(model_draws == 1);
    CHECK(memcmp(&fighter, &before, sizeof before) == 0);
    if (tint != 0) {
        CHECK(mu_wg_cursor == pipe + 10);
        CHECK(pipe[5] == 0xF8 && !(pipe[6] | pipe[7] | pipe[8] | pipe[9]));
    } else {
        CHECK(mu_wg_cursor == pipe);
    }
    return tint;
}

static void select_overlay(enum MuColorOverlay id)
{
    memset(&fighter, 0, sizeof fighter);
    settings = 1ull << (3 * id);
}

int main(void)
{
    select_overlay(MU_OVERLAY_LCANCEL_SUCCESS);
    fighter.co_attrs.landingairn_lag = 20;
    fighter.frame_speed_mul = 4;
    fighter.motion_id = ftCo_MS_AttackAirN;
    CHECK(!draw());
    fighter.motion_id = ftCo_MS_LandingAirN;
    CHECK(draw());
    fighter.x67F = 255;
    CHECK(draw());
    fighter.motion_id = ftCo_MS_Wait;
    CHECK(!draw());

    select_overlay(MU_OVERLAY_LCANCEL_MISS);
    fighter.kind = Ft_Kind_GameWatch;
    fighter.co_attrs.landingairb_lag = 20;
    fighter.frame_speed_mul = 2;
    fighter.motion_id = ftGw_MS_AttackAirB;
    CHECK(!draw());
    fighter.motion_id = ftGw_MS_LandingAirB;
    CHECK(draw());
    fighter.frame_speed_mul = 4;
    CHECK(!draw());
    fighter.frame_speed_mul = 2;
    fighter.motion_id = ftCo_MS_Landing;
    CHECK(!draw());

    select_overlay(MU_OVERLAY_LEDGE);
    fighter.motion_id = ftCo_MS_CliffWait;
    CHECK(!draw());
    fighter.x1990 = 1;
    CHECK(draw());
    fighter.x1990 = 0;
    CHECK(!draw());
    fighter.x1990 = 1;
    fighter.motion_id = ftCo_MS_Fall;
    CHECK(!draw());

    select_overlay(MU_OVERLAY_HITLAG);
    fighter.dmg.x195c_hitlag_frames = 1;
    CHECK(!draw());
    fighter.allow_sdi = true;
    CHECK(draw());
    fighter.dmg.x195c_hitlag_frames = 0;
    CHECK(!draw());

    select_overlay(MU_OVERLAY_SHIELDSTUN);
    fighter.motion_id = ftCo_MS_Guard;
    CHECK(!draw());
    fighter.motion_id = ftCo_MS_GuardSetOff;
    fighter.x2219_b5 = true;
    CHECK(!draw());
    fighter.x2219_b5 = false;
    CHECK(draw());
    fighter.motion_id = ftCo_MS_GuardOff;
    CHECK(!draw());

    select_overlay(MU_OVERLAY_HITSTUN);
    fighter.motion_id = ftCo_MS_DamageFall;
    CHECK(!draw());
    fighter.x221C_b6 = true;
    fighter.x2219_b5 = true;
    CHECK(!draw());
    fighter.x2219_b5 = false;
    CHECK(draw());
    fighter.x221C_b6 = false;
    CHECK(!draw());

    select_overlay(MU_OVERLAY_INVINCIBLE);
    fighter.x1994 = 1;
    fighter.x198C = 1;
    CHECK(draw());
    fighter.x1994 = 0;
    fighter.x198C = 0;
    CHECK(!draw());
    fighter.x221D_b6 = true;
    fighter.x1988 = 2;
    CHECK(!draw());

    select_overlay(MU_OVERLAY_INTANGIBLE);
    fighter.x198C = 1;
    CHECK(!draw());
    fighter.x1990 = 1;
    fighter.x198C = 2;
    CHECK(draw());
    fighter.x1990 = 0;
    fighter.x198C = 0;
    CHECK(!draw());

    select_overlay(MU_OVERLAY_AUTOCANCEL);
    fighter.kind = Ft_Kind_GameWatch;
    fighter.motion_id = ftGw_MS_AttackAirHi;
    CHECK(draw());
    fighter.cmd_vars[0] = 1;
    CHECK(!draw());
    fighter.cmd_vars[0] = 0;
    CHECK(draw());
    fighter.motion_id = ftGw_MS_LandingAirHi;
    CHECK(!draw());

    select_overlay(MU_OVERLAY_FASTFALL);
    fighter.ground_or_air = GA_Air;
    CHECK(!draw());
    fighter.fall_fast = true;
    CHECK(draw());
    fighter.ground_or_air = GA_Ground;
    CHECK(!draw());

    select_overlay(MU_OVERLAY_ACTIONABLE);
    fighter.motion_id = ftCo_MS_Landing;
    fighter.mv.co.landing.allow_interrupt = true;
    fighter.co_attrs.normal_landing_lag = 4;
    fighter.cur_anim_frame = 3;
    CHECK(!draw());
    fighter.cur_anim_frame = 4;
    CHECK(draw());
    fighter.motion_id = ftCo_MS_AttackAirN;
    CHECK(!draw());
    fighter.allow_interrupt = true;
    CHECK(draw());
    fighter.x2219_b5 = true;
    CHECK(!draw());
    fighter.x2219_b5 = false;

    /* The specific condition wins when the fighter is actionable and can auto-cancel. */
    settings |= 2ull << (3 * MU_OVERLAY_AUTOCANCEL);
    const unsigned offline_tint = draw();
    CHECK(offline_tint == 0x99FF3939);
    mode = GM_TRAINING;
    CHECK(draw() == offline_tint);
    mode = GM_DEBUG_VS;
    scene = 1;
    CHECK(draw() == offline_tint);
    online = true;
    CHECK(!draw());
    online = false;
    pending = true;
    CHECK(!draw());
    pending = false;
    mode = GM_HANYU_CSS;
    CHECK(!draw());
    mode = GM_VS;
    scene = gmVsMode_State_Results;
    CHECK(!draw());
    return 0;
}
