// Per-output VRR for a Vulkan window. IDXGIOutput::GetFrameStatistics is only
// guaranteed in fullscreen. When unavailable ask the display driver about the
// selected output, never infer VRR from system-wide ALLOW_TEARING support.
// SPDX-License-Identifier: GPL-2.0-or-later
#pragma once
#include <windows.h>
#include <dxgi.h>
#include <cstdlib>
#include <vector>

namespace gx::vrr {

// Public NVAPI interface IDs (nvapi_interface.h), NV_GET_VRR_INFO_V1.
// Load once, as with the Vulkan loader. No dependency on an installed SDK.
inline int nvidia_vrr(const char* name) {
  struct Info { unsigned version, flags, reserved[4]; };
  using Query = void* (__cdecl*)(unsigned);
  static auto query = []() -> Query {
    auto dll = LoadLibraryExW(L"nvapi64.dll", nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32);
    auto get = dll ? reinterpret_cast<Query>(GetProcAddress(dll, "nvapi_QueryInterface")) : nullptr;
    auto init = get ? reinterpret_cast<int (__cdecl*)()>(get(0x0150e828)) : nullptr;
    return init && init() == 0 ? get : nullptr;
  }();
  if (!query) return -1;
  static auto display = reinterpret_cast<int (__cdecl*)(const char*, unsigned*)>(query(0xae457190));
  static auto read = reinterpret_cast<int (__cdecl*)(unsigned, Info*)>(query(0xdf8fda57));
  unsigned id = 0;
  Info info{sizeof(Info) | (1u << 16)};
  if (!display || !read || display(name, &id) || read(id, &info)) return -1;
  return info.flags & 1;
}

// Windows ADL2 AdapterInfo and ADLDisplayInfo layouts (adl_structures.h).
// Logical adapters carry the GDI name. Only a connected, mapped display on
// that adapter counts, and only the gaming bit of the current use-case mask.
inline int amd_vrr(const char* name) {
  struct Adapter {
    int size, index;
    char udid[256];
    int bus, device, function, vendor;
    char adapter[256], display[256];
    int present, exists;
    char paths[3][256];
    int os_index;
  };
  struct Display {
    int logical, physical, adapter, physical_adapter, controller;
    char label[256], manufacturer[256];
    int type, output, connector, mask, flags;
  };
  static auto dll = LoadLibraryExW(L"atiadlxx.dll", nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32);
  if (!dll) return -1;
  using Alloc = void* (__stdcall*)(int);
  static auto create = reinterpret_cast<int (*)(Alloc, int, void**)>(GetProcAddress(dll, "ADL2_Main_Control_Create"));
  static auto destroy = reinterpret_cast<int (*)(void*)>(GetProcAddress(dll, "ADL2_Main_Control_Destroy"));
  static auto count = reinterpret_cast<int (*)(void*, int*)>(GetProcAddress(dll, "ADL2_Adapter_NumberOfAdapters_Get"));
  static auto adapters = reinterpret_cast<int (*)(void*, Adapter*, int)>(GetProcAddress(dll, "ADL2_Adapter_AdapterInfo_Get"));
  static auto displays = reinterpret_cast<int (*)(void*, int, int*, Display**, int)>(GetProcAddress(dll, "ADL2_Display_DisplayInfo_Get"));
  static auto state = reinterpret_cast<int (*)(void*, int, int, int*, int*, int*, int*)>(GetProcAddress(dll, "ADL2_Display_FreeSyncState_Get"));
  if (!create || !destroy || !count || !adapters || !displays || !state) return -1;
  void* ctx = nullptr;
  if (create([](int n) { return std::malloc(n); }, 1, &ctx)) return -1;
  struct Context { void* ctx; ~Context() { destroy(ctx); } } owner{ctx};
  int n = 0;
  if (count(ctx, &n) || n <= 0 || n > 256) return -1;
  std::vector<Adapter> list(n);
  if (adapters(ctx, list.data(), int(n * sizeof(Adapter)))) return -1;
  for (const auto& a : list) {
    if (!a.present || _stricmp(a.display, name)) continue;
    Display* d = nullptr;
    int size = 0, result = -1;
    if (!displays(ctx, a.index, &size, &d, 0) && d) {
      for (int i = 0; i < size; ++i) {
        if (d[i].adapter != a.index || (d[i].flags & 3) != 3) continue;
        int current = 0, def = 0, low = 0, high = 0;
        if (!state(ctx, a.index, d[i].logical, &current, &def, &low, &high))
          result = (current & 4) != 0;
      }
    }
    std::free(d);
    return result;
  }
  return -1;
}

inline int driver_vrr(IDXGIOutput* output) {
  DXGI_OUTPUT_DESC desc{};
  char name[64]{};
  if (!output || FAILED(output->GetDesc(&desc)) ||
      !WideCharToMultiByte(CP_ACP, 0, desc.DeviceName, -1, name, sizeof name, nullptr, nullptr)) return -1;
  const int nv = nvidia_vrr(name);
  return nv >= 0 ? nv : amd_vrr(name);
}
}  // namespace gx::vrr
