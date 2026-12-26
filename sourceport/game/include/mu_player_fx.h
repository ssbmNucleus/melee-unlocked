/* Draw-only effect picks. Owner tags are 0 for unowned or 1–4 for P1–P4.
 * Spawn tags live in restored objects, alongside the retail lifetime and owner.
 * The selected graphics live outside the simulation and are reapplied every draw.
 * SPDX-License-Identifier: GPL-2.0-or-later */
#ifndef MU_PLAYER_FX_H
#define MU_PLAYER_FX_H

#include <mu_effect_draw.h>
#include <mu_snapshot_sidecar.h>
#include <dolphin/gx/GXStruct.h>
#include <dolphin/mtx.h>

struct HSD_GObj;
struct HSD_JObj;
struct HSD_DObj;
struct HSD_DObjDesc;
struct HSD_Archive;
struct HSD_Particle;

int mu_fx_scope_begin(struct HSD_GObj* owner, int hint);
void mu_fx_scope_end(int* saved);
unsigned mu_fx_spawn_owner(void);
struct HSD_GObj* mu_fx_jobj_owner(struct HSD_JObj* joint);
void mu_fx_reset(void);
void mu_fx_bind(const char* file, const struct HSD_Archive* archive, const void* root);

int mu_fx_draw_owner(const struct HSD_JObj* joint);
unsigned mu_fx_joint_flags(const struct HSD_JObj* joint);
unsigned mu_fx_dobj_flags(const struct HSD_DObj* dobj, const struct HSD_DObjDesc* desc);
void mu_fx_disp_dobj(struct HSD_DObj* dobj, const struct HSD_DObjDesc* desc,
                    Mtx view, Mtx model, unsigned mode);
const void* mu_fx_bytes(const void* source, unsigned kind, unsigned owner);
const void* mu_fx_draw_bytes(const void* source, unsigned kind);
int mu_fx_model_scope(const struct HSD_JObj* joint);
void mu_fx_model_unscope(int* saved);
int mu_fx_has_draw_data(const void* source);
extern unsigned char mu_fx_particle_picks;
void mu_fx_particle_command(const struct HSD_Particle* particle, const unsigned char* timing,
                            unsigned channels, int environment);
void mu_fx_particle_remove(const struct HSD_Particle* particle);
int mu_fx_particle_recolored(const struct HSD_Particle* particle);
void mu_fx_particle_colors(const struct HSD_Particle* particle, GXColor* primary, GXColor* environment);
void mu_fx_particle_snapshot(MuSnapshotSidecar* sidecar);

#define MU_FX_SCOPE(owner) MU_FX_SCOPE_PORT((owner), -1)
#define MU_FX_SCOPE_PORT(owner, port) \
    int mu_fx_scope_ __attribute__((cleanup(mu_fx_scope_end))) = mu_fx_scope_begin((owner), (port))
#define MU_FX_MODEL_SCOPE(joint) \
    int mu_fx_model_ __attribute__((cleanup(mu_fx_model_unscope))) = mu_fx_model_scope(joint)

#endif
