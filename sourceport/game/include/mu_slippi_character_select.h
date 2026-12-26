/* Slippi online menus: online character select (shim/mu_slippi_css.c; hooks in mn/mncharsel.c). */
#ifndef MU_SLIPPI_CSS_DECLS
#define MU_SLIPPI_CSS_DECLS

struct CSSData;
struct HSD_JObj;
int mu_slippi_css_online(void);              /* flag on and major 8 state 0 */
unsigned int mu_css_roster_offered(void);    /* bit k: the select screen shows installed fighter k (custom fighters online) */
unsigned int mu_css_roster_selectable(void); /* ... and online, every player in the session has it (else greyed out) */
void mu_css_roster_hover(int fighter);       /* mncharsel.c: the local hand is over that greyed-out fighter (-1 none) */
int mu_slippi_css_teams(void);               /* ... and the Teams mode */
void mu_slippi_css_enter(struct CSSData** css, unsigned char* char_chosen, signed char* ctrl_port,
                         unsigned char* scene_request, signed char* name_entry_port,
                         struct HSD_JObj** single_menu_root);   /* SceneLoadCSS */
void mu_slippi_css_poll(void);               /* FetchMatchInfo: B3 per cursor think */
/* mncharsel.c (mu_css_transfer.inc): door `door`'s live pick, fighter 0xFF while the coin is carried. */
void mu_css_pick_preview(int door, int port, unsigned char* ck, unsigned char* color);
int mu_slippi_css_inputs(unsigned int trigger);   /* HandleInputsOnCSS: 1 = both ready, start */
void mu_slippi_css_text_init(void);          /* LoadCSSText */
int mu_slippi_css_skip_return_sound(void);   /* SkipReturnToCssSound: 1 = skip the voice */
int mu_slippi_css_block_unselect(void);      /* PreventA/BPressCharUnselect */
int mu_slippi_css_block_costume_change(void);   /* PreventColorChange */
int mu_slippi_css_local_ready(void);         /* MSRB local lock-in of the last poll */
int mu_css_shield_online_busy(void);
int mu_slippi_css_team_idx(void);            /* CSSDT team index (1 red, 2 blue, 3 green) */
void mu_slippi_css_set_team_idx(int team);   /* also the injection byte kept across loads */
#endif
