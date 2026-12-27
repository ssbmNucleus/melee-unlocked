// Replay one recorded frame through one Direct3D backend on WARP and write the presented PPM.
// Built twice (FRAME_REPLAY_D3D11 / FRAME_REPLAY_D3D12). The two backends share no process: each
// defines its own internal helpers.
// SPDX-License-Identifier: GPL-2.0-or-later
#include "host_diagnostics.h"
#include <windows.h>
#include "frame_record.h"
#include "border_art.h"
#include "host_options.h"
#include "host_exit.h"
#if FRAME_REPLAY_D3D12
#include "gx_d3d12.h"
#elif FRAME_REPLAY_D3D11
#include "gx_d3d11.h"
#else
#error "FRAME_REPLAY_D3D11 or FRAME_REPLAY_D3D12"
#endif
#include <cstdio>
#include <cstdlib>
#include <stdexcept>
#include <string>

#define MU_TEST_RENDERER_HOST
#include "test_fixtures.h"
#undef MU_TEST_RENDERER_HOST

namespace host {
bool window_keep_hidden() { return true; }
Options options;
void set_device_loss_notice(const std::string&) {}
}
#if FRAME_REPLAY_D3D11
namespace gx {
unsigned gx_capture_request() { return 0; }
void gx_capture_request_set(unsigned) {}
}
#endif
static void usage() {
  std::fprintf(stderr, "usage: frame_replay --render <frame.mfr1> <out.ppm> --frames N --cache dir [--crt look]\n");
}

int main(int argc, char** argv) {
  std::string in, out, cache = "frame-replay-cache";
  unsigned frames = 16;
  for (int i = 1; i < argc; ++i) {
    const std::string arg = argv[i];
    auto need = [&](const char* flag) -> const char* {
      if (i + 1 >= argc) throw std::runtime_error(std::string(flag) + " needs a value");
      return argv[++i];
    };
    if (arg == "--render") in = need("--render");
    else if (arg == "--frames") frames = (unsigned)std::strtoul(need("--frames"), nullptr, 10);
    else if (arg == "--cache") cache = need("--cache");
    else if (arg == "--crt") gx::RenderOptions::live_crt_filter() = std::atoi(need("--crt"));
    else if (out.empty() && !in.empty()) out = arg;
    else { usage(); return 2; }
  }
  if (in.empty() || out.empty() || frames == 0) { usage(); return 2; }
  HWND window = nullptr;
  try {
    _putenv_s("MELEE_FRAME_WARP", "1");
    std::string error;
    gx::Frame frame;
    if (!gx::frame_record::load(in, frame, &error)) throw std::runtime_error(error);
    WNDCLASSW wc{};
    wc.lpfnWndProc = DefWindowProcW;
    wc.hInstance = GetModuleHandleW(nullptr);
    wc.lpszClassName = L"MeleeFrameReplay";
    RegisterClassW(&wc);
    window = CreateWindowW(wc.lpszClassName, L"Frame replay", WS_OVERLAPPEDWINDOW, 0, 0, 640, 480,
                           nullptr, nullptr, wc.hInstance, nullptr);
    if (!window) throw std::runtime_error("hidden window creation");
    gx::RenderOptions options;
    options.efb_scale = 1;
    options.capture_frame = frames;
    options.capture_path = out;
    options.shader_cache = cache;
    options.vsync = false;
#if FRAME_REPLAY_D3D12
    std::unique_ptr<gx::Backend> renderer(gx::create_d3d12_backend(window, 640, 480, options));
#else
    std::unique_ptr<gx::Backend> renderer(gx::create_d3d11_backend(window, 640, 480, options));
    if (!renderer) throw std::runtime_error("D3D11 did not start");
#endif
    uint32_t ready = 0;
    for (unsigned n = 1; n <= frames; ++n) {
      frame.sequence = n;
      renderer->submit_frame(frame);
      if (gx::RenderOptions::live_crt_filter()) Sleep(100);   // its shader compiles on another thread
      MSG msg;
      while (PeekMessageW(&msg, nullptr, 0, 0, PM_REMOVE)) { TranslateMessage(&msg); DispatchMessageW(&msg); }
      ready = 0;
      for (const gx::DrawCall& draw : frame.draws) ready += draw.cached_pipeline != nullptr;
    }
    uint32_t pipelines = 0;
#if FRAME_REPLAY_D3D12
    gx::d3d12_stats(renderer.get(), nullptr, &pipelines, nullptr);
#else
    gx::d3d11_stats(renderer.get(), nullptr, &pipelines, nullptr);
#endif
    renderer.reset();
    DestroyWindow(window);
    window = nullptr;
    std::printf("captured %s draws %u/%u pipelines %u\n", out.c_str(), ready, (unsigned)frame.draws.size(), pipelines);
    return 0;
  } catch (const std::exception& error) {
    if (window) DestroyWindow(window);
    std::fprintf(stderr, "%s\n", error.what());
    return 1;
  }
}
