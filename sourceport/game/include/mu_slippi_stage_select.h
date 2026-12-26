/* Slippi online menus: connect-code entry and stage select (shim/mu_slippi_sss.c). */
#ifndef MU_SLIPPI_SSS_DECLS
#define MU_SLIPPI_SSS_DECLS

void mu_slippi_sss_set_slpcss(void* root);   /* CSS: the slpCSS symbol after SceneLoadCSS loads it */
void* mu_slippi_sss_slpcss(void);            /* NULL until the CSS registered it */
int mu_slippi_sss_frozen(void);              /* frozen Stadium cave byte */
void mu_slippi_sss_frozen_flip(void);        /* CursorOnHoverStadium Z */
int mu_slippi_sss_lock_in(int stage_behavior);           /* FN_TX_LOCK_IN: -2 random, -1 unset, 0+ pick; 1 sent, 0 refused, -1 held */
void mu_css_frame(void);                                 /* every character select frame, any mode: the host's CSS features */
int mu_human_zelda_as_sheik(void);                       /* Settings > Game > Zelda starts as Sheik; 0 online and in replays */
int mu_host_button_label(int port, unsigned button_mask, char* out, int n); /* a keyboard port's key for a pad button, for prompts; 0 keeps the GameCube name */
void mu_slippi_css_hand(int port, float x, float y);     /* the CSS hand, each frame (the easter egg's face) */
void mu_slippi_sss_find_match(void);                     /* FN_TX_FIND_MATCH (B4, typed code) */
void mu_slippi_sss_run_callback(int stage_behavior);     /* r13-0x5018 lock-in callback */
#endif
