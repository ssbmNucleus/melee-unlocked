/* The public slpCSS symbol shared by the native CSS, chat and rank badges. */
#ifndef MU_SLIPPI_CSS_DATA_H
#define MU_SLIPPI_CSS_DATA_H
#include <melee/sc/types.h>
#include <sysdolphin/baselib/jobj.h>

typedef struct ChatWindowDesc {
    DISC_PTR(HSD_Joint) joint;
} DISC_STRUCT ChatWindowDesc;

typedef struct SlpCss {
    DISC_PTR(ChatWindowDesc) chat_window;
    DISC_PTR(DynamicModelDesc) chat_message;
    DISC_PTR(HSD_MatAnimJoint) mode;
    DISC_PTR(HSD_Joint) connect_help;
    DISC_PTR(DynamicModelDesc) rank_icons;
    DISC_PTR(HSD_Joint) sheik_selector;
} DISC_STRUCT SlpCss;
#endif
