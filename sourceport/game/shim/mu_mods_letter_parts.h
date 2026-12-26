/* Disc lettering pieces shared by the category descriptors. */
#ifndef MU_MODS_LETTER_PARTS_H
#define MU_MODS_LETTER_PARTS_H

/* Source pictures: cursor label frames (176x30 IA4) and the panel's italic headings (168x28 I4). */
enum { F00, F02, F04, F05, F08, F14, F26, F30, F31, F54, HEAD0 = 10, HEAD2, SOURCES };

typedef struct Piece {
    signed char src;          /* -1 ends the word */
    unsigned char left, right;
    unsigned char advance;    /* 0: right - left */
    float slope;              /* italic cut: x(y) = edge + slope * (h - 1 - y) */
    /* clip_y > 0: from row clip_y down, the columns from clip_x on are row clip_y - 1's (an E without
     * its bottom arm is an F: the label letters' only capital F is the narrow one of Fixed-Camera Mode) */
    unsigned char clip_x, clip_y;
} Piece;

/* The Gallery panel's headings (mu_mods_lettering.c mu_mods_swap_panel_pictures). */
enum { H_CHARACTERS, H_STAGES, H_MANAGE, H_PARTICLES, HEADINGS };

typedef struct Cut {
    signed char src;   /* -1 ends the word */
    unsigned char left, right, base;
    float slope;
} Cut;
enum { P_STADIUM, P_TRAINING, P_ARCHIVES, P_CUSTOM, P_ONE_P, V_REGULAR, V_TROPHIES, V_SPECIAL, V_RECORDS,
       V_CLASSIC, NEW_SOURCES };

#endif
