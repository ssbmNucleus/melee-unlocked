/* Slippi online menus: VS splash, in-game names, online results (shim/mu_slippi_splash.c). */
#ifndef MU_SLIPPI_SPLASH_DECLS
#define MU_SLIPPI_SPLASH_DECLS

struct HSD_JObj;
struct HSD_Text;
int mu_slippi_splash_active(void);                              /* 8:4 with the flag on */
void mu_slippi_splash_text(void);                               /* gm_Scene_IntroEasy_OnEnter */
unsigned int mu_slippi_splash_announce_char(unsigned int vanilla);   /* fn_80184AB8 */
void mu_slippi_splash_hide_letters(struct HSD_JObj* jobj);      /* fn_80184AB8 */
int mu_slippi_splash_skip_stage_number(void);                   /* fn_80184AB8 */
int mu_slippi_splash_hide_stage(struct HSD_JObj* jobj);         /* fn_8018504C: 1 = return */
void mu_slippi_ingame_hud_init(void);                           /* ifStatus_802F665C */
struct HSD_Text* mu_slippi_hud_text(void);                      /* disconnect/desync text */
int mu_slippi_digits_no_kerning(void);                          /* HSD_SisLib_803A67EC */
void mu_slippi_results_control_all_panels(void);                /* fn_80179350 */
unsigned char mu_slippi_results_slot_type(int port, unsigned char slot_type);  /* fn_80178BB4 */
#endif
