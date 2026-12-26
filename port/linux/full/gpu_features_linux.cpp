// Linux video memory readings and frame capture requests.
// SPDX-License-Identifier: GPL-2.0-or-later
#include "gx_d3d12.h"
#include "render_options.h"
#include "gpu_readings.h"
#include <atomic>

namespace gx {
// The Vulkan renderer measures it (gpu_readings.h); OpenGL does not, and reads 0.
bool vram_usage(float* used_gb, float* total_gb) { return gpu_readings::vram(used_gb, total_gb); }
// F2: the next frames are captured; the OpenGL renderer reads the shared request count.
namespace { std::atomic<unsigned> g_capture_request{0}; }
unsigned gx_capture_request() { return g_capture_request.load(std::memory_order_relaxed); }
void gx_capture_request_set(unsigned frames) { g_capture_request.store(frames, std::memory_order_relaxed); }
void request_frame_capture(unsigned frames) { gx_capture_request_set(frames); }
}  // namespace gx
