// The CRT look: the picture as a tube draws it, in the present pass's place. Shared by Direct3D and Vulkan.
//  - The picture is rebuilt as scanlines, whatever the internal resolution: each one averages the
//    rendered rows inside it and blurs along the line the way a video signal does.
//  - A scanline is a beam that widens with brightness and keeps its light, so highlights fill the gaps
//    and dark parts show them. Sums are made on light (the square of a color), not on stored colors.
//  - Every scanline is the same whole number of output pixels tall, and the phosphor mask lies on the
//    display's own pixels. A pitch that is not whole beats against the pixel grid (moire).
// SPDX-License-Identifier: GPL-2.0-or-later
#pragma once
#include "present_shader.h"
#include <algorithm>
#include <cmath>
#include <cstring>

namespace gx {

inline constexpr const char* kCrtShader = R"(
Texture2D src : register(t0); SamplerState samp : register(s0);
cbuffer C : register(b0) {
  float4 rect;         // xy = uv scale, zw = uv offset, as in the present pass
  float2 texel_size;
  float2 cell;         // a column and a scanline, as parts of the picture
  float2 taps;         // samples across a column's blur and down a scanline
  float pitch;         // output pixels per scanline
  float curve;
  float2 beam;         // width in scanlines, black and white
  float mask;
  float glow;
};
float3 light(float2 p) {
  float2 edge = 0.5 * texel_size / rect.xy;   // the frame buffer holds old rows past the picture
  float3 c = src.SampleLevel(samp, clamp(p, edge, 1.0 - edge) * rect.xy + rect.zw, 0).rgb;
  return c * c;
}
float3 scanline(float2 p) {
  float3 sum = 0;
  float total = 0;
  for (float i = 0.5; i < taps.x; ++i) {
    float x = i / taps.x * 2.4 - 1.2, weight = exp(-1.65 * x * x);
    for (float j = 0.5; j < taps.y; ++j) sum += weight * light(p + float2(x, j / taps.y - 0.5) * cell);
    total += weight;
  }
  return sum / (total * taps.y);
}
// A scanline's light d scanlines from its middle, over the height of one output pixel.
float3 spread(float3 c, float d) {
  float3 width = lerp(beam.x, beam.y, sqrt(c));
  width = sqrt(width * width + 1.0 / (12.0 * pitch * pitch));
  return c * exp(-0.5 * d * d / (width * width)) / (width * 2.5066);
}
// Curved glass: the picture bends behind straight scanlines. Bent ones would leave the pixel grid.
float2 glass(float2 p) {
  float2 q = p * 2.0 - 1.0;
  return q * (1.0 + curve * q.yx * q.yx) * 0.5 + 0.5;
}
float4 PS(float4 pos : SV_Position, float2 uv : TEXCOORD0) : SV_Target {
  float2 p = (uv - rect.zw) / rect.xy, q = glass(p);
  float rim = length(max(abs(q * 2.0 - 1.0) - 0.94, 0.0)) / 0.06;   // 1 on the edge of the glass, corners rounded
  float y = (floor(p.y / cell.y * pitch) - floor((pitch - 1.0) * 0.5)) / pitch;
  float upper = floor(y + 0.001), d = y - upper;
  float3 c = spread(scanline(glass(float2(p.x, (upper + 0.5) * cell.y))), d) +
             spread(scanline(glass(float2(p.x, (upper + 1.5) * cell.y))), 1.0 - d);
  float2 h = 1.6 * cell;
  float3 halo = 0.25 * (light(q - h) + light(q + h) + light(q + float2(h.x, -h.y)) + light(q + float2(-h.x, h.y)));
  c = lerp(c, max(c, halo), glow);
  // Stripes one pixel wide. Magenta and green pairs are finer, but turn pink wherever video keeps every
  // second pixel's color (streams, many televisions).
  float column = fmod(floor(pos.x), 3.0);
  c *= lerp(1.0, float3(column == 0.0, column == 1.0, column == 2.0), mask) / (1.0 - mask * 2.0 / 3.0);
  return float4(sqrt(saturate(c)) * (curve > 0.0 ? saturate((1.0 - rim) / fwidth(rim) + 0.5) : 1.0), 1.0);
})";

struct CrtConstants {
  float rect[4];
  float texel_size[2], cell[2], taps[2];
  float pitch, curve;
  float beam[2];
  float mask, glow;
};
static_assert(sizeof(CrtConstants) == sizeof(PresentConstants));

// The present pass's constants for a CRT look (1 studio monitor, 2 home television). `lines` is the
// console's own count, and the picture is width x height output pixels.
inline PresentConstants crt_constants(int look, const PresentConstants& plain, float lines, float width, float height) {
  CrtConstants k = look == 2 ? CrtConstants{{}, {}, {}, {}, 0, 0.04f, {0.39f, 0.51f}, 0.45f, 0.14f}
                             : CrtConstants{{}, {}, {}, {}, 0, 0.00f, {0.30f, 0.46f}, 0.30f, 0.06f};
  std::memcpy(k.rect, plain.rect, sizeof k.rect);
  std::memcpy(k.texel_size, plain.texel_size, sizeof k.texel_size);
  k.pitch = std::max(std::floor(height / lines + 0.01f), 2.0f);
  k.cell[0] = height / (lines * width);   // as wide as a console line is tall
  k.cell[1] = k.pitch / height;
  // A bilinear sample covers two rendered pixels.
  k.taps[0] = std::clamp(std::round(1.2f * k.cell[0] * k.rect[0] / k.texel_size[0]), 4.0f, 8.0f);
  k.taps[1] = std::clamp(std::round(0.5f * k.cell[1] * k.rect[1] / k.texel_size[1]), 2.0f, 4.0f);
  PresentConstants out;
  std::memcpy(&out, &k, sizeof out);
  return out;
}

}  // namespace gx
