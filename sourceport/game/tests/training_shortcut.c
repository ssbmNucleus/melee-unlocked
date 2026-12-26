#include <mu_tmce_ess.h>
#include <sysdolphin/baselib/controller.h>
#include "queue_shortcut_body.h"

int main(void)
{
    HSD_PadStatus pad = { .trigger = HSD_PAD_Z };
    if (!queue_shortcut(&pad, 1)) return __LINE__; /* Z alone on the drill list */
    const struct { unsigned buttons, left, right, opens; } cases[] = {
        { 0, 0, 0, 0 }, { HSD_PAD_L | HSD_PAD_R, 0, 0, 1 },
        { HSD_PAD_L, 0, 42, 0 }, { HSD_PAD_L, 0, 43, 1 },
        { HSD_PAD_R, 42, 0, 0 }, { HSD_PAD_R, 43, 0, 1 },
        { 0, 42, 43, 0 }, { 0, 43, 42, 0 }, { 0, 43, 43, 1 },
    };
    for (unsigned i = 0; i < sizeof cases / sizeof cases[0]; ++i) {
        pad.button = cases[i].buttons;
        pad.analogL = cases[i].left;
        pad.analogR = cases[i].right;
        if (queue_shortcut(&pad, 0) != cases[i].opens) return i + 1;
    }
    pad.err = PAD_ERR_NO_CONTROLLER;
    if (queue_shortcut(&pad, 0)) return __LINE__;
    pad.err = 0;
    pad.button = HSD_PAD_Z;
    pad.trigger = 0;
    if (queue_shortcut(&pad, 0)) return __LINE__; /* held Z cannot reopen */
    return 0;
}
