/* MOD_BROWSER 19 transfers only changed renderer payloads, in disc byte order. */
#ifndef MU_EFFECT_DRAW_H
#define MU_EFFECT_DRAW_H

enum {
    MU_FX_COLOR,
    MU_FX_TEXTURE,
    MU_FX_MODEL,
    MU_FX_TRACK,
    MU_FX_TRAIL,
    MU_FX_KEYFRAME,
    MU_FX_PARTICLE_COLOR,
    MU_FX_SHINE,
    MU_FX_MESH,
    MU_FX_PARTICLE_HIDE,
    MU_FX_KINDS,
    MU_FX_SHINE_SIDE = 128,
    MU_FX_SHINE_BYTES = MU_FX_SHINE_SIDE * MU_FX_SHINE_SIDE * 4,
    MU_FX_ALIGN = 32,
    MU_FX_HEADER = 32,
    MU_FX_RECORD = 32,
    MU_FX_LIMIT = 2 * 1024 * 1024
};

#endif
