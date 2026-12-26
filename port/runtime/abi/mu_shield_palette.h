/* SPDX-License-Identifier: GPL-2.0-or-later */
#ifndef MU_SHIELD_PALETTE_H
#define MU_SHIELD_PALETTE_H

/* The CSS picker uses the first six presets from the shared shield palette. */
#define MU_CSS_SHIELD_PALETTE(X) \
    X("Red",     0xF2, 0x59, 0x59) \
    X("Blue",    0x66, 0x66, 0xFF) \
    X("Yellow",  0xFF, 0xBF, 0x40) \
    X("Green",   0x4D, 0xE6, 0x4D) \
    X("Cyan",    0x4D, 0xE6, 0xE6) \
    X("Magenta", 0xF2, 0x59, 0xF2)

#endif
