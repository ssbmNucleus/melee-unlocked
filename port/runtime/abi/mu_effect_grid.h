/* Local Particles gallery picture. All fields are bytes, never sent to a peer.
 * SPDX-License-Identifier: GPL-2.0-or-later */
#pragma once
enum { FX_GRID_PICTURE = 3, FX_ROWS = 5, FX_COLUMNS = 5, FX_SWATCHES = 13, FX_TITLE_WORDS = 12 };
enum { FX_CHOOSE, FX_CANCEL, FX_LEFT, FX_RIGHT, FX_UP, FX_DOWN, FX_RESET, FX_MANAGE, FX_PREV, FX_NEXT };
typedef struct {
    char label[12];
    unsigned char rgb[3], shareable;
} FxCell;
typedef struct {
    char name[40];
    FxCell cells[FX_COLUMNS];
} FxLine;
typedef struct {
    char fighter[32], title[512];
    unsigned char empty, row, column, count, above, below, editing, choice, options, beam, more;
    FxLine lines[FX_ROWS];
    FxCell swatches[FX_SWATCHES];
} FxGrid;
