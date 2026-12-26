#ifndef MU_COLOR_OVERLAYS_H
#define MU_COLOR_OVERLAYS_H

/* Row order also defines priority when several conditions have a color. */
#define MU_COLOR_OVERLAY_ROWS(X) \
    X(LCANCEL_SUCCESS, "L-cancel Success", "During reduced aerial landing lag.") \
    X(LCANCEL_MISS, "L-cancel Miss", "During full aerial landing lag.") \
    X(LEDGE, "Ledge Protection", "On the ledge while protected.") \
    X(HITLAG, "Defender Hitlag", "While frozen by a hit you took.") \
    X(SHIELDSTUN, "Shieldstun", "While recovering from a shield hit.") \
    X(HITSTUN, "Hitstun", "While stunned by knockback.") \
    X(INVINCIBLE, "Invincibility", "When hits connect but do no damage.") \
    X(INTANGIBLE, "Intangibility", "When attacks pass through the fighter.") \
    X(AUTOCANCEL, "Auto-cancel Window", "When this aerial would land without lag.") \
    X(FASTFALL, "Fast Fall", "While a fast fall is in progress.") \
    X(ACTIONABLE, "Actionable / IASA", "During free movement or attack interrupts.")

enum MuColorOverlay {
#define MU_COLOR_OVERLAY_ENUM(id, label, description) MU_OVERLAY_##id,
    MU_COLOR_OVERLAY_ROWS(MU_COLOR_OVERLAY_ENUM)
#undef MU_COLOR_OVERLAY_ENUM
    MU_OVERLAY_COUNT
};

#define MU_COLOR_OVERLAY_PALETTE(X) \
    X("OFF",    0x00000000) \
    X("GREEN",  0x9947FF30) \
    X("RED",    0x99FF3939) \
    X("CYAN",   0x9947EFFF) \
    X("YELLOW", 0x99FFDE38) \
    X("PURPLE", 0x99BD65FF) \
    X("WHITE",  0x99FFFFFF)

enum {
    MU_OVERLAY_SETTING_BASE = 0x40,
    MU_OVERLAY_COLOR_COUNT = 0
#define MU_COLOR_OVERLAY_ONE(name, argb) + 1
        MU_COLOR_OVERLAY_PALETTE(MU_COLOR_OVERLAY_ONE)
#undef MU_COLOR_OVERLAY_ONE
};

#endif
