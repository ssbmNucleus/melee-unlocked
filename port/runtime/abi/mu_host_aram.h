/* ARAM the native hosts back (MuHostApi::aram_size). The game sizes its animation heap (AllA)
 * from it. The host backs 40 MiB so AllA holds four fighters a side
 * (MU_SQUAD_ONLINE_ALLA in mu_squad_wire.h); AllA keeps its start and the ARAM heap above it stays
 * 1 MiB, so nothing else moves. ARAM is outside the rollback snapshots.
 * Kept out of mu_host.h, which is the ABI table and carries no build switches.
 * SPDX-License-Identifier: GPL-2.0-or-later */
#ifndef MU_HOST_ARAM_H
#define MU_HOST_ARAM_H

#ifndef MU_HOST_ARAM_BYTES
#define MU_HOST_ARAM_BYTES 0x02800000u
#endif

/* Extra backing for AX; the game's allocation limit is still MU_HOST_ARAM_BYTES. */
#define MU_VOICE_SLOTS 8u
#define MU_VOICE_SAMPLE_BYTES (640u * 1024u)
#define MU_HOST_ARAM_BACKING_BYTES (MU_HOST_ARAM_BYTES + MU_VOICE_SLOTS * MU_VOICE_SAMPLE_BYTES)

#endif
