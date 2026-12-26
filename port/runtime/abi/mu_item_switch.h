#ifndef MU_ITEM_SWITCH_H
#define MU_ITEM_SWITCH_H

/* Retail Item Switch bits index GamePrefs, while the start block indexes item
 * kinds. 0x23 is the unused switch. Keep the other start-block bits as shipped. */
#define MU_ITEM_SWITCH_KINDS                                                  \
    0x06, 0x0B, 0x07, 0x19, 0x14, 0x12, 0x11, 0x0E, 0x1C, 0x18, 0x08,       \
    0x1A, 0x04, 0x10, 0x17, 0x22, 0x20, 0x13, 0x09, 0x21, 0x0D, 0x0F,       \
    0x1F, 0x16, 0x15, 0x1E, 0x0A, 0x0C, 0x23, 0x05, 0x1D, 0x1B

enum {
    MU_ITEM_SWITCH_QUERY, MU_ITEM_SWITCH_OPEN, MU_ITEM_SWITCH_CLOSE, MU_ITEM_SWITCH_EDIT, MU_ITEM_SWITCH_POLL,
    MU_ITEM_SWITCH_MEDIUM = 2, MU_ITEM_SWITCH_NONE = 255
};

static inline int mu_item_switch_frequency_valid(unsigned char frequency)
{
    return frequency <= 4 || frequency == MU_ITEM_SWITCH_NONE;
}

static inline unsigned long long mu_item_switch_match_mask(unsigned int switches)
{
    static const unsigned char kinds[] = { MU_ITEM_SWITCH_KINDS };
    unsigned long long mask = ~0ull;
    unsigned int i;
    for (i = 0; i < sizeof kinds; ++i) {
        if (kinds[i] != 0x23 && !(switches & (1u << i)))
            mask &= ~(1ull << kinds[i]);
    }
    return mask;
}

#endif
