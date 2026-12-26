/* The character-select Options bar and the shared Codes screen. The screens use the
 * retail Options panel, Additional Rules rows and Item Switch editor over the current
 * scene. Keeping that scene alive preserves picks, cursor positions and connections. */
#include "mu_slippi_chat.h"
#include <string.h>
#include <dolphin/os.h>
#include <melee/gm/gm_1A36.h>
#include <melee/lb/lbarchive.h>
#include <melee/lb/lbaudio_ax.h>
#include <melee/lb/lbfile.h>
#include <melee/lb/lb_00B0.h>
#include <melee/lb/lbheap.h>
#include <melee/lb/lblanguage.h>
#include <melee/lb/lbspdisplay.h>
#include <melee/mn/mnmain.h>
#include <melee/mn/mnitemsw.h>
#include <melee/mn/types.h>
#include <melee/sc/types.h>
#include <sysdolphin/baselib/aobj.h>
#include <sysdolphin/baselib/archive.h>
#include <sysdolphin/baselib/cobj.h>
#include <sysdolphin/baselib/controller.h>
#include <sysdolphin/baselib/displayfunc.h>
#include <sysdolphin/baselib/dobj.h>
#include <sysdolphin/baselib/fog.h>
#include <sysdolphin/baselib/gobj.h>
#include <sysdolphin/baselib/gobjgxlink.h>
#include <sysdolphin/baselib/gobjobject.h>
#include <sysdolphin/baselib/gobjplink.h>
#include <sysdolphin/baselib/gobjproc.h>
#include <sysdolphin/baselib/jobj.h>
#include <sysdolphin/baselib/lobj.h>
#include <sysdolphin/baselib/mobj.h>
#include <sysdolphin/baselib/sislib.h>
#include <sysdolphin/baselib/sislib_font.h>
#include <sysdolphin/baselib/tobj.h>
#include <mu_native.h>
#include <mu_display_menu.h>
#include <mu_color_overlays.h>
#include "mu_menu_label.h"
#include <mu_wire.gen.h>
#include <mu_item_switch.h>
#include "mu_test_env.h"
int mu_online_abi_command(unsigned int command, const unsigned char* payload, unsigned int size,
                          unsigned char* response, unsigned int capacity, unsigned int* response_size);
int snprintf(char* buffer, __SIZE_TYPE__ size, const char* format, ...);

/* MU_CMD_ONLINE_OPTION (mu_commands.h): an online select option (port/app/source_host.cpp). */

/* ---- the options ---- */

/* A piece of a row label: columns left..right of a source picture, rows top..bottom, `flip` mirrored
 * left to right (Squad Strike's q is Handicap's p). src -2 is a space of `left` columns, -1 ends it. */
typedef struct Piece {
    signed char src;
    unsigned short left, right;   /* Stage Selection's strip is 704 columns wide */
    unsigned char top, bottom;
    unsigned char flip;
    unsigned char straight_top; /* repeat this row above it, to cut U from the ON strip's O */
} Piece;

typedef struct Option {
    const char* label;          /* the words (logs); the row shows `cut` */
    const Piece* cut;           /* the label, cut from the disc's pictures */
    const char* desc[2];        /* the description's lines */
    int count;                  /* values; a toggle has 2: 0 off, 1 on */
    unsigned char host_id;      /* online option id or local Codes setting id */
    unsigned int code_bit;      /* community code, from mu_display_options() */
} Option;

/* Source pictures of the labels: MenMainCursorRl joint 7's frames 0-3 (152x16 I4: "Rules",
 * "Time Limit", "Stock", "Handicap") and MenMainCursorTr02's ON/OFF strip (128x16 I4). */
enum {
    F_RULES, F_TIME, F_STOCK, F_HANDICAP, F_ONOFF, F_ITEM_SWITCH, F_FRIENDLY_FIRE,
    F_ADDITIONAL_RULES, F_SELF_DESTRUCTS, SOURCES, SPACE = -2, END = -1
};
enum { LW = 152, LH = 16, LBYTES = LW * LH / 2, SW = 128, SBYTES = SW * LH / 2, WIDE = 320 };
enum { HEADING_W = 168, HEADING_H = 28, HEADING_BYTES = HEADING_W * 32 / 2 };
#define SOURCE_HASH 0x31FD5334u   /* FNV-1a of the 1.02 pictures above, in that order */
#define ITEM_SWITCH 6             /* the same animation's "Item Switch" picture (152x16 I4) */
#define ITEM_SWITCH_HASH 0x209CD4BBu   /* its FNV-1a on 1.02 */
#define FRIENDLY_FIRE 9           /* ... and its "Friendly Fire" picture: Squad Strike's r */
#define FRIENDLY_FIRE_HASH 0x0CA07DB8u /* its FNV-1a on 1.02 (MnMaAll.usd) */
#define ADDITIONAL_RULES 7            /* "Additional Rules": A */
#define ADDITIONAL_RULES_HASH 0x4245DE19u
#define SELF_DESTRUCTS 12             /* "Self-Destructs": hyphen */
#define SELF_DESTRUCTS_HASH 0xF69B2A31u
#define LABEL_GAP 2               /* blank columns between letters, as the disc's labels have */
#define LABEL_FIT 150             /* the label's widest, as the game fits a long one */

static const Piece cut_opponents_skins[] = {
    {F_ONOFF, 16, 30, 0, 15},      /* O of ON */
    {F_HANDICAP, 83, 94, 0, 15},   /* p */
    {F_HANDICAP, 83, 94, 0, 15},   /* p */
    {F_STOCK, 26, 37, 0, 15},      /* o */
    {F_HANDICAP, 29, 39, 0, 15},   /* n */
    {F_RULES, 36, 47, 0, 15},      /* e */
    {F_HANDICAP, 29, 39, 0, 15},   /* n */
    {F_STOCK, 16, 24, 0, 15},      /* t */
    {F_RULES, 48, 58, 0, 15},      /* s */
    {F_RULES, 29, 33, 0, 4},       /* ', the top of the l */
    {SPACE, 5, 0, 0, 0},
    {F_RULES, 48, 58, 0, 15},      /* s */
    {F_STOCK, 53, 63, 0, 15},      /* k */
    {F_TIME, 15, 19, 0, 15},       /* i */
    {F_HANDICAP, 29, 39, 0, 15},   /* n */
    {F_RULES, 48, 58, 0, 15},      /* s */
    {END, 0, 0, 0, 0},
};

#ifndef NUCLEUS_PUBLIC_BUILD
static const Piece cut_test_row[] = {
    {F_RULES, 1, 58, 0, 15},
    {END, 0, 0, 0, 0},
};
#endif

static const Piece cut_items[] = {
    {F_ITEM_SWITCH, 1, 45, 0, 15}, /* Item, of Item Switch */
    {F_RULES, 48, 58, 0, 15},      /* s */
    {END, 0, 0, 0, 0},
};

/* No q and no lowercase r in the rules screen's own labels: q is Handicap's p mirrored, r comes from
 * the same animation's "Friendly Fire" (the same lettering). Without that picture the label stays empty. */
static const Piece cut_squad_strike[] = {
    {F_STOCK, 1, 14, 0, 15},          /* S */
    {F_HANDICAP, 83, 94, 0, 15, 1},   /* q: p mirrored */
    {F_RULES, 16, 26, 0, 15},         /* u */
    {F_HANDICAP, 16, 27, 0, 15},      /* a */
    {F_HANDICAP, 41, 51, 0, 15},      /* d */
    {SPACE, 5, 0, 0, 0},
    {F_STOCK, 1, 14, 0, 15},          /* S */
    {F_STOCK, 16, 24, 0, 15},         /* t */
    {F_FRIENDLY_FIRE, 13, 20, 0, 15}, /* r, of Friendly */
    {F_TIME, 15, 18, 0, 15},          /* i */
    {F_STOCK, 53, 63, 0, 15},         /* k */
    {F_RULES, 36, 47, 0, 15},         /* e */
    {END, 0, 0, 0, 0},
};

static const Piece cut_auto_lcancel[] = {
    {F_ADDITIONAL_RULES, 0, 14, 0, 15}, /* A */
    {F_RULES, 16, 26, 0, 15},           /* u */
    {F_STOCK, 16, 24, 0, 15},           /* t */
    {F_STOCK, 26, 37, 0, 15},           /* o */
    {SPACE, 5, 0, 0, 0},
    {F_TIME, 58, 68, 0, 15},            /* L */
    {F_SELF_DESTRUCTS, 43, 49, 0, 15},  /* - */
    {F_HANDICAP, 59, 70, 0, 15},        /* c */
    {F_HANDICAP, 16, 27, 0, 15},        /* a */
    {F_HANDICAP, 29, 39, 0, 15},        /* n */
    {F_HANDICAP, 59, 70, 0, 15},        /* c */
    {F_RULES, 36, 47, 0, 15},           /* e */
    {F_RULES, 29, 33, 0, 15},           /* l */
    {END, 0, 0, 0, 0},
};

static const Piece cut_no_shake[] = {
    {F_ONOFF, 36, 48, 0, 15},         /* N */
    {F_STOCK, 26, 37, 0, 15},         /* o */
    {SPACE, 5, 0, 0, 0},
    {F_STOCK, 1, 14, 0, 15},          /* S */
    {F_HANDICAP, 59, 70, 0, 15},      /* c */
    {F_FRIENDLY_FIRE, 13, 20, 0, 15}, /* r */
    {F_RULES, 36, 47, 0, 15},         /* e */
    {F_RULES, 36, 47, 0, 15},         /* e */
    {F_HANDICAP, 29, 39, 0, 15},      /* n */
    {SPACE, 5, 0, 0, 0},
    {F_STOCK, 1, 14, 0, 15},          /* S */
    {F_ITEM_SWITCH, 110, 120, 0, 15}, /* h */
    {F_HANDICAP, 16, 27, 0, 15},      /* a */
    {F_STOCK, 53, 63, 0, 15},         /* k */
    {F_RULES, 36, 47, 0, 15},         /* e */
    {END, 0, 0, 0, 0},
};

static const Piece cut_lcancel_flash[] = {
    {F_TIME, 58, 68, 0, 15},           /* L */
    {F_SELF_DESTRUCTS, 43, 49, 0, 15}, /* - */
    {F_HANDICAP, 59, 70, 0, 15},       /* c */
    {F_HANDICAP, 16, 27, 0, 15},       /* a */
    {F_HANDICAP, 29, 39, 0, 15},       /* n */
    {F_HANDICAP, 59, 70, 0, 15},       /* c */
    {F_RULES, 36, 47, 0, 15},          /* e */
    {F_RULES, 29, 33, 0, 15},          /* l */
    {SPACE, 5, 0, 0, 0},
    {F_FRIENDLY_FIRE, 1, 11, 0, 15},   /* F */
    {F_RULES, 29, 33, 0, 15},          /* l */
    {F_HANDICAP, 16, 27, 0, 15},       /* a */
    {F_RULES, 48, 58, 0, 15},          /* s */
    {F_ITEM_SWITCH, 110, 120, 0, 15},  /* h */
    {END, 0, 0, 0, 0},
};

/* ---- the value words of Chat and Rank Display ---- */

/* Their capitals come from the rules screens' own value strips: Additional Rules' ON/OFF
 * (MenMainCursorTr02), Rules' TIME STOCK COIN BONUS (Rl01), Handicap's ON OFF AUTO (Rl03) and
 * Stage Selection's LOSER ON RANDOM ORDERED TURNS (Rl05). Rules' E and T are bolder than ON/OFF's
 * letters, so those two come from Stage Selection's. None of them has Y, H or P: those come from the
 * disc's text font at the strips' size, as the rows' labels without a cut do. */
enum { W_ONOFF, W_RULES, W_HANDICAP, W_STAGES, W_FONT, WORD_SOURCES };
#define WORDS_HASH 0x4F173A25u   /* FNV-1a of Rl01, Rl03 and Rl05's pictures on 1.02, in that order */
enum { SLOT = 64, WORD_GAP = 8, FONT_W = 48 };   /* the strips' value spacing; about Rules' least gap */

static const Piece word_on[] = {{W_ONOFF, 16, 48, 0, 15}, {END, 0, 0, 0, 0}};     /* Tr02's own ON */
static const Piece word_off[] = {{W_ONOFF, 76, 117, 0, 15}, {END, 0, 0, 0, 0}};   /* and OFF */
static const Piece word_direct_only[] = {
    {W_STAGES, 220, 230, 0, 15},   /* D, of RANDOM */
    {W_RULES, 20, 24, 0, 15},      /* I, of TIME */
    {W_STAGES, 389, 401, 0, 15},   /* R, of TURNS */
    {W_STAGES, 52, 62, 0, 15},     /* E, of LOSER */
    {W_RULES, 103, 115, 0, 15},    /* C, of STOCK */
    {W_STAGES, 361, 372, 0, 15},   /* T, of TURNS */
    {SPACE, 6, 0, 0, 0},
    {W_ONOFF, 16, 30, 0, 15},      /* O */
    {W_ONOFF, 36, 48, 0, 15},      /* N */
    {W_STAGES, 13, 23, 0, 15},     /* L, of LOSER */
    {W_FONT, 2, 15, 0, 15},        /* Y */
    {END, 0, 0, 0, 0},
};
static const Piece word_your_rank[] = {
    {W_FONT, 2, 15, 0, 15},        /* Y */
    {W_ONOFF, 16, 30, 0, 15},      /* O */
    {W_STAGES, 374, 386, 0, 15},   /* U, of TURNS */
    {W_STAGES, 389, 401, 0, 15},   /* R */
    {SPACE, 6, 0, 0, 0},
    {W_STAGES, 389, 401, 0, 15},   /* R */
    {W_HANDICAP, 133, 146, 0, 15}, /* A, of AUTO */
    {W_ONOFF, 36, 48, 0, 15},      /* N */
    {W_RULES, 116, 127, 0, 15},    /* K, of STOCK */
    {END, 0, 0, 0, 0},
};
static const Piece word_opponent[] = {
    {W_ONOFF, 16, 30, 0, 15},      /* O */
    {W_FONT, 35, 46, 0, 15},       /* P */
    {W_FONT, 35, 46, 0, 15},       /* P */
    {W_ONOFF, 16, 30, 0, 15},      /* O */
    {W_ONOFF, 36, 48, 0, 15},      /* N */
    {W_STAGES, 52, 62, 0, 15},     /* E */
    {W_ONOFF, 36, 48, 0, 15},      /* N */
    {W_STAGES, 361, 372, 0, 15},   /* T */
    {END, 0, 0, 0, 0},
};
static const Piece word_both[] = {
    {W_RULES, 193, 203, 0, 15},    /* B, of BONUS */
    {W_ONOFF, 16, 30, 0, 15},      /* O */
    {W_STAGES, 361, 372, 0, 15},   /* T */
    {W_FONT, 18, 30, 0, 15},       /* H */
    {END, 0, 0, 0, 0},
};

/* One value strip: a rules screen's own model and slide (Handicap's three values for Chat, Rules'
 * four for Rank Display), its picture redrawn with the row's words. Slot s (SLOT columns) of the
 * picture shows value (s - shift) mod count, where the model's frames stop (mn_8022FEC8). */
typedef struct WordStrip {
    const Piece* const* words;
    int count, width, shift, repeat;
    unsigned char* pixels;
    HSD_ImageDesc desc;          /* the archive's picture on these pixels */
    HSD_ImageDesc* source;       /* the archive's own, which the model shows */
} WordStrip;

static const Piece* const chat_words[] = {word_on, word_direct_only, word_off};
static const Piece* const rank_words[] = {word_off, word_your_rank, word_opponent, word_both};
static unsigned char chat_word_pixels[6 * SLOT * 16 / 2] __attribute__((aligned(32)));
static unsigned char rank_word_pixels[4 * SLOT * 16 / 2] __attribute__((aligned(32)));
enum { WS_CHAT, WS_RANK, WORD_STRIPS };
static WordStrip word_strips[WORD_STRIPS] = {
    {chat_words, 3, 6 * SLOT, 1, 0, chat_word_pixels},   /* Rl03: 384x16, clamped at its ends */
    {rank_words, 4, 4 * SLOT, 0, 1, rank_word_pixels},   /* Rl01: 256x16, repeating */
};

/* Online Options, then the two Codes pages in display order. */
enum {
    OPT_CHAT, OPT_RANK_DISPLAY,
    OPT_SKINS, OPT_ITEMS, OPT_ITEM_SWITCH, OPT_SQUAD,
    ONLINE_OPTION_COUNT,
#ifndef NUCLEUS_PUBLIC_BUILD
    OPT_TEST_FIRST = ONLINE_OPTION_COUNT, OPT_TEST_SECOND, OPT_TEST_THIRD, OPT_TEST_FOURTH,
    OPT_AUTO_LCANCEL,
#else
    OPT_AUTO_LCANCEL = ONLINE_OPTION_COUNT,
#endif
    OPT_LCANCEL_FLASH, OPT_SHOW_HITBOXES, OPT_HITBOX_ORDER, OPT_HITBOX_ANGLES, OPT_HITBOX_COLORS,
    OPT_HUD_FADE, OPT_CENTER_2P_HUD, OPT_NO_SHAKE, OPT_OVERLAYS, OPT_OVERLAY_FIRST,
};
static const Option options[] = {
    {"Chat", NULL, {"Send and receive quick chat online.", "Left or right changes who can chat."},
     3, MUW_ONLINE_OPTION_OP_CHAT},
    {"Rank Display", NULL, {"Show your rank and your opponent's rank.", "Applies to your display only."},
     4, MUW_ONLINE_OPTION_OP_RANK_DISPLAY},
    {"Opponents' skins", cut_opponents_skins,
     {"With this on, you see your opponent's", "SSBM Nucleus skin, and they see yours."},
     3, MUW_ONLINE_OPTION_OP_OPPONENT_SKINS},   /* 0 off, 1 everywhere, 2 Direct and Teams only (the host's Scope) */
    {"Items", cut_items,
     {"Items appear in Direct and Teams", "when every player turns them on."},
     2, MUW_ONLINE_OPTION_OP_ITEMS},
    {"Item Switch", NULL, {"Press A to choose items and frequency.", "Any player in the lobby can change it."}, 0, 0},
    {"Squad Strike", cut_squad_strike,
     {"Squad Strike in Direct: up to four", "fighters each, when all turn it on."},
     2, MUW_ONLINE_OPTION_OP_SQUAD},
#ifndef NUCLEUS_PUBLIC_BUILD
    {"Test row", cut_test_row, {"Test row for Options paging.", ""}, 0, 0},
    {"Test row", cut_test_row, {"Test row for Options paging.", ""}, 0, 0},
    {"Test row", cut_test_row, {"Test row for Options paging.", ""}, 0, 0},
    {"Test row", cut_test_row, {"Test row for Options paging.", ""}, 0, 0},
#endif
    {"Auto L-cancel", cut_auto_lcancel, {"Automatically L-cancels your aerials.", "Applies in offline play."},
     2, MU_DISPLAY_SETTING_AUTO_LCANCEL},
    {"L-cancel Flash", cut_lcancel_flash, {NULL, NULL}, 4, MU_DISPLAY_SETTING_LCANCEL_FLASH},
    {"Show Hitboxes", NULL, {"Shows attack hitboxes during matches.", "Applies to your display only."},
     2, MU_DISPLAY_SETTING_SHOW_HITBOXES, MU_DISPLAY_HITBOXES},
    {"Hitbox Priority Order", NULL, {"Draws visible hitboxes in priority order.", "The highest priority is in front."},
     2, MU_DISPLAY_SETTING_HITBOX_ID_ORDER, MU_DISPLAY_HITBOX_ID_ORDER},
    {"Hitbox Angles", NULL, {"Draws a line on visible hitboxes", "showing their knockback angles."},
     2, MU_DISPLAY_SETTING_HITBOX_ANGLES, MU_DISPLAY_HITBOX_ANGLES},
    {"Hitbox ID Colors", NULL, {"Colors visible hitboxes by ID.", "IDs 0 to 3: red, green, cyan, purple."},
     2, MU_DISPLAY_SETTING_HITBOX_ID_COLORS, MU_DISPLAY_HITBOX_ID_COLORS},
    {"HUD Transparency", NULL, {"Fades the HUD when a fighter moves", "behind it."},
     2, MU_DISPLAY_SETTING_HUD_FADE, MU_DISPLAY_HUD_FADE},
    {"Center 2P HUD", NULL, {"Centers damage and stocks", "when only P1 and P2 are playing."},
     2, MU_DISPLAY_SETTING_CENTER_2P_HUD, MU_DISPLAY_CENTER_2P_HUD},
    {"No Screen Shake", cut_no_shake, {"Stops camera shake on your screen.", "Applies to your display only."},
     2, MU_DISPLAY_SETTING_NO_SHAKE},
    {"Color Overlays", NULL, {"Choose fighter colors for offline practice.", "Press A to open."}, 0, 0},
#define OVERLAY_ROW(id, label, description) \
    {label, NULL, {description, "Left or right changes the color."}, \
     MU_OVERLAY_COLOR_COUNT, MU_OVERLAY_SETTING_BASE + MU_OVERLAY_##id},
    MU_COLOR_OVERLAY_ROWS(OVERLAY_ROW)
#undef OVERLAY_ROW
};
enum { OPTION_COUNT = sizeof options / sizeof options[0] };

/* The host's Items status (port/runtime/hle/slippi_online.h ItemsStatus). */
enum { ITEMS_NO_PEERS, ITEMS_ON, ITEMS_OFF_MINE, ITEMS_OFF_THEIRS, ITEMS_UNSUPPORTED, ITEMS_OTHER_MODE, ITEMS_WAITING };

/* Items is a Direct and Teams option: never shown in Ranked or Unranked. Squad Strike: Direct only
 * (the host also keeps it out of a peer-to-peer session). */
static int mode_offers(int i)
{
    const int mode = mu_slippi_state()->mode;
    if (i == OPT_SQUAD) return mode == MU_SLP_MODE_DIRECT && !mu_online_p2p_menus();
    if (i == OPT_AUTO_LCANCEL)
        return (mode == MU_SLP_MODE_DIRECT || mode == MU_SLP_MODE_TEAMS) && !mu_online_p2p_menus();
    return i != OPT_ITEMS || mode == MU_SLP_MODE_DIRECT || mode == MU_SLP_MODE_TEAMS;
}

/* The options every player must agree on (each player's choice goes to the peers; the host decides). */
static int agreed(int i)
{
    return i == OPT_ITEMS || i == OPT_SQUAD || i == OPT_AUTO_LCANCEL;
}

/* What the host says of an option besides its value (Items: what the match will use). */
typedef struct Extra {
    int status;     /* ITEMS_* */
    int blocker;    /* the port (0-3) of the player keeping items off, -1 none or this player */
    int locked;     /* this player is locked in: the choice waits */
} Extra;

static int display_setting(int id, int value)
{
    unsigned char reply[4096];
    const unsigned char payload[] = {(unsigned char) id, (unsigned char) value};
    unsigned int got = 0;
    if (mu_online_abi_command(MU_CMD_DISPLAY_SETTINGS, payload, sizeof payload,
                              reply, sizeof reply, &got) != 0 || got != 1) return -1;
    return reply[0];
}

int mu_hide_match_hud(void)
{
    return display_setting(MU_DISPLAY_SETTING_HIDE_HUD, 0xFF) == 1;
}

/* The host's value of an option (0xFF asks), and whether it offers it at all. -1: no answer. */
static int host_option(int i, int value, int* shown, Extra* extra)
{
    static unsigned char reply[4096];   /* the host answers into no less */
    unsigned char payload[MUW_ONLINE_OPTION_WITH_MODE_TX_SIZE];
    unsigned int got = 0;
    const int with_mode = i == OPT_AUTO_LCANCEL;
    muw_online_option_tx_set_option(payload, with_mode ? MUW_ONLINE_OPTION_OP_AUTO_LCANCEL : options[i].host_id);
    muw_online_option_tx_set_value(payload, (unsigned) value);
    if (with_mode) muw_online_option_with_mode_tx_set_mode(payload, (unsigned) mu_slippi_state()->mode);
    if (extra) extra->status = ITEMS_NO_PEERS, extra->blocker = -1, extra->locked = 0;
    if (mu_online_abi_command(MU_CMD_ONLINE_OPTION, payload,
                              with_mode ? MUW_ONLINE_OPTION_WITH_MODE_TX_SIZE : MUW_ONLINE_OPTION_TX_SIZE,
                              reply, sizeof reply, &got) != 0 || got < MUW_ONLINE_OPTION_RX_MIN_SIZE) {
        if (shown) *shown = 0;
        return -1;
    }
    if (shown) *shown = muw_online_option_rx_available(reply) != 0 && mode_offers(i);
    if (extra && got >= 5) {
        extra->status = (int) muw_online_option_rx_status(reply);
        extra->blocker = (int) muw_online_option_rx_blocker(reply) - 1;
        extra->locked = muw_online_option_rx_locked(reply) != 0;
    }
    return (int) muw_online_option_rx_value(reply);
}

/* ---- the select's cursor (mncharsel.c's file-private cursors, by the pointer TM-CE reads) ---- */

typedef struct Cursor {
    HSD_GObj* gobj;
    u8 port, state, door, x7;
    u16 hover, timer;
    f32 x, y;
} Cursor;
extern void* mu_tmce_ref_stc_css_cursors;   /* &mnCharSel_804A0BC0 */

static Cursor* hand(int port)
{
    Cursor** cursors = (Cursor**) mu_tmce_ref_stc_css_cursors;
    return cursors != NULL ? cursors[port] : NULL;
}

/* Both buttons draw the same frame-zero bracket from MnSlChr. Only their horizontal
 * placement and scale differ. The three pairs below are the outline at each mesh height,
 * including the bracket joint's translation. The fingertip is on the hand sprite, whose
 * parent is two units forward of the bracket in the CSS camera (eye at z = 130). */
typedef struct CssBracket {
    float x, scale;
} CssBracket;

static const CssBracket options_bracket = {-3.35f, 0.76f};
static const CssBracket codes_bracket = {16.4f, 0.22f};

static int over_bracket(const CssBracket* bracket, float x, float y)
{
    const float top = 23.72007f, middle = 22.18003f, bottom = 20.74009f;
    const float cursor_to_bracket = 130.0f / 128.0f;
    float left, right, t;
    x = (x + 4.8f) * cursor_to_bracket;
    y = (y - 0.4f) * cursor_to_bracket;
    if (y < bottom || y > top) return 0;
    if (y < middle) {
        t = (y - bottom) / (middle - bottom);
        left = -13.70005f - t * 0.125f;
        right = 20.46694f + t * 0.875f;
    } else {
        t = (y - middle) / (top - middle);
        left = -13.82505f + t * 0.875f;
        right = 21.34194f - t * 0.125f;
    }
    return x >= bracket->x + bracket->scale * left && x < bracket->x + bracket->scale * right;
}

/* ---- state ---- */

/* Gx links of the menu (above every link the select uses) and its cameras' render order (after
 * the select's camera and its text cameras). */
enum { L_LIGHTS = 20, L_FOG, L_BACK, L_PANEL, L_ROWS, L_DESC = 26, CAM_A_PRIO = 200, CAM_B_PRIO = 201 };
enum { ROW_PARTS = 17, ROWS_PER_PAGE = 7, OPEN_COOLDOWN = 5, ITEM_FONT = 4 };

enum Select { SELECT_NONE, SELECT_VS, SELECT_ONLINE };
enum OptionsScreen { MENU_OFFLINE_CODES, MENU_OPTIONS, MENU_ONLINE_CODES, MENU_OVERLAYS, MENU_SHIELD };

static struct {
    enum Select select;
    enum OptionsScreen menu;
    int input_port;
    int online_port;
    int leaving;
    int options_row, codes_row;
    int built;                 /* the bar: 0 not yet, 1 shown, -1 not this visit */
    unsigned counter;
    HSD_Text* bar_text;
    const StaticModelDesc* bar_model;
    HSD_JObj* vs_model;
    HSD_Text* vs_rules_text;
    int open;
    int swallow;               /* after closing: buttons held over stay with the menu until released */
    int cooldown;
    int row;
    int page, page_count, visible_count, display_start;
    int visible_rows[OPTION_COUNT];
    HSD_Text* page_text;
    HSD_GObj* item_switch;
    int item_canvas;
    int value[OPTION_COUNT];
    int shown[OPTION_COUNT];
    Extra extra[OPTION_COUNT];
    int bar_items;             /* rules the bar names as on: Items, Squad Strike, Auto L-cancel */
    /* this visit's MnMaAll and what it gave */
    HSD_Archive* archive;
    int loaded;                /* 1 loaded, -1 refused this visit */
    int labels;                /* 1 cut, -1 the disc's pictures differ */
    int canvas;                /* the description's SIS canvas, -1 none yet */
    StaticModelSyms back, panel, con, cursor, onoff, item_con, item_cursor;
    StaticModelSyms word_models[WORD_STRIPS];   /* Handicap's and Rules' value strips (Chat, Rank Display) */
    HSD_Joint* stages_strip;                    /* Stage Selection's: letters only */
    int words;                 /* 1 drawn, 0 the strips show none, -1 no strips (the ON/OFF one, blank) */
    HSD_CObjDesc* cam;
    LightListSlot* lights;
    HSD_FogDesc* fogdesc;
    /* the open menu */
    HSD_GObj *cam_a, *cam_b, *light_gobj, *fog_gobj, *back_gobj, *panel_gobj, *con_gobj;
    HSD_LObj* lobj;
    HSD_Fog* fog;
    HSD_JObj* con_enter;       /* the container's joint 2: its entry */
    int entering;
    HSD_JObj* parts[OPTION_COUNT][ROW_PARTS];
    HSD_JObj* values[OPTION_COUNT];
    HSD_Text* desc;
    HSD_Text* text_values[OPTION_COUNT];
    HSD_JObj* text_rows[OPTION_COUNT];
} oo;

static int menu_option_end(void)
{
    if (oo.menu == MENU_OVERLAYS) return OPTION_COUNT;
    if (oo.menu != MENU_OPTIONS) return OPT_OVERLAY_FIRST;
#ifndef NUCLEUS_PUBLIC_BUILD
    if (mu_slippi_state()->mode == MU_SLP_MODE_DIRECT && mu_test_getenv("MELEE_TEST_OPTIONS_PAGES") != NULL)
        return OPT_AUTO_LCANCEL;
#endif
    return ONLINE_OPTION_COUNT;
}

static int offline_only(int i)
{
    return oo.menu == MENU_ONLINE_CODES &&
           (i == OPT_OVERLAYS ||
            (options[i].code_bit & MU_CODES_OFFLINE_ONLY) ||
            ((options[i].code_bit & MU_CODES_HITBOXES) && mu_slippi_state()->mode == MU_SLP_MODE_RANKED));
}

static int read_option(int i, int value, int* shown, Extra* extra)
{
    if (i == OPT_OVERLAYS) {
        if (shown) *shown = 1;
        return 0;
    }
    if (i < OPT_AUTO_LCANCEL) {
        if (i == OPT_ITEM_SWITCH) return host_option(OPT_ITEMS, 0xFF, shown, NULL) < 0 ? -1 : 0;
        if (i >= ONLINE_OPTION_COUNT) {
            if (shown) *shown = 1;
            return 0;
        }
        return host_option(i, value, shown, extra);
    }
    if (i == OPT_AUTO_LCANCEL && oo.menu == MENU_ONLINE_CODES) {
        int offered = 0;
        const int current = host_option(i, value, &offered, extra);
        if (!offered && extra != NULL) extra->status = ITEMS_OTHER_MODE;
        if (shown) *shown = 1;
        return offered ? current : 0;
    }
    {
        const Option* o = &options[i];
        const int current = offline_only(i) ? 0 : display_setting(o->host_id, value);
        const int valid = current >= 0 && current < o->count;
        if (shown) *shown = valid;
        return valid ? current : -1;
    }
}

static int submenu(int i)
{
    return i == OPT_ITEM_SWITCH || i == OPT_OVERLAYS;
}

static void restore_think(HSD_GObj* gobj);
static void row_pictures(int i);
static int greyed(int i);
static int item_switch_command(u8 op, int active, u8* frequency, u32* mask)
{
    u8 request[6] = {op};
    static u8 reply[4096];
    unsigned int size = 1, received = 0;
    int i;
    if (op == MU_ITEM_SWITCH_EDIT) {
        request[1] = *frequency;
        for (i = 0; i < 4; ++i) request[2 + i] = (u8) (*mask >> (24 - i * 8));
        size = sizeof request;
    } else if (op == MU_ITEM_SWITCH_POLL) {
        request[1] = active != 0;
        size = 2;
    }
    if (mu_online_abi_command(MU_CMD_ITEM_SWITCH, request, size, reply, sizeof reply, &received) != 0 ||
        received != 5) return 0;
    if (frequency != NULL) *frequency = reply[0];
    if (mask != NULL) {
        *mask = 0;
        for (i = 1; i <= 4; ++i) *mask = (*mask << 8) | reply[i];
    }
    return 1;
}

static unsigned char label_pixels[OPTION_COUNT][LBYTES] __attribute__((aligned(32)));
static HSD_ImageDesc label_desc[OPTION_COUNT];
/* A row the player cannot change (Items against a game without the rule): its label and value strip
 * at under half their brightness, as the menus dim a locked row (shim/mu_mex_menu.c). */
static unsigned char label_dim_pixels[OPTION_COUNT][LBYTES] __attribute__((aligned(32)));
static HSD_ImageDesc label_dim_desc[OPTION_COUNT];
static unsigned char strip_dim_pixels[SBYTES] __attribute__((aligned(32)));
static HSD_ImageDesc strip_dim_desc;
static unsigned char strip_blank_pixels[SBYTES] __attribute__((aligned(32)));
static HSD_ImageDesc strip_blank_desc;
static HSD_ImageDesc* strip_desc;   /* the archive's own ON/OFF strip, to undo the dimming */
static unsigned char codes_heading_pixels[HEADING_BYTES] __attribute__((aligned(32)));
static unsigned char overlays_heading_pixels[HEADING_BYTES] __attribute__((aligned(32)));
static unsigned char shield_heading_pixels[HEADING_BYTES] __attribute__((aligned(32)));
static HSD_ImageDesc shield_heading_desc, overlays_heading_desc;
static HSD_ImageDesc codes_heading_desc;
static HSD_ImageDesc* options_heading_desc;

/* The rules screen's own tables (mnruleplus.c, mnmain.c). */
static AnimLoopSettings row_glow = {0.0f, 99.0f, 0.0f};          /* the selected row's highlight */
static AnimLoopSettings row_arrows = {200.0f, 399.0f, 200.0f};   /* its value arrows */
static AnimLoopSettings submenu_arrow = {0.0f, 99.0f, 60.0f};
static AnimLoopSettings submenu_body[2] = {{50.0f, 74.0f, -0.1f}, {75.0f, 99.0f, -0.1f}};
static AnimLoopSettings row_body[2] = {{100.0f, 124.0f, -0.1f}, {125.0f, 149.0f, -0.1f}};
/* a value strip's slides (mnmainrule.c's mn_803EC734 and mn_803EC770): Additional Rules' ON/OFF uses
 * the first two, Handicap's three, Rules' four */
static AnimLoopSettings value_right[4] = {
    {0.0f, 3.0f, -0.1f}, {20.0f, 23.0f, -0.1f}, {40.0f, 43.0f, -0.1f}, {60.0f, 63.0f, -0.1f}};
static AnimLoopSettings value_left[4] = {
    {100.0f, 103.0f, -0.1f}, {120.0f, 123.0f, -0.1f}, {140.0f, 143.0f, -0.1f}, {160.0f, 163.0f, -0.1f}};
static AnimLoopSettings con_entry = {30.0f, 49.0f, -0.1f};
static AnimLoopSettings panel_loop = {0.0f, 799.0f, 0.0f};
static const float label_frames[2] = {20.0f, 21.0f};             /* the first row's, not selected and selected */
/* The heading: the Options menu's ("Options", its gold light), mnmain.c's kind 4. The VS rules
 * screen's own would be {2900, 2999, 2920} with light 1 ("VS. Mode", "Custom Rules", red). */
static AnimLoopSettings heading_idle = {900.0f, 999.0f, 900.0f};
#define MENU_LIGHT 3

/* ---- the label, cut from the disc's pictures ---- */

typedef struct Pic { const unsigned char* data; int w; } Pic;

static unsigned fnv(const unsigned char* p, int n, unsigned h)
{
    int i;
    for (i = 0; i < n; ++i) h = (h ^ p[i]) * 0x01000193u;
    return h;
}

static unsigned i4_get(const Pic* p, int x, int y)
{
    const unsigned v = p->data[((y >> 3) * (p->w >> 3) + (x >> 3)) * 32 + (y & 7) * 4 + ((x & 7) >> 1)];
    return x & 1 ? v & 15 : v >> 4;
}

static void i4_set(unsigned char* data, int w, int x, int y, unsigned v)
{
    unsigned char* b = &data[((y >> 3) * (w >> 3) + (x >> 3)) * 32 + (y & 7) * 4 + ((x & 7) >> 1)];
    *b = (unsigned char) (x & 1 ? (*b & 0xF0) | (v & 15) : (*b & 0x0F) | (v & 15) << 4);
}

/* MatAnimJoint walk in the archive's order (as shim/mu_mods_menu.c): the first texture animation
 * with pictures of joint number `want`. */
static int find_texanim(HSD_MatAnimJoint* joint, int index, int want, HSD_TexAnim** out, int depth)
{
    int next = index + 1;
    if (joint == NULL || depth > 64) return next;
    if (index == want && *out == NULL) {
        HSD_MatAnim* material;
        for (material = DP(joint->matanim); material != NULL && *out == NULL; material = DP(material->next)) {
            HSD_TexAnim* texture;
            for (texture = DP(material->texanim); texture != NULL; texture = DP(texture->next))
                if (!DISC_NULL(texture->imagetbl)) { *out = texture; break; }
        }
    }
    if (!DISC_NULL(joint->child)) next = find_texanim(DP(joint->child), next, want, out, depth + 1);
    if (!DISC_NULL(joint->next)) next = find_texanim(DP(joint->next), next, want, out, depth + 1);
    return next;
}

/* The first picture of a joint tree, by its descriptions. */
static HSD_ImageDesc* first_picture(HSD_Joint* joint, int depth)
{
    for (; joint != NULL && depth < 64; joint = DP(joint->next)) {
        const u32 flags = joint->flags;
        if (!(flags & (JOBJ_PTCL | JOBJ_SPLINE))) {
            HSD_DObjDesc* dobj;
            for (dobj = DP(joint->u.dobjdesc); dobj != NULL; dobj = DP(dobj->next)) {
                HSD_MObjDesc* mobj = DP(dobj->mobjdesc);
                HSD_TObjDesc* tobj;
                for (tobj = mobj ? DP(mobj->texdesc) : NULL; tobj != NULL; tobj = DP(tobj->next))
                    if (!DISC_NULL(tobj->imagedesc)) return DP(tobj->imagedesc);
            }
        }
        if (!(flags & JOBJ_INSTANCE) && !DISC_NULL(joint->child)) {
            HSD_ImageDesc* found = first_picture(DP(joint->child), depth + 1);
            if (found != NULL) return found;
        }
    }
    return NULL;
}

static int is_i4(const HSD_ImageDesc* image, int w, int h)
{
    return image != NULL && image->width == w && image->height == h && image->format == GX_TF_I4 &&
           !DISC_NULL(image->image_ptr);
}

static unsigned char plane[LH][WIDE];   /* a label or value word before it is fitted */

/* The pieces side by side on the plane (each copied only inside its rows), LABEL_GAP apart as
 * the disc's labels have them; the columns they take. */
static int compose(const Piece* pieces, const Pic* src)
{
    int total = 0, cursor = 0, i, x, y;
    memset(plane, 0, sizeof plane);
    for (i = 0; pieces[i].src != END; ++i) {
        const Piece* p = &pieces[i];
        if (p->src == SPACE) {
            cursor += p->left;
            continue;
        }
        for (y = p->top; y <= p->bottom && y < LH; ++y)
            for (x = p->left; x < p->right; ++x) {
                const int tx = cursor + x - p->left;
                const int sx = p->flip ? p->right - 1 - (x - p->left) : x;
                const int sy = y > 0 && y < p->straight_top ? p->straight_top : y;
                const unsigned v = i4_get(&src[p->src], sx, sy);
                if (tx >= 0 && tx < WIDE && v > plane[y][tx]) plane[y][tx] = (unsigned char) v;
            }
        cursor += p->right - p->left + LABEL_GAP;
        total = cursor - LABEL_GAP;
    }
    return total;
}

/* The plane's first `total` columns narrowed to `width` (each column the average of what it
 * covers, as the game fits a long label) onto an I4 picture `out_w` wide from column `at`, wrapping
 * round it when `wrap` and cut at its edges otherwise. */
static void fit_onto(int total, int width, unsigned char* out, int out_w, int at, int wrap)
{
    const float step = width < total ? (float) total / (float) width : 1.0f;
    int x, y;
    if (width > total) width = total;
    for (y = 0; y < LH; ++y)
        for (x = 0; x < width; ++x) {
            const float x0 = (float) x * step, x1 = (float) (x + 1) * step;
            float sum = 0.0f;
            int c, v, tx = at + x;
            for (c = (int) x0; (float) c < x1 && c < total; ++c) {
                const float lo = x0 > (float) c ? x0 : (float) c;
                const float hi = x1 < (float) (c + 1) ? x1 : (float) (c + 1);
                sum += (float) plane[y][c] * (hi - lo);
            }
            v = (int) (sum / step + 0.5f);
            if (wrap) tx = (tx % out_w + out_w) % out_w;
            if (tx >= 0 && tx < out_w) {
                const Pic now = {out, out_w};
                if ((unsigned) v > i4_get(&now, tx, y)) i4_set(out, out_w, tx, y, (unsigned) (v > 15 ? 15 : v));
            }
        }
}

/* One label: narrowed to LABEL_FIT columns when longer, from column 1 as the disc's have it. */
static void cut_label(const Piece* pieces, const Pic* src, unsigned char* out)
{
    const int total = compose(pieces, src);
    memset(out, 0, LBYTES);
    fit_onto(total, total > LABEL_FIT ? LABEL_FIT : total, out, LW, 1, 0);
}

/* Cut ASCII from the disc's SIS glyph atlas into the same I4 label as the rules rows.
 * Half-size glyphs match the rules' 16-pixel strips. Fit long labels horizontally. */
static int font_strip(const char* label, unsigned char* out, int w, int centered)
{
    u8 encoded[128];
    int length = HSD_SisLib_803A67EC(encoded, (u8*) label);
    unsigned char wide[LH][WIDE] = {{0}};
    int width = 0, i, x, y;
    for (i = 0; i < length && width < WIDE - 16;) {
        unsigned op = encoded[i++];
        const TextGlyphMetrics* metrics;
        Pic glyph;
        int left, right;
        if (op == 0x1A) {
            width += 6;
            continue;
        }
        if (op < 0x20) {
            i += mu_menu_sis_command_size(op) - 1;
            continue;
        }
        op = (op << 8) | encoded[i++];
        if (op < 0x2000 || op >= 0x2000 + sizeof HSD_SisLib_FontAtlas / sizeof HSD_SisLib_FontAtlas[0])
            continue;
        op -= 0x2000;
        metrics = &HSD_SisLib_8040CB00[op];
        glyph = (Pic) {HSD_SisLib_FontAtlas[op].data, 32};
        left = metrics->left;
        right = 32 - metrics->right;
        for (x = left; x < right && x < 32; x += 2, ++width) {
            for (y = 0; y < LH; ++y) {
                const int x2 = x + 1 < right && x + 1 < 32 ? x + 1 : x;
                const int y2 = y * 2;
                wide[y][width] = (i4_get(&glyph, x, y2) + i4_get(&glyph, x2, y2) +
                                  i4_get(&glyph, x, y2 + 1) + i4_get(&glyph, x2, y2 + 1) + 2) / 4;
            }
        }
        ++width;
    }
    memset(out, 0, w * LH / 2);
    if (width == 0) return 0;
    const int fit = width < w - 2 ? width : w - 2;
    const int start = centered ? (w - fit) / 2 : 1;
    for (y = 0; y < LH; ++y)
        for (x = 0; x < fit; ++x)
            i4_set(out, w, x + start, y, wide[y][x * width / fit]);
    return fit + 1;
}

static int cut_font_label(const char* label, unsigned char* out)
{
    return font_strip(label, out, LW, 0);
}

/* A roster name on the results panel or winner banner. Keep the source
 * bounded even if the manifest contains a long or non-ASCII name. */
void mu_result_label(HSD_TObj* tex, const char* name, int slot)
{
    static HSD_ImageDesc image[5];
    static u8 pixels[5][LBYTES] __attribute__((aligned(32)));
    char label[25];
    int n = 0;
    if (!tex || !tex->imagedesc || (unsigned) slot >= 5) return;
    for (; name && *name && n < 24; ++name) {
        unsigned char c = *name;
        if (c >= 'a' && c <= 'z') c -= 'a' - 'A';
        if ((c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') ||
            c == '.' || c == '-' || c == 39 || (n && c == ' ')) label[n++] = c;
    }
    label[n] = 0;
    const int width = slot == 4 ? LW : 96;
    if (!font_strip(n ? label : "FIGHTER", pixels[slot], width, 1)) return;
    HSD_TObjRemoveAnim(tex);
    image[slot] = *tex->imagedesc;
    image[slot].width = width;
    image[slot].height = LH;
    image[slot].format = GX_TF_I4;
    image[slot].mipmap = 0;
    DISC_SET(image[slot].image_ptr, pixels[slot]);
    tex->imagedesc = &image[slot];
}

static HSD_ImageDesc* heading_picture(int joint, int frame)
{
    HSD_TexAnim* anim = NULL;
    HSD_ImageDesc* picture;
    find_texanim(oo.panel.matanim_joint, 0, joint, &anim, 0);
    if (anim == NULL || frame >= anim->n_imagetbl) return NULL;
    picture = DP(DP(anim->imagetbl)[frame]);
    return is_i4(picture, HEADING_W, HEADING_H) ? picture : NULL;
}

static void make_codes_heading(void)
{
    HSD_ImageDesc* options = heading_picture(84, 3);
    HSD_ImageDesc* vs_mode = heading_picture(84, 1);
    HSD_ImageDesc* custom_rules = heading_picture(85, 8);
    const Pic glyphs[] = {
        {custom_rules != NULL ? DP(custom_rules->image_ptr) : NULL, HEADING_W},
        {options != NULL ? DP(options->image_ptr) : NULL, HEADING_W},
        {vs_mode != NULL ? DP(vs_mode->image_ptr) : NULL, HEADING_W},
    };
    /* Cut the title-case letters from the panel's own headings at full resolution.
     * These x coordinates follow the italic slant (x + y/3). Custom Rules squeezes its C. */
    static const struct { int pic, src_x, src_y, src_w, dst_x, dst_w; } cuts[] = {
        {0,   8, 1, 16,  41, 20},  /* C, Custom Rules */
        {1,  93, 0, 16,  63, 16},  /* o, Options */
        {2, 120, 0, 16,  81, 16},  /* d, VS. Mode */
        {2, 137, 0, 17,  99, 17},  /* e, VS. Mode */
        {1, 128, 0, 15, 118, 15},  /* s, Options */
    };
    int i, x, y;
    options_heading_desc = NULL;
    if (options == NULL || vs_mode == NULL || custom_rules == NULL) return;
    memset(codes_heading_pixels, 0, sizeof codes_heading_pixels);
    for (i = 0; i < sizeof cuts / sizeof cuts[0]; ++i) {
        for (y = 0; y < 24; ++y) {
            const int sy = y + cuts[i].src_y;
            const int left = cuts[i].src_x - sy / 3;
            for (x = 0; x < cuts[i].dst_w; ++x) {
                const int step = x * (cuts[i].src_w - 1);
                const int span = cuts[i].dst_w - 1;
                const int sx = step / span;
                const int blend = step % span;
                unsigned value = i4_get(&glyphs[cuts[i].pic], left + sx, sy);
                if (blend != 0) {
                    const unsigned next = i4_get(&glyphs[cuts[i].pic], left + sx + 1, sy);
                    value = (value * (span - blend) + next * blend + span / 2) / span;
                }
                i4_set(codes_heading_pixels, HEADING_W, cuts[i].dst_x + x - y / 3, y, value);
            }
        }
    }
    codes_heading_desc = *options;
    DISC_SET(codes_heading_desc.image_ptr, codes_heading_pixels);
    for (int shield = 0; shield < 2; ++shield) {
        unsigned char* pixels = shield ? shield_heading_pixels : overlays_heading_pixels;
        HSD_ImageDesc* desc = shield ? &shield_heading_desc : &overlays_heading_desc;
        unsigned char font[LBYTES];
        const Pic glyphs = {font, LW};
        const int width = cut_font_label(shield ? "Shield Color" : "Color Overlays", font);
        const int span = width * 2 < HEADING_W - 8 ? width * 2 : HEADING_W - 8;
        for (y = 0; y < 24; ++y)
            for (x = 0; x < span; ++x)
                i4_set(pixels, HEADING_W, (HEADING_W - span) / 2 + x, y,
                       i4_get(&glyphs, x * width / span, y * LH / 24));
        *desc = *options;
        DISC_SET(desc->image_ptr, pixels);
    }
    options_heading_desc = options;
}

/* A dimmed copy of an I4 picture: each pixel at 2/5 of its intensity (shim/mu_mex_menu.c's locked rows). */
static void dim_copy(const unsigned char* from, unsigned char* to, int bytes)
{
    int i;
    for (i = 0; i < bytes; ++i)
        to[i] = (unsigned char) (((from[i] >> 4) * 2 / 5) << 4 | ((from[i] & 15) * 2 / 5));
}

/* One more picture of the label animation, checked on its own (its FNV-1a); 1 when it is the 1.02 one. */
static int extra_source(HSD_TexAnim* anim, int index, unsigned want, Pic* out)
{
    HSD_ImageDesc* pic;
    if (anim->n_imagetbl <= index) return 0;
    pic = DP(DP(anim->imagetbl)[index]);
    if (!is_i4(pic, LW, LH) || fnv(DP(pic->image_ptr), LBYTES, 0x811C9DC5u) != want) return 0;
    out->data = DP(pic->image_ptr);
    out->w = LW;
    return 1;
}

/* The labels into this visit's MnMaAll: every picture of the row label's animation becomes the first
 * option's label, so a row shows one at whatever frame the rules screen's animation picks; each row
 * then swaps in its own (row_pictures). "Item" comes from the same animation's "Item Switch" picture
 * and Squad Strike's r from its "Friendly Fire", each checked on its own: on another disc the row whose
 * letters it gives keeps an empty label. */
static int make_labels(void)
{
    HSD_TexAnim* anim = NULL;
    HSD_ImageDesc* frames[4];
    HSD_ImageDesc* strip;
    Pic src[SOURCES];
    int have[SOURCES];
    unsigned hash = 0x811C9DC5u;
    int i, k, item_switch = 0;
    find_texanim(oo.cursor.matanim_joint, 0, 7, &anim, 0);
    strip = first_picture(oo.onoff.joint, 0);
    if (anim == NULL || anim->n_imagetbl < 4 || !is_i4(strip, SW, LH)) return -1;
    for (i = 0; i < 4; ++i) {
        frames[i] = DP(DP(anim->imagetbl)[i]);
        if (!is_i4(frames[i], LW, LH)) return -1;
        src[i].data = DP(frames[i]->image_ptr);
        src[i].w = LW;
        hash = fnv(src[i].data, LBYTES, hash);
    }
    src[F_ONOFF].data = DP(strip->image_ptr);
    src[F_ONOFF].w = SW;
    hash = fnv(src[F_ONOFF].data, SBYTES, hash);
    if (hash != SOURCE_HASH) {
        OSReport("[options] the disc's rule labels are not the 1.02 ones (%08x); rows without labels\n", hash);
        return -1;
    }
    for (i = 0; i < SOURCES; ++i) have[i] = i < F_ITEM_SWITCH;
    item_switch = have[F_ITEM_SWITCH] = extra_source(anim, ITEM_SWITCH, ITEM_SWITCH_HASH, &src[F_ITEM_SWITCH]);
    have[F_FRIENDLY_FIRE] = extra_source(anim, FRIENDLY_FIRE, FRIENDLY_FIRE_HASH, &src[F_FRIENDLY_FIRE]);
    have[F_ADDITIONAL_RULES] = extra_source(anim, ADDITIONAL_RULES, ADDITIONAL_RULES_HASH, &src[F_ADDITIONAL_RULES]);
    have[F_SELF_DESTRUCTS] = extra_source(anim, SELF_DESTRUCTS, SELF_DESTRUCTS_HASH, &src[F_SELF_DESTRUCTS]);
    if (!item_switch) OSReport("[options] the disc's \"Item Switch\" label differs; the Items row has no label\n");
    if (!have[F_FRIENDLY_FIRE])
        OSReport("[options] the disc's \"Friendly Fire\" label differs; the Squad Strike row has no label\n");
    if (!have[F_ADDITIONAL_RULES] || !have[F_SELF_DESTRUCTS])
        OSReport("[options] the disc's Auto L-cancel artwork differs; that row has no label\n");
    for (i = 0; i < OPTION_COUNT; ++i) {
        const Piece* cut = options[i].cut;
        if (i == OPT_ITEM_SWITCH && item_switch) {
            memcpy(label_pixels[i], src[F_ITEM_SWITCH].data, LBYTES);
        } else if (cut != NULL) {
            for (k = 0; cut[k].src != END; ++k)
                if (cut[k].src >= 0 && !have[cut[k].src]) break;
            if (cut[k].src == END) cut_label(cut, src, label_pixels[i]);
            else memset(label_pixels[i], 0, LBYTES);
        } else if (i != OPT_ITEM_SWITCH) {
            cut_font_label(options[i].label, label_pixels[i]);
        }
        dim_copy(label_pixels[i], label_dim_pixels[i], LBYTES);
        label_desc[i] = *frames[0];
        DISC_SET(label_desc[i].image_ptr, label_pixels[i]);
        label_dim_desc[i] = *frames[0];
        DISC_SET(label_dim_desc[i].image_ptr, label_dim_pixels[i]);
    }
    dim_copy(src[F_ONOFF].data, strip_dim_pixels, SBYTES);
    strip_dim_desc = *strip;
    DISC_SET(strip_dim_desc.image_ptr, strip_dim_pixels);
    strip_desc = strip;
    strip_blank_desc = *strip;
    DISC_SET(strip_blank_desc.image_ptr, strip_blank_pixels);
    for (k = 0; k < anim->n_imagetbl; ++k) DISC_SET(DP(anim->imagetbl)[k], &label_desc[0]);
    return 1;
}

/* Y, H and P at the strips' size: the text font's capitals, each 2x2 averaged (as cut_font_label). */
static void font_letters(unsigned char* out)
{
    static const char letters[] = "YHP";
    int k, x, y;
    memset(out, 0, FONT_W * LH / 2);
    for (k = 0; k < 3; ++k) {
        const Pic glyph = {HSD_SisLib_FontAtlas[10 + letters[k] - 'A'].data, 32};   /* 0-9, then A */
        for (y = 0; y < LH; ++y)
            for (x = 0; x < 16; ++x)
                i4_set(out, FONT_W, 16 * k + x, y,
                       (i4_get(&glyph, 2 * x, 2 * y) + i4_get(&glyph, 2 * x + 1, 2 * y) +
                        i4_get(&glyph, 2 * x, 2 * y + 1) + i4_get(&glyph, 2 * x + 1, 2 * y + 1) + 2) / 4);
    }
}

/* The Chat and Rank Display strips' pictures (make_labels' way): each word from its letters, centered
 * on its slot, narrowed when it and a neighbor would come closer than WORD_GAP to the slots' edge
 * between them (with at most half a pair's room taken from a long neighbor). 1 drawn; 0 when a source
 * differs from 1.02's (the strips then show no words); -1 when this visit has no such strips. */
static int make_words(void)
{
    static unsigned char font[FONT_W * LH / 2] __attribute__((aligned(32)));
    static const char* const names[WORD_STRIPS] = {"Chat", "Rank Display"};
    const int pair = 2 * (SLOT - WORD_GAP);
    HSD_ImageDesc* pics[WORD_SOURCES] = {0};
    Pic src[WORD_SOURCES];
    unsigned hash = 0x811C9DC5u;
    int i, k, slot;
    pics[W_ONOFF] = first_picture(oo.onoff.joint, 0);
    pics[W_RULES] = oo.word_models[WS_RANK].joint ? first_picture(oo.word_models[WS_RANK].joint, 0) : NULL;
    pics[W_HANDICAP] = oo.word_models[WS_CHAT].joint ? first_picture(oo.word_models[WS_CHAT].joint, 0) : NULL;
    pics[W_STAGES] = oo.stages_strip ? first_picture(oo.stages_strip, 0) : NULL;
    if (!is_i4(pics[W_RULES], 4 * SLOT, LH) || !is_i4(pics[W_HANDICAP], 6 * SLOT, LH) ||
        oo.word_models[WS_CHAT].matanim_joint == NULL || oo.word_models[WS_RANK].matanim_joint == NULL)
        return -1;
    for (i = 0; i < WORD_STRIPS; ++i) {
        WordStrip* s = &word_strips[i];
        s->source = pics[i == WS_CHAT ? W_HANDICAP : W_RULES];
        memset(s->pixels, 0, s->width * LH / 2);
        s->desc = *s->source;
        DISC_SET(s->desc.image_ptr, s->pixels);
    }
    if (!is_i4(pics[W_ONOFF], SW, LH) || !is_i4(pics[W_STAGES], 11 * SLOT, LH)) return 0;
    for (i = 0; i < W_FONT; ++i) {
        src[i].data = DP(pics[i]->image_ptr);
        src[i].w = pics[i]->width;
        if (i != W_ONOFF) hash = fnv(src[i].data, src[i].w * LH / 2, hash);   /* ON/OFF: make_labels' */
    }
    if (hash != WORDS_HASH) {
        OSReport("[options] the disc's rules strips are not the 1.02 ones (%08x); Chat and Rank Display show no words\n",
                 hash);
        return 0;
    }
    font_letters(font);
    src[W_FONT].data = font;
    src[W_FONT].w = FONT_W;
    for (i = 0; i < WORD_STRIPS; ++i) {
        WordStrip* s = &word_strips[i];
        int natural[4], fitted[4];
        for (k = 0; k < s->count; ++k) natural[k] = compose(s->words[k], src);
        for (k = 0; k < s->count; ++k) {
            const int before = natural[(k + s->count - 1) % s->count], after = natural[(k + 1) % s->count];
            const int room_before = pair - (before < pair / 2 ? before : pair / 2);
            const int room_after = pair - (after < pair / 2 ? after : pair / 2);
            const int room = room_before < room_after ? room_before : room_after;
            fitted[k] = natural[k] < room ? natural[k] : room;
            if (fitted[k] < natural[k])
                OSReport("[options] %s's value %d narrowed from %d to %d columns\n", names[i], k, natural[k], fitted[k]);
        }
        for (slot = 0; slot < s->width / SLOT; ++slot) {
            const int value = ((slot - s->shift) % s->count + s->count) % s->count;
            compose(s->words[value], src);
            fit_onto(natural[value], fitted[value], s->pixels, s->width, slot * SLOT + SLOT / 2 - fitted[value] / 2,
                     s->repeat);
        }
    }
    return 1;
}

/* Every w x h I4 picture of a joint tree becomes `to` (with `only`, just the ones showing `only` or
 * `to`'s dimmed twin). Run after the frame's animations, which may set the pictures again. */
static void swap_pictures(HSD_JObj* j, int w, int h, HSD_ImageDesc* to, const HSD_ImageDesc* only, int depth)
{
    HSD_JObj* child;
    if (j == NULL || to == NULL || depth > 32) return;
    if (!(j->flags & (JOBJ_PTCL | JOBJ_SPLINE))) {
        HSD_DObj* dobj;
        for (dobj = j->u.dobj; dobj != NULL; dobj = dobj->next) {
            HSD_TObj* texture;
            if (dobj->mobj == NULL) continue;
            for (texture = dobj->mobj->tobj; texture != NULL; texture = texture->next) {
                const HSD_ImageDesc* now = texture->imagedesc;
                if (now == NULL || now->width != w || now->height != h || now->format != GX_TF_I4) continue;
                if (only == NULL || now == only || now == &strip_dim_desc) texture->imagedesc = to;
            }
        }
    }
    if (!(j->flags & JOBJ_INSTANCE))
        for (child = j->child; child != NULL; child = child->next) swap_pictures(child, w, h, to, only, depth + 1);
}

/* ---- this visit's MnMaAll ---- */

static int load_menus(void)
{
    const size_t size = lbFileGetSize("MnMaAll");
    long room;
    if (oo.loaded != 0) return oo.loaded;
    room = lbHeap_HsdFreeBytes(0);
    if (size == 0 || room < 0 || (unsigned long) room < (unsigned long) size + 0x80000ul) {
        OSReport("[options] no room for the menus' archive (%u bytes, %ld free); Options stays shut\n",
                 (unsigned) size, room);
        return oo.loaded = -1;
    }
    oo.archive = lbArchive_LoadArchive("MnMaAll");
    if (oo.archive == NULL) return oo.loaded = -1;
    lbArchive_LoadSections(
        oo.archive, (void**) &oo.back.joint, "MenMainBack_Top_joint", &oo.back.animjoint, "MenMainBack_Top_animjoint",
        &oo.back.matanim_joint, "MenMainBack_Top_matanim_joint", &oo.back.shapeanim_joint,
        "MenMainBack_Top_shapeanim_joint", &oo.panel.joint, "MenMainPanel_Top_joint", &oo.panel.animjoint,
        "MenMainPanel_Top_animjoint", &oo.panel.matanim_joint, "MenMainPanel_Top_matanim_joint",
        &oo.panel.shapeanim_joint, "MenMainPanel_Top_shapeanim_joint", &oo.con.joint, "MenMainConRl_Top_joint",
        &oo.con.animjoint, "MenMainConRl_Top_animjoint", &oo.con.matanim_joint, "MenMainConRl_Top_matanim_joint",
        &oo.con.shapeanim_joint, "MenMainConRl_Top_shapeanim_joint", &oo.cursor.joint, "MenMainCursorRl_Top_joint",
        &oo.cursor.animjoint, "MenMainCursorRl_Top_animjoint", &oo.cursor.matanim_joint,
        "MenMainCursorRl_Top_matanim_joint", &oo.cursor.shapeanim_joint, "MenMainCursorRl_Top_shapeanim_joint",
        &oo.onoff.joint, "MenMainCursorTr02_Top_joint", &oo.onoff.animjoint, "MenMainCursorTr02_Top_animjoint",
        &oo.onoff.matanim_joint, "MenMainCursorTr02_Top_matanim_joint", &oo.onoff.shapeanim_joint,
        "MenMainCursorTr02_Top_shapeanim_joint", &oo.cam, "ScMenMain_cam_int1_camera", &oo.lights,
        "ScMenMain_scene_lights", &oo.fogdesc, "ScMenMain_fog", NULL);
    if (oo.select == SELECT_ONLINE) {
        lbArchive_LoadSections(
            oo.archive, (void**) &oo.item_con.joint, "MenMainConIs_Top_joint",
            &oo.item_con.animjoint, "MenMainConIs_Top_animjoint",
            &oo.item_con.matanim_joint, "MenMainConIs_Top_matanim_joint",
            &oo.item_con.shapeanim_joint, "MenMainConIs_Top_shapeanim_joint",
            &oo.item_cursor.joint, "MenMainCursorIs_Top_joint",
            &oo.item_cursor.animjoint, "MenMainCursorIs_Top_animjoint",
            &oo.item_cursor.matanim_joint, "MenMainCursorIs_Top_matanim_joint",
            &oo.item_cursor.shapeanim_joint, "MenMainCursorIs_Top_shapeanim_joint", NULL);
        lbArchive_LoadSections(
            oo.archive, (void**) &oo.word_models[WS_CHAT].joint, "MenMainCursorRl03_Top_joint",
            &oo.word_models[WS_CHAT].animjoint, "MenMainCursorRl03_Top_animjoint",
            &oo.word_models[WS_CHAT].matanim_joint, "MenMainCursorRl03_Top_matanim_joint",
            &oo.word_models[WS_CHAT].shapeanim_joint, "MenMainCursorRl03_Top_shapeanim_joint",
            &oo.word_models[WS_RANK].joint, "MenMainCursorRl01_Top_joint",
            &oo.word_models[WS_RANK].animjoint, "MenMainCursorRl01_Top_animjoint",
            &oo.word_models[WS_RANK].matanim_joint, "MenMainCursorRl01_Top_matanim_joint",
            &oo.word_models[WS_RANK].shapeanim_joint, "MenMainCursorRl01_Top_shapeanim_joint",
            &oo.stages_strip, "MenMainCursorRl05_Top_joint", NULL);
    }
    if (oo.back.joint == NULL || oo.panel.joint == NULL || oo.con.joint == NULL || oo.cursor.joint == NULL ||
        oo.onoff.joint == NULL || oo.cam == NULL || oo.lights == NULL || oo.fogdesc == NULL) {
        OSReport("[options] the menus' archive lacks the rules screen's parts; Options stays shut\n");
        return oo.loaded = -1;
    }
    oo.labels = make_labels();
    if (oo.labels > 0) make_codes_heading();
    oo.words = make_words();
    OSReport("[options] menus' archive read (%u bytes, %ld were free), labels %s, value words %s\n", (unsigned) size,
             room, oo.labels > 0 ? "cut" : "left empty", oo.words > 0 ? "cut" : oo.words == 0 ? "left empty" : "none");
    return oo.loaded = 1;
}

/* ---- the bar ---- */

/* A text object's words as one stream of the game's own (as shim/mu_menu_label.c builds them): an
 * optional head of commands, the lines' glyphs (the game's encoder, glyphs and spaces only) with
 * `between` after each but the last, an optional tail. The text object owns and frees it. */
static void set_stream(HSD_Text* text, const u8* head, int head_n, const char* const* lines, int n_lines,
                       const u8* between, int between_n, const u8* tail, int tail_n)
{
    static u8 encoded[512], stream[1024];
    SisBuffer* alloc;
    int n = 0, line, i;
    if (text == NULL) return;
    if (head_n > 0) memcpy(stream, head, head_n), n = head_n;
    for (line = 0; line < n_lines; ++line) {
        const int length = strlen(lines[line]) < 200 ? HSD_SisLib_803A67EC(encoded, (u8*) lines[line]) : 0;
        for (i = 0; i < length;) {
            const unsigned op = encoded[i];
            const int size = op >= 0x20 ? 2 : mu_menu_sis_command_size(op);
            if ((op >= 0x20 || op == 0x1A) && n + size < (int) sizeof stream - 64) {
                memcpy(stream + n, encoded + i, size);
                n += size;
            }
            i += size;
        }
        if (line + 1 < n_lines && between_n > 0) memcpy(stream + n, between, between_n), n += between_n;
    }
    if (tail_n > 0) memcpy(stream + n, tail, tail_n), n += tail_n;
    stream[n] = 0;
    alloc = (SisBuffer*) HSD_SisLib_Alloc(sizeof *alloc);
    if (alloc == NULL) return;
    alloc->data = (u8*) HSD_SisLib_Alloc(n + 1);
    if (alloc->data == NULL) {
        HSD_SisLib_Free(alloc);
        return;
    }
    memcpy(alloc->data, stream, n + 1);
    alloc->end = alloc->data + n;
    alloc->size = n + 1;
    alloc->count = 0;
    if (text->alloc_data != NULL) {
        HSD_SisLib_Free(text->alloc_data->data);
        HSD_SisLib_Free(text->alloc_data);
    }
    HSD_SisLib_803A6368(text, 0);   /* the drawing state a premade line starts from (colour, scale, ...) */
    text->alloc_data = alloc;
    text->sis_buffer = alloc->data;
    text->x60 = NULL;
}

static void hide_all_but(HSD_JObj* j, int* index, int keep)
{
    for (; j != NULL; j = j->next) {
        if ((*index)++ != keep) HSD_JObjSetFlags(j, JOBJ_HIDDEN);
        if (!(j->flags & JOBJ_INSTANCE)) hide_all_but(j->child, index, keep);
    }
}

static HSD_DObj* rules_bracket(HSD_JObj* root)
{
    HSD_JObj* bar = NULL;
    lb_80011E24(root, &bar, 1, -1);
    return bar != NULL && bar->u.dobj != NULL ? bar->u.dobj->next : NULL;
}

static void draw_bracket(const StaticModelDesc* model, const CssBracket* placement)
{
    HSD_JObj* root = HSD_JObjLoadJoint(DP(model->joint));
    HSD_JObj* bar = NULL;
    HSD_DObj* dobj;
    HSD_DObj* bracket = rules_bracket(root);
    HSD_GObj* g;
    int index = 0;
    HSD_JObjAddAnimAll(root, DP(model->animjoint), DP(model->matanim_joint), DP(model->shapeanim_joint));
    HSD_JObjReqAnimAll(root, 0.0f);
    HSD_JObjAnimAll(root);
    HSD_ForeachAnim(root, JOBJ_TYPE, ALL_TYPE_MASK, HSD_AObjStopAnim, AOBJ_ARG_AOV, 0, 0);
    hide_all_but(root, &index, 1);
    lb_80011E24(root, &bar, 1, -1);
    /* Joint 1 also holds the VS heading and the shade under the top row. */
    for (dobj = bar != NULL ? bar->u.dobj : NULL; dobj != NULL; dobj = dobj->next)
        if (dobj != bracket) dobj->flags |= DOBJ_HIDDEN;
    HSD_JObjSetScaleX(root, placement->scale);
    HSD_JObjSetTranslateX(root, placement->x);
    g = GObj_Create(4, 5, 0x80);
    HSD_GObjObject_80390A70(g, HSD_GObj_JObjKind, root);
    GObj_SetupGXLink(g, HSD_GObj_JObjCallback, 1, 0x80);
}

/* The hand over the bar flashes as over the rules bar (updateCursorDisplay's hover colour), after
 * the cursor's own think set its colour for the frame. */
static void flash_think(HSD_GObj* gobj)
{
    const int ports = oo.select == SELECT_VS ? 4 : 1;
    int i;
    (void) gobj;
    if (oo.open || oo.leaving) return;
    for (i = 0; i < ports; ++i) {
        Cursor* c = hand(i);
        HSD_JObj* color = NULL;
        if (c == NULL || c->gobj == NULL || c->state == 3) continue;
        if (!(c->state != 1 && mu_css_codes_over_button(c->x, c->y)) &&
            !mu_css_options_over_button(c->x, c->y)) continue;
        lb_80011E24((HSD_JObj*) c->gobj->hsd_obj, &color, 3, -1);
        if (color == NULL) continue;
        HSD_ForeachAnim(color, JOBJ_TYPE, TOBJ_MASK, HSD_AObjReqAnim, AOBJ_ARG_AF,
                        (f32) ((oo.counter & 3) + (unsigned) (ports == 4 ? i : oo.online_port) * 4));
        HSD_JObjAnimAll(color);
        HSD_ForeachAnim(color, JOBJ_TYPE, TOBJ_MASK, HSD_AObjStopAnim, AOBJ_ARG_AOV, 0, 0);
    }
}

/* The bar's text box (the VS select's rules line). The bar has the top of the screen to itself: the
 * opponent's name and picks ("Found:", "Playing:") are in the status block at the bottom right
 * (shim/mu_slippi_css.c), so the words stay centered whoever is connected. */
#define BAR_X -12.0f
#define BAR_SIZE 0.07f

/* The bar's words: "Options", or what every player agreed on (the host's ITEMS_ON: peers known, every
 * game has the rule, every player has it on): "Options: Items on", "Options: Squad Strike on" or both. */
static void bar_words(void)
{
    static const char* const words[8][1] = {
        {"Options"}, {"Options: Items on"}, {"Options: Squad Strike on"}, {"Options: Items, Squad Strike on"},
        {"Options: Auto L-cancel on"}, {"Options: Items, Auto L-cancel on"},
        {"Options: Squad Strike, Auto L-cancel on"}, {"Options: Items, Squad Strike, Auto L-cancel on"}};
    const int on = (oo.shown[OPT_ITEMS] && oo.extra[OPT_ITEMS].status == ITEMS_ON ? 1 : 0) |
                   (oo.shown[OPT_SQUAD] && oo.extra[OPT_SQUAD].status == ITEMS_ON ? 2 : 0) |
                   (oo.shown[OPT_AUTO_LCANCEL] && oo.extra[OPT_AUTO_LCANCEL].status == ITEMS_ON ? 4 : 0);
    if (oo.select != SELECT_ONLINE || oo.bar_text == NULL || on == oo.bar_items) return;
    oo.bar_items = on;
    set_stream(oo.bar_text, NULL, 0, words[on], 1, NULL, 0, NULL, 0);
    OSReport("[options] bar: %s\n", words[on][0]);
}

static void build_bar(void)
{
    const StaticModelDesc* model = oo.bar_model;
    HSD_Text* text;
    const int vs = oo.select == SELECT_VS;
    int i, any = vs;
    oo.built = -1;
    for (i = 0; !vs && i < ONLINE_OPTION_COUNT; ++i) {
        oo.value[i] = read_option(i, 0xFF, &oo.shown[i], &oo.extra[i]);
        any |= oo.shown[i] && oo.value[i] >= 0;
    }
    if (!any) {
        OSReport("[options] the host offers no online options (Vanilla, a replay, or an older host); no bar\n");
        return;
    }
    if (model == NULL || DISC_NULL(model->joint)) {
        OSReport("[options] the select's VS menu model was not found; no bar\n");
        return;
    }
    if (vs) {
        HSD_DObj* bracket = oo.vs_model != NULL ? rules_bracket(oo.vs_model) : NULL;
        if (bracket == NULL || oo.vs_rules_text == NULL) return;
        /* Split the retail rules bar before Back. Fighter icons, including custom ones, keep
         * their space and the existing rules control keeps the left part of its hit area. */
        bracket->flags |= DOBJ_HIDDEN;
        oo.vs_rules_text->font_size.x = 0.062f;
        oo.vs_rules_text->box_size_x = 350.0f;
    }
    draw_bracket(model, &options_bracket);
    draw_bracket(model, &codes_bracket);

    /* The words: the rules bar's own text object (mnCharSel_802640A0: place, box, size, centred,
     * fitted), its line plain glyphs as the VS select's rules line is (SdSlChr's 0x4A). */
    text = HSD_SisLib_803A5ACC(0, 0, 14.55f, -23.3f, 0.0f, 102.0f, 32.0f);
    text->default_alignment = 1;
    text->default_kerning = 1;
    text->default_fitting = 1;
    text->font_size.x = 0.057f;
    text->font_size.y = BAR_SIZE;
    {
        const char* const words[1] = {"Codes"};
        set_stream(text, NULL, 0, words, 1, NULL, 0, NULL, 0);
    }
    if (!vs) {
        oo.bar_text = HSD_SisLib_803A5ACC(0, 0, BAR_X, -23.3f, 0.0f, 350.0f, 32.0f);
        oo.bar_text->default_alignment = 1;
        oo.bar_text->default_kerning = 1;
        oo.bar_text->default_fitting = 1;
        oo.bar_text->font_size.x = 0.062f;
        oo.bar_text->font_size.y = BAR_SIZE;
        oo.bar_items = -1;
        bar_words();
    }

    HSD_GObj_SetupProc(GObj_Create(4, 5, 0x80), flash_think, 4);
    oo.built = 1;
    if (vs) {
        OSReport("[options] Codes button on VS character select\n");
        return;
    }
    OSReport("[options] Codes button on online character select\n");
    OSReport("[options] bar on the online select; %s %s; %s %s (status %d); %s %s (status %d)\n",
             options[OPT_SKINS].label, oo.value[OPT_SKINS] ? "on" : "off", options[OPT_ITEMS].label,
             !oo.shown[OPT_ITEMS] ? "not offered" : oo.value[OPT_ITEMS] ? "on" : "off", oo.extra[OPT_ITEMS].status,
             options[OPT_SQUAD].label, !oo.shown[OPT_SQUAD] ? "not offered" : oo.value[OPT_SQUAD] ? "on" : "off",
             oo.extra[OPT_SQUAD].status);
}

/* ---- the menu ---- */

static void cam_a_render(HSD_GObj* gobj, intptr_t pass)
{
    (void) pass;
    if (HSD_CObjSetCurrent(gobj->hsd_obj)) {
        if (oo.fog != NULL) {
            HSD_SetEraseColor(oo.fog->color.r, oo.fog->color.g, oo.fog->color.b, oo.fog->color.a);
        } else {
            HSD_SetEraseColor(0, 0, 0, 0xFF);
        }
        HSD_CObjEraseScreen(gobj->hsd_obj, 1, 0, 1);
        HSD_GObj_80390ED0(gobj, 7);
        HSD_CObjEndCurrent();
    }
}

/* The row's value strip: Chat's and Rank Display's own words (make_words), or ON and OFF. */
static const WordStrip* word_strip(int i)
{
    if (oo.words < 0) return NULL;
    return i == OPT_CHAT ? &word_strips[WS_CHAT] : i == OPT_RANK_DISPLAY ? &word_strips[WS_RANK] : NULL;
}

/* The slide to `value` (mn_8022FEC8): right runs the segment that stops on it, left the one that stops
 * on it from the other side; a strip at rest shows its right segment's last frame. The ON/OFF strip
 * has two values: every value but 0 is ON. */
static AnimLoopSettings* value_anim(int i, int value, int left)
{
    const WordStrip* s = word_strip(i);
    const int n = s != NULL ? s->count : 2;
    if (s == NULL) value = value != 0;
    else if (value < 0 || value >= n) value = 0;
    return left ? &value_left[n - 1 - value] : &value_right[value == 0 ? n - 1 : value - 1];
}

/* Opponents' skins: what each of its three values means, for the description and the log. */
static const char* skins_word(int value)
{
    return value == 0 ? "Off" : value == 2 ? "Direct and Teams only" : "Everywhere";
}

/* The value as the log says it (Chat's and Rank Display's strips show it in capitals). */
static const char* value_word(int i, int value)
{
    static const char* const chat[] = {"On", "Direct only", "Off"};
    static const char* const rank[] = {"Off", "Your rank", "Opponent", "Both"};
    if (i == OPT_CHAT) return value >= 0 && value < 3 ? chat[value] : "?";
    if (i == OPT_RANK_DISPLAY) return value >= 0 && value < 4 ? rank[value] : "?";
    if (i == OPT_SKINS) return skins_word(value);
    return value ? "ON" : "OFF";
}

static void pose_rule(HSD_JObj** parts, int selected, int submenu_row, int has_value, int enabled)
{
    HSD_JObjReqAnim(parts[7], label_frames[selected]);
    HSD_JObjAnim(parts[7]);
    if (submenu_row && selected && enabled) {
        HSD_JObjClearFlagsAll(parts[8], JOBJ_HIDDEN);
        HSD_JObjReqAnimAll(parts[8], submenu_arrow.start_frame);
    } else {
        HSD_JObjSetFlagsAll(parts[8], JOBJ_HIDDEN);
    }
    if (selected) {
        HSD_JObjClearFlagsAll(parts[16], JOBJ_HIDDEN);
        HSD_JObjReqAnimAll(parts[16], row_glow.start_frame);
        if (has_value && enabled) {
            HSD_JObjClearFlagsAll(parts[13], JOBJ_HIDDEN);
            HSD_JObjReqAnimAll(parts[13], row_arrows.start_frame);
        } else {
            HSD_JObjSetFlagsAll(parts[13], JOBJ_HIDDEN);
        }
    } else {
        HSD_JObjSetFlagsAll(parts[16], JOBJ_HIDDEN);
        HSD_JObjSetFlagsAll(parts[13], JOBJ_HIDDEN);
    }
    HSD_JObjReqAnimAll(parts[2], (has_value ? row_body : submenu_body)[selected].start_frame);
    HSD_JObjAnimAll(parts[2]);
}

static void set_row(int i, int selected)
{
    pose_rule(oo.parts[i], selected, submenu(i), options[i].count != 0, !greyed(i));
    if (oo.labels <= 0) HSD_JObjSetFlagsAll(oo.parts[i][7], JOBJ_HIDDEN);
    row_pictures(i);
}

/* The page indicator sits next to the heading, above the rows. */
static const u8 page_head[] = {0x12, 0x0C, 0xAA, 0xAA, 0xAA, 0x0E, 0x00, 0xB3, 0x00, 0x80, 0x16,
                               0x07, 0x00, 0x00, 0xFF, 0xEC, 0x03, 0x06, 0x00, 0x00, 0x00, 0x00, 0x18};
static const u8 page_tail[] = {0x19, 0x0F, 0x0D};

/* An unavailable rule or offline-only code displays a dimmed OFF value. */
static int greyed(int i)
{
    return offline_only(i) ||
           (i == OPT_AUTO_LCANCEL && oo.menu == MENU_ONLINE_CODES && oo.extra[i].status == ITEMS_OTHER_MODE) ||
           (agreed(i) && oo.extra[i].status == ITEMS_UNSUPPORTED);
}

/* Squad Strike's row: what the match will be and whose setting or game keeps squads off. */
static int squad_lines(const Extra* e, const char* lines[2], char* first, char* second, size_t size)
{
    const int who = e->blocker + 1;
    switch (e->status) {
    case ITEMS_ON:
        lines[0] = "Every player has Squad Strike on:";
        lines[1] = "Z picks up to four fighters.";
        break;
    case ITEMS_OFF_MINE:
        lines[0] = "No squads: your Squad Strike is off.";
        lines[1] = "On when every player turns it on.";
        break;
    case ITEMS_OFF_THEIRS:
        snprintf(first, size, "No squads: P%d has Squad Strike off.", who);
        lines[0] = first;
        lines[1] = "On when every player turns it on.";
        break;
    case ITEMS_UNSUPPORTED:
        snprintf(first, size, "No squads: P%d's game has no Squad", who);
        snprintf(second, size, "Strike option, so squads stay off.");
        lines[0] = first;
        lines[1] = second;
        return 2;
    default:
        break;
    }
    if (e->locked) lines[1] = "Unlock your character to change it.";
    return 2;
}

static int auto_lcancel_lines(const Extra* e, const char* lines[2], char* first, size_t size)
{
    switch (e->status) {
    case ITEMS_ON:
        lines[0] = "Every player has Auto L-cancel on.";
        lines[1] = "This match will use Auto L-cancel.";
        break;
    case ITEMS_OFF_MINE:
        lines[0] = "Your Auto L-cancel is off.";
        lines[1] = "On when every player turns it on.";
        break;
    case ITEMS_OFF_THEIRS:
        snprintf(first, size, "P%d has Auto L-cancel off.", e->blocker + 1);
        lines[0] = first;
        lines[1] = "On when every player turns it on.";
        break;
    case ITEMS_UNSUPPORTED:
        lines[0] = "A player's version cannot agree.";
        lines[1] = "Your Auto L-cancel stays off.";
        return 2;
    case ITEMS_OTHER_MODE:
        lines[0] = "Unavailable in this online mode.";
        lines[1] = "Requires agreement from every player.";
        return 2;
    case ITEMS_WAITING:
        lines[0] = "Waiting for your opponent's game.";
        lines[1] = "On when every player turns it on.";
        break;
    default:
        break;
    }
    if (e->locked) lines[1] = "Unlock your character to change it.";
    return 2;
}

/* The row's description: an option's own two lines, or for Items what the match will use and whose
 * setting keeps items off (letters, digits, spaces and . , ' : only: the game draws nothing else). */
static int row_lines(int i, const char* lines[2])
{
    static char first[48], second[48];
    const Option* o = &options[i];
    const Extra* e = &oo.extra[i];
    const int who = e->blocker + 1;
    lines[0] = o->desc[0];
    lines[1] = o->desc[1];
    if (offline_only(i)) {
        lines[0] = i == OPT_OVERLAYS ? "Unavailable online." : "Unavailable in Ranked.";
        lines[1] = i == OPT_OVERLAYS ? "Color overlays are off online." : "Hitboxes reveal live attack ranges.";
        return 2;
    }
    if (i == OPT_AUTO_LCANCEL) {
        if (oo.menu == MENU_OFFLINE_CODES) return 2;
        lines[0] = "On when every player turns it on.";
        lines[1] = "Automatically L-cancels your aerials.";
        return auto_lcancel_lines(e, lines, first, sizeof first);
    }
    if (i == OPT_LCANCEL_FLASH) {
        static const char* const feedback[] = {
            "Off. Left or right changes the flash.", "Flashes after a missed L-cancel.",
            "Flashes after a successful L-cancel.", "Flashes on a miss or success."
        };
        lines[0] = feedback[oo.value[i]];
        lines[1] = "Applies to your display only.";
        return 2;
    }
    if (i == OPT_RANK_DISPLAY) {
        static const char* const rank_descriptions[] = {
            "Hide both ranks and ratings.",
            "Show only your rank and rating.",
            "Show only your opponent's rank and rating.",
            "Show both players' ranks and ratings."
        };
        lines[0] = rank_descriptions[oo.value[i]];
        return 2;
    }
    if (i == OPT_CHAT) return 2;

    if (i == OPT_ITEM_SWITCH && !item_switch_command(MU_ITEM_SWITCH_QUERY, 0, NULL, NULL)) {
        lines[0] = "Connect with players who have";
        lines[1] = "Item Switch to choose the item set.";
    }
    if (i >= ONLINE_OPTION_COUNT || submenu(i)) return 2;
    if (i == OPT_SKINS) {
        /* where they apply: the strip reads ON for both "everywhere" and "Direct and Teams only" */
        if (oo.value[i] == 0) {
            lines[0] = "Off: every opponent wears the standard";
            lines[1] = "costume, and none sees your skin.";
        } else if (oo.value[i] == 2) {
            lines[0] = "On in Direct and Teams only: skins of";
            lines[1] = "players you chose. Off in other modes.";
        } else {
            lines[0] = "On everywhere: you see your opponent's";
            lines[1] = "SSBM Nucleus skin, and they see yours.";
        }
        return 2;
    }
    if (i == OPT_SQUAD) return squad_lines(e, lines, first, second, sizeof first);
    switch (e->status) {
    case ITEMS_ON:
        lines[0] = "Every player has Items on:";
        lines[1] = "This match uses the Item Switch set.";
        break;
    case ITEMS_OFF_MINE:
        lines[0] = "No items: your Items is off.";
        lines[1] = "On when every player turns them on.";
        break;
    case ITEMS_OFF_THEIRS:
        snprintf(first, sizeof first, "No items: P%d has Items off.", who);
        lines[0] = first;
        lines[1] = "On when every player turns them on.";
        break;
    case ITEMS_UNSUPPORTED:
        snprintf(first, sizeof first, "No items: P%d's game has no Items", who);
        snprintf(second, sizeof second, "option, so items stay off.");
        lines[0] = first;
        lines[1] = second;
        return 2;
    default:
        break;
    }
    if (e->locked) lines[1] = "Unlock your character to change it.";
    return 2;
}

static void describe(int i)
{
    HSD_Text* text;
    const char* lines[2];
    if (oo.desc != NULL) HSD_SisLib_803A5CC4(oo.desc);
    /* where and how big the menus put their description (mnmain.c, the Options menu's box) */
    text = HSD_SisLib_803A5ACC(0, oo.canvas, -9.5f, 9.1f, 17.0f, 364.68332f, 38.38772f);
    oo.desc = text;
    if (text == NULL) return;
    text->font_size.x = 0.0521f;
    text->font_size.y = 0.0521f;
    HSD_SisLib_803A6368(text, 0);
    row_lines(i, lines);
    mu_menu_description_lines(text, lines[0], lines[1]);
}

/* A row's own label (every row's animation shows the first option's) and, for a greyed row, its
 * label and value dimmed. After the frame's animations. */
static void row_pictures(int i)
{
    const WordStrip* words = word_strip(i);
    if (oo.values[i] != NULL && words != NULL)   /* Chat's and Rank Display's words, on their own strip */
        swap_pictures(oo.values[i], words->width, LH, (HSD_ImageDesc*) &words->desc, words->source, 0);
    if (oo.labels <= 0) return;
    if (oo.parts[i][7] != NULL)
        swap_pictures(oo.parts[i][7], LW, LH, greyed(i) ? &label_dim_desc[i] : &label_desc[i], NULL, 0);
    if (oo.values[i] != NULL && words == NULL && strip_desc != NULL) {   /* only the ON/OFF strip itself */
        const int text_value = i == OPT_LCANCEL_FLASH || i == OPT_CHAT || i == OPT_RANK_DISPLAY;
        HSD_ImageDesc* picture = text_value ? &strip_blank_desc :
                                 greyed(i) ? &strip_dim_desc : strip_desc;
        swap_pictures(oo.values[i], SW, LH, picture, strip_desc, 0);
    }
}

/* The value strip straight to a value (no slide), as the menu opens with it. */
static void show_value(int i)
{
    if (oo.values[i] == NULL) return;
    HSD_JObjReqAnimAll(oo.values[i], value_anim(i, oo.value[i], 0)->end_frame);
    HSD_JObjAnimAll(oo.values[i]);
}

static const char* const flash_labels[] = {"OFF", "MISSED", "SUCCESS", "BOTH"};
static const char* const overlay_labels[] = {
#define OVERLAY_COLOR_LABEL(name, argb) name,
    MU_COLOR_OVERLAY_PALETTE(OVERLAY_COLOR_LABEL)
#undef OVERLAY_COLOR_LABEL
};

static const char* text_value(int i)
{
    if (i == OPT_LCANCEL_FLASH) return flash_labels[oo.value[i]];
    if (i >= OPT_OVERLAY_FIRST) return overlay_labels[oo.value[i]];
    return NULL;
}

static void position_text_value(int i)
{
    HSD_Text* text = oo.text_values[i];
    Vec3 row;
    lb_8000B1CC(oo.text_rows[i], NULL, &row);
    text->pos_x = row.x + 1.3f;
    text->pos_y = -row.y - 0.65f;
}

static void show_text_value(int i)
{
    const char* label = text_value(i);
    set_stream(oo.text_values[i], NULL, 0, &label, 1, NULL, 0, NULL, 0);
}

static HSD_JObj* load_model(const StaticModelSyms* m, f32 frame)
{
    HSD_JObj* jobj = HSD_JObjLoadJoint(m->joint);
    HSD_JObjAddAnimAll(jobj, m->animjoint, m->matanim_joint, m->shapeanim_joint);
    HSD_JObjReqAnimAll(jobj, frame);
    HSD_JObjAnimAll(jobj);
    return jobj;
}

/* The rotation lobby opens over Main, where the Rules cursor is already resident.
 * Use the Codes label cutter and the same selection pose without opening CSS. */
void mu_rotation_rule(int i, int selected, float x, float y, float size, int create)
{
    extern StaticModelSyms MenMainCursorRl_Top;
    static HSD_JObj* rows[2 + 8][ROW_PARTS];
    static unsigned char pixels[2][LBYTES] __attribute__((aligned(32)));
    static HSD_ImageDesc labels[2];
    HSD_JObj** parts = rows[i];
    if (create) {
        HSD_TexAnim* anim = NULL;
        const StaticModelSyms* m = &MenMainCursorRl_Top;
        u16 map[ROW_PARTS];
        for (int k = 0; k < ROW_PARTS; ++k) map[k] = k;
        HSD_GObj* g = GObj_Create(6, 7, 0x80);
        HSD_JObj* j = load_model(m, 0);
        HSD_GObjObject_80390A70(g, HSD_GObj_JObjKind, j);
        GObj_SetupGXLink(g, HSD_GObj_JObjCallback, i < 2 ? 10 : 9, 0x80);
        lb_8001204C(j, parts, map, ROW_PARTS);
        j->translate = (Vec3){x, y, 0};
        j->scale = (Vec3){i < 2 ? size : 2.2f, size, size};
        HSD_JObjSetMtxDirtySub(j);
        if (i < 2) find_texanim(m->matanim_joint, 0, 7, &anim, 0);
        if (anim && anim->n_imagetbl) {
            labels[i] = *DP(DP(anim->imagetbl)[0]);
            cut_font_label(i ? "Set Length" : "Rotation", pixels[i]);
            DISC_SET(labels[i].image_ptr, pixels[i]);
        }
    }
    if (selected < 0) {
        HSD_JObjSetFlagsAll(parts[0], JOBJ_HIDDEN);
        return;
    }
    if (i >= 2) HSD_JObjClearFlagsAll(parts[0], JOBJ_HIDDEN);
    /* The roster uses the same bars with SIS columns and no switch arrows. */
    pose_rule(parts, selected, 0, 1, i < 2);
    if (i >= 2) {
        HSD_JObjSetFlagsAll(parts[7], JOBJ_HIDDEN);
        return;
    }
    if (selected) HSD_JObjAnimAll(parts[13]);
    swap_pictures(parts[7], LW, LH, &labels[i], NULL, 0);
}

/* A row's value strip, at rest on its value. Chat's and Rank Display's are the Handicap and Rules
 * strips, moved to where the ON/OFF strip stands on these rows (on their own screens they stand
 * further left). */
static HSD_JObj* load_value(int i)
{
    const WordStrip* s = word_strip(i);
    HSD_JObj* strip = load_model(s != NULL ? &oo.word_models[s - word_strips] : &oo.onoff,
                                 value_anim(i, oo.value[i], 0)->end_frame);
    if (s != NULL && strip->child != NULL && !DISC_NULL(oo.onoff.joint->child))
        HSD_JObjSetTranslateX(strip->child, DP(oo.onoff.joint->child)->position.x);
    return strip;
}

static void free_page(void)
{
    for (int i = 0; i < OPTION_COUNT; ++i)
        if (oo.text_values[i] != NULL) HSD_SisLib_803A5CC4(oo.text_values[i]);
    if (oo.page_text != NULL) HSD_SisLib_803A5CC4(oo.page_text);
    if (oo.con_gobj != NULL) HSD_GObjFree(oo.con_gobj);
    memset(oo.text_values, 0, sizeof oo.text_values);
    oo.page_text = NULL;
    oo.con_gobj = NULL;
    oo.con_enter = NULL;
    oo.entering = 0;
    memset(oo.parts, 0, sizeof oo.parts);
    memset(oo.values, 0, sizeof oo.values);
}

static int page_first(int page)
{
    if (page == oo.page_count) return oo.visible_count;
    if (oo.menu == MENU_OPTIONS || oo.menu == MENU_OVERLAYS) return page * ROWS_PER_PAGE;
    return page == 0 ? 0 : oo.display_start;
}

static void build_page(int animate_entry)
{
    HSD_GObj* g;
    HSD_JObj* jobj;
    HSD_JObj* slots[3 + ROWS_PER_PAGE] = {0};
    u16 map[ROW_PARTS];
    const int first = page_first(oo.page);
    const int visible = page_first(oo.page + 1) - first;
    int slot, i;
    for (i = 0; i < ROW_PARTS; ++i) map[i] = (u16) i;
    g = oo.con_gobj = GObj_Create(6, 7, 0x80);
    jobj = load_model(&oo.con, 0.0f);
    HSD_GObjObject_80390A70(g, HSD_GObj_JObjKind, jobj);
    GObj_SetupGXLink(g, HSD_GObj_JObjCallback, L_ROWS, 0x80);
    for (i = 0; i < 3 + ROWS_PER_PAGE; ++i) lb_80011E24(jobj, &slots[i], i, -1);
    oo.con_enter = slots[2];
    HSD_JObjReqAnim(oo.con_enter, animate_entry ? con_entry.start_frame : con_entry.end_frame);
    HSD_JObjAnim(oo.con_enter);
    oo.entering = animate_entry;
    for (slot = 0; slot < visible; ++slot) {
        HSD_JObj* row = slots[3 + slot];
        i = oo.visible_rows[first + slot];
        HSD_JObjReqAnim(row, (f32) visible);
        HSD_JObjAnim(row);
        jobj = load_model(&oo.cursor, 0.0f);
        lb_8001204C(jobj, oo.parts[i], map, ROW_PARTS);
        HSD_JObjAddChild(row, jobj);
        if (options[i].count != 0 && i < OPT_OVERLAY_FIRST) {
            oo.values[i] = load_value(i);
            HSD_JObjAddChild(row, oo.values[i]);
        }
        set_row(i, i == oo.row);
        if (i == OPT_CHAT || i == OPT_RANK_DISPLAY)
            OSReport("[options] %s saved: %s\n", options[i].label, value_word(i, oo.value[i]));
        if (text_value(i) != NULL) {
            HSD_Text* text = HSD_SisLib_803A5ACC(0, oo.canvas, 0, 0, 17.0f, 255.0f, 38.0f);
            if (text != NULL) {
                oo.text_values[i] = text;
                oo.text_rows[i] = row;
                text->default_alignment = 1;
                text->default_fitting = 1;
                text->default_kerning = 1;
                text->font_size.x = 0.029f;
                text->font_size.y = 0.036f;
                position_text_value(i);
                show_text_value(i);
            }
            if (i == OPT_LCANCEL_FLASH)
                OSReport("[options] L-cancel Flash saved: %s\n", text_value(i));
        }
    }
    if (oo.page_count > 1) {
        char label[32];
        const char* lines[] = {label};
        snprintf(label, sizeof label, "L R     %d of %d", oo.page + 1, oo.page_count);
        oo.page_text = HSD_SisLib_803A5ACC(0, oo.canvas, 3.8f, -9.7f, 17.0f, 210.0f, 38.0f);
        oo.page_text->font_size.x = 0.045f;
        oo.page_text->font_size.y = 0.045f;
        set_stream(oo.page_text, page_head, sizeof page_head, lines, 1, NULL, 0,
                   page_tail, sizeof page_tail);
        OSReport("[options] page %d of %d\n", oo.page + 1, oo.page_count);
    }
}

static int select_menu_rows(void)
{
    const int first = oo.menu == MENU_OPTIONS ? 0 : oo.menu == MENU_OVERLAYS ? OPT_OVERLAY_FIRST : OPT_AUTO_LCANCEL;
    const int end = menu_option_end();
    int i;
    oo.visible_count = 0;
    for (i = first; i < end; ++i) {
        if (i == OPT_HUD_FADE) oo.display_start = oo.visible_count;
        oo.value[i] = read_option(i, 0xFF, &oo.shown[i], &oo.extra[i]);
        if (oo.shown[i] && oo.value[i] >= 0) oo.visible_rows[oo.visible_count++] = i;
    }
    if (oo.visible_count == 0) return 0;
    for (i = 0; i < oo.visible_count && oo.visible_rows[i] != oo.row; ++i) {}
    if (i == oo.visible_count) i = 0;
    oo.row = oo.visible_rows[i];
    if (oo.menu == MENU_OPTIONS || oo.menu == MENU_OVERLAYS) {
        oo.page = i / ROWS_PER_PAGE;
        oo.page_count = (oo.visible_count + ROWS_PER_PAGE - 1) / ROWS_PER_PAGE;
    } else {
        oo.page = i >= oo.display_start && oo.display_start > 0;
        oo.page_count = oo.display_start > 0 && oo.display_start < oo.visible_count ? 2 : 1;
    }
    return 1;
}

/* The panel's vertical NEXT SCREEN lettering (part 74, in the main menu's preview window). The
 * Options heading's frames show it, as the main menu's Options does beside its preview; the rules
 * screen's keep it shut. Here it stood behind the rows and showed through them. */
static void hide_preview(HSD_JObj* root)
{
    HSD_JObj* next_screen = NULL;
    lb_80011E24(root, &next_screen, 74, -1);
    if (next_screen != NULL) HSD_JObjSetFlagsAll(next_screen, JOBJ_HIDDEN);
}

#include "mu_shield_screen.inc"

static void open_menu(void)
{
    HSD_GObj* g;
    HSD_JObj* jobj;
    HSD_JObj* part;
    HSD_LObj* point;
    oo.row = oo.menu == MENU_OPTIONS ? oo.options_row : oo.codes_row;
    if (load_menus() <= 0 || (oo.menu != MENU_SHIELD && !select_menu_rows())) return;

    /* lights (mn_8022C304), the menu's colour at once */
    g = oo.light_gobj = GObj_Create(3, 4, 0x80);
    GObj_SetupGXLink(g, HSD_GObj_LObjCallback, L_LIGHTS, 0x80);
    oo.lobj = lb_80011AC4(oo.lights);
    HSD_GObjObject_80390A70(g, HSD_GObj_LightKind, oo.lobj);
    for (point = oo.lobj; point != NULL && !(point->flags & LOBJ_POINT); point = point->next) {
    }
    if (point != NULL) {
        const GXColor* color = mn_8022BFBC(MENU_LIGHT);
        point->color.r = color->r;
        point->color.g = color->g;
        point->color.b = color->b;
    }
    /* fog (mn_8022BCF8) */
    g = oo.fog_gobj = GObj_Create(1, 2, 0x80);
    oo.fog = HSD_FogLoadDesc(oo.fogdesc);
    HSD_GObjObject_80390A70(g, HSD_GObj_FogKind, oo.fog);
    GObj_SetupGXLink(g, HSD_GObj_FogCallback, L_FOG, 0x80);
    /* the two cameras (mn_8022BE34, mn_8022BEDC): the first clears the screen to the fog's colour */
    g = oo.cam_a = GObj_Create(2, 3, 0x80);
    HSD_GObjObject_80390A70(g, HSD_GObj_CameraKind, HSD_CObjLoadDesc(oo.cam));
    GObj_SetupGXLinkMax(g, cam_a_render, CAM_A_PRIO);
    g->gxlink_prios = (1ull << L_LIGHTS) | (1ull << L_FOG) | (1ull << L_BACK) | (1ull << L_PANEL) | (1ull << L_ROWS);
    g = oo.cam_b = GObj_Create(2, 3, 0x80);
    HSD_GObjObject_80390A70(g, HSD_GObj_CameraKind, HSD_CObjLoadDesc(oo.cam));
    GObj_SetupGXLinkMax(g, HSD_GObj_803910D8, CAM_B_PRIO);
    g->gxlink_prios = 1ull << L_DESC;
    if (oo.canvas < 0) oo.canvas = HSD_SisLib_803A611C(0, g, 7, 8, 0x80, L_DESC, 0x80, 0);
    /* background (mn_80229B2C) */
    g = oo.back_gobj = GObj_Create(4, 5, 0x80);
    HSD_GObjObject_80390A70(g, HSD_GObj_JObjKind, load_model(&oo.back, 0.0f));
    GObj_SetupGXLink(g, HSD_GObj_JObjCallback, L_BACK, 0x80);
    /* panel (mn_80229DC0), the heading at rest */
    g = oo.panel_gobj = GObj_Create(5, 6, 0x80);
    jobj = HSD_JObjLoadJoint(oo.panel.joint);
    HSD_GObjObject_80390A70(g, HSD_GObj_JObjKind, jobj);
    GObj_SetupGXLink(g, HSD_GObj_JObjCallback, L_PANEL, 0x80);
    HSD_JObjAddAnimAll(jobj, oo.panel.animjoint, oo.panel.matanim_joint, oo.panel.shapeanim_joint);
    part = NULL;
    lb_80011E24(jobj, &part, 4, -1);
    if (part != NULL) {
        HSD_JObjReqAnimAll(part, panel_loop.start_frame);
        HSD_JObjAnimAll(part);
    }
    part = NULL;
    lb_80011E24(jobj, &part, 0x29, -1);
    if (part != NULL) {
        HSD_JObjReqAnimAll(part, heading_idle.start_frame);
        HSD_JObjAnimAll(part);
    }
    hide_preview(jobj);
    if (oo.menu == MENU_SHIELD) {
        shield_build(oo.cam_b->hsd_obj, oo.canvas);
    } else {
        build_page(1);
        describe(oo.row);
    }
    oo.open = 1;
    oo.cooldown = OPEN_COOLDOWN;
    lbAudioAx_80024030(1);   /* sfxForward, as the rules bar */
    OSReport("[options] %s menu open\n", oo.menu == MENU_SHIELD ? "Shield Color" : oo.menu == MENU_OPTIONS ? "Options" : "Codes");
}

static void close_menu(int sound)
{
    if (oo.item_switch != NULL) {
        item_switch_command(MU_ITEM_SWITCH_CLOSE, 0, NULL, NULL);
        mnItemSw_CloseInSelect(oo.item_switch);
        oo.item_switch = NULL;
        OSReport("[options] Item Switch closed\n");
    }
    if (oo.menu == MENU_SHIELD) shield_destroy();
    else if (oo.menu == MENU_OPTIONS) oo.options_row = oo.row;
    else oo.codes_row = oo.menu == MENU_OVERLAYS ? OPT_OVERLAYS : oo.row;
    oo.menu = oo.select == SELECT_ONLINE ? MENU_OPTIONS : MENU_OFFLINE_CODES;
    free_page();
    if (oo.desc != NULL) HSD_SisLib_803A5CC4(oo.desc);
    if (oo.panel_gobj != NULL) HSD_GObjFree(oo.panel_gobj);
    if (oo.back_gobj != NULL) HSD_GObjFree(oo.back_gobj);
    if (oo.cam_b != NULL) HSD_GObjFree(oo.cam_b);
    if (oo.cam_a != NULL) HSD_GObjFree(oo.cam_a);
    if (oo.fog_gobj != NULL) HSD_GObjFree(oo.fog_gobj);
    if (oo.light_gobj != NULL) HSD_GObjFree(oo.light_gobj);
    oo.desc = NULL;
    oo.con_gobj = oo.panel_gobj = oo.back_gobj = oo.cam_b = oo.cam_a = oo.fog_gobj = oo.light_gobj = NULL;
    oo.fog = NULL;
    oo.lobj = NULL;
    oo.open = 0;
    oo.swallow = 1;
    if (sound >= 0) lbAudioAx_80024030(sound);
    OSReport("[options] menu closed\n");
}

static int next_row(int step)
{
    const int first = page_first(oo.page);
    const int count = page_first(oo.page + 1) - first;
    int i;
    for (i = 0; oo.visible_rows[first + i] != oo.row; ++i) {}
    return oo.visible_rows[first + (i + step + count) % count];
}

static void open_item_switch(void)
{
    u32 mask;
    u8 frequency;
    HSD_JObj* heading = NULL;
    if (oo.item_con.joint == NULL || oo.item_cursor.joint == NULL ||
        !item_switch_command(MU_ITEM_SWITCH_OPEN, 0, &frequency, &mask)) {
        lbAudioAx_80024030(3);
        return;
    }
    if (oo.item_canvas < 0) {
        /* The item names come from the character select's own text file, as they do for the
         * retail Item Switch opened from the character select. Slippi's SdMenu turns the left
         * column's opening right-align (0x14) into a pop (0x15), so from SdMenu the names
         * start at the panel's left edge, over their icons (#78). */
        HSD_SisLib_803A62A0(ITEM_FONT, lbLang_IsSavedLanguageJP() ? "SdSlChr.dat" : "SdSlChr.usd",
                            "SIS_SelCharData");
        oo.item_canvas = HSD_SisLib_803A611C(ITEM_FONT, oo.cam_b, 7, 8, 0x80, L_DESC, 0x80, 0);
    }
    free_page();
    HSD_SisLib_803A5CC4(oo.desc);
    oo.desc = NULL;
    lb_80011E24(oo.panel_gobj->hsd_obj, &heading, 0x29, -1);
    HSD_JObjReqAnimAll(heading, mnMain_ItemSwitchHeading()->start_frame);
    HSD_JObjAnimAll(heading);
    oo.item_switch = mnItemSw_OpenInSelect(&oo.item_con, &oo.item_cursor, L_ROWS, frequency, mask);
    lbAudioAx_80024030(1);
    OSReport("[options] Item Switch opened\n");
}

static void item_switch_frame(int port)
{
    u32 mask, before_mask;
    u8 frequency, before_frequency;
    const u64 down = gm_GetButtonsTriggered((u8) port);
    const u64 navigation = gm_801A36C0((u8) port) & (PAD_ANY_UP | PAD_ANY_DOWN | PAD_ANY_LEFT | PAD_ANY_RIGHT);
    if (down & (PAD_CANCEL | PAD_BUTTON_START)) {
        close_menu(down & PAD_CANCEL ? 0 : 1);
        return;
    }
    if (!item_switch_command(MU_ITEM_SWITCH_POLL, (down | navigation) != 0, &frequency, &mask)) {
        close_menu(0);
        return;
    }
    before_mask = mask;
    before_frequency = frequency;
    mnItemSw_UpdateInSelect(oo.item_switch, port, ITEM_FONT, oo.item_canvas, &frequency, &mask);
    if (mask != before_mask || frequency != before_frequency)
        item_switch_command(MU_ITEM_SWITCH_EDIT, 0, &frequency, &mask);
}

static void change_menu(enum OptionsScreen menu, int row, int sound)
{
    oo.menu = menu;
    oo.row = row;
    select_menu_rows();
    free_page();
    build_page(0);
    describe(oo.row);
    oo.cooldown = OPEN_COOLDOWN;
    lbAudioAx_80024030(sound);
}

static void menu_input(int port)
{
    const u64 down = gm_GetButtonsTriggered((u8) port);
    const u64 repeat = gm_801A36C0((u8) port);
    const Option* o;
    int was, now;
    if (oo.cooldown > 0) {
        --oo.cooldown;
        return;
    }
    if (down & PAD_BUTTON_START) {
        close_menu(1);   /* sfxForward: the rules screen's START takes its rules back to the select */
        return;
    }
    if (down & PAD_CANCEL) {
        if (oo.menu == MENU_OVERLAYS) change_menu(MENU_OFFLINE_CODES, OPT_OVERLAYS, 0);
        else close_menu(0);
        return;
    }
    if (oo.row == OPT_ITEM_SWITCH && (down & PAD_BUTTON_A)) {
        open_item_switch();
        return;
    }
    if (oo.row == OPT_OVERLAYS && (down & PAD_BUTTON_A)) {
        if (greyed(oo.row)) {
            lbAudioAx_80024030(3);
            OSReport("[options] Color Overlays: no change (unavailable)\n");
        } else {
            change_menu(MENU_OVERLAYS, OPT_OVERLAY_FIRST, 1);
            OSReport("[options] Color Overlays menu open\n");
        }
        return;
    }
    if (oo.page_count > 1 && (down & (PAD_TRIGGER_L | PAD_TRIGGER_R))) {
        const int step = (down & PAD_TRIGGER_L) ? -1 : 1;
        oo.page = (oo.page + step + oo.page_count) % oo.page_count;
        oo.row = oo.visible_rows[page_first(oo.page)];
        free_page();
        build_page(0);
        describe(oo.row);
        lbAudioAx_80024030(2);
        return;
    }
    if (repeat & (PAD_ANY_UP | PAD_ANY_DOWN)) {
        const int to = next_row((repeat & PAD_ANY_UP) ? -1 : 1);
        lbAudioAx_80024030(2);   /* sfxMove, even with one row, as the rules screen wraps */
        if (to != oo.row) {
            set_row(oo.row, 0);
            oo.row = to;
            set_row(oo.row, 1);
            describe(oo.row);
        }
        return;
    }
    if (!(repeat & (PAD_ANY_LEFT | PAD_ANY_RIGHT))) return;
    o = &options[oo.row];
    if (o->count == 0) return;
    was = oo.value[oo.row];
    if (greyed(oo.row) || (agreed(oo.row) && oo.extra[oo.row].locked)) {
        /* The host also refuses unavailable or locked choices. */
        lbAudioAx_80024030(3);   /* the error sound */
        OSReport("[options] %s: no change (%s)\n", o->label,
                 greyed(oo.row) ? "unavailable" : "locked in");
        return;
    }
    now = (repeat & PAD_ANY_LEFT) ? (was + o->count - 1) % o->count : (was + 1) % o->count;
    lbAudioAx_80024030(2);   /* sfxMove */
    now = read_option(oo.row, now, NULL, &oo.extra[oo.row]);
    if (now < 0 || now == was) {
        if (agreed(oo.row)) describe(oo.row);   /* the host's reason (locked in since, a new peer) */
        return;
    }
    oo.value[oo.row] = now;
    if (text_value(oo.row) != NULL) {
        show_text_value(oo.row);
        OSReport("[options] %s: %s\n", o->label, text_value(oo.row));
    } else {
        OSReport("[options] %s: %s\n", o->label, value_word(oo.row, now));
    }
    /* The strip slides to the new value. The ON/OFF strip has two, so it slides only between them. */
    if (oo.values[oo.row] != NULL && (word_strip(oo.row) != NULL || (was != 0) != (now != 0))) {
        HSD_JObjReqAnimAll(oo.values[oo.row], value_anim(oo.row, now, (repeat & PAD_ANY_LEFT) != 0)->start_frame);
        HSD_JObjAnimAll(oo.values[oo.row]);
    }
    if (agreed(oo.row) || o->count > 2) describe(oo.row);   /* a row of more than two values says which in words */
}

/* The host's state of an agreed option now and then (a peer joins, changes theirs, locks in): the
 * row's value, dimming and description, and the bar's words. */
static void bar_words(void);
static void agreed_refresh(int i)
{
    Extra was;
    int value, shown;
    was = oo.extra[i];
    value = host_option(i, 0xFF, &shown, &oo.extra[i]);
    if (value < 0) return;
    if (i == OPT_AUTO_LCANCEL && !shown) oo.extra[i].status = ITEMS_OTHER_MODE;
    oo.shown[i] = shown;
    bar_words();
    if (!oo.open || oo.values[i] == NULL) {
        oo.value[i] = value;
        return;
    }
    if (value != oo.value[i]) {
        oo.value[i] = value;
        show_value(i);
    }
    if (memcmp(&was, &oo.extra[i], sizeof was) != 0) {
        OSReport("[options] %s: status %d, P%d, %s\n", options[i].label, oo.extra[i].status, oo.extra[i].blocker + 1,
                 oo.extra[i].locked ? "locked in" : "not locked");
        if (oo.row == i) {
            set_row(i, 1);
            describe(i);
        }
    }
}

/* Refresh every peer-agreed option every 20 frames (and at once when asked). */
static void choices_refresh(int now)
{
    if (!now && oo.counter % 20 != 0) return;
    agreed_refresh(OPT_ITEMS);
    agreed_refresh(OPT_SQUAD);
    agreed_refresh(OPT_AUTO_LCANCEL);
}

/* Each frame the menu is up: the rules screen's own animations. */
static void menu_animate(void)
{
    int i;
    if (oo.lobj != NULL) HSD_LObjAnimAll(oo.lobj);
    if (oo.back_gobj != NULL) HSD_JObjAnimAll((HSD_JObj*) oo.back_gobj->hsd_obj);
    if (oo.panel_gobj != NULL) {
        HSD_JObj* root = (HSD_JObj*) oo.panel_gobj->hsd_obj;
        HSD_JObj* part = NULL;
        lb_80011E24(root, &part, 0x29, -1);
        if (part != NULL) {
            mn_8022ED6C(part, oo.item_switch != NULL ? mnMain_ItemSwitchHeading() : &heading_idle);
            if (options_heading_desc != NULL) {
                HSD_ImageDesc* heading = oo.menu == MENU_OPTIONS ? options_heading_desc :
                                         oo.menu == MENU_SHIELD ? &shield_heading_desc :
                                         oo.menu == MENU_OVERLAYS ? &overlays_heading_desc : &codes_heading_desc;
                HSD_ImageDesc* headings[] = {options_heading_desc, &codes_heading_desc, &overlays_heading_desc, &shield_heading_desc};
                for (int h = 0; h < 4; ++h)
                    if (headings[h] != heading)
                        swap_pictures(part, HEADING_W, HEADING_H, heading, headings[h], 0);
            }
        }
        part = NULL;
        lb_80011E24(root, &part, 4, -1);
        if (part != NULL) mn_8022ED6C(part, &panel_loop);
        hide_preview(root);
    }
    if (oo.entering && oo.con_enter != NULL) {
        if (mn_8022F298(oo.con_enter) >= con_entry.end_frame) oo.entering = 0;
        HSD_JObjAnim(oo.con_enter);
    }
    for (i = 0; i < OPTION_COUNT; ++i) {
        HSD_JObj** parts = oo.parts[i];
        if (parts[0] == NULL) continue;
        if (i == oo.row) {
            mn_8022ED6C(parts[16], &row_glow);
            if (submenu(i)) mn_8022ED6C(parts[8], &submenu_arrow);
            else if (options[i].count != 0) mn_8022ED6C(parts[13], &row_arrows);
        }
        mn_8022ED6C(parts[2], &(options[i].count != 0 ? row_body : submenu_body)[i == oo.row]);
        if (oo.values[i] != NULL) {   /* mn_80232660: run the value's segment to its end */
            const f32 frame = mn_8022F298(oo.values[i]);
            AnimLoopSettings* seg = NULL;
            int k;
            for (k = 0; k < 4 && seg == NULL; ++k) {
                if (value_left[k].start_frame <= frame && frame <= value_left[k].end_frame) seg = &value_left[k];
                else if (value_right[k].start_frame <= frame && frame <= value_right[k].end_frame) seg = &value_right[k];
            }
            if (seg != NULL) mn_8022ED6C(oo.values[i], seg);
        }
        row_pictures(i);
        if (oo.text_values[i] != NULL) position_text_value(i);
    }
}

void mu_display_menu_scene(void)
{
    memset(&oo, 0, sizeof oo);
    oo.menu = MENU_OFFLINE_CODES;
    oo.canvas = -1;
}

int mu_display_menu_open(void)
{
    open_menu();
    return oo.open;
}

int mu_display_menu_frame(void)
{
    if (!oo.open) return 0;
    menu_input(4);   /* the main menu accepts input from any port */
    if (oo.open) menu_animate();
    return 1;
}

/* The select sees no input from any controller while the menu is up (and after it, until the
 * buttons that closed it are let go): its cursor, coin, lock-in, chat and camera stay as they were.
 * The pads are emptied for this frame's readers and put back at the frame's end (restore_think),
 * so the pad library's next frame (presses, held buttons, repeats) goes on from the real ones. */
static HSD_PadStatus saved_pads[2][4];
static int pads_saved;
static int opening_port = -1;
static u32 opening_game_a;

static void swallow(void)
{
    int i;
    if (!pads_saved) {
        memcpy(saved_pads[0], HSD_PadCopyStatus, sizeof saved_pads[0]);
        memcpy(saved_pads[1], HSD_PadGameStatus, sizeof saved_pads[1]);
        pads_saved = 1;
    }
    for (i = 0; i < 4; ++i) {
        HSD_PadStatus* pads[2];
        int k;
        pads[0] = &HSD_PadCopyStatus[i];
        pads[1] = &HSD_PadGameStatus[i];
        for (k = 0; k < 2; ++k) {
            const s8 err = pads[k]->err;
            memset(pads[k], 0, sizeof *pads[k]);
            pads[k]->err = err;
        }
    }
}

/* The last proc of the frame (after the cursor, the select's menus and its camera). */
static void restore_think(HSD_GObj* gobj)
{
    (void) gobj;
    if (opening_port >= 0) {
        HSD_PadCopyStatus[opening_port].trigger |= HSD_PAD_A;
        HSD_PadGameStatus[opening_port].trigger |= opening_game_a;
        opening_port = -1;
    }
    if (!pads_saved) return;
    memcpy(HSD_PadCopyStatus, saved_pads[0], sizeof saved_pads[0]);
    memcpy(HSD_PadGameStatus, saved_pads[1], sizeof saved_pads[1]);
    pads_saved = 0;
}

/* ---- character select ---- */

/* The select already loaded this visit's bracket model, including when it reuses MnSlChr. */
void mu_css_options_scene(const StaticModelDesc* model, int online, int vs)
{
    mu_display_menu_scene();
    pads_saved = 0;
    opening_port = -1;
    oo.bar_model = model;
    oo.select = online ? SELECT_ONLINE : vs ? SELECT_VS : SELECT_NONE;
    oo.item_canvas = -1;
}

void mu_css_options_rebuild(void)
{
    /* Rules and Name Entry discard the GObjs and text. The archive stays loaded. */
    HSD_GObj_SetupProc(GObj_Create(4, 5, 0x80), restore_think, 0x18);
    oo.built = 0;
    oo.bar_text = NULL;
    oo.vs_model = NULL;
    oo.vs_rules_text = NULL;
    oo.canvas = -1;
    oo.item_canvas = -1;
}

void mu_vs_codes_rules_bar(HSD_JObj* model, HSD_Text* text)
{
    if (oo.select != SELECT_VS) return;
    oo.vs_model = model;
    oo.vs_rules_text = text;
}

/* Online Options or Codes, or a page inside one, has the controller: open, or just closed with the
 * buttons that closed it still held. */
int mu_online_options_busy(void)
{
    return oo.select == SELECT_ONLINE && (oo.open || oo.swallow);
}

void mu_online_options_leave(void)
{
    if (oo.open) close_menu(-1);
}

int mu_shield_busy(void) { return oo.open && oo.menu == MENU_SHIELD; }
int mu_css_shield_online_busy(void) { return oo.select == SELECT_ONLINE && mu_shield_busy(); }
void mu_shield_leave(void) { if (mu_shield_busy()) close_menu(-1); }

void mu_shield_screen(int port, int profile, HSD_JObj* portrait, HSD_JObj* emblem)
{
    if (oo.open || oo.swallow || oo.leaving || port < 0 || port >= 4) return;
    oo.input_port = port;
    oo.menu = MENU_SHIELD;
    shield_begin(profile, portrait, emblem);
    open_menu();
    if (!oo.open) lbAudioAx_80024030(3);
}

int mu_css_codes_over_button(float x, float y)
{
    if (oo.built <= 0) return 0;
    if (oo.select == SELECT_ONLINE) return over_bracket(&codes_bracket, x, y);
    return x >= 10.5f && x < 17.3f && y > 22.0f;   /* VS Rules split */
}

/* Called by the empty hand after its movement, beside the retail hit tests. */
static int press_menu(enum OptionsScreen menu, int port)
{
    int i;
    if (oo.open || oo.swallow || oo.leaving || oo.loaded < 0 ||
        !(HSD_PadCopyStatus[port].trigger & HSD_PAD_A)) return 0;
    if (oo.select == SELECT_ONLINE && mu_slippi_css_chat_open()) return 0;
    for (i = 0; i < 4; ++i)
        if (HSD_PadCopyStatus[i].trigger & HSD_PAD_START) return 0;
    oo.menu = menu;
    oo.input_port = port;
    open_menu();
    if (!oo.open) return 0;
    /* On this frame only the opener's A press belongs to Codes. */
    opening_port = port;
    opening_game_a = HSD_PadGameStatus[port].trigger & HSD_PAD_A;
    HSD_PadCopyStatus[port].trigger &= ~HSD_PAD_A;
    HSD_PadGameStatus[port].trigger &= ~HSD_PAD_A;
    return 1;
}

int mu_css_codes_press(int port)
{
    return press_menu(oo.select == SELECT_ONLINE ? MENU_ONLINE_CODES : MENU_OFFLINE_CODES, port);
}

int mu_css_options_over_button(float x, float y)
{
    return oo.select == SELECT_ONLINE && oo.built > 0 && over_bracket(&options_bracket, x, y);
}

int mu_css_options_press(int port)
{
    return press_menu(MENU_OPTIONS, port);
}

#ifndef NUCLEUS_PUBLIC_BUILD
/* Exercise the host command even when the online menu itself disables the row. */
static void test_code_write(int online)
{
    static int enabled = -1;
    static int before_connection;
    int id, before, after;
    if (enabled < 0) {
        const char* fixture = mu_test_getenv("MELEE_TEST_CODES_WRITE");
        enabled = fixture != NULL;
        before_connection = fixture != NULL && strcmp(fixture, "css") == 0;
    }
    if (!enabled) return;
    if (online && !before_connection && mu_slippi_css_msrb()->connection_state != MU_SLP_MM_CONNECTION_SUCCESS)
        return;
    enabled = 0;
    id = online ? MU_DISPLAY_SETTING_VCANCEL_SOUND : MU_DISPLAY_SETTING_HUD_FADE;
    before = display_setting(id, 0xFF);
    after = display_setting(id, 1);
    if (online) {
        OSReport("codes-test: offline code online %d -> %d\n", before, after);
        before = display_setting(MU_DISPLAY_SETTING_SHOW_HITBOXES, 0xFF);
        after = display_setting(MU_DISPLAY_SETTING_SHOW_HITBOXES, !before);
        OSReport("codes-test: Show Hitboxes online %d -> %d\n", before, after);
        if (mu_slippi_css_msrb()->connection_state == MU_SLP_MM_CONNECTION_SUCCESS)
            OSReport("codes-test: online hitbox display bits %X\n", mu_display_options() &
                     (MU_CODES_HITBOXES | MU_DISPLAY_PROJECTILE_HITBOXES | MU_DISPLAY_HITBOXES_BEHIND));
    } else {
        OSReport("codes-test: HUD Transparency %d -> %d\n", before, after);
    }
}
#endif

/* Build the bar and service the open menu before the select's own input. */
void mu_css_options_frame(int scene_request, int online_port)
{
    const int online = oo.select == SELECT_ONLINE;
    if (oo.select == SELECT_NONE && !oo.open && !oo.swallow) return;
#ifndef NUCLEUS_PUBLIC_BUILD
    test_code_write(online);
#endif
    oo.leaving = scene_request != 0;
    oo.online_port = online_port & 3;
    ++oo.counter;
    if (oo.select != SELECT_NONE && oo.built == 0) build_bar();
    if (online && oo.built > 0) choices_refresh(0);
    if (oo.open) {
        if (oo.leaving) {
            close_menu(-1);
            return;
        }
        if (oo.menu == MENU_SHIELD) {
            int sound = shield_input(&HSD_PadCopyStatus[oo.input_port]);
            if (sound >= 0) close_menu(sound);
        } else if (oo.item_switch != NULL) item_switch_frame(oo.input_port);
        else menu_input(oo.input_port);
        if (oo.open) menu_animate();
        swallow();
        return;
    }
    if (oo.swallow) {
        if (HSD_PadCopyStatus[oo.input_port].button != 0) {
            swallow();
            return;
        }
        oo.swallow = 0;
    }
}
