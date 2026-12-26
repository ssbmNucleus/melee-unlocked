/* Local Mods command (0xC5) layout for the character select skin list. */
/* SPDX-License-Identifier: GPL-2.0-or-later */
#ifndef MU_CSS_SKIN_SLOTS_H
#define MU_CSS_SKIN_SLOTS_H

enum {
    MU_CSS_MAX_SKINS = 255, /* 0 is retail; the door and local commands carry a one-byte index. */
    MU_CSS_SKIN_LIST_HEAD = 6,
    MU_CSS_SKIN_NAME = 24,
    MU_CSS_SKIN_LIST_ENTRY = 2 + MU_CSS_SKIN_NAME,
    MU_CSS_SKIN_LIST_PAGE = 128,
    MU_CSS_SKIN_REPLACEMENT = 4, /* This entry supplies a retail slot's pictures. */
};

/* Port costume subcommand 7, after the op and port comes the costume filename.
 * A successful voice reply is this byte header followed by the validated SSM. */
enum { MU_COSTUME_VOICE_US = 2, MU_COSTUME_VOICE_JP = 3 };
typedef struct {
    unsigned char bank;
    unsigned char sha256[32];
} MuCostumeVoiceHeader;

#endif
