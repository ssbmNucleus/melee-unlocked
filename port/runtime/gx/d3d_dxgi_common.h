// SPDX-License-Identifier: GPL-2.0-or-later
#pragma once

#include "dxgi_paced_mode.h"
#include "pacing_diagnostics_win.h"
#include "render_options.h"
#include "vrr_detect.h"
#include "window.h"

#include <cstdio>
#include <cstring>
#include <d3dcompiler.h>
#include <xmmintrin.h>

namespace gx {

inline void resize_exclusive_target(IDXGISwapChain* swapchain, double cap) {
  Microsoft::WRL::ComPtr<IDXGIOutput> output;
  DXGI_OUTPUT_DESC desc{};
  if (SUCCEEDED(swapchain->GetContainingOutput(&output)) && SUCCEEDED(output->GetDesc(&desc))) {
    DXGI_MODE_DESC mode{};
    mode.Width = (UINT)(desc.DesktopCoordinates.right - desc.DesktopCoordinates.left);
    mode.Height = (UINT)(desc.DesktopCoordinates.bottom - desc.DesktopCoordinates.top);
    mode.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
    if (mode.Width >= 320 && mode.Height >= 240) {
      pick_paced_mode(output.Get(), cap, mode);
      swapchain->ResizeTarget(&mode);
    }
  }
}

inline void read_exclusive_size(IDXGISwapChain* swapchain, int& width, int& height) {
  Microsoft::WRL::ComPtr<IDXGIOutput> output;
  DXGI_OUTPUT_DESC desc{};
  if (SUCCEEDED(swapchain->GetContainingOutput(&output)) && SUCCEEDED(output->GetDesc(&desc))) {
    width = desc.DesktopCoordinates.right - desc.DesktopCoordinates.left;
    height = desc.DesktopCoordinates.bottom - desc.DesktopCoordinates.top;
  } else host::window_client_size(&width, &height);
}

// On the first sample or a failed query, line is ready to return. The backend
// formats the deltas on later samples, including its own diagnostics.
inline bool sample_display_timing(IDXGISwapChain* swapchain, const char* mode, bool& have_frame_stats,
                                  DXGI_FRAME_STATISTICS& last_frame_stats, char (&line)[256],
                                  UINT& shown, UINT& refreshes) {
  DXGI_FRAME_STATISTICS st{};
  const HRESULT hr = swapchain->GetFrameStatistics(&st);
  if (FAILED(hr)) {
    have_frame_stats = false;
    if (hr == DXGI_ERROR_FRAME_STATISTICS_DISJOINT)
      std::snprintf(line, sizeof line, "%s, display statistics reset (mode or output changed)", mode);
    else
      std::snprintf(line, sizeof line, "%s, no display statistics (0x%08X), usually because Windows composes the window with the desktop", mode, (unsigned)hr);
    return false;
  }
  if (!have_frame_stats) { have_frame_stats = true; last_frame_stats = st;
    std::snprintf(line, sizeof line, "%s, the display owns the frames (statistics start)", mode); return false; }
  shown = st.PresentCount - last_frame_stats.PresentCount;
  refreshes = st.SyncRefreshCount - last_frame_stats.SyncRefreshCount;
  last_frame_stats = st;
  return true;
}

// Each Direct3D renderer keeps its own cached performance-counter frequency.
static inline void update_dxgi_variable_refresh(IDXGISwapChain* swapchain, pacing_diag::WindowsRecorder& diagnostics,
                                                bool& readable, vrr::Detector& detector, double nominal_hz) {
  DXGI_FRAME_STATISTICS st{};
  HRESULT diagnostic_statistics_result = E_FAIL;
  readable = swapchain && SUCCEEDED(diagnostic_statistics_result = swapchain->GetFrameStatistics(&st));
  diagnostics.statistics(diagnostic_statistics_result, st);
  if (!readable) { detector.restart(); return; }
  static const double qpc_hz = [] { LARGE_INTEGER f{}; QueryPerformanceFrequency(&f); return f.QuadPart > 0 ? (double)f.QuadPart : 1e7; }();
  if (!detector.add({st.PresentCount, st.SyncRefreshCount, (double)st.SyncQPCTime.QuadPart / qpc_hz}, nominal_hz)) return;
  if (detector.state() == 1)
    host::log("display: variable refresh (G-Sync or FreeSync) is on: %.0f refreshes a second for %.0f frames on a %.0f Hz "
              "display; frame cap below %.0f fps, V-Sync follows the player's setting", detector.refreshes(), detector.shown(),
              nominal_hz, vrr::under_refresh(nominal_hz));
  else
    host::log("display: fixed refresh: %.0f refreshes a second for %.0f frames on a %.0f Hz display", detector.refreshes(),
              detector.shown(), nominal_hz);
  RenderOptions::live_variable_refresh().store(detector.state(), std::memory_order_relaxed);   // the automatic V-Sync reads it
}

// Atomically publish complete cache files. Concurrent instances may replace one
// another's cache, but cannot expose a truncated file to a reader.
inline void write_shader_cache_file(const std::string& path, const void* data, size_t size) {
  std::string temporary = path + "." + std::to_string(GetCurrentProcessId()) + ".tmp";
  FILE* file = std::fopen(temporary.c_str(), "wb");
  if (!file) return;
  bool ok = std::fwrite(data, 1, size, file) == size;
  ok = std::fclose(file) == 0 && ok;
  if (ok) ok = MoveFileExA(temporary.c_str(), path.c_str(), MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH) != 0;
  if (!ok) DeleteFileA(temporary.c_str());
}

inline bool load_shader_blob(const std::string& path, Microsoft::WRL::ComPtr<ID3DBlob>& blob) {
  FILE* f = std::fopen(path.c_str(), "rb");
  if (!f) return false;
  std::fseek(f, 0, SEEK_END); long n = std::ftell(f); std::fseek(f, 0, SEEK_SET);
  if (n <= 0 || n > (16 << 20) || FAILED(D3DCreateBlob((SIZE_T)n, &blob))) { std::fclose(f); return false; }
  bool ok = std::fread(blob->GetBufferPointer(), 1, (size_t)n, f) == (size_t)n;
  std::fclose(f);
  if (!ok) blob.Reset();
  return ok;
}

inline void save_shader_blob(const std::string& path, ID3DBlob* blob) {
  write_shader_cache_file(path, blob->GetBufferPointer(), blob->GetBufferSize());
}

struct FloatEnvironment {
  unsigned saved = _mm_getcsr();
  FloatEnvironment() { _mm_setcsr(0x1f80); }
  ~FloatEnvironment() { _mm_setcsr(saved); }
};

// Sample zero of the multisampled depth, written to the single-sample EFB depth.
inline bool compile_depth_resolve(Microsoft::WRL::ComPtr<ID3DBlob>& dvs, Microsoft::WRL::ComPtr<ID3DBlob>& dps,
                                  Microsoft::WRL::ComPtr<ID3DBlob>& derr) {
  const char* dr = "Texture2DMS<float> msdepth : register(t0);\n"
                   "float4 VS(uint id : SV_VertexID) : SV_Position { float2 p = float2((id << 1) & 2, id & 2); return float4(p * 2 - 1, 0, 1); }\n"
                   "float PS(float4 pos : SV_Position) : SV_Depth { return msdepth.Load(int2(pos.xy), 0); }\n";
  return SUCCEEDED(D3DCompile(dr, std::strlen(dr), nullptr, nullptr, nullptr, "VS", "vs_5_0", 0, 0, &dvs, &derr)) &&
         SUCCEEDED(D3DCompile(dr, std::strlen(dr), nullptr, nullptr, nullptr, "PS", "ps_5_0", 0, 0, &dps, &derr));
}

}  // namespace gx
