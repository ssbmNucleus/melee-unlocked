/* Slippi online menus: online CSS chat (shim/mu_slippi_chat.c; hooks in mn/mncharsel.c). */
#ifndef MU_SLIPPI_CHAT_DECLS
#define MU_SLIPPI_CHAT_DECLS

void mu_slippi_chat_enter(void);             /* end of mnCharSel_Scene_OnEnter: C3 */
void mu_slippi_chat_frame(void);             /* end of mnCharSel_Scene_OnFrame: chat listeners */
/* The other players' messages in Training Mode, from mu_training_queue.c. */
void mu_slippi_training_chat_begin(int canvas, float x, float y);
void mu_slippi_training_chat_frame(void);
void mu_slippi_training_chat_take(void);
int mu_slippi_chat_enabled(void);            /* effective local policy for this character select */
struct MuMatchState;
const struct MuMatchState* mu_slippi_css_msrb(void);   /* the CSS data table's MSRB (last poll) */
void* mu_slippi_css_slpcss(void);            /* slpCSS symbol of this CSS load, or NULL */
void mu_slippi_css_set_chat_open(int open);  /* CSS data table chat-window byte */
int mu_slippi_css_chat_open(void);
int mu_slippi_css_scene_request(void);       /* mnCharSel_804D6CF6 */
int mu_slippi_css_port(void);                /* mnCharSel_804D6CF0 as a byte */
int mu_slippi_css_zelda_icon_reset(void);    /* OnEnter: 1 = apply the OnLoad/OnUnload icon kind */
unsigned mu_slippi_online_load_count(void);  /* online major OnLoad count (mu_slippi_menu.c) */
#endif
