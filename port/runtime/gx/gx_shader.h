// HLSL generation for GX vertex/pixel pipelines (transcribed from Dolphin's shader generators).
// SPDX-License-Identifier: GPL-2.0-or-later
#pragma once
#include <cstdint>
#include <string>
#include "gx_core.h"

namespace gx {

// Constant buffer layouts shared with the generated HLSL.
// Post-transform matrices are uploaded only when dual-texture transform is enabled.
size_t vs_constants_bytes(const DrawCall& dc);

struct VSConstants {
  float projection[4][4];
  float depthparams[4];
  float viewparams[4];
  float materials[4][4];
  float lights[40][4];
  float texmatrices[24][4];
  float transformmatrices[64][4];
  float normalmatrices[32][4];
  float posttransformmatrices[64][4];
};
struct PSConstants {
  int32_t colors[4][4];
  int32_t kcolors[4][4];
  int32_t alpha[4];
  float texdims[8][4];
  int32_t zbias[2][4];
  int32_t indtexscale[2][4];
  int32_t indtexmtx[6][4];
  int32_t fogcolor[4];
  int32_t fogi[4];
  float fogf[2][4];
  float zslope[4];
  int32_t flags[4];
  float efbscale[4];
  // Display-only colour multiply applied to the finished pixel, xyz, with w the blend amount.
  // (1,1,1,0) for every draw unless a per-player tint is set, and an amount of 0 leaves the pixel
  // exactly as it was.
  float tint[4];
};

struct VSUid {
  uint32_t components;
  uint32_t numTexGens, numColorChans;
  uint32_t xf_regs[0x58];   // channel controls, texgen infos, dual tex, post infos
  uint32_t reserved;  // Keeps the shader key and serialized Metal recipe layout stable.
  uint64_t hash() const;
  bool operator==(const VSUid& o) const;
};
struct PSUid {
  BPMemory bp;              // full BP image; hash covers the relevant registers only
  uint32_t numTexGens;
  uint32_t reserved;  // Keeps the shader key and serialized Metal recipe layout stable.
  uint64_t hash() const;
  bool operator==(const PSUid& o) const;
};

VSUid make_vs_uid(const DrawCall& dc);
PSUid make_ps_uid(const DrawCall& dc);
std::string generate_vertex_shader(const VSUid& uid);
std::string generate_pixel_shader(const PSUid& uid);

void build_projection(const DrawCall& dc, float m[16], const float* override_projection = nullptr);   // row-major, as dotted in the vertex shader
// The Arcade look's 2D camera: the orthographic matrix equal to the GX perspective `p` on the plane `d`
// units in front of the camera, depth kept in GX's -1 (near) to 0 (far) range.
void arcade_orthographic(const float* p, float d, float m[16]);
void fill_vs_constants(const DrawCall& dc, VSConstants& out, int efb_scale, const DrawMatrices* override_matrices = nullptr);
void fill_ps_constants(const DrawCall& dc, PSConstants& out, int efb_scale);

// Display-only per-player fighter tint (the missed-L-cancel red flash). `amount` 0 disables it.
// Nothing here reads or writes guest memory: the draw already carries the player slot that rendered
// it (DrawCall::owner_player), so this only decides a colour. Set from the simulation thread, read
// by fill_ps_constants on the render thread.
void set_player_tint(int player, float r, float g, float b, float amount);
void clear_player_tints();

}  // namespace gx
