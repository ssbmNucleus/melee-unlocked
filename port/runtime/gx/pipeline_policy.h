// What a backend does when a draw's real shader is not ready, and how GX cull mode 3 is resolved.
// One function per decision. Each backend calls these and keeps the behavior it has today.
// The backends do not agree. The differences are selected by PipelineBackend, not merged.
// SPDX-License-Identifier: GPL-2.0-or-later
#pragma once

#include <cstdint>

namespace gx {

enum class PipelineBackend : uint8_t {
  D3D12 = 0,   // Windows default
  D3D11 = 1,   // older GPUs and D3D12 fallback
  Vulkan = 2,
  OpenGL = 3,  // Linux default, Mac fallback
  Metal = 4,   // spike, not in the Windows or Linux build
};

// What to do with a draw whose real pipeline is not in the cache yet.
enum class ShaderMissAction : uint8_t {
  Wait = 0,          // poll again; the caller waits up to the deadline this decision names
  DrawFallback = 1,  // a generic stand-in shader
  Skip = 2,          // drop the draw
  CompileNow = 3,    // compile on the render thread, no deadline
};

// Facts the caller already knows. The function does not read a clock: exact_deadline_hit is the
// previous poll's answer, and ordinary_budget_us is the budget still left in this frame.
struct ShaderMissFacts {
  PipelineBackend backend = PipelineBackend::D3D12;
  bool async_workers = false;
  bool in_match = false;
  bool capturing_efb = false;     // this frame copies the EFB into a texture (not the XFB)
  bool depth_texture = false;     // BP ztex2 bits 2 and 3: the draw samples a depth texture
  bool blended = false;           // blend mode bit 0
  bool exiting = false;
  int ordinary_budget_us = 0;
  bool exact_deadline_hit = false;
  bool force_inline = false;      // OpenGL prewarm / sync / a translation that already failed; Metal diagnostic
  bool inline_budget_left = false; // OpenGL on Mac: the per-frame compile budget is not spent
};

struct ShaderMissDecision {
  ShaderMissAction action = ShaderMissAction::CompileNow;
  bool exact_wait = false;   // the wait uses the 2s exact deadline, not ordinary_budget_us
  bool copy_tainted = false; // a stand-in or a skipped draw would bake a wrong EFB copy
};

// The ordinary-draw wait armed at the start of a presented frame.
// D3D12 resets this to 0 (it does not wait). D3D11 arms kShaderWaitBudget (12 ms).
inline int shader_wait_frame_budget_us(PipelineBackend backend) {
  return backend == PipelineBackend::D3D11 ? 12000 : 0;
}

// True when this draw is one whose real shader is waited for (a portrait or a depth texture),
// using that backend's rule. Vulkan compiles all misses on the render thread.
inline bool shader_wait_is_exact(PipelineBackend backend, bool in_match, bool capturing_efb, bool depth_texture) {
  switch (backend) {
  case PipelineBackend::D3D12:
    // In a match the screen copies are redrawn every frame, so a stand-in lasts a frame or two.
    return (capturing_efb && !in_match) || depth_texture;
  case PipelineBackend::D3D11:
    // No in-match exemption. An EFB copy waits even during a match.
    return capturing_efb || depth_texture;
  case PipelineBackend::Vulkan:
  case PipelineBackend::OpenGL:
  case PipelineBackend::Metal:
    return false;
  }
  return false;
}

inline ShaderMissDecision shader_not_ready(const ShaderMissFacts& f) {
  ShaderMissDecision d;
  switch (f.backend) {
  case PipelineBackend::D3D12:
  case PipelineBackend::D3D11: {
    d.exact_wait = shader_wait_is_exact(f.backend, f.in_match, f.capturing_efb, f.depth_texture);
    if (!f.async_workers) {
      d.action = ShaderMissAction::CompileNow;
      break;
    }
    const bool waiting = d.exact_wait ? (!f.exiting && !f.exact_deadline_hit)
                                       : (f.ordinary_budget_us > 0);
    if (waiting) {
      d.action = ShaderMissAction::Wait;
      break;
    }
    // D3D12 drops a blended miss: a translucent stand-in ignores texture alpha. D3D11 never skips.
    d.action = f.backend == PipelineBackend::D3D12 && f.blended ? ShaderMissAction::Skip
                                                                : ShaderMissAction::DrawFallback;
    d.copy_tainted = d.exact_wait;
    break;
  }
  case PipelineBackend::Vulkan:
    d.action = ShaderMissAction::CompileNow;
    break;
  case PipelineBackend::OpenGL: {
    // No stand-in and no "exact" draw. Mac compiles on the GL thread until its budget is spent,
    // then skips. Linux skips while a background translation is in flight, and compiles inline
    // during prewarm or after a translation has already failed.
    const bool inline_compile = f.force_inline || f.inline_budget_left;
    d.action = inline_compile ? ShaderMissAction::CompileNow : ShaderMissAction::Skip;
    d.copy_tainted = d.action == ShaderMissAction::Skip && (f.capturing_efb || f.depth_texture);
    break;
  }
  case PipelineBackend::Metal: {
    // The spike has a stand-in. The diagnostic MELEE sync path waits on the worker (the caller
    // keeps its 120s limit). Every other miss draws the stand-in immediately.
    if (f.force_inline) {
      d.action = ShaderMissAction::Wait;
      d.exact_wait = true;
      break;
    }
    d.action = ShaderMissAction::DrawFallback;
    d.copy_tainted = f.capturing_efb || f.depth_texture;
    break;
  }
  }
  return d;
}

// One byte per decision, so a sweep of inputs can be compared with memcmp.
// Bits 0-1 action, bit 4 exact_wait, bit 5 copy_tainted.
inline unsigned char shader_miss_byte(const ShaderMissDecision& d) {
  return static_cast<unsigned char>(static_cast<unsigned>(d.action) |
                                    (d.exact_wait ? 0x10 : 0) |
                                    (d.copy_tainted ? 0x20 : 0));
}

// How GX's 2-bit cull field is carried out. 0 draws both faces, 1 culls back (front faces show),
// 2 culls front. Mode 3 is GX_CULL_ALL and the backends do not agree.
enum class CullSelect : uint8_t {
  Off = 0,
  CullBack = 1,
  CullFront = 2,
  CullBoth = 3,   // OpenGL mode 3
  SkipDraw = 4,   // Metal mode 3: the draw is not issued
};

inline CullSelect cull_select(PipelineBackend backend, uint32_t gx_cull) {
  switch (gx_cull & 3) {
  case 0: return CullSelect::Off;
  case 1: return CullSelect::CullBack;
  case 2: return CullSelect::CullFront;
  case 3:
    switch (backend) {
    case PipelineBackend::OpenGL: return CullSelect::CullBoth;
    case PipelineBackend::Metal: return CullSelect::SkipDraw;
    case PipelineBackend::D3D12:
    case PipelineBackend::D3D11:
    case PipelineBackend::Vulkan: return CullSelect::CullBack;
    }
    break;
  }
  return CullSelect::Off;
}

} // namespace gx
