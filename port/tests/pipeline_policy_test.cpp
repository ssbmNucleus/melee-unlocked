// Pins each backend's shader-miss and cull-mode behavior as it was before the backends
// called pipeline_policy.h. The oracles below are the old per-backend branches, written out
// again so a later edit of the shared function cannot move one backend without failing here.
// Where the backends disagree, the expected result is the disagreement, not a single answer.
// SPDX-License-Identifier: GPL-2.0-or-later
#include "pipeline_policy.h"
#include "pipeline_wait.h"

#include <cstdio>
#include <cstring>
#include <vector>

static int failures = 0;

#define check(cond) do { \
  if (!(cond)) { \
    std::printf("pipeline_policy_test FAILED line %d: %s\n", __LINE__, #cond); \
    std::fflush(stdout); \
    ++failures; \
  } \
} while (0)

static bool same(gx::ShaderMissDecision a, gx::ShaderMissDecision b) {
  return a.action == b.action && a.exact_wait == b.exact_wait && a.copy_tainted == b.copy_tainted;
}

// gx_d3d12.cpp get_pso, the branch taken when the pipeline is not cached yet.
static gx::ShaderMissDecision d3d12_before(const gx::ShaderMissFacts& f) {
  gx::ShaderMissDecision d;
  const bool exact = (f.capturing_efb && !f.in_match) || f.depth_texture;
  d.exact_wait = exact;
  if (!f.async_workers) {
    d.action = gx::ShaderMissAction::CompileNow;
    return d;
  }
  const bool waiting = exact ? (!f.exiting && !f.exact_deadline_hit) : (f.ordinary_budget_us > 0);
  if (waiting) {
    d.action = gx::ShaderMissAction::Wait;
    return d;
  }
  d.action = f.blended ? gx::ShaderMissAction::Skip : gx::ShaderMissAction::DrawFallback;
  d.copy_tainted = exact;
  return d;
}

// gx_d3d11.cpp get_pipeline. Same wait clock, no in-match exemption, and the miss is never dropped.
static gx::ShaderMissDecision d3d11_before(const gx::ShaderMissFacts& f) {
  gx::ShaderMissDecision d;
  const bool exact = f.capturing_efb || f.depth_texture;
  d.exact_wait = exact;
  if (!f.async_workers) {
    d.action = gx::ShaderMissAction::CompileNow;
    return d;
  }
  const bool waiting = exact ? (!f.exiting && !f.exact_deadline_hit) : (f.ordinary_budget_us > 0);
  if (waiting) {
    d.action = gx::ShaderMissAction::Wait;
    return d;
  }
  d.action = gx::ShaderMissAction::DrawFallback;
  d.copy_tainted = exact;
  return d;
}

// renderer_gl.cpp: a missing shader is skipped, unless this call is allowed to compile inline.
static gx::ShaderMissDecision opengl_before(const gx::ShaderMissFacts& f) {
  gx::ShaderMissDecision d;
  const bool inline_compile = f.force_inline || f.inline_budget_left;
  d.action = inline_compile ? gx::ShaderMissAction::CompileNow : gx::ShaderMissAction::Skip;
  d.copy_tainted = d.action == gx::ShaderMissAction::Skip && (f.capturing_efb || f.depth_texture);
  return d;
}

// gx_metal.mm pipeline(): stand-in, or the diagnostic wait when sync shaders are requested.
static gx::ShaderMissDecision metal_before(const gx::ShaderMissFacts& f) {
  gx::ShaderMissDecision d;
  if (f.force_inline) {
    d.action = gx::ShaderMissAction::Wait;
    d.exact_wait = true;
    return d;
  }
  d.action = gx::ShaderMissAction::DrawFallback;
  d.copy_tainted = f.capturing_efb || f.depth_texture;
  return d;
}

static gx::ShaderMissDecision before(const gx::ShaderMissFacts& f) {
  switch (f.backend) {
  case gx::PipelineBackend::D3D12: return d3d12_before(f);
  case gx::PipelineBackend::D3D11: return d3d11_before(f);
  case gx::PipelineBackend::Vulkan: return {};
  case gx::PipelineBackend::OpenGL: return opengl_before(f);
  case gx::PipelineBackend::Metal: return metal_before(f);
  }
  return {};
}

static gx::CullSelect d3d_cull_before(uint32_t cull) {
  const gx::CullSelect table[] = {gx::CullSelect::Off, gx::CullSelect::CullBack, gx::CullSelect::CullFront, gx::CullSelect::CullBack};
  return table[cull & 3];
}

static gx::CullSelect vulkan_cull_before(uint32_t mode) {
  const gx::CullSelect table[] = {gx::CullSelect::Off, gx::CullSelect::CullBack, gx::CullSelect::CullFront, gx::CullSelect::CullBack};
  return table[mode & 3];
}

static gx::CullSelect opengl_cull_before(uint32_t cull) {
  if (cull == 0) return gx::CullSelect::Off;
  if (cull == 2) return gx::CullSelect::CullFront;
  if (cull == 3) return gx::CullSelect::CullBoth;
  return gx::CullSelect::CullBack;
}

static gx::CullSelect metal_cull_before(uint32_t cull) {
  if (cull == 3) return gx::CullSelect::SkipDraw;
  if (cull == 1) return gx::CullSelect::CullBack;
  if (cull == 2) return gx::CullSelect::CullFront;
  return gx::CullSelect::Off;
}

int main() {
  using gx::PipelineBackend;
  check(gx::kShaderWaitBudget.count() == 12000);
  check(gx::shader_wait_frame_budget_us(PipelineBackend::D3D12) == 0);
  check(gx::shader_wait_frame_budget_us(PipelineBackend::D3D11) == static_cast<int>(gx::kShaderWaitBudget.count()));
  check(gx::shader_wait_frame_budget_us(PipelineBackend::Vulkan) == 0);
  check(gx::shader_wait_frame_budget_us(PipelineBackend::OpenGL) == 0);
  check(gx::shader_wait_frame_budget_us(PipelineBackend::Metal) == 0);

  const PipelineBackend backends[] = {
    PipelineBackend::D3D12, PipelineBackend::D3D11, PipelineBackend::Vulkan,
    PipelineBackend::OpenGL, PipelineBackend::Metal,
  };
  const bool bits[] = {false, true};
  const int budgets[] = {0, 12000};

  std::vector<unsigned char> d3d12_now;
  std::vector<unsigned char> d3d12_then;
  int d3d_pair_disagree = 0;
  int five_way_disagree = 0;
  int swept = 0;

  for (bool async_workers : bits)
  for (bool in_match : bits)
  for (bool capturing : bits)
  for (bool depth : bits)
  for (bool blended : bits)
  for (bool exiting : bits)
  for (int budget : budgets)
  for (bool deadline : bits)
  for (bool force_inline : bits)
  for (bool inline_budget : bits) {
    ++swept;
    gx::ShaderMissAction actions[5];
    bool unanimous = true;
    gx::ShaderMissDecision d3d12_decision{}, d3d11_decision{};
    for (int i = 0; i < 5; ++i) {
      gx::ShaderMissFacts f;
      f.backend = backends[i];
      f.async_workers = async_workers;
      f.in_match = in_match;
      f.capturing_efb = capturing;
      f.depth_texture = depth;
      f.blended = blended;
      f.exiting = exiting;
      f.ordinary_budget_us = budget;
      f.exact_deadline_hit = deadline;
      f.force_inline = force_inline;
      f.inline_budget_left = inline_budget;
      const gx::ShaderMissDecision now = gx::shader_not_ready(f);
      const gx::ShaderMissDecision then = before(f);
      check(same(now, then));
      actions[i] = now.action;
      if (i > 0 && (now.action != actions[0] || now.exact_wait != d3d12_decision.exact_wait ||
                    now.copy_tainted != d3d12_decision.copy_tainted))
        unanimous = false;
      if (i == 0) {
        d3d12_decision = now;
        d3d12_now.push_back(gx::shader_miss_byte(now));
        d3d12_then.push_back(gx::shader_miss_byte(then));
      }
      if (i == 1) d3d11_decision = now;
    }
    if (!same(d3d12_decision, d3d11_decision)) ++d3d_pair_disagree;
    if (!unanimous) ++five_way_disagree;
  }

  check(swept == 1024);
  check(d3d12_now.size() == d3d12_then.size());
  check(std::memcmp(d3d12_now.data(), d3d12_then.data(), d3d12_now.size()) == 0);
  // Direct3D 12 and 11 disagree on 280 of these inputs (in-match copies, blended misses, the
  // 12 ms ordinary budget). The five backends never return the same decision.
  check(d3d_pair_disagree == 280);
  check(five_way_disagree == 1024);

  // Named cases: one set of facts, a different action per backend. These are the drifts players see.
  auto facts = [](PipelineBackend backend) {
    gx::ShaderMissFacts f;
    f.backend = backend;
    f.async_workers = true;
    return f;
  };

  // Ordinary menu draw, shader missing, no wait budget left, opaque.
  {
    gx::ShaderMissFacts base = facts(PipelineBackend::D3D12);
    base.backend = PipelineBackend::D3D12;
    check(gx::shader_not_ready(base).action == gx::ShaderMissAction::DrawFallback);
    base.backend = PipelineBackend::D3D11;
    check(gx::shader_not_ready(base).action == gx::ShaderMissAction::DrawFallback);
    base.backend = PipelineBackend::Vulkan;
    check(gx::shader_not_ready(base).action == gx::ShaderMissAction::CompileNow);
    base.backend = PipelineBackend::OpenGL;
    check(gx::shader_not_ready(base).action == gx::ShaderMissAction::Skip);
    base.backend = PipelineBackend::Metal;
    check(gx::shader_not_ready(base).action == gx::ShaderMissAction::DrawFallback);
  }
  // The same draw, blended. D3D12 drops it. D3D11 still draws the stand-in.
  {
    gx::ShaderMissFacts base = facts(PipelineBackend::D3D12);
    base.blended = true;
    check(gx::shader_not_ready(base).action == gx::ShaderMissAction::Skip);
    base.backend = PipelineBackend::D3D11;
    check(gx::shader_not_ready(base).action == gx::ShaderMissAction::DrawFallback);
  }
  // In a match, with an EFB copy, budget exhausted. D3D12 does not wait. D3D11 does.
  {
    gx::ShaderMissFacts base = facts(PipelineBackend::D3D12);
    base.in_match = true;
    base.capturing_efb = true;
    check(gx::shader_not_ready(base).action == gx::ShaderMissAction::DrawFallback);
    check(!gx::shader_not_ready(base).exact_wait);
    base.backend = PipelineBackend::D3D11;
    check(gx::shader_not_ready(base).action == gx::ShaderMissAction::Wait);
    check(gx::shader_not_ready(base).exact_wait);
    base.backend = PipelineBackend::Vulkan;
    check(gx::shader_not_ready(base).action == gx::ShaderMissAction::CompileNow);
    check(!gx::shader_not_ready(base).copy_tainted);
  }
  // Portrait frame outside a match, deadline not hit: D3D waits, Vulkan compiles inline, OpenGL skips.
  {
    gx::ShaderMissFacts base = facts(PipelineBackend::D3D12);
    base.capturing_efb = true;
    check(gx::shader_not_ready(base).action == gx::ShaderMissAction::Wait);
    base.exact_deadline_hit = true;
    const gx::ShaderMissDecision gave_up = gx::shader_not_ready(base);
    check(gave_up.action == gx::ShaderMissAction::DrawFallback);
    check(gave_up.copy_tainted);
    base.blended = true;
    check(gx::shader_not_ready(base).action == gx::ShaderMissAction::Skip);
    check(gx::shader_not_ready(base).copy_tainted);
    base.blended = false;
    base.exact_deadline_hit = false;
    base.backend = PipelineBackend::Vulkan;
    check(gx::shader_not_ready(base).action == gx::ShaderMissAction::CompileNow);
    base.backend = PipelineBackend::OpenGL;
    const gx::ShaderMissDecision gl = gx::shader_not_ready(base);
    check(gl.action == gx::ShaderMissAction::Skip);
    check(gl.copy_tainted);
  }
  // D3D11's ordinary budget still has time. D3D12's frame budget is 0, so the same function waits
  // only when the caller actually has budget left (production D3D12 never passes any).
  {
    gx::ShaderMissFacts base = facts(PipelineBackend::D3D11);
    base.ordinary_budget_us = gx::shader_wait_frame_budget_us(PipelineBackend::D3D11);
    check(gx::shader_not_ready(base).action == gx::ShaderMissAction::Wait);
    base.backend = PipelineBackend::D3D12;
    base.ordinary_budget_us = gx::shader_wait_frame_budget_us(PipelineBackend::D3D12);
    check(gx::shader_not_ready(base).action == gx::ShaderMissAction::DrawFallback);
  }
  // Leaving the process does not start another exact wait.
  {
    gx::ShaderMissFacts base = facts(PipelineBackend::D3D12);
    base.capturing_efb = true;
    base.exiting = true;
    check(gx::shader_not_ready(base).action == gx::ShaderMissAction::DrawFallback);
    base.backend = PipelineBackend::D3D11;
    check(gx::shader_not_ready(base).action == gx::ShaderMissAction::DrawFallback);
  }
  // No worker: D3D and Vulkan compile on this thread. OpenGL still skips until told to compile inline.
  {
    gx::ShaderMissFacts base = facts(PipelineBackend::D3D12);
    base.async_workers = false;
    check(gx::shader_not_ready(base).action == gx::ShaderMissAction::CompileNow);
    base.backend = PipelineBackend::Vulkan;
    check(gx::shader_not_ready(base).action == gx::ShaderMissAction::CompileNow);
    base.backend = PipelineBackend::OpenGL;
    check(gx::shader_not_ready(base).action == gx::ShaderMissAction::Skip);
    base.force_inline = true;
    check(gx::shader_not_ready(base).action == gx::ShaderMissAction::CompileNow);
    base.force_inline = false;
    base.inline_budget_left = true;
    check(gx::shader_not_ready(base).action == gx::ShaderMissAction::CompileNow);
    base.inline_budget_left = false;
    base.backend = PipelineBackend::Metal;
    check(gx::shader_not_ready(base).action == gx::ShaderMissAction::DrawFallback);
    base.force_inline = true;
    check(gx::shader_not_ready(base).action == gx::ShaderMissAction::Wait);
  }

  // Cull modes 0, 1 and 2 agree. Mode 3 does not.
  for (uint32_t mode = 0; mode < 4; ++mode) {
    check(gx::cull_select(PipelineBackend::D3D12, mode) == d3d_cull_before(mode));
    check(gx::cull_select(PipelineBackend::D3D11, mode) == d3d_cull_before(mode));
    check(gx::cull_select(PipelineBackend::Vulkan, mode) == vulkan_cull_before(mode));
    check(gx::cull_select(PipelineBackend::OpenGL, mode) == opengl_cull_before(mode));
    check(gx::cull_select(PipelineBackend::Metal, mode) == metal_cull_before(mode));
  }
  check(gx::cull_select(PipelineBackend::D3D12, 3) == gx::CullSelect::CullBack);
  check(gx::cull_select(PipelineBackend::D3D11, 3) == gx::CullSelect::CullBack);
  check(gx::cull_select(PipelineBackend::Vulkan, 3) == gx::CullSelect::CullBack);
  check(gx::cull_select(PipelineBackend::OpenGL, 3) == gx::CullSelect::CullBoth);
  check(gx::cull_select(PipelineBackend::Metal, 3) == gx::CullSelect::SkipDraw);
  check(gx::cull_select(PipelineBackend::D3D12, 0) == gx::cull_select(PipelineBackend::OpenGL, 0));
  check(gx::cull_select(PipelineBackend::D3D12, 1) == gx::cull_select(PipelineBackend::Metal, 1));
  check(gx::cull_select(PipelineBackend::D3D12, 2) == gx::cull_select(PipelineBackend::Vulkan, 2));

  if (failures) {
    std::printf("pipeline_policy_test: %d checks failed\n", failures);
    return 1;
  }
  std::printf("pipeline_policy_test: %d inputs, D3D12 bytes match the pre-change oracle (%zu), "
              "D3D12/D3D11 disagree on %d, five backends disagree on %d\n",
              swept, d3d12_now.size(), d3d_pair_disagree, five_way_disagree);
  return 0;
}
