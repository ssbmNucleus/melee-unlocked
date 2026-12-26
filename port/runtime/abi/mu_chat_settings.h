#ifndef MU_CHAT_SETTINGS_H
#define MU_CHAT_SETTINGS_H

static inline int mu_chat_allowed(int policy, int direct)
{
    return policy == 0 || (policy == 1 && direct);
}

enum MuRankVisibility {
    MU_RANK_SHOW_SELF = 1,
    MU_RANK_SHOW_OPPONENT = 2,
    MU_RANK_SHOW_BOTH = MU_RANK_SHOW_SELF | MU_RANK_SHOW_OPPONENT,
};

enum {
    MU_CHAT_DIRECTIONS = 4,
    MU_CHAT_SLOTS = MU_CHAT_DIRECTIONS * MU_CHAT_DIRECTIONS,
    MU_CHAT_TEXT_LENGTH = 25,
    MU_CHAT_TEXT_BYTES = 2 * MU_CHAT_TEXT_LENGTH + 1,
};

/* MU_CMD_CHAT_TICKET takes no payload and replies with a big-endian u32 that
 * changes with every match ticket the host takes in (0 with none). The game
 * reloads its chat phrase table when the number changes. */
#endif
