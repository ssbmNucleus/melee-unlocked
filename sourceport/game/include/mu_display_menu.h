/* The local Codes screen and its match HUD draw preference. */
#ifndef MU_DISPLAY_MENU_H
#define MU_DISPLAY_MENU_H

#define MU_CODES_OFFLINE_ONLY (MU_DISPLAY_HQ_FOD_REFLECTIONS | MU_DISPLAY_VCANCEL_SOUND | \
                               MU_DISPLAY_INSTANT_MELEE | MU_DISPLAY_FREE_PAUSE_CAMERA | MU_DISPLAY_BOOT_TO_CSS)
#define MU_CODES_HITBOXES (MU_DISPLAY_HITBOXES | MU_DISPLAY_HITBOX_ID_COLORS | MU_DISPLAY_HITBOX_ID_ORDER | MU_DISPLAY_HITBOX_ANGLES)

struct HSD_JObj;
struct HSD_Text;
struct StaticModelDesc;
struct HitCapsule;
int mu_draw_attack_hitbox(const struct HitCapsule* hit, unsigned pass, float scale, unsigned id);
void mu_display_menu_scene(void);
int mu_display_menu_open(void);
int mu_display_menu_frame(void);
int mu_display_menu_has_label(void);
void mu_display_menu_label(struct HSD_JObj* label, int menu_kind, int selection);
int mu_hide_match_hud(void);
void mu_css_options_scene(const struct StaticModelDesc* model, int online, int vs);
void mu_css_options_rebuild(void);
void mu_vs_codes_rules_bar(struct HSD_JObj* model, struct HSD_Text* text);
int mu_css_codes_over_button(float x, float y);
int mu_css_codes_press(int port);
int mu_online_options_busy(void);
void mu_shield_screen(int port, int profile, struct HSD_JObj* portrait, struct HSD_JObj* emblem);
int mu_shield_busy(void);
void mu_shield_leave(void);
int mu_css_options_over_button(float x, float y);
int mu_css_options_press(int port);
void mu_css_options_frame(int scene_request, int online_port);

#endif
