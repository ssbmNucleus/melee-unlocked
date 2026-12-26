// SPDX-License-Identifier: GPL-2.0-or-later
#ifndef MU_SNAPSHOT_SIDECAR_H
#define MU_SNAPSHOT_SIDECAR_H

enum { MU_SNAPSHOT_PAGE_SIZE = 4096 };

/* Draw-only bytes restored with the game, outside its determinism spans.
 * The game marks each touched page relative to address. The engine clears
 * the flags as it consumes them. Both buffers stay fixed for the process. */
typedef struct MuSnapshotSidecar {
    void* address;
    unsigned size;
    unsigned char* dirty;
} MuSnapshotSidecar;

#endif
