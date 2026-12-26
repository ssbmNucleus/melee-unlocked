// Shared blit for Direct3D and Vulkan.
// SPDX-License-Identifier: GPL-2.0-or-later
#pragma once

namespace gx {

struct PresentConstants {
  float rect[4];
  float texel_size[2] = {};
  float taps[2] = {1, 1};
  float picture_bounds[4] = {};
  float shadow_reach = 0;
  float copy_mode = 0;
  float padding[2] = {};
};
static_assert(sizeof(PresentConstants) == 16 * sizeof(float));
inline constexpr auto kPresentDwords = sizeof(PresentConstants) / sizeof(float);

inline constexpr const char* kPresentShader = R"(
Texture2D src : register(t0); SamplerState samp : register(s0);
cbuffer C : register(b0) {
  float4 rect;  // xy = uv scale, zw = uv offset
  float2 texel_size;
  float2 taps;
  float4 picture_bounds;
  float shadow_reach;
  float copy_mode;
};
struct O { float4 pos : SV_Position; float2 uv : TEXCOORD0; };
O VS(uint id : SV_VertexID) { O o; float2 p = float2((id << 1) & 2, id & 2); o.pos = float4(p * float2(2,-2) + float2(-1,1), 0, 1); o.uv = p * rect.xy + rect.zw; return o; }
// Border art (shadow_reach > 0): the picture casts a soft shadow on the art beside it, darkest at the
// picture's edge. picture_bounds = the picture's rectangle in window pixels, shadow_reach = how far the shadow reaches.
float3 art_frame(float2 px, float3 c) {
  if (shadow_reach <= 0.0) return c;
  float2 d = max(max(picture_bounds.xy - px, px - picture_bounds.zw), 0.0);
  float near = saturate(1.0 - length(d) / max(shadow_reach, 1.0));
  return c * (1.0 - 0.88 * near * near);
}
// Downsampling: average the whole footprint of one output pixel (a box of taps x taps bilinear
// samples) instead of one bilinear sample, which at 3x or more would skip most of the rendered
// pixels (shimmering, jagged edges). This is what makes a 4x or 6x internal resolution look
// supersampled on a 1080p screen.
float4 downsample(float2 uv) {
  int nx = (int)taps.x, ny = (int)taps.y;
  if (nx <= 1 && ny <= 1) return src.Sample(samp, uv);
  float2 foot = texel_size * float2(nx, ny);   // footprint of one output pixel in uv
  float4 acc = 0;
  for (int y = 0; y < ny; ++y)
    for (int x = 0; x < nx; ++x)
      acc += src.Sample(samp, uv + (float2(x, y) + 0.5) / float2(nx, ny) * foot - 0.5 * foot);
  return acc / (nx * ny);
}
float4 PS(O i) : SV_Target {
  if (copy_mode < -1.5) {
    uint z = min((uint)((1.0 - src.Sample(samp, i.uv).r) * 16777216.0), 0xFFFFFFu);
    return float4(float3((z >> 16) & 255u, (z >> 8) & 255u, z & 255u) / 255.0, 1.0);
  }
  float4 c = downsample(i.uv);
  // An EFB copy from a frame buffer without alpha reads as opaque on hardware.
  if (copy_mode < 0.0) return float4(c.rgb, 1.0);
  return float4(art_frame(i.pos.xy, c.rgb), c.a);
})";

}  // namespace gx
