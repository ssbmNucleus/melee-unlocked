// Vulkan renderer for the shared GX command decoder.
// The generated GX shaders (gx_shader.cpp, HLSL) stay the single TEV/lighting implementation:
// Windows compiles them to SPIR-V with the DirectX Shader Compiler the game already ships
// (dxcompiler.dll), Linux with glslangValidator as the OpenGL renderer does. The loader (vulkan-1 /
// libvulkan.so.1) is opened at run time, so a machine without Vulkan still starts on another backend.
// What it draws follows the Direct3D 12 renderer: the EFB at the internal scale, EFB copies into
// textures keyed by their address, and the shared present pass (present_shader.h: box averaging and border art) onto the window. Pacing follows it too: two
// frames in flight, the presentation loop's deadline, and per-output statistics for the
// G-Sync / FreeSync verdict (vrr_detect.h, vblank_clock.h); a present wait (VK_KHR_present_wait) is
// there for measurement, off by default.
// SPDX-License-Identifier: GPL-2.0-or-later
#include "host_diagnostics.h"
#define VK_NO_PROTOTYPES
#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#define VK_USE_PLATFORM_WIN32_KHR
#include <windows.h>
#include <dxgi1_6.h>
#include <dxcapi.h>
#include <wrl/client.h>
#else
#include <dlfcn.h>
#include <unistd.h>
#ifdef __APPLE__
#include <mach-o/dyld.h>
#endif
#endif
#include <vulkan/vulkan.h>
#include "gx_vulkan.h"
#include "replay_record.h"
#include "efb_scale.h"
#include "gx_shader.h"
#include "pipeline_policy.h"
#include "gx_texture.h"
#include "crt_shader.h"
#include "present_shader.h"
#include "vulkan_recipes.h"
#include "vulkan_shader_cache.h"
#include "host_exit.h"
#include "host_log.h"
#include "host_options.h"
#include "host_timing.h"
#include "test_env.h"
#include <exception>
#include <string>
#include <string_view>
#include "pipeline_cache_store.h"
#include "progress_frame.h"
#include "slippi_host.h"
#include "window.h"
#include "sim_work.h"
#include "fullscreen_state.h"
#include "vrr_detect.h"
#include "gpu_readings.h"
#include "border_art.h"
#include "gx_backend.h"   // solver_pair_counter, for the "gpu:" line
#ifdef _WIN32
#include "vblank_clock.h"
#include "vrr_output_win.h"
#endif
#ifdef GX_PC_SETTINGS
#include "pc_settings.h"
#include "pc_settings_shared.h"
#include "texture_replacements.h"
#include "imgui.h"
#include "backends/imgui_impl_vulkan.h"
#endif
#include <algorithm>
#include <array>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <chrono>
#include <fstream>
#include <future>
#include <map>
#include <memory>
#include <sstream>
#include <stdexcept>
#include <unordered_map>
#include <unordered_set>
#include <mutex>
#include <atomic>
#include <thread>
#include <condition_variable>
#include <deque>
#include <vector>

namespace gx {
#if defined(__linux__)
// gx_dxc_linux.cpp: DXC from libdxcompiler.so, the same compiler and arguments as Windows.
bool linux_dxc_available();
std::vector<uint32_t> linux_dxc_spirv(const std::string& hlsl, const std::vector<std::wstring>& arguments, std::string* error);
#endif
namespace {

// ---- Loader -------------------------------------------------------------------------------------

#define MU_VK_GLOBAL(X) X(vkCreateInstance) X(vkEnumerateInstanceExtensionProperties) X(vkEnumerateInstanceVersion)
// Extension functions load as null when the extension is not enabled; every use checks first.
#ifdef _WIN32
#define MU_VK_SURFACE_PLATFORM(X) X(vkCreateWin32SurfaceKHR) X(vkGetPhysicalDeviceSurfacePresentModes2EXT)
#define MU_VK_DEVICE_PLATFORM(X) X(vkAcquireFullScreenExclusiveModeEXT) X(vkReleaseFullScreenExclusiveModeEXT)
#else
#define MU_VK_SURFACE_PLATFORM(X)
#define MU_VK_DEVICE_PLATFORM(X) X(vkGetRefreshCycleDurationGOOGLE) X(vkGetPastPresentationTimingGOOGLE)
#endif
#define MU_VK_INSTANCE(X) X(vkDestroyInstance) X(vkEnumeratePhysicalDevices) X(vkGetPhysicalDeviceProperties) \
  X(vkGetPhysicalDeviceQueueFamilyProperties) X(vkGetPhysicalDeviceMemoryProperties) X(vkGetPhysicalDeviceFeatures) \
  X(vkCreateDevice) X(vkGetDeviceProcAddr) X(vkDestroySurfaceKHR) X(vkGetPhysicalDeviceSurfaceSupportKHR) \
  X(vkGetPhysicalDeviceSurfaceCapabilitiesKHR) X(vkGetPhysicalDeviceSurfaceFormatsKHR) \
  X(vkGetPhysicalDeviceSurfacePresentModesKHR) X(vkEnumerateDeviceExtensionProperties) X(vkGetPhysicalDeviceFeatures2) \
  X(vkGetPhysicalDeviceMemoryProperties2) X(vkCreateDebugUtilsMessengerEXT) X(vkDestroyDebugUtilsMessengerEXT) MU_VK_SURFACE_PLATFORM(X)
#define MU_VK_DEVICE(X) X(vkDestroyDevice) X(vkGetDeviceQueue) X(vkCreateSwapchainKHR) X(vkDestroySwapchainKHR) \
  X(vkGetSwapchainImagesKHR) X(vkAcquireNextImageKHR) X(vkQueuePresentKHR) X(vkQueueSubmit) X(vkQueueWaitIdle) \
  X(vkDeviceWaitIdle) X(vkCreateCommandPool) X(vkDestroyCommandPool) X(vkAllocateCommandBuffers) X(vkResetCommandPool) \
  X(vkBeginCommandBuffer) X(vkEndCommandBuffer) X(vkCreateFence) X(vkDestroyFence) X(vkWaitForFences) X(vkResetFences) \
  X(vkCreateSemaphore) X(vkDestroySemaphore) X(vkCreateBuffer) X(vkDestroyBuffer) X(vkGetBufferMemoryRequirements) \
  X(vkAllocateMemory) X(vkFreeMemory) X(vkBindBufferMemory) X(vkMapMemory) X(vkUnmapMemory) X(vkCreateImage) \
  X(vkDestroyImage) X(vkGetImageMemoryRequirements) X(vkBindImageMemory) X(vkCreateImageView) X(vkDestroyImageView) \
  X(vkCreateSampler) X(vkDestroySampler) X(vkCreateShaderModule) X(vkDestroyShaderModule) X(vkCreatePipelineLayout) \
  X(vkDestroyPipelineLayout) X(vkCreateDescriptorSetLayout) X(vkDestroyDescriptorSetLayout) X(vkCreateDescriptorPool) \
  X(vkDestroyDescriptorPool) X(vkResetDescriptorPool) X(vkAllocateDescriptorSets) X(vkUpdateDescriptorSets) \
  X(vkCreateGraphicsPipelines) X(vkDestroyPipeline) X(vkCreatePipelineCache) X(vkDestroyPipelineCache) \
  X(vkGetPipelineCacheData) X(vkCmdBeginRendering) X(vkCmdEndRendering) X(vkCmdPipelineBarrier) X(vkCmdBindPipeline) \
  X(vkCmdBindDescriptorSets) X(vkCmdBindVertexBuffers) X(vkCmdBindIndexBuffer) X(vkCmdSetViewport) X(vkCmdSetScissor) \
  X(vkCmdDrawIndexed) X(vkCmdDraw) X(vkCmdClearAttachments) X(vkCmdCopyBufferToImage) X(vkCmdCopyImageToBuffer) X(vkCmdCopyImage) \
  X(vkCmdPushConstants) X(vkWaitForPresentKHR) X(vkCreateQueryPool) X(vkDestroyQueryPool) X(vkCmdResetQueryPool) \
  X(vkCmdWriteTimestamp) X(vkGetQueryPoolResults) X(vkGetFenceStatus) X(vkCmdPushDescriptorSetKHR) MU_VK_DEVICE_PLATFORM(X)

#define MU_VK_DECLARE(name) PFN_##name name = nullptr;
MU_VK_GLOBAL(MU_VK_DECLARE)
MU_VK_INSTANCE(MU_VK_DECLARE)
MU_VK_DEVICE(MU_VK_DECLARE)
PFN_vkGetInstanceProcAddr vkGetInstanceProcAddr = nullptr;

bool load_loader() {
  static const bool loaded = [] {
#ifdef _WIN32
    HMODULE library = LoadLibraryW(L"vulkan-1.dll");
    if (!library) return false;
    vkGetInstanceProcAddr = (PFN_vkGetInstanceProcAddr)(void*)GetProcAddress(library, "vkGetInstanceProcAddr");
#else
#ifdef __APPLE__
    void* library = dlopen(moltenvk_library(), RTLD_NOW | RTLD_LOCAL);
#else
    void* library = dlopen("libvulkan.so.1", RTLD_NOW | RTLD_LOCAL);
    if (!library) library = dlopen("libvulkan.so", RTLD_NOW | RTLD_LOCAL);
#endif
    if (!library) return false;
    vkGetInstanceProcAddr = (PFN_vkGetInstanceProcAddr)dlsym(library, "vkGetInstanceProcAddr");
#endif
    if (!vkGetInstanceProcAddr) return false;
#define MU_VK_LOAD_GLOBAL(name) name = (PFN_##name)vkGetInstanceProcAddr(nullptr, #name);
    MU_VK_GLOBAL(MU_VK_LOAD_GLOBAL)
    return vkCreateInstance && vkEnumerateInstanceExtensionProperties;
  }();
  return loaded;
}
void load_instance(VkInstance instance) {
#define MU_VK_LOAD_INSTANCE(name) name = (PFN_##name)vkGetInstanceProcAddr(instance, #name);
  MU_VK_INSTANCE(MU_VK_LOAD_INSTANCE)
}
void load_device(VkDevice device) {
#define MU_VK_LOAD_DEVICE(name) name = (PFN_##name)vkGetDeviceProcAddr(device, #name);
  MU_VK_DEVICE(MU_VK_LOAD_DEVICE)
}

struct DeviceLost : std::runtime_error { using std::runtime_error::runtime_error; };

void check(VkResult r, const char* what) {
  if (r == VK_ERROR_DEVICE_LOST) {
    cache_store::freeze();   // never publish a cache from a process after a driver reset
    throw DeviceLost(what);
  }
  if (r != VK_SUCCESS) throw std::runtime_error(std::string("vulkan: ") + what + " failed (" + std::to_string((int)r) + ")");
}

// ---- Shaders: HLSL to SPIR-V ----------------------------------------------------------------------

// Bindings shared by every GX program: b0 VSBlock and b1 PSBlock (dynamic uniform buffers), the
// eight textures as one array at 2 and the eight samplers at 3 (register shifts below).
constexpr uint32_t kBindingVS = 0, kBindingPS = 1, kBindingTex = 2, kBindingSamp = 3;

// The Vulkan namespace under the shader cache folder (--shader-cache, "shadercache" by default, as the
// Direct3D renderers use it). It was always "shadercache" beside the working folder, which the Mac app
// (it passes its own folder, outside the read-only bundle) and the tests could not move.
std::mutex g_cache_mutex;
std::filesystem::path g_cache_root = "shadercache";
// The evidence trace records the source frame even when a worker builds ahead of presentation.
struct PipelineTraceFrame {
  uint64_t sequence = 0;
  unsigned major = 0, minor = 0;
  int64_t match = -1;
};
thread_local PipelineTraceFrame pipeline_trace_frame;
double pipeline_trace_start() {
  static const bool enabled = host::test_env::getenv("MELEE_TEST_VK_PIPELINE_TRACE") != nullptr;
  return enabled ? host::now_seconds() : 0.0;
}
void trace_pipeline(double start, const char* kind, uint64_t vs = 0, uint64_t ps = 0,
                    uint32_t state = 0, unsigned feedback = 0) {
  if (!start) return;
  const double finish = host::now_seconds();
  const auto& f = pipeline_trace_frame;
  host::log("vkpipe,%s,%llu,%u,%u,%lld,%016llx,%016llx,%08x,%u,%.6f,%.3f", kind,
            static_cast<unsigned long long>(f.sequence), f.major, f.minor, static_cast<long long>(f.match),
            static_cast<unsigned long long>(vs), static_cast<unsigned long long>(ps), state, feedback,
            start, (finish - start) * 1000.0);
}
std::filesystem::path shader_cache_dir() {
  std::lock_guard<std::mutex> lock(g_cache_mutex);   // the render thread and the pipeline worker both ask
  static std::filesystem::path made;
  const std::filesystem::path p = g_cache_root / "vulkan-v1";
  if (p != made) { std::error_code ec; std::filesystem::create_directories(p, ec); made = p; }
  return p;
}

#ifdef _WIN32
struct Dxc {
  Microsoft::WRL::ComPtr<IDxcUtils> utils;
  Microsoft::WRL::ComPtr<IDxcCompiler3> compiler;
};
Dxc* dxc() {
  static Dxc* instance = [] () -> Dxc* {
    HMODULE module = LoadLibraryW(L"dxcompiler.dll");
    if (!module) { host::log("vulkan: dxcompiler.dll is missing beside the game"); return nullptr; }
    auto create = (DxcCreateInstanceProc)(void*)GetProcAddress(module, "DxcCreateInstance");
    auto* d = new Dxc;
    if (!create || FAILED(create(CLSID_DxcUtils, IID_PPV_ARGS(&d->utils))) || FAILED(create(CLSID_DxcCompiler, IID_PPV_ARGS(&d->compiler)))) {
      host::log("vulkan: the shader compiler did not start"); delete d; return nullptr;
    }
    return d;
  }();
  return instance;
}
// present: the shared present pass (present_shader.h): b0 at 0, t0 at 1, s0 at 2, and the
// vertex shader's Direct3D clip space flipped for Vulkan.
std::vector<uint32_t> compile_hlsl(const std::string& hlsl, bool vertex, std::string* error, const char* entry = "main", bool present = false) {
  static std::mutex dxc_mutex;
  std::lock_guard<std::mutex> lock(dxc_mutex);
  Dxc* d = dxc();
  if (!d) { *error = "no shader compiler"; return {}; }
  DxcBuffer source{hlsl.data(), hlsl.size(), DXC_CP_UTF8};
  const std::wstring wentry(entry, entry + std::strlen(entry));
  std::vector<const wchar_t*> args = {L"-spirv", L"-E", wentry.c_str(), L"-T", vertex ? L"vs_6_0" : L"ps_6_0", L"-fspv-target-env=vulkan1.3",
                                      L"-fvk-b-shift", L"0", L"0", L"-fvk-t-shift", present ? L"1" : L"2", L"0",
                                      L"-fvk-s-shift", present ? L"2" : L"3", L"0", L"-O3", L"-Wno-ignored-attributes"};
  if (present && vertex) args.push_back(L"-fvk-invert-y");
  Microsoft::WRL::ComPtr<IDxcResult> result;
  if (FAILED(d->compiler->Compile(&source, args.data(), (UINT32)args.size(), nullptr, IID_PPV_ARGS(&result)))) { *error = "compile call failed"; return {}; }
  HRESULT status = E_FAIL; result->GetStatus(&status);
  if (FAILED(status)) {
    Microsoft::WRL::ComPtr<IDxcBlobUtf8> errors;
    result->GetOutput(DXC_OUT_ERRORS, IID_PPV_ARGS(&errors), nullptr);
    *error = errors && errors->GetStringLength() ? std::string(errors->GetStringPointer(), errors->GetStringLength()) : "unknown error";
    return {};
  }
  Microsoft::WRL::ComPtr<IDxcBlob> object;
  result->GetOutput(DXC_OUT_OBJECT, IID_PPV_ARGS(&object), nullptr);
  if (!object || object->GetBufferSize() % 4) { *error = "no SPIR-V output"; return {}; }
  std::vector<uint32_t> words(object->GetBufferSize() / 4);
  std::memcpy(words.data(), object->GetBufferPointer(), object->GetBufferSize());
  return words;
}
#else
// glslangValidator writes raw SPIR-V to a process-specific temporary file.
std::vector<uint32_t> read_compiled_spirv(const std::filesystem::path& path) {
  std::ifstream f(path, std::ios::binary);
  if (!f) return {};
  std::string bytes((std::istreambuf_iterator<char>(f)), {});
  if (bytes.size() < spirv_cache::kMinSpirvBytes || bytes.size() % sizeof(uint32_t)) return {};
  std::vector<uint32_t> words(bytes.size() / sizeof(uint32_t));
  std::memcpy(words.data(), bytes.data(), bytes.size());
  return words[0] == spirv_cache::kSpirvMagic ? words : std::vector<uint32_t>{};
}

std::vector<uint32_t> compile_hlsl(const std::string& hlsl, bool vertex, std::string* error, const char* entry = "main", bool present = false) {
#if defined(__linux__)
  // DXC first (bin/libdxcompiler.so): the Windows compiler and arguments, so the same SPIR-V.
  if (linux_dxc_available()) {
    const std::wstring wentry(entry, entry + std::strlen(entry));
    std::vector<std::wstring> args = {L"-spirv", L"-E", wentry, L"-T", vertex ? L"vs_6_0" : L"ps_6_0", L"-fspv-target-env=vulkan1.3",
                                      L"-fvk-b-shift", L"0", L"0", L"-fvk-t-shift", present ? L"1" : L"2", L"0",
                                      L"-fvk-s-shift", present ? L"2" : L"3", L"0", L"-O3", L"-Wno-ignored-attributes"};
    if (present && vertex) args.push_back(L"-fvk-invert-y");
    std::string dxc_error;
    std::vector<uint32_t> words;
    {
      static std::mutex dxc_mutex;
      std::lock_guard<std::mutex> lock(dxc_mutex);
      words = linux_dxc_spirv(hlsl, args, &dxc_error);
    }
    if (!words.empty()) return words;
    host::log("vulkan: DXC could not compile a shader (%s), trying glslangValidator", dxc_error.substr(0, 300).c_str());
  }
#endif
  const auto dir = shader_cache_dir();
  static std::atomic<unsigned> next_compile{0};
  const std::string stem = (dir / ("tmp-" + std::to_string(getpid()) + "-" + std::to_string(next_compile++))).string();
  const std::string in = stem + ".hlsl", out = stem + ".spv", log = stem + ".log";
  { std::ofstream f(in, std::ios::binary); f << hlsl; }
  // The release ships glslangValidator in bin/ beside the program (as the OpenGL renderer uses it);
  // a system copy is the fallback. Run by name alone, a system without glslang could not start Vulkan.
  static const std::string tool = [] {
    std::error_code ec;
#ifdef __APPLE__
    char path[4096]; uint32_t size = sizeof path;
    const std::filesystem::path exe = _NSGetExecutablePath(path, &size) == 0 ? std::filesystem::path(path) : std::filesystem::path();
    if (exe.empty()) ec = std::make_error_code(std::errc::no_such_file_or_directory);
#else
    const auto exe = std::filesystem::read_symlink("/proc/self/exe", ec);
#endif
    std::filesystem::path shipped;
    if (!ec)   // bin/ beside the program (Linux), or the app bundle's Resources/bin (Mac)
      for (const auto& candidate : {exe.parent_path() / "bin" / "glslangValidator", exe.parent_path().parent_path() / "Resources" / "bin" / "glslangValidator"})
        if (std::filesystem::is_regular_file(candidate, ec)) { shipped = candidate; break; }
    return !shipped.empty() ? "'" + shipped.string() + "'" : std::string("glslangValidator");
  }();
  const std::string command = tool + " -D -V -e " + entry + " -S " + (vertex ? "vert" : "frag") +
      " --target-env vulkan1.3 --auto-map-locations --shift-UBO-binding 0 --shift-texture-binding " + (present ? "1" : "2") +
      " --shift-sampler-binding " + (present ? "2" : "3") + (present && vertex ? " --invert-y" : "") + " -o '" +
      out + "' '" + in + "' > '" + log + "' 2>&1";
  const int code = std::system(command.c_str());
  std::vector<uint32_t> words = code == 0 ? read_compiled_spirv(out) : std::vector<uint32_t>{};
  if (words.empty()) { std::ifstream f(log); *error = std::string((std::istreambuf_iterator<char>(f)), {}); if (error->empty()) *error = "glslangValidator is not installed"; }
  std::error_code ec; std::filesystem::remove(in, ec); std::filesystem::remove(out, ec); std::filesystem::remove(log, ec);
  return words;
}
#endif

// SPIR-V for one HLSL source, from the disk cache when it was compiled before.
uint64_t spirv_hash(const std::string& hlsl, bool vertex, const char* entry = "main", bool present = false) {
  uint64_t hash = hash_bytes(hlsl.data(), hlsl.size()) ^ (vertex ? 0x5653ull : 0x5053ull);
  return hash ^ (hash_bytes(entry, std::strlen(entry)) * 31 + (present ? 0x7071ull : 0));
}
std::filesystem::path spirv_path(uint64_t hash, bool vertex) {
  char name[40]; std::snprintf(name, sizeof name, "%s-%016llx.spvc", vertex ? "vs" : "ps", (unsigned long long)hash);
  return shader_cache_dir() / name;
}
std::vector<uint32_t> spirv_for(const std::string& hlsl, bool vertex, const char* entry = "main", bool present = false) {
  const auto path = spirv_path(spirv_hash(hlsl, vertex, entry, present), vertex);
  // The offline recorder uses these sources to build both compiler variants from the same draws.
  static const char* sources = host::test_env::getenv("MELEE_TEST_VK_SHADER_SOURCES");
  if (sources) {
    auto source = std::filesystem::u8path(sources) / path.filename();
    source.replace_extension(".hlsl");
    if (std::error_code ec; !std::filesystem::exists(source, ec))
      std::ofstream(source, std::ios::binary) << hlsl;
  }
  std::vector<uint32_t> words = spirv_cache::read(path);
  if (!words.empty()) return words;
  std::string error;
  words = compile_hlsl(hlsl, vertex, &error, entry, present);
  if (words.empty()) throw std::runtime_error("vulkan: shader compile failed: " + error.substr(0, 600));
  spirv_cache::write(path, words);
  return words;
}

const char* shader_compiler() {
#if defined(_WIN32)
  return "dxc";
#elif defined(__linux__)
  return linux_dxc_available() ? "dxc" : "glslang";
#else
  return "glslang";
#endif
}

uint64_t seed_identity() {
#ifndef GX_VK_SHADER_ABI
#define GX_VK_SHADER_ABI "unversioned"
#endif
  constexpr std::string_view abi = GX_VK_SHADER_ABI;
  return hash_bytes(abi.data(), abi.size());
}

uint64_t recipe_identity() {
#ifndef MELEE_PORT_VERSION
#define MELEE_PORT_VERSION "dev"
#endif
  constexpr std::string_view version = MELEE_PORT_VERSION;
  const std::string_view compiler = shader_compiler();
  return seed_identity() ^ hash_bytes(version.data(), version.size()) ^ hash_bytes(compiler.data(), compiler.size());
}

// The fixed passes: an EFB region into a copy texture, and the frame onto the window.
const char* kBlitShader = R"(
[[vk::push_constant]] struct PC { float4 rect; float4 box; int4 kind; } pc;
[[vk::binding(0)]] Texture2D src;
[[vk::binding(1)]] SamplerState samp;
struct V { float4 pos : SV_Position; float2 uv : TEXCOORD0; };
#ifdef VERTEX
V main(uint id : SV_VertexID) {
  float2 p = float2((id << 1) & 2, id & 2);
  V o; o.pos = float4(p * 2 - 1, 0, 1); o.uv = pc.rect.zw + p * pc.rect.xy; return o;
}
#else
float4 main(V i) : SV_Target {
  if (pc.kind.x == 3) {   // the window: the frame region averaged over each output pixel
    int nx = pc.kind.y, ny = pc.kind.z;
    if (nx <= 1 && ny <= 1) return float4(src.SampleLevel(samp, i.uv, 0).rgb, 1);
    float2 foot = pc.box.xy;
    float4 acc = 0;
    for (int y = 0; y < ny; ++y)
      for (int x = 0; x < nx; ++x)
        acc += src.SampleLevel(samp, i.uv + (float2(x, y) + 0.5) / float2(nx, ny) * foot - 0.5 * foot, 0);
    return float4(acc.rgb / (nx * ny), 1);
  }
  float4 c = src.SampleLevel(samp, i.uv, 0);
  if (pc.kind.x == 1) c.a = 1;
  if (pc.kind.x == 2) {
    uint z = min(uint((1 - c.r) * 16777216.0), 0xFFFFFFu);
    c = float4(float3((z >> 16) & 255u, (z >> 8) & 255u, z & 255u) / 255.0, 1);
  }
  return c;
}
#endif
)";
struct BlitConstants { float rect[4]; float box[4]; int32_t kind[4]; };

#ifdef _WIN32
const char* kSdrToScRgbShader = R"(
[[vk::push_constant]] struct PC { float4 rect; float4 box; int4 kind; } pc;
[[vk::binding(0)]] Texture2D src;
float4 main(float4 pos : SV_Position) : SV_Target {
  float3 s = src.Load(int3(int2(pos.xy), 0)).rgb;
  float3 color = lerp(s / 12.92, pow((s + 0.055) / 1.055, 2.4), step(0.04045, s));
  return float4(color * pc.box.x, 1);
}
)";

std::optional<bool> desktop_hdr(IDXGIFactory1* factory, HMONITOR monitor, Microsoft::WRL::ComPtr<IDXGIOutput>& selected) {
  using Microsoft::WRL::ComPtr;
  ComPtr<IDXGIAdapter1> adapter;
  for (UINT a = 0; factory->EnumAdapters1(a, adapter.ReleaseAndGetAddressOf()) == S_OK; ++a) {
    ComPtr<IDXGIOutput> output;
    for (UINT o = 0; adapter->EnumOutputs(o, output.ReleaseAndGetAddressOf()) == S_OK; ++o) {
      DXGI_OUTPUT_DESC desc{};
      if (FAILED(output->GetDesc(&desc)) || desc.Monitor != monitor) continue;
      selected = output;
      ComPtr<IDXGIOutput6> output6;
      DXGI_OUTPUT_DESC1 color{};
      if (SUCCEEDED(output.As(&output6)) && SUCCEEDED(output6->GetDesc1(&color)))
        return color.ColorSpace == DXGI_COLOR_SPACE_RGB_FULL_G2084_NONE_P2020;
      return std::nullopt;
    }
  }
  return std::nullopt;
}

float desktop_sdr_white(HMONITOR monitor) {
  MONITORINFOEXW info{};
  info.cbSize = sizeof(info);
  if (!GetMonitorInfoW(monitor, &info)) return 1.0f;
  // DisplayConfig names the desktop source and takes the white-level query on the physical target.
  for (int attempt = 0; attempt < 3; ++attempt) {
    UINT32 paths = 0, modes = 0;
    if (GetDisplayConfigBufferSizes(QDC_ONLY_ACTIVE_PATHS, &paths, &modes) != ERROR_SUCCESS) break;
    std::vector<DISPLAYCONFIG_PATH_INFO> path(paths);
    std::vector<DISPLAYCONFIG_MODE_INFO> mode(modes);
    const LONG result = QueryDisplayConfig(QDC_ONLY_ACTIVE_PATHS, &paths, path.data(), &modes, mode.data(), nullptr);
    if (result == ERROR_INSUFFICIENT_BUFFER) continue;   // topology changed during the query
    if (result != ERROR_SUCCESS) break;
    for (UINT32 i = 0; i < paths; ++i) {
      const auto& source = path[i].sourceInfo;
      const auto& target = path[i].targetInfo;
      DISPLAYCONFIG_SOURCE_DEVICE_NAME name{{DISPLAYCONFIG_DEVICE_INFO_GET_SOURCE_NAME, sizeof(name), source.adapterId, source.id}};
      if (DisplayConfigGetDeviceInfo(&name.header) != ERROR_SUCCESS || lstrcmpiW(name.viewGdiDeviceName, info.szDevice) != 0) continue;
      DISPLAYCONFIG_SDR_WHITE_LEVEL white{{DISPLAYCONFIG_DEVICE_INFO_GET_SDR_WHITE_LEVEL, sizeof(white), target.adapterId, target.id}};
      if (DisplayConfigGetDeviceInfo(&white.header) == ERROR_SUCCESS && white.SDRWhiteLevel != 0)
        return white.SDRWhiteLevel / 1000.0f;   // Windows reports thousandths of the scRGB reference white (80 nits)
    }
    break;
  }
  return 1.0f;
}
#endif

// ---- Memory -------------------------------------------------------------------------------------

// Images share large blocks (Melee keeps thousands of textures alive, more than a driver's limit of
// separate allocations). A block is handed back when its last image is gone.
struct Allocation { VkDeviceMemory memory = VK_NULL_HANDLE; VkDeviceSize offset = 0; int block = -1; VkDeviceSize size = 0; };

class Heap {
 public:
  void init(VkDevice device, VkPhysicalDevice physical) {
    device_ = device; vkGetPhysicalDeviceMemoryProperties(physical, &props_);
  }
  uint32_t type(uint32_t bits, VkMemoryPropertyFlags want) const {
    for (uint32_t i = 0; i < props_.memoryTypeCount; ++i)
      if ((bits & (1u << i)) && (props_.memoryTypes[i].propertyFlags & want) == want) return i;
    throw std::runtime_error("vulkan: no suitable memory type");
  }
  Allocation allocate(const VkMemoryRequirements& req, VkMemoryPropertyFlags want) {
    const uint32_t t = type(req.memoryTypeBits, want);
    constexpr VkDeviceSize kBlock = 64ull << 20;
    if (req.size > kBlock / 2) {
      VkMemoryAllocateInfo info{VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO, nullptr, req.size, t};
      Allocation a; check(vkAllocateMemory(device_, &info, nullptr, &a.memory), "dedicated allocation");
      a.size = req.size; held_ += req.size; return a;
    }
    for (size_t i = 0; i < blocks_.size(); ++i) {
      Block& b = blocks_[i];
      if (!b.memory || b.type != t) continue;
      const VkDeviceSize at = (b.used + req.alignment - 1) / req.alignment * req.alignment;
      if (at + req.size > kBlock) continue;
      b.used = at + req.size; ++b.live;
      return {b.memory, at, (int)i};
    }
    Block b; b.type = t;
    VkMemoryAllocateInfo info{VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO, nullptr, kBlock, t};
    check(vkAllocateMemory(device_, &info, nullptr, &b.memory), "memory block");
    held_ += kBlock;
    b.used = req.size; b.live = 1;
    for (size_t i = 0; i < blocks_.size(); ++i) if (!blocks_[i].memory) { blocks_[i] = b; return {b.memory, 0, (int)i}; }
    blocks_.push_back(b);
    return {b.memory, 0, (int)blocks_.size() - 1};
  }
  void release(const Allocation& a) {
    if (a.block < 0) { if (a.memory) { vkFreeMemory(device_, a.memory, nullptr); held_ -= std::min(held_, a.size); } return; }
    Block& b = blocks_[a.block];
    if (--b.live == 0) { vkFreeMemory(device_, b.memory, nullptr); b = Block{}; held_ -= std::min<VkDeviceSize>(held_, 64ull << 20); }
  }
  void destroy() { for (auto& b : blocks_) if (b.memory) vkFreeMemory(device_, b.memory, nullptr); blocks_.clear(); }
  // Device memory this heap holds: whole blocks plus dedicated allocations.
  VkDeviceSize bytes() const { return held_; }
 private:
  struct Block { VkDeviceMemory memory = VK_NULL_HANDLE; VkDeviceSize used = 0; uint32_t type = 0; int live = 0; };
  VkDevice device_ = VK_NULL_HANDLE;
  VkPhysicalDeviceMemoryProperties props_{};
  std::vector<Block> blocks_;
  VkDeviceSize held_ = 0;
};

struct Image {
  VkImage image = VK_NULL_HANDLE;
  VkImageView view = VK_NULL_HANDLE;
  Allocation memory;
  VkFormat format = VK_FORMAT_UNDEFINED;
  VkImageLayout layout = VK_IMAGE_LAYOUT_UNDEFINED;
  uint32_t width = 0, height = 0, levels = 1;
  uint64_t used = 0, bytes = 0;
  uint64_t charged = 0;   // a pack replacement's share of the replacement budget, given back when it goes
};

struct Buffer {
  VkBuffer buffer = VK_NULL_HANDLE;
  VkDeviceMemory memory = VK_NULL_HANDLE;
  uint8_t* mapped = nullptr;
  VkDeviceSize size = 0, used = 0;
};

// ---- Pipelines ----------------------------------------------------------------------------------

struct PipelineKey {
  uint64_t vs = 0, ps = 0;
  uint32_t state = 0;   // blend, depth, cull, topology, fill (see pipeline_state)
  bool operator==(const PipelineKey& o) const { return vs == o.vs && ps == o.ps && state == o.state; }
};
struct PipelineKeyHash { size_t operator()(const PipelineKey& k) const { return size_t(k.vs ^ (k.ps * 31) ^ (uint64_t(k.state) << 7)); } };

// MoltenVK lost its Metal device in repeated trials when it shared the prepared handles.
#ifdef __APPLE__
constexpr bool kReusePreparedPrograms = false;
#else
constexpr bool kReusePreparedPrograms = true;
#endif

// Set while a Vulkan renderer runs: the settings panel then needs no probe instance.
bool g_vulkan_running = false;

// Frames in flight. Two, as the Direct3D 12 renderer (its FRAME_SLOTS): with three the CPU could run
// two whole GPU frames ahead, and when the GPU was the bottleneck those two frames sat in the queue
// as input delay for the whole session. The slot fence only ever waits when the GPU is already more
// than a frame behind. The swapchain keeps three images so acquiring one never waits on the display
// (the present wait below holds the queue instead, after the frame is recorded and submitted).
constexpr int kFrames = 2;
inline VkSampleCountFlagBits state_samples(uint32_t state) { return VkSampleCountFlagBits((state >> 19) & 0xF); }
constexpr VkDeviceSize kRingBytes = 96ull << 20;   // vertices, indices, constants and uploads of one frame

class VulkanBackend final : public Backend {
 public:
  VulkanBackend(const VulkanWindow& window, int client_w, int client_h, RenderOptions& options, bool replacing)
      : window_(window), opts_(options), replacing_(replacing), client_w_(std::max(client_w, 1)), client_h_(std::max(client_h, 1)) {}

  void initialize(uint32_t presented = 0) {
    presented_ = presented;
    create_instance();
    create_device();
    heap_.init(device_, physical_);
    {
      // Pack replacements get a quarter of the graphics card's own memory (at least 256 MB, at most
      // 2 GB), as on Direct3D 12, instead of a fixed 512 MB.
      VkPhysicalDeviceMemoryProperties mp; vkGetPhysicalDeviceMemoryProperties(physical_, &mp);
      VkDeviceSize local = 0;
      for (uint32_t i = 0; i < mp.memoryHeapCount; ++i)
        if (mp.memoryHeaps[i].flags & VK_MEMORY_HEAP_DEVICE_LOCAL_BIT) local = std::max(local, mp.memoryHeaps[i].size);
      replacement_budget_ = std::clamp<uint64_t>(local / 4, 256ull << 20, 2048ull << 20);
    }
    create_layouts();
    create_frames();
    apply_fullscreen_mode();   // the window over the whole monitor first when fullscreen or exclusive is saved
    create_swapchain();
#ifdef _WIN32
    track_vblank();
#endif
    if (const char* fault = host::test_env::getenv("MELEE_TEST_VULKAN_FAULT"); fault && *fault == '3')
      throw std::runtime_error("vulkan: the renderer could not finish starting (MELEE_TEST_VULKAN_FAULT)");
    // A recording draws its own picture of the requested size, whatever size the hidden window got.
    if (opts_.replay_recording) { client_w_ = opts_.replay_recording->width; client_h_ = opts_.replay_recording->height; }
    scale_ = pick_scale();
    create_efb();
    start_cache_saver();   // before the prewarm: a first start that is cut short keeps what it built
    prewarm_pipelines();
    if (!blit_vs_) blit_vs_ = module(spirv_for(std::string("#define VERTEX 1\n") + kBlitShader, true));
    blit_ps_ = module(spirv_for(kBlitShader, false));
    copy_pipeline_ = blit_pipeline(VK_FORMAT_R8G8B8A8_UNORM);
    present_pipeline_ = blit_pipeline(draw_format_);
    create_present_pass();
    VkSamplerCreateInfo s{VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO};
    s.magFilter = s.minFilter = VK_FILTER_LINEAR; s.addressModeU = s.addressModeV = s.addressModeW = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
    s.maxLod = 0;
    check(vkCreateSampler(device_, &s, nullptr, &linear_), "sampler");
    s.magFilter = s.minFilter = VK_FILTER_NEAREST;
    check(vkCreateSampler(device_, &s, nullptr, &nearest_), "sampler");
    create_white();
#ifdef GX_PC_SETTINGS
    if (opts_.pc_settings) create_settings_ui();
#endif
    host::log("vulkan: %s, internal resolution EFB x%d (window %dx%d), %s", device_name_.c_str(), scale_, client_w_, client_h_,
              present_mode_ == VK_PRESENT_MODE_FIFO_KHR ? "vsync" : present_mode_ == VK_PRESENT_MODE_MAILBOX_KHR ? "mailbox" : "immediate");
    if (opts_.prewarm_only) { cache_dirty_ = true; cache_saver_.mark_dirty(); }
    g_vulkan_running = true;
    if (!opts_.prewarm_only) vulkan_forget_failed_starts();
  }

  PrewarmStats prewarm_stats() const override {
    return {"vulkan", recipes_.size(), pipelines_hit_.load(), pipelines_compiled_.load()};
  }
  bool supports_game_reset() const override { return true; }
  void reset_game_state() override {
    deferred_frames_.clear();
    deferred_bytes_ = 0;
    idle();
    for (auto& t : textures_) destroy(t.second);
    for (auto& c : copies_) destroy(c.second);
    textures_.clear(); copies_.clear(); pending_hd_.clear();
    destroy(efb_color_); destroy(efb_depth_); destroy(msaa_color_); destroy(msaa_depth_);
    create_efb();
    for (auto& f : frames_) {
      for (auto& img : f.dead) destroy(img);
      f.dead.clear(); vkResetDescriptorPool(device_, f.pool, 0);
    }
  }
  ~VulkanBackend() override {
#ifdef _WIN32
    if (present_timer_) CloseHandle(present_timer_);
#endif
    if (!device_) { destroy_instance(); return; }
    stop_prewarm_ = true;
    join_prewarm();
    stop_pipeline_worker();
    vkDeviceWaitIdle(device_);
    // The last save, on the saver thread, while the pipeline cache and the device still exist.
    cache_saver_.stop();
    if (deferred_peak_) host::log("vulkan: deferred frame queue peaked at %zu (%zu forced)", deferred_peak_, forced_deferred_);
    if (g_vulkan_running) log_pipeline_stats("session", cache_saver_.saved_bytes());
    g_vulkan_running = false;
#ifdef _WIN32
    vblank_.stop();
#endif
    // Quitting: keep the caches and leave the device to Windows. NVIDIA's driver crashed inside
    // vkDestroyDevice as the game closed (RTX 3060, 0.9.96 reports), after everything was saved.
    if (host::process_ending()) return;
#ifdef GX_PC_SETTINGS
    destroy_settings_ui();
#endif
    for (auto& p : programs_) if (p.handle) vkDestroyPipeline(device_, p.handle, nullptr);
    for (auto& p : pipelines_) vkDestroyPipeline(device_, p.second, nullptr);
    for (auto& m : modules_) vkDestroyShaderModule(device_, m.second, nullptr);
    for (auto& t : textures_) destroy(t.second);
    for (auto& c : copies_) destroy(c.second);
    for (auto& f : frames_) { for (auto& img : f.dead) destroy(img); f.dead.clear(); }
    destroy(efb_color_); destroy(efb_depth_); destroy(msaa_color_); destroy(msaa_depth_); destroy(white_);
    for (auto& image : video_images_) destroy(image);
    if (efb_blit_) vkDestroyPipeline(device_, efb_blit_, nullptr);
    for (auto& s : samplers_) vkDestroySampler(device_, s.second, nullptr);
    vkDestroySampler(device_, linear_, nullptr); vkDestroySampler(device_, nearest_, nullptr);
    vkDestroyPipeline(device_, copy_pipeline_, nullptr); vkDestroyPipeline(device_, present_pipeline_, nullptr);
    if (scrgb_pipeline_) vkDestroyPipeline(device_, scrgb_pipeline_, nullptr);
    if (scrgb_ps_) vkDestroyShaderModule(device_, scrgb_ps_, nullptr);
    if (present_plain_) vkDestroyPipeline(device_, present_plain_, nullptr);
    drop_crt_pipeline();
    for (VkShaderModule m : {present_vs_, present_ps_}) if (m) vkDestroyShaderModule(device_, m, nullptr);
    if (present_layout_) vkDestroyPipelineLayout(device_, present_layout_, nullptr);
    if (present_set_layout_) vkDestroyDescriptorSetLayout(device_, present_set_layout_, nullptr);
    vkDestroyShaderModule(device_, blit_vs_, nullptr); vkDestroyShaderModule(device_, blit_ps_, nullptr);
    release_exclusive();
    destroy_swapchain();
    if (capture_buffer_.buffer) { vkDestroyBuffer(device_, capture_buffer_.buffer, nullptr); vkFreeMemory(device_, capture_buffer_.memory, nullptr); }
    destroy(record_target_);
    for (Geometry& g : geometry_) destroy_geometry(g);
    for (auto& f : frames_) {
      for (auto& b : f.dead_buffers) { vkDestroyBuffer(device_, b.first, nullptr); vkFreeMemory(device_, b.second, nullptr); }
      vkDestroyFence(device_, f.fence, nullptr);
      vkDestroySemaphore(device_, f.acquired, nullptr);
      vkDestroyDescriptorPool(device_, f.pool, nullptr);
      if (f.timers) vkDestroyQueryPool(device_, f.timers, nullptr);
      vkDestroyCommandPool(device_, f.commands, nullptr);
      vkDestroyBuffer(device_, f.ring.buffer, nullptr); vkFreeMemory(device_, f.ring.memory, nullptr);
    }
    vkDestroyPipelineLayout(device_, layout_, nullptr); vkDestroyPipelineLayout(device_, blit_layout_, nullptr);
    vkDestroyDescriptorSetLayout(device_, set_layout_, nullptr); vkDestroyDescriptorSetLayout(device_, blit_set_layout_, nullptr);
    if (pipeline_cache_) vkDestroyPipelineCache(device_, pipeline_cache_, nullptr);
    heap_.destroy();
    vkDestroyDevice(device_, nullptr);
    destroy_instance();
  }

  void destroy_instance() {
    if (!instance_) return;
    if (surface_) vkDestroySurfaceKHR(instance_, surface_, nullptr);
    if (messenger_ && vkDestroyDebugUtilsMessengerEXT) vkDestroyDebugUtilsMessengerEXT(instance_, messenger_, nullptr);
    vkDestroyInstance(instance_, nullptr);
  }

  const RenderOptions* presentation_options() const override { return &opts_; }
  void set_skip_present(bool skip) override { skip_present_ = skip; }
  void resize(int w, int h) override { if (w > 0 && h > 0 && (w != client_w_ || h != client_h_)) { client_w_ = w; client_h_ = h; swapchain_dirty_ = true; } }
  void presentation_stats(uint32_t* frames, uint32_t* pipes, uint32_t* textures) const override {
    if (frames) *frames = presented_;
    if (pipes) *pipes = (uint32_t)(pipelines_.size() + prepared_count_.load());
    if (textures) *textures = (uint32_t)(textures_.size() + copies_.size());
  }
  // The pacing contract the Direct3D renderers keep with the presentation loop (threaded_backend.cpp):
  // the deadline for this present, how long the frame waited for the display, and the display's own
  // verdict (follows the frames, or refreshes at a fixed rate) from counts it cannot fake.
  void set_present_deadline(double deadline) override { present_deadline_ = deadline; }
  double presentation_wait_seconds() const override { return present_wait_; }
  std::string profile_line() const override {
    char line[320];
    const double f = (double)std::max<uint64_t>(1, stat_frames_);
    std::snprintf(line, sizeof line, "vulkan per presented frame: acquire %.3f, present wait %.3f, deadline %.3f, present %.3f ms | %zu pipelines, %zu shader modules, %s",
                  1e3 * stat_acquire_ / f, 1e3 * stat_wait_ / f, 1e3 * stat_spin_ / f, 1e3 * stat_present_ / f, (pipelines_.size() + prepared_count_.load()), modules_.size(),
                  present_mode_ == VK_PRESENT_MODE_FIFO_KHR ? "synced" : present_mode_ == VK_PRESENT_MODE_IMMEDIATE_KHR ? "immediate" : "mailbox");
    stat_acquire_ = stat_wait_ = stat_spin_ = stat_present_ = 0; stat_frames_ = 0;
    return line;
  }
  std::string display_timing_line() override {
    char line[256];
    const char* mode = fullscreen_state_.exclusive_active ? "exclusive fullscreen" : "windowed or borderless";
#ifdef _WIN32
    if (!vblank_.healthy()) {
      timing_shown_ = presented_; timing_blanks_ = vblank_.wakes();
      std::snprintf(line, sizeof line, "%s, no vertical blank readings from this output", mode);
      return line;
    }
    const uint64_t shown = presented_ - timing_shown_, blanks = vblank_.wakes() - timing_blanks_;
    timing_shown_ = presented_; timing_blanks_ = vblank_.wakes();
    std::snprintf(line, sizeof line, "%s, %s: %llu frames presented over %llu vertical blanks (%llu blanks repeated a frame)", mode,
                  present_wait_active() ? "synced, one frame in line for the display" : present_synced_ ? "synced, the driver's own present queue" : "not synced",
                  (unsigned long long)shown, (unsigned long long)blanks, (unsigned long long)(blanks > shown ? blanks - shown : 0));
#else
    if (!display_timing_on_) { std::snprintf(line, sizeof line, "%s, no display timing from this driver", mode); return line; }
    std::snprintf(line, sizeof line, "%s, %s: %u frames presented, %u of %u present intervals on the refresh grid", mode,
                  present_wait_active() ? "synced, one frame in line for the display" : present_synced_ ? "synced, the driver's own present queue" : "not synced",
                  presented_ - timing_shown_, timing_line_on_grid_, timing_line_intervals_);
    timing_shown_ = presented_; timing_line_on_grid_ = timing_line_intervals_ = 0;
#endif
    return line;
  }
  int variable_refresh() const override {
#ifdef _WIN32
    return vrr_.state() >= 0 ? vrr_.state() : driver_vrr_;
#else
    return timing_state_;
#endif
  }
  bool display_counts_readable() const override { return vrr_readable_; }
  void set_display_refresh(double hz, bool tear_free) override { vrr_nominal_hz_ = hz; tear_free_ = tear_free; }
  bool vblank_next(double after, double nominal_hz, double* when, double* period, std::string* why) override {
#ifdef _WIN32
    if (!vblank_tracked_) track_vblank();
    return vblank_.next_after(after, nominal_hz, when, period, why);
#else
    (void)after; (void)nominal_hz; (void)when; (void)period;
    *why = "no vertical blank clock on this renderer";
    return false;
#endif
  }
  void submit_and_recycle(Frame& frame) override {
    // The threaded presenter calls submit_frame directly. Inline rendering can keep accepting
    // frames from the first match retrace, including the entrance before rollback starts.
    if (deferred_frames_.empty() &&
        (!frame_in_match(frame) || host::options.fast || !opts_.capture_path.empty())) {
      Backend::submit_and_recycle(frame);
      return;
    }
    if (!workers_.front().joinable()) start_pipeline_workers();
    cache_saver_.hold(frame_in_match(frame));
    integrate_pipelines();
    auto missing = request_pipelines(frame);
    if (missing.empty() && deferred_frames_.empty()) {
      Backend::submit_and_recycle(frame);
      return;
    }
    const size_t bytes = deferred_size(frame);
    while (!deferred_frames_.empty() &&
           (deferred_frames_.size() >= 32 || deferred_bytes_ + bytes > (256u << 20))) {
      render_deferred(true);
      ++forced_deferred_;
    }
    deferred_frames_.push_back({std::move(frame), std::move(missing), bytes});
    deferred_bytes_ += bytes;
    deferred_peak_ = std::max(deferred_peak_, deferred_frames_.size());
    const Frame& queued = deferred_frames_.back().frame;
    frame = std::move(deferred_recycle_);
    frame.clear();
    // Reserve from the frame just queued. Reserving the usual full match buffers for every
    // queued entrance frame can exhaust the byte limit before the worker finishes.
    frame.reserve_gameplay_capacity(queued.vertices.size(), queued.draws.size(),
                                    queued.segments.size(), queued.commands.size(), queued.copies.size());
    const double deadline = host::now_seconds() + 0.006;
    do {
      const auto& oldest = deferred_frames_.front();
      if (!std::all_of(oldest.pipelines.begin(), oldest.pipelines.end(), [&](const PipelineKey& key) {
            return find_pipeline(key) || worker_failed_.count(key);
          })) break;
      // Execute EFB copies in order, even when catching up without an XFB present.
      render_deferred(deferred_frames_.size() > 1 && host::now_seconds() - last_deferred_present_ < 1.0 / 60);
    } while (!deferred_frames_.empty() && host::now_seconds() < deadline);
  }

  // Offline recording: the window pass is drawn into an image of the recording's size and read
  // back; nothing is acquired from or presented to the swapchain.
  bool record_frame(const Frame& frame, const DrawMatrices* overrides, std::vector<uint8_t>& rgb) override {
    record_copy_ = true; record_done_ = false;
    submit_frame(frame, overrides);
    record_copy_ = false;
    if (!record_done_) throw std::runtime_error("Vulkan replay frame had no output image");
    check(vkWaitForFences(device_, 1, &frames_[slot_].fence, VK_TRUE, UINT64_MAX), "video readback");
    const size_t w = record_target_.width, h = record_target_.height;
    const int red = draw_format_ == VK_FORMAT_B8G8R8A8_UNORM ? 2 : 0;
    rgb.resize(w * h * 3);
    const uint8_t* source = capture_buffer_.mapped;
    uint8_t* target = rgb.data();
    for (size_t i = 0; i < w * h; ++i, source += 4, target += 3) {
      target[0] = source[red]; target[1] = source[1]; target[2] = source[2 - red];
    }
    return true;
  }
  void submit_frame(const Frame& frame) override { submit_frame(frame, nullptr); }
  void submit_frame(const Frame& frame, const DrawMatrices* overrides) override {
    pipeline_trace_frame = {frame.sequence, frame.scene_major, frame.scene_minor, frame.source_match_frame};
    begin_frame(frame);
    cache_saver_.hold(frame_in_match(frame));   // timed cache saves wait for the next menu
    const size_t original = frame.vertices.size();
    vertex_offsets_.assign(frame.draws.size(), kNoOverride);
    size_t extra = 0;
    if (overrides) for (size_t i = 0; i < frame.draws.size(); ++i)
      if (overrides[i].vertices) { vertex_offsets_[i] = extra; extra += frame.draws[i].vertex_count; }
    Frame_& f = frames_[slot_];
    // The frame's own vertices: kept for all of its presents in a geometry buffer (uploaded by the
    // first), as the Direct3D renderers do; the re-posed vertices of this present go in the ring.
    statics_buffer_ = f.ring.buffer; statics_offset_ = 0;
    if (original && !select_geometry(frame)) {
      const VkDeviceSize at = ring_alloc(original * sizeof(Vertex), 16);
      std::memcpy(f.ring.mapped + at, frame.vertices.data(), original * sizeof(Vertex));
      statics_offset_ = at;
    }
    override_base_ = 0;
    if (extra) {
      const VkDeviceSize at = ring_alloc(extra * sizeof(Vertex), 16);
      override_base_ = at;
      for (size_t i = 0; i < frame.draws.size(); ++i)
        if (vertex_offsets_[i] != kNoOverride)
          std::memcpy(f.ring.mapped + at + vertex_offsets_[i] * sizeof(Vertex), overrides[i].vertices, frame.draws[i].vertex_count * sizeof(Vertex));
    }
    const auto css = border_art::css_layer(frame, opts_.video_backgrounds);
    bool presented = false;
    try {
      for (const auto& command : frame.commands) {
        if (command.kind == FrameCommand::Draw) {
          const DrawCall& dc = frame.draws.at(command.index);
          if (&dc == css.before) draw_video_background(css.image, *css.screen);
          draw(frame, dc, overrides ? overrides + command.index : nullptr, vertex_offsets_[command.index]);
        } else {
          const auto& c = frame.copies.at(command.index);
          if (c.to_xfb) { if (!skip_present_ && !presented) { present(c, frame.test_fill); presented = true; } }
          else copy(c);
          if (c.clear) clear(c);
        }
      }
    } catch (const RingOverflow& e) {
      // The per-frame buffer ran out (a small one on a driver that could not map the full size):
      // the rest of this frame is not drawn; what was recorded is still submitted.
      if (++ring_overflows_ <= 3) host::log("%s; the rest of this frame was skipped", e.what());
    }
    const uint64_t previous_present = present_id_;
    end_frame(presented, frame);
    if (present_id_ != previous_present) {
      static const char* path = host::test_env::getenv("MELEE_TEST_VK_PRESENT_TRACE");
      if (path) {
        static std::ofstream trace(path);
        trace << frame.sequence << ',' << unsigned(frame.scene_major) << ',' << unsigned(frame.scene_minor)
              << ',' << frame.source_match_frame << ',' << static_cast<uint64_t>(host::now_seconds() * 1000000.0) << std::endl;
      }
    }
    trim();
  }

 private:
  // ---- Pacing, the display, fullscreen ----
  bool synced_wanted() const { return opts_.vsync || tear_free_; }

  // Blocks until the previous present reached the display (VK_KHR_present_wait), so at most one frame
  // is ever in line for it, as the Direct3D 12 frame latency waitable object with a latency of one.
  // Called after this frame is recorded and submitted, never before: waiting before recording made
  // every frame take CPU plus GPU time under a heavy GPU load. A wait that fails or keeps timing out
  // gives up for the session rather than slowing the game to the timeout, and says so once.
  // Synced presents (FIFO) only: only there do frames queue for a vertical blank, which is the delay
  // this wait removes. Immediate and mailbox presents never wait for a blank, and the two frame
  // slots already hold the GPU to a frame behind; there NVIDIA's driver also never completed the
  // wait for a hidden window (three 100 ms timeouts, 2026-11-04 hidden runs, V-Sync off).
  // The present wait stays off: at a locked 60 Hz it took 8 to 15 ms of every frame and frames missed
  // their slot (31 to 56 fps where the shipped renderer held 57 to 60, 2026-11-05), and its latency
  // gain was never measured. Two frames in flight stay.
  static bool present_wait_wanted() { return false; }
  bool present_wait_active() const { return present_wait_on_ && present_wait_wanted() && present_mode_ == VK_PRESENT_MODE_FIFO_KHR; }
  void wait_previous_present() {
    if (!present_wait_active() || !last_present_id_) return;
    host::perf::Scope wait_cost(host::perf::Stage::Wait);
    const VkResult r = vkWaitForPresentKHR(device_, swapchain_, last_present_id_, 100ull * 1000 * 1000);   // 100 ms, as the Direct3D 12 wait
    if (r == VK_SUCCESS) { present_wait_timeouts_ = 0; return; }
    if (r == VK_SUBOPTIMAL_KHR) { swapchain_dirty_ = true; present_wait_timeouts_ = 0; return; }
    if (r == VK_ERROR_OUT_OF_DATE_KHR || exclusive_lost(r)) { swapchain_dirty_ = true; return; }
    if (r == VK_ERROR_DEVICE_LOST) check(r, "present wait");
    if (r == VK_TIMEOUT) {
      if (++present_wait_timeouts_ < 3) return;
      host::log("vulkan: the present wait timed out three frames in a row; presenting with the driver's own queue from now on");
    } else {
      host::log("vulkan: the present wait failed (%d); presenting with the driver's own queue from now on", (int)r);
    }
    present_wait_on_ = false;
  }

  // The presentation loop's deadline for this present (set_present_deadline): a high resolution
  // timer until shortly before it, then a spin, as the Direct3D 12 renderer does. 0 = no deadline.
  void spin_to_deadline() {
    if (present_deadline_ <= 0) return;
    host::perf::Scope wait_cost(host::perf::Stage::Wait);
    for (;;) {
      const double remaining = present_deadline_ - host::now_seconds();
      if (remaining <= 0) break;
#ifdef _WIN32
      if (present_timer_ && remaining > 0.0004) {
        LARGE_INTEGER due; due.QuadPart = -(LONGLONG)((remaining - 0.0002) * 1e7);
        if (SetWaitableTimer(present_timer_, &due, 0, nullptr, nullptr, FALSE)) WaitForSingleObject(present_timer_, INFINITE);
        else SwitchToThread();
      } else YieldProcessor();
#else
      if (remaining > 0.0004) std::this_thread::sleep_for(std::chrono::duration<double>(remaining - 0.0002));
      else std::this_thread::yield();
#endif
    }
  }

  // The window over the whole monitor when fullscreen or exclusive fullscreen is wanted, as the
  // Direct3D renderers (apply_fullscreen_mode there); exclusive itself is the swapchain's (Windows).
  void apply_fullscreen_mode() {
    if (host::window_keep_hidden()) return;
    const bool want_window = opts_.fullscreen || opts_.exclusive_fullscreen;
    if (want_window != host::window_is_fullscreen()) {
      host::window_set_fullscreen(want_window);
#ifdef _WIN32
      swapchain_dirty_ = true;   // the color path can change even when the client extent stays the same
#endif
    }
#ifdef _WIN32
    if (opts_.exclusive_fullscreen && !fse_supported_ && !fse_logged_) {
      fse_logged_ = true;
      host::log("vulkan: exclusive fullscreen is not offered by this driver; borderless fullscreen instead");
    }
    const bool want_exclusive = opts_.exclusive_fullscreen && fse_supported_ && !fse_failed_;
    if (want_exclusive != want_exclusive_) { want_exclusive_ = want_exclusive; swapchain_dirty_ = true; }   // made again with or without the chain
#endif
  }
#ifdef _WIN32
  void acquire_exclusive() {
    if (!vkAcquireFullScreenExclusiveModeEXT || !swapchain_ || fullscreen_state_.exclusive_active) return;
    VkResult r = VK_ERROR_INITIALIZATION_FAILED;
    fullscreen_state_.enter_exclusive([&] { r = vkAcquireFullScreenExclusiveModeEXT(device_, swapchain_); return r == VK_SUCCESS; });
    if (r == VK_ERROR_DEVICE_LOST) check(r, "exclusive fullscreen");
    if (r == VK_SUCCESS) { host::log("vulkan: exclusive fullscreen"); return; }
    host::log("vulkan: exclusive fullscreen unavailable (%d); using borderless fullscreen", (int)r);
    fse_failed_ = true; want_exclusive_ = false; swapchain_dirty_ = true;   // made again without the chain
  }
  void release_exclusive() {
    if (!fullscreen_state_.exclusive_active || !vkReleaseFullScreenExclusiveModeEXT || !swapchain_) return;
    vkReleaseFullScreenExclusiveModeEXT(device_, swapchain_);
    fullscreen_state_.exclusive_active = false;
  }
  bool exclusive_lost(VkResult r) {
    if (r != VK_ERROR_FULL_SCREEN_EXCLUSIVE_MODE_LOST_EXT) return false;
    fullscreen_state_.exclusive_active = false;
    host::log("vulkan: exclusive fullscreen was taken away (another window came up); it is entered again");
    return true;
  }
  bool update_desktop_hdr(HMONITOR monitor) {
    const bool moved = monitor != desktop_monitor_;
    const bool factory_current = desktop_factory_ && desktop_factory_->IsCurrent();
    if (factory_current && !moved) return false;
    desktop_monitor_ = monitor;
    if (!factory_current)
      CreateDXGIFactory1(IID_PPV_ARGS(desktop_factory_.ReleaseAndGetAddressOf()));
    desktop_output_.Reset();
    vrr_.restart();
    vrr_readable_ = false;
    driver_vrr_ = -1;
    next_vrr_check_ = 0;
    const auto hdr = desktop_factory_ && monitor ? desktop_hdr(desktop_factory_.Get(), monitor, desktop_output_) : std::nullopt;
    if (!moved && hdr == desktop_hdr_) return false;
    desktop_hdr_ = hdr;
    scrgb_rejected_ = false;
    return true;
  }
  void log_desktop_present(bool exclusive, bool scrgb) {
    const std::string_view path = scrgb ? "scRGB (SDR content)" : opts_.vulkan_legacy_sdr ? "sRGB (forced)" :
        exclusive ? "sRGB (exclusive)" : !host::window_is_fullscreen() ? "sRGB (windowed)" :
        desktop_hdr_.value_or(false) ? "sRGB (scRGB unavailable)" : "sRGB";
    if (path == logged_color_path_ && desktop_hdr_ == logged_desktop_hdr_) return;
    logged_color_path_ = path;
    logged_desktop_hdr_ = desktop_hdr_;
    host::log("vulkan: desktop HDR %s, presentation %s", desktop_hdr_ ? (*desktop_hdr_ ? "on" : "off") : "unknown", path.data());
  }
  void track_vblank() {
    const HMONITOR monitor = MonitorFromWindow((HWND)window_.window, MONITOR_DEFAULTTONEAREST);
    vblank_.track(monitor);
    vblank_tracked_ = true;
    if (update_desktop_hdr(monitor)) swapchain_dirty_ = true;
    if (frames_[0].sdr_picture.image && desktop_hdr_.value_or(false)) desktop_white_scale_ = desktop_sdr_white(monitor);
  }
  // WaitForVBlank can keep nominal time even under G-Sync. Use the same counters
  // as Direct3D if DXGI supplies them. A composed window usually has no statistics.
  Microsoft::WRL::ComPtr<IDXGIOutput> desktop_output_;
  int driver_vrr_ = -1;
  double next_vrr_check_ = 0;
  void update_variable_refresh() {
    const int previous = variable_refresh();
    if (update_desktop_hdr(MonitorFromWindow((HWND)window_.window, MONITOR_DEFAULTTONEAREST))) swapchain_dirty_ = true;
    DXGI_FRAME_STATISTICS st{};
    vrr_readable_ = desktop_output_ && SUCCEEDED(desktop_output_->GetFrameStatistics(&st)) && st.SyncQPCTime.QuadPart > 0;
    const double now = host::now_seconds();
    const bool first = next_vrr_check_ == 0;
    // Inline mode has no presentation loop to pass down the monitor rate.
    const double nominal = vrr_nominal_hz_ > 0 ? vrr_nominal_hz_ : host::window_refresh_rate();
    if (vrr_readable_) {
      static const double hz = [] { LARGE_INTEGER f{}; QueryPerformanceFrequency(&f); return double(f.QuadPart); }();
      vrr_.add({st.PresentCount, st.SyncRefreshCount, st.SyncQPCTime.QuadPart / hz}, nominal);
      driver_vrr_ = -1;
      next_vrr_check_ = now;
    } else {
      vrr_.restart();
      if (now >= next_vrr_check_) {
        driver_vrr_ = vrr::driver_vrr(desktop_output_.Get());
        next_vrr_check_ = now + 5;
      }
    }
    const int state = variable_refresh();
    if (first || previous != state)
      host::log("display: Vulkan variable refresh %s (%s, %.2f Hz)", state < 0 ? "unknown" : state ? "on" : "off",
                vrr_readable_ ? "DXGI output statistics" : "display driver", nominal);
    if (vrr_nominal_hz_ <= 0) tear_free_ = state == 1;
    RenderOptions::live_variable_refresh().store(state, std::memory_order_relaxed);
  }
  void timing_reset() {}
#else
  void release_exclusive() {}
  bool exclusive_lost(VkResult) { return false; }
  void timing_reset() { last_actual_present_ = 0; timing_intervals_ = timing_on_grid_ = 0; timing_window_start_ = 0; present_times_ = {}; }
  // Latency probe: when a present reached the screen, from the times update_variable_refresh
  // collects (VK_GOOGLE_display_timing reports each once). Nanoseconds on CLOCK_MONOTONIC, the
  // clock now_seconds reads.
  uint64_t probe_present_id() override { return display_timing_on_ ? present_id_ : 0; }
  int probe_presented(uint64_t id, double* seconds) override {
    if (!display_timing_on_ || !id) return -1;
    update_variable_refresh();
    for (const auto& t : present_times_)
      if (t.second && t.first == (uint32_t)id) { *seconds = (double)t.second * 1e-9; return 1; }
    return 0;
  }
  // Linux: VK_GOOGLE_display_timing says when each frame really reached the screen. On a display
  // that refreshes at a fixed rate those times sit on its refresh grid (intervals are whole
  // refreshes); on one that follows the frames they follow the frame times. Verdict after two
  // one-second windows agree, as vrr::Detector does. Not run on real Linux hardware yet.
  void update_variable_refresh() {
    if (!display_timing_on_ || !vkGetPastPresentationTimingGOOGLE || !vkGetRefreshCycleDurationGOOGLE || !swapchain_) { vrr_readable_ = false; return; }
    uint32_t n = 0;
    if (vkGetPastPresentationTimingGOOGLE(device_, swapchain_, &n, nullptr) != VK_SUCCESS) { vrr_readable_ = false; return; }
    std::vector<VkPastPresentationTimingGOOGLE> t(n);
    if (n) vkGetPastPresentationTimingGOOGLE(device_, swapchain_, &n, t.data());
    VkRefreshCycleDurationGOOGLE cycle{};
    if (vkGetRefreshCycleDurationGOOGLE(device_, swapchain_, &cycle) != VK_SUCCESS || !cycle.refreshDuration) { vrr_readable_ = false; return; }
    vrr_readable_ = true;
    for (uint32_t i = 0; i < n; ++i) {
      if (last_actual_present_ && t[i].actualPresentTime > last_actual_present_) {
        const double k = double(t[i].actualPresentTime - last_actual_present_) / double(cycle.refreshDuration);
        ++timing_intervals_; ++timing_line_intervals_;
        if (std::fabs(k - std::round(k)) < 0.05) { ++timing_on_grid_; ++timing_line_on_grid_; }
      }
      last_actual_present_ = std::max(last_actual_present_, t[i].actualPresentTime);
      present_times_[present_times_next_++ % present_times_.size()] = {t[i].presentID, t[i].actualPresentTime};
    }
    const double now = host::now_seconds();
    if (timing_window_start_ <= 0) { timing_window_start_ = now; timing_window_presents_ = presented_; return; }
    if (now - timing_window_start_ < 1.0) return;
    const double shown = double(presented_ - timing_window_presents_) / (now - timing_window_start_);
    timing_window_start_ = now; timing_window_presents_ = presented_;
    int verdict = -1;
    if (timing_intervals_ >= 30 && vrr_nominal_hz_ >= 75.0 && shown >= 30.0 && shown <= 0.96 * vrr_nominal_hz_) {
      const double on_grid = double(timing_on_grid_) / timing_intervals_;
      verdict = on_grid > 0.9 ? 0 : on_grid < 0.5 ? 1 : -1;
    }
    timing_intervals_ = timing_on_grid_ = 0;
    if (verdict < 0) { timing_pending_ = -1; timing_votes_ = 0; return; }
    if (verdict != timing_pending_) { timing_pending_ = verdict; timing_votes_ = 1; return; }
    if (++timing_votes_ < 2 || verdict == timing_state_) return;
    timing_state_ = verdict;
    host::log(verdict == 1 ? "display: variable refresh (present times follow the frames) on a %.0f Hz display; frames are presented synced under %.0f a second"
                           : "display: fixed refresh (present times sit on the refresh grid) on a %.0f Hz display", vrr_nominal_hz_, vrr::under_refresh(vrr_nominal_hz_));
  }
#endif

  // ---- GPU timers and video memory ----
  // This slot's previous frame is finished (its fence passed), so its timestamps are ready: read
  // without waiting. A frame that did not write a pair contributes nothing.
  void read_gpu_timers(int slot) {
    Frame_& f = frames_[slot];
    if (!f.timers || !(f.timer_mask & 1)) return;
    uint64_t ts[kTimers]{};
    if (vkGetQueryPoolResults(device_, f.timers, 0, kTimers, sizeof ts, ts, sizeof(uint64_t), VK_QUERY_RESULT_64_BIT) != VK_SUCCESS) return;
    const uint64_t mask = timestamp_bits_ >= 64 ? ~0ull : ((1ull << timestamp_bits_) - 1);
    auto ms = [&](int a, int b) { const uint64_t d = (ts[b] - ts[a]) & mask; return (double)d * limits_.timestampPeriod * 1e-6; };
    if ((f.timer_mask & 9) == 9) { const double v = ms(0, 3); if (v >= 0 && v < 1000) { gpu_frame_ms_ += v; ++gpu_frame_samples_; } }
    if ((f.timer_mask & 6) == 6) { const double v = ms(1, 2); if (v >= 0 && v < 1000) { gpu_present_ms_ += v; ++gpu_present_samples_; } }
  }
  // VRAM meter (the settings panel's "Video memory in use"): VK_EXT_memory_budget's usage of the
  // device-local heaps, against the largest of them (the card's own memory on a discrete GPU).
  void update_vram() {
    if (!vkGetPhysicalDeviceMemoryProperties2) return;
    VkPhysicalDeviceMemoryBudgetPropertiesEXT budget{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_MEMORY_BUDGET_PROPERTIES_EXT};
    VkPhysicalDeviceMemoryProperties2 props{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_MEMORY_PROPERTIES_2};
    if (memory_budget_on_) props.pNext = &budget;
    vkGetPhysicalDeviceMemoryProperties2(physical_, &props);
    VkDeviceSize used = 0, total = 0;
    for (uint32_t i = 0; i < props.memoryProperties.memoryHeapCount; ++i) {
      if (!(props.memoryProperties.memoryHeaps[i].flags & VK_MEMORY_HEAP_DEVICE_LOCAL_BIT)) continue;
      total = std::max(total, props.memoryProperties.memoryHeaps[i].size);
      if (memory_budget_on_) used += budget.heapUsage[i];
    }
    if (!memory_budget_on_) used = heap_.bytes();   // only what this renderer allocated
    gpu_readings::vram_total_gb().store((float)(total / 1073741824.0), std::memory_order_relaxed);
    gpu_readings::vram_used_gb().store((float)(used / 1073741824.0), std::memory_order_relaxed);
  }

  // ---- Setup ----
  void create_instance() {
    if (!load_loader()) throw std::runtime_error("vulkan: no Vulkan loader on this system");
    uint32_t version = VK_API_VERSION_1_0;
    if (vkEnumerateInstanceVersion) vkEnumerateInstanceVersion(&version);
    if (version < VK_API_VERSION_1_3) throw std::runtime_error("vulkan: the loader is older than Vulkan 1.3");
    std::vector<const char*> extensions{VK_KHR_SURFACE_EXTENSION_NAME};
#ifdef _WIN32
    extensions.push_back(VK_KHR_WIN32_SURFACE_EXTENSION_NAME);
#else
    if (window_.instance_extensions) extensions = window_.instance_extensions();
#endif
    // Optional instance extensions, by what the loader offers: surface capabilities 2 (exclusive
    // fullscreen needs it) and portability enumeration (MoltenVK behind the Vulkan loader on macOS
    // shows its device only with it).
    std::unordered_set<std::string> offered;
    {
      uint32_t n = 0; vkEnumerateInstanceExtensionProperties(nullptr, &n, nullptr);
      std::vector<VkExtensionProperties> props(n); vkEnumerateInstanceExtensionProperties(nullptr, &n, props.data());
      for (uint32_t i = 0; i < n; ++i) offered.insert(props[i].extensionName);
    }
    VkInstanceCreateFlags flags = 0;
    if (offered.count(VK_KHR_GET_SURFACE_CAPABILITIES_2_EXTENSION_NAME)) { extensions.push_back(VK_KHR_GET_SURFACE_CAPABILITIES_2_EXTENSION_NAME); surface_caps2_on_ = true; }
#ifdef _WIN32
    if (!opts_.vulkan_legacy_sdr && offered.count(VK_EXT_SWAPCHAIN_COLOR_SPACE_EXTENSION_NAME)) {
      extensions.push_back(VK_EXT_SWAPCHAIN_COLOR_SPACE_EXTENSION_NAME);
      swapchain_colorspace_on_ = true;
    }
#endif
    if (offered.count(VK_KHR_PORTABILITY_ENUMERATION_EXTENSION_NAME)) { extensions.push_back(VK_KHR_PORTABILITY_ENUMERATION_EXTENSION_NAME); flags |= VK_INSTANCE_CREATE_ENUMERATE_PORTABILITY_BIT_KHR; }
    // MELEE_VULKAN_VALIDATION=1 (tests and reports): Khronos' validation layer, its messages in the
    // log. Only when the layer is installed (the Vulkan SDK); a player never has it on by accident.
    const char* layers[] = {"VK_LAYER_KHRONOS_validation"};
    const bool validation = [] { const char* v = std::getenv("MELEE_VULKAN_VALIDATION"); return v && *v == '1'; }() &&
                            offered.count(VK_EXT_DEBUG_UTILS_EXTENSION_NAME);
    if (validation) extensions.push_back(VK_EXT_DEBUG_UTILS_EXTENSION_NAME);
    VkApplicationInfo app{VK_STRUCTURE_TYPE_APPLICATION_INFO};
    app.pApplicationName = "Melee Unlocked"; app.apiVersion = VK_API_VERSION_1_3;
    VkInstanceCreateInfo info{VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO};
    info.flags = flags;
    info.pApplicationInfo = &app; info.enabledExtensionCount = (uint32_t)extensions.size(); info.ppEnabledExtensionNames = extensions.data();
    if (validation) { info.enabledLayerCount = 1; info.ppEnabledLayerNames = layers; }
    VkResult created = vkCreateInstance(&info, nullptr, &instance_);
    if (created == VK_ERROR_LAYER_NOT_PRESENT && validation) {
      host::log("vulkan: MELEE_VULKAN_VALIDATION=1 but the validation layer is not installed; running without it");
      info.enabledLayerCount = 0; extensions.pop_back(); info.enabledExtensionCount = (uint32_t)extensions.size();
      created = vkCreateInstance(&info, nullptr, &instance_);
    } else if (validation) validation_on_ = true;
    check(created, "instance");
    load_instance(instance_);
    if (validation_on_ && vkCreateDebugUtilsMessengerEXT) {
      VkDebugUtilsMessengerCreateInfoEXT m{VK_STRUCTURE_TYPE_DEBUG_UTILS_MESSENGER_CREATE_INFO_EXT};
      m.messageSeverity = VK_DEBUG_UTILS_MESSAGE_SEVERITY_WARNING_BIT_EXT | VK_DEBUG_UTILS_MESSAGE_SEVERITY_ERROR_BIT_EXT;
      m.messageType = VK_DEBUG_UTILS_MESSAGE_TYPE_GENERAL_BIT_EXT | VK_DEBUG_UTILS_MESSAGE_TYPE_VALIDATION_BIT_EXT | VK_DEBUG_UTILS_MESSAGE_TYPE_PERFORMANCE_BIT_EXT;
      m.pfnUserCallback = [](VkDebugUtilsMessageSeverityFlagBitsEXT severity, VkDebugUtilsMessageTypeFlagsEXT, const VkDebugUtilsMessengerCallbackDataEXT* data, void*) -> VkBool32 {
        // Each distinct message once (by its id), so a per-draw complaint does not flood the log.
        static std::mutex mutex; static std::unordered_set<int32_t> seen;
        std::lock_guard<std::mutex> lock(mutex);
        if (seen.insert(data->messageIdNumber).second && seen.size() <= 200)
          host::log("vulkan validation %s: %s", severity >= VK_DEBUG_UTILS_MESSAGE_SEVERITY_ERROR_BIT_EXT ? "ERROR" : "warning",
                    data->pMessage ? std::string(data->pMessage).substr(0, 700).c_str() : "");
        return VK_FALSE;
      };
      if (vkCreateDebugUtilsMessengerEXT(instance_, &m, nullptr, &messenger_) == VK_SUCCESS) host::log("vulkan: validation layer on");
    }
#ifdef _WIN32
    VkWin32SurfaceCreateInfoKHR s{VK_STRUCTURE_TYPE_WIN32_SURFACE_CREATE_INFO_KHR};
    s.hinstance = window_.display ? (HINSTANCE)window_.display : GetModuleHandleW(nullptr); s.hwnd = (HWND)window_.window;
    check(vkCreateWin32SurfaceKHR(instance_, &s, nullptr, &surface_), "window surface");
#else
    if (!window_.create_surface || !window_.create_surface(instance_, &surface_)) throw std::runtime_error("vulkan: the window surface could not be created");
#endif
  }

  void create_device() {
    if (const char* fault = host::test_env::getenv("MELEE_TEST_VULKAN_FAULT");
        fault && (*fault == '2' || (replacing_ && *fault == '5')))
      throw std::runtime_error("vulkan: no device could be created (MELEE_TEST_VULKAN_FAULT)");
    uint32_t count = 0; vkEnumeratePhysicalDevices(instance_, &count, nullptr);
    std::vector<VkPhysicalDevice> devices(count); vkEnumeratePhysicalDevices(instance_, &count, devices.data());
    int best = -1;
    for (VkPhysicalDevice d : devices) {
      VkPhysicalDeviceProperties p; vkGetPhysicalDeviceProperties(d, &p);
      if (p.apiVersion < VK_API_VERSION_1_3) continue;
      uint32_t qn = 0; vkGetPhysicalDeviceQueueFamilyProperties(d, &qn, nullptr);
      std::vector<VkQueueFamilyProperties> qs(qn); vkGetPhysicalDeviceQueueFamilyProperties(d, &qn, qs.data());
      for (uint32_t q = 0; q < qn; ++q) {
        VkBool32 present = VK_FALSE; vkGetPhysicalDeviceSurfaceSupportKHR(d, q, surface_, &present);
        if (!(qs[q].queueFlags & VK_QUEUE_GRAPHICS_BIT) || !present) continue;
        const int score = p.deviceType == VK_PHYSICAL_DEVICE_TYPE_DISCRETE_GPU ? 3 : p.deviceType == VK_PHYSICAL_DEVICE_TYPE_INTEGRATED_GPU ? 2 : 1;
        if (score > best) { best = score; physical_ = d; queue_family_ = q; device_name_ = p.deviceName; limits_ = p.limits; timestamp_bits_ = qs[q].timestampValidBits; }
        break;
      }
    }
    if (!physical_) throw std::runtime_error("vulkan: no Vulkan 1.3 GPU that can draw to this window");
    VkPhysicalDeviceFeatures available{}; vkGetPhysicalDeviceFeatures(physical_, &available);
    VkPhysicalDeviceFeatures features{};
    features.samplerAnisotropy = available.samplerAnisotropy;
    anisotropy_supported_ = available.samplerAnisotropy;
    // Reads past the end of a buffer return zeros instead of faulting: on AMD's Linux driver such a
    // read lost the device ("GPUVM fault", then "submit failed") as a Training stage loaded.
    features.robustBufferAccess = available.robustBufferAccess;
    VkPhysicalDeviceVulkan12Features v12{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_2_FEATURES};
    VkPhysicalDeviceVulkan13Features v13{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_3_FEATURES};
    if (vkGetPhysicalDeviceFeatures2) {
      VkPhysicalDeviceVulkan12Features have12{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_2_FEATURES};
      VkPhysicalDeviceVulkan13Features have13{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_3_FEATURES};
      have12.pNext = &have13;
      VkPhysicalDeviceFeatures2 f2{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2};
      f2.pNext = &have12;
      vkGetPhysicalDeviceFeatures2(physical_, &f2);
      // The shader compiler turns HLSL's discard into demote-to-helper for Vulkan 1.3 (DXC), which
      // needs this feature; drivers drew it without, but the shaders were invalid.
      v13.shaderDemoteToHelperInvocation = have13.shaderDemoteToHelperInvocation;
    }
    v12.pNext = &v13;
    v13.dynamicRendering = VK_TRUE;
    // Optional device extensions, by what the driver offers. Present id + present wait hold the
    // display queue to one frame (the Direct3D 12 frame latency waitable object's job); exclusive
    // fullscreen is Windows; display timing (Linux) reports when frames really reached the screen;
    // the memory budget feeds the VRAM meter; portability subset must be enabled where it exists (MoltenVK).
    std::unordered_set<std::string> offered;
    {
      uint32_t n = 0; vkEnumerateDeviceExtensionProperties(physical_, nullptr, &n, nullptr);
      std::vector<VkExtensionProperties> props(n); vkEnumerateDeviceExtensionProperties(physical_, nullptr, &n, props.data());
      for (uint32_t i = 0; i < n; ++i) offered.insert(props[i].extensionName);
    }
    std::vector<const char*> extensions{VK_KHR_SWAPCHAIN_EXTENSION_NAME};
    VkPhysicalDevicePresentIdFeaturesKHR present_id_features{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PRESENT_ID_FEATURES_KHR};
    VkPhysicalDevicePresentWaitFeaturesKHR present_wait_features{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PRESENT_WAIT_FEATURES_KHR};
    if (offered.count(VK_KHR_PRESENT_ID_EXTENSION_NAME) && offered.count(VK_KHR_PRESENT_WAIT_EXTENSION_NAME) && vkGetPhysicalDeviceFeatures2) {
      VkPhysicalDeviceFeatures2 f2{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2};
      f2.pNext = &present_id_features; present_id_features.pNext = &present_wait_features;
      vkGetPhysicalDeviceFeatures2(physical_, &f2);
      present_id_features.pNext = nullptr; present_wait_features.pNext = nullptr;
      if (present_id_features.presentId && present_wait_features.presentWait) {
        extensions.push_back(VK_KHR_PRESENT_ID_EXTENSION_NAME);
        extensions.push_back(VK_KHR_PRESENT_WAIT_EXTENSION_NAME);
        present_id_features.pNext = &present_wait_features;
        v13.pNext = &present_id_features;
        present_id_on_ = present_wait_on_ = true;
      }
    }
#ifdef _WIN32
    if (surface_caps2_on_ && offered.count(VK_EXT_FULL_SCREEN_EXCLUSIVE_EXTENSION_NAME)) { extensions.push_back(VK_EXT_FULL_SCREEN_EXCLUSIVE_EXTENSION_NAME); fse_supported_ = true; }
#else
    if (offered.count(VK_GOOGLE_DISPLAY_TIMING_EXTENSION_NAME)) { extensions.push_back(VK_GOOGLE_DISPLAY_TIMING_EXTENSION_NAME); display_timing_on_ = true; }
#endif
    if (offered.count(VK_EXT_MEMORY_BUDGET_EXTENSION_NAME)) { extensions.push_back(VK_EXT_MEMORY_BUDGET_EXTENSION_NAME); memory_budget_on_ = true; }
    // Each draw's constants, textures and samplers written straight into the command buffer
    // (vkCmdPushDescriptorSetKHR) instead of a descriptor set allocated and written for every draw:
    // less work per draw, and no limit on draws a frame.
    if (offered.count(VK_KHR_PUSH_DESCRIPTOR_EXTENSION_NAME)) { extensions.push_back(VK_KHR_PUSH_DESCRIPTOR_EXTENSION_NAME); push_descriptors_on_ = true; }
    if (offered.count("VK_KHR_portability_subset")) extensions.push_back("VK_KHR_portability_subset");
    const float priority = 1.0f;
    VkDeviceQueueCreateInfo queue{VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO};
    queue.queueFamilyIndex = queue_family_; queue.queueCount = 1; queue.pQueuePriorities = &priority;
    VkDeviceCreateInfo info{VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO};
    info.pNext = &v12; info.queueCreateInfoCount = 1; info.pQueueCreateInfos = &queue;
    info.enabledExtensionCount = (uint32_t)extensions.size(); info.ppEnabledExtensionNames = extensions.data(); info.pEnabledFeatures = &features;
    check(vkCreateDevice(physical_, &info, nullptr, &device_), "device");
    load_device(device_);
    vkGetDeviceQueue(device_, queue_family_, 0, &queue_);
    if (!vkWaitForPresentKHR) present_wait_on_ = false;
    if (!vkCmdPushDescriptorSetKHR) push_descriptors_on_ = false;
    host::log("vulkan: draw bindings %s", push_descriptors_on_ ? "pushed with each draw" : "in a descriptor set per draw");
    host::log("vulkan: pacing: %s; exclusive fullscreen %s; display timing %s",
              present_wait_on_ ? "two frames in flight, the driver's own present queue (present wait available, off)" : "two frames in flight, the driver's own present queue",
              fse_supported_ ? "available" : "not offered", display_timing_on_ ? "available" : "not offered");
    // A start that died while building pipelines (a 0.9.86 Intel Mesa player segfaulted inside
    // vkCreateGraphicsPipelines, every start) left this marker behind: the cached pipelines, recipes
    // and SPIR-V are then cleared and built anew, so a bad cache costs one crash, not every start.
    // Startup uses the marker to select the fallback renderer after repeated failures.
    if (!opts_.prewarm_only) {
      std::error_code ec;
      const auto marker = shader_cache_dir() / "startup.pending";
      const int failed = vulkan_failed_starts();
      if (failed > 0) {
        seed_allowed_ = false;
        host::log("vulkan: the last start did not finish; clearing the Vulkan shader cache");
        for (const auto& entry : std::filesystem::directory_iterator(shader_cache_dir(), ec))
          if (entry.path().filename() != "prewarm.lock") std::filesystem::remove(entry.path(), ec);
      }
      std::ofstream(marker, std::ios::binary) << (failed + 1);
    }
    VkPipelineCacheCreateInfo cache{VK_STRUCTURE_TYPE_PIPELINE_CACHE_CREATE_INFO};
    const auto data = read_driver_cache();
    cache.initialDataSize = data.size(); cache.pInitialData = data.empty() ? nullptr : data.data();
    if (vkCreatePipelineCache(device_, &cache, nullptr, &pipeline_cache_) != VK_SUCCESS) {
      cache.initialDataSize = 0; cache.pInitialData = nullptr;
      vkCreatePipelineCache(device_, &cache, nullptr, &pipeline_cache_);
    }
  }

  static constexpr size_t kMaxDriverCacheBytes = 128u << 20;
  std::vector<uint8_t> read_driver_cache() {
    std::ifstream file(shader_cache_dir() / "pipelines.bin", std::ios::binary | std::ios::ate);
    if (!file) return {};
    const auto size = file.tellg();
    VkPipelineCacheHeaderVersionOne header{};
    if (size < static_cast<std::streamoff>(sizeof header) || size > static_cast<std::streamoff>(kMaxDriverCacheBytes)) return {};
    file.seekg(0);
    VkPhysicalDeviceProperties properties{};
    vkGetPhysicalDeviceProperties(physical_, &properties);
    if (!file.read(reinterpret_cast<char*>(&header), sizeof header) || header.headerSize != sizeof header ||
        header.headerVersion != VK_PIPELINE_CACHE_HEADER_VERSION_ONE || header.vendorID != properties.vendorID ||
        header.deviceID != properties.deviceID || std::memcmp(header.pipelineCacheUUID, properties.pipelineCacheUUID, VK_UUID_SIZE)) return {};
    std::vector<uint8_t> bytes(static_cast<size_t>(size));
    file.seekg(0);
    if (!file.read(reinterpret_cast<char*>(bytes.data()), size)) return {};
    return bytes;
  }

  // ---- Saving the caches while the game runs (pipeline_cache_store.h) ----
  // The saver thread writes pipelines.bin and vk_recipes.bin a moment after new pipelines arrive, on
  // an exit or relaunch (flush_all), and once more from the destructor. A VkPipelineCache is
  // internally synchronized, so reading its data there needs no lock against the pipeline worker.
  // The saver itself is the class's last member (destroyed first).
  std::atomic<bool> cache_dirty_{false};
  std::atomic<uint64_t> pipelines_hit_{0}, pipelines_compiled_{0}, pipelines_unreported_{0};
  std::mutex recipes_mutex_;              // recipes_: the render thread appends, the saver thread copies
  size_t recipes_saved_ = 0;              // saver thread
  std::atomic<bool> recipes_ready_{false};   // after the prewarm: a list saved halfway would drop recipes
  bool seed_allowed_ = true;
  using Recipe = vk_recipes::Recipe;      // the file format (vulkan_recipes.h, unit-tested)

  void start_cache_saver() {
    // A failed write is forgotten as saved, so the next round writes it again (pipeline_cache_store.h).
    cache_saver_.add((shader_cache_dir() / "vk_recipes.bin").string(), [this](cache_store::Buffer& out) { return produce_recipes(out); },
                     [this] { std::lock_guard<std::mutex> lock(recipes_mutex_); recipes_saved_ = 0; });
    cache_saver_.add((shader_cache_dir() / "pipelines.bin").string(), [this](cache_store::Buffer& out) { return produce_pipeline_cache(out); },
                     [this] { cache_dirty_ = true; });
    cache_saver_.on_saved([this](uint64_t bytes, const char* why) { log_pipeline_stats(why, bytes); });
    cache_saver_.start();
  }
  // One line per save and per session; the second launch should say compiled=0. "unreported" counts
  // pipelines whose driver gave no cache feedback (neither hit nor compiled is known).
  void log_pipeline_stats(const char* why, uint64_t saved_bytes) {
    host::log("vulkan: pipelines cache_hits=%llu compiled=%llu unreported=%llu saved_bytes=%llu (%s)",
              (unsigned long long)pipelines_hit_.load(), (unsigned long long)pipelines_compiled_.load(),
              (unsigned long long)pipelines_unreported_.load(), (unsigned long long)saved_bytes, why);
  }
  // The dirty mark is taken first, so a pipeline the worker adds during the copy marks it again. A
  // copy that fails gives the mark back (the failed write path, start_cache_saver). VK_INCOMPLETE:
  // the cache grew past the room given between the size and the copy, so it is asked again.
  cache_store::Produce produce_pipeline_cache(cache_store::Buffer& out) {
    if (!pipeline_cache_ || !cache_dirty_.exchange(false)) return cache_store::Produce::Nothing;
    for (int attempt = 0; attempt < 4; ++attempt) {
      size_t size = 0;
      if (vkGetPipelineCacheData(device_, pipeline_cache_, &size, nullptr) != VK_SUCCESS) break;
      if (!size || size > kMaxDriverCacheBytes) return cache_store::Produce::Nothing;
      size += size / 8;   // room for what the worker adds before the copy
      out.resize(size);
      const VkResult copied = vkGetPipelineCacheData(device_, pipeline_cache_, &size, out.data());
      if (copied == VK_SUCCESS && size <= kMaxDriverCacheBytes) { out.resize(size); return cache_store::Produce::Write; }
      if (copied != VK_INCOMPLETE) break;
    }
    return cache_store::Produce::Failed;
  }
  cache_store::Produce produce_recipes(cache_store::Buffer& out) {
    if (!recipes_ready_) return cache_store::Produce::Nothing;
    std::lock_guard<std::mutex> lock(recipes_mutex_);
    if (recipes_.empty() || recipes_.size() == recipes_saved_) return cache_store::Produce::Nothing;
    recipes_saved_ = recipes_.size();
    const size_t bytes = recipes_.size() * sizeof(Recipe);
    const auto head = vk_recipes::header(vk_recipes::kMagic, (uint32_t)recipes_.size(), recipe_identity(), recipes_.data(), bytes);
    out.resize(sizeof head + bytes);
    std::memcpy(out.data(), &head, sizeof head);
    std::memcpy(out.data() + sizeof head, recipes_.data(), bytes);
    return cache_store::Produce::Write;
  }
  void remember_recipe(const Recipe& r) {   // render thread
    {
      std::lock_guard<std::mutex> lock(recipes_mutex_);
      if (recipes_.size() >= kMaxRecipes) return;
      recipes_.push_back(r);
    }
    if (recipes_ready_) cache_saver_.mark_dirty();
  }

  // ---- "Preparing graphics" while the prewarm compiles (progress_frame.h) ----
  // A frame of its own between pipelines: solid clears only, so it needs nothing the prewarm is
  // still building. It is not a game frame: no present counters or parity signals move.
  progress_frame::Pacer progress_pacer_;
  void show_progress(size_t done, size_t total) {
    if (!progress_pacer_.due()) return;
#ifdef _WIN32
    // This thread owns the window (it made it, and pumps it between frames): a long prewarm keeps
    // reading its messages, so Windows never marks the game Not Responding.
    host::window_pump();
#endif
    if (!swapchain_ || swapchain_dirty_ || swap_images_.empty()) return;
    slot_ = (slot_ + 1) % kFrames;
    Frame_& f = frames_[slot_];
    check(vkWaitForFences(device_, 1, &f.fence, VK_TRUE, UINT64_MAX), "frame fence");
    uint32_t image = 0;
    // Never waits for an image: a hidden or covered window may not give one back for a long time,
    // and the prewarm must not slow down for a frame nobody sees.
    const VkResult acquired = vkAcquireNextImageKHR(device_, swapchain_, 0, f.acquired, VK_NULL_HANDLE, &image);
    if (acquired == VK_ERROR_DEVICE_LOST) check(acquired, "progress acquire");
    if (acquired == VK_ERROR_OUT_OF_DATE_KHR) { swapchain_dirty_ = true; return; }
    if (acquired != VK_SUCCESS && acquired != VK_SUBOPTIMAL_KHR) return;   // not ready (hidden, minimized): skip this one
    vkResetCommandPool(device_, f.commands, 0);
    VkCommandBufferBeginInfo begin{VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO};
    begin.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
    check(vkBeginCommandBuffer(f.cmd, &begin), "begin progress");
    const VkImage target = swap_images_[image];
    raw_barrier(f.cmd, target, VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL);
    auto rgba = [scale = f.sdr_picture.image ? desktop_white_scale_ : 0.0f](uint32_t c) {
      VkClearValue v{};
      v.color = {{((c >> 24) & 255) / 255.0f, ((c >> 16) & 255) / 255.0f, ((c >> 8) & 255) / 255.0f, (c & 255) / 255.0f}};
      if (scale > 0.0f) for (int i = 0; i < 3; ++i) {
        const float s = v.color.float32[i];
        v.color.float32[i] = scale * (s <= 0.04045f ? s / 12.92f : std::pow((s + 0.055f) / 1.055f, 2.4f));
      }
      return v;
    };
    VkRenderingAttachmentInfo color{VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO};
    color.imageView = swap_views_[image]; color.imageLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
    color.loadOp = VK_ATTACHMENT_LOAD_OP_CLEAR; color.storeOp = VK_ATTACHMENT_STORE_OP_STORE;
    color.clearValue = rgba(progress_frame::kBackground);
    VkRenderingInfo info{VK_STRUCTURE_TYPE_RENDERING_INFO};
    info.renderArea = {{0, 0}, swap_extent_}; info.layerCount = 1; info.colorAttachmentCount = 1; info.pColorAttachments = &color;
    vkCmdBeginRendering(f.cmd, &info);
    const auto rects = progress_frame::layout((int)swap_extent_.width, (int)swap_extent_.height, done, total);
    // One clear call per colour, with all of that colour's rectangles.
    for (uint32_t c : {progress_frame::kPanel, progress_frame::kTrack, progress_frame::kFill, progress_frame::kText, progress_frame::kDim}) {
      std::vector<VkClearRect> clears;
      for (const auto& r : rects)
        if (r.rgba == c) clears.push_back({{{r.x, r.y}, {(uint32_t)r.w, (uint32_t)r.h}}, 0, 1});
      if (clears.empty()) continue;
      VkClearAttachment att{VK_IMAGE_ASPECT_COLOR_BIT, 0, rgba(c)};
      vkCmdClearAttachments(f.cmd, 1, &att, (uint32_t)clears.size(), clears.data());
    }
    vkCmdEndRendering(f.cmd);
    raw_barrier(f.cmd, target, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL, VK_IMAGE_LAYOUT_PRESENT_SRC_KHR);
    check(vkEndCommandBuffer(f.cmd), "end progress");
    VkSubmitInfo submit{VK_STRUCTURE_TYPE_SUBMIT_INFO};
    const VkPipelineStageFlags wait_stage = VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT;
    submit.waitSemaphoreCount = 1; submit.pWaitSemaphores = &f.acquired; submit.pWaitDstStageMask = &wait_stage;
    submit.commandBufferCount = 1; submit.pCommandBuffers = &f.cmd;
    submit.signalSemaphoreCount = 1; submit.pSignalSemaphores = &swap_done_[image];
    check(vkResetFences(device_, 1, &f.fence), "frame fence");
    check(vkQueueSubmit(queue_, 1, &submit, f.fence), "submit progress");
    VkPresentInfoKHR p{VK_STRUCTURE_TYPE_PRESENT_INFO_KHR};
    p.waitSemaphoreCount = 1; p.pWaitSemaphores = &swap_done_[image];
    p.swapchainCount = 1; p.pSwapchains = &swapchain_; p.pImageIndices = &image;
    const VkResult presented = vkQueuePresentKHR(queue_, &p);
    if (presented == VK_ERROR_DEVICE_LOST) check(presented, "progress present");
    if (presented == VK_ERROR_OUT_OF_DATE_KHR || presented == VK_SUBOPTIMAL_KHR) swapchain_dirty_ = true;
  }

  void create_layouts() {
    // Pushed bindings cannot be dynamic uniform buffers: the constants' place in the ring then goes
    // in each write instead of a dynamic offset. The shaders are the same either way.
    const VkDescriptorType constants = push_descriptors_on_ ? VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER : VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER_DYNAMIC;
    VkDescriptorSetLayoutBinding b[4]{};
    b[0] = {kBindingVS, constants, 1, VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT, nullptr};
    b[1] = {kBindingPS, constants, 1, VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT, nullptr};
    b[2] = {kBindingTex, VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE, 8, VK_SHADER_STAGE_FRAGMENT_BIT, nullptr};
    b[3] = {kBindingSamp, VK_DESCRIPTOR_TYPE_SAMPLER, 8, VK_SHADER_STAGE_FRAGMENT_BIT, nullptr};
    VkDescriptorSetLayoutCreateInfo li{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO};
    li.bindingCount = 4; li.pBindings = b;
    if (push_descriptors_on_) li.flags = VK_DESCRIPTOR_SET_LAYOUT_CREATE_PUSH_DESCRIPTOR_BIT_KHR;
    check(vkCreateDescriptorSetLayout(device_, &li, nullptr, &set_layout_), "descriptor layout");
    li.flags = 0;
    VkPipelineLayoutCreateInfo pl{VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO};
    pl.setLayoutCount = 1; pl.pSetLayouts = &set_layout_;
    check(vkCreatePipelineLayout(device_, &pl, nullptr, &layout_), "pipeline layout");
    VkDescriptorSetLayoutBinding bb[2]{};
    bb[0] = {0, VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE, 1, VK_SHADER_STAGE_FRAGMENT_BIT, nullptr};
    bb[1] = {1, VK_DESCRIPTOR_TYPE_SAMPLER, 1, VK_SHADER_STAGE_FRAGMENT_BIT, nullptr};
    li.bindingCount = 2; li.pBindings = bb;
    check(vkCreateDescriptorSetLayout(device_, &li, nullptr, &blit_set_layout_), "descriptor layout");
    VkPushConstantRange push{VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT, 0, sizeof(BlitConstants)};
    pl.pSetLayouts = &blit_set_layout_; pl.pushConstantRangeCount = 1; pl.pPushConstantRanges = &push;
    check(vkCreatePipelineLayout(device_, &pl, nullptr, &blit_layout_), "pipeline layout");
  }

  void create_frames() {
    for (auto& f : frames_) {
      VkCommandPoolCreateInfo pool{VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO};
      pool.flags = VK_COMMAND_POOL_CREATE_TRANSIENT_BIT; pool.queueFamilyIndex = queue_family_;
      check(vkCreateCommandPool(device_, &pool, nullptr, &f.commands), "command pool");
      VkCommandBufferAllocateInfo alloc{VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO};
      alloc.commandPool = f.commands; alloc.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY; alloc.commandBufferCount = 2;
      VkCommandBuffer buffers[2];
      check(vkAllocateCommandBuffers(device_, &alloc, buffers), "command buffers");
      f.upload = buffers[0]; f.cmd = buffers[1];
      VkFenceCreateInfo fence{VK_STRUCTURE_TYPE_FENCE_CREATE_INFO}; fence.flags = VK_FENCE_CREATE_SIGNALED_BIT;
      check(vkCreateFence(device_, &fence, nullptr, &f.fence), "fence");
      VkSemaphoreCreateInfo sem{VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO};
      check(vkCreateSemaphore(device_, &sem, nullptr, &f.acquired), "semaphore");
      VkDescriptorPoolSize sizes[] = {{VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER_DYNAMIC, 2 * 8192}, {VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE, 8 * 8192 + 64},
                                      {VK_DESCRIPTOR_TYPE_SAMPLER, 8 * 8192 + 64}};
      VkDescriptorPoolCreateInfo dp{VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO};
      dp.maxSets = 8192 + 64; dp.poolSizeCount = 3; dp.pPoolSizes = sizes;
      check(vkCreateDescriptorPool(device_, &dp, nullptr, &f.pool), "descriptor pool");
      f.ring = mapped_buffer(kRingBytes, VK_BUFFER_USAGE_VERTEX_BUFFER_BIT | VK_BUFFER_USAGE_INDEX_BUFFER_BIT | VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT |
                                         VK_BUFFER_USAGE_TRANSFER_SRC_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT, true);
      // GPU timers: frame start, present pass start and end, frame end (read a slot later, never waited on).
      if (timestamp_bits_ && limits_.timestampPeriod > 0 && vkCreateQueryPool) {
        VkQueryPoolCreateInfo q{VK_STRUCTURE_TYPE_QUERY_POOL_CREATE_INFO};
        q.queryType = VK_QUERY_TYPE_TIMESTAMP; q.queryCount = kTimers;
        if (vkCreateQueryPool(device_, &q, nullptr, &f.timers) != VK_SUCCESS) f.timers = VK_NULL_HANDLE;
      }
    }
  }

  // A host-visible buffer the CPU writes through. Some drivers (Mesa's lavapipe under WSL) report a
  // successful vkMapMemory and hand back MAP_FAILED for a large allocation, so the pointer is checked,
  // other host-visible memory types are tried, and the per-frame ring may shrink (to 24 MB) before
  // giving up, which makes the game fall back to another renderer instead of writing through it.
  // prefer: tried first on top of host-visible and coherent. A buffer the CPU reads back asks for
  // cached memory: the first mappable type can be video memory, slow to read (a 960x720 recording
  // took 250 ms an image from it on an RTX 5060 Ti).
  Buffer mapped_buffer(VkDeviceSize size, VkBufferUsageFlags usage, bool may_shrink, VkMemoryPropertyFlags prefer = 0) {
    VkPhysicalDeviceMemoryProperties props; vkGetPhysicalDeviceMemoryProperties(physical_, &props);
    const VkMemoryPropertyFlags visible = VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT;
    for (VkDeviceSize bytes = size; bytes >= (may_shrink ? (24ull << 20) : size); bytes /= 2) {
      Buffer b; b.size = bytes;
      VkBufferCreateInfo bi{VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO}; bi.size = bytes; bi.usage = usage;
      check(vkCreateBuffer(device_, &bi, nullptr, &b.buffer), "buffer");
      VkMemoryRequirements req; vkGetBufferMemoryRequirements(device_, b.buffer, &req);
      for (int pass = prefer ? 0 : 1; pass < 2; ++pass)
      for (uint32_t t = 0; t < props.memoryTypeCount; ++t) {
        const VkMemoryPropertyFlags want = pass ? visible : visible | prefer;
        if (!(req.memoryTypeBits & (1u << t)) || (props.memoryTypes[t].propertyFlags & want) != want) continue;
        VkMemoryAllocateInfo mi{VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO, nullptr, req.size, t};
        if (vkAllocateMemory(device_, &mi, nullptr, &b.memory) != VK_SUCCESS) continue;
        void* p = nullptr;
        if (vkBindBufferMemory(device_, b.buffer, b.memory, 0) == VK_SUCCESS &&
            vkMapMemory(device_, b.memory, 0, req.size, 0, &p) == VK_SUCCESS && p && p != reinterpret_cast<void*>(~uintptr_t(0))) {
          b.mapped = static_cast<uint8_t*>(p);
          if (bytes != size) host::log("vulkan: per-frame buffer %llu MB (the driver could not map %llu MB)", (unsigned long long)(bytes >> 20), (unsigned long long)(size >> 20));
          return b;
        }
        vkFreeMemory(device_, b.memory, nullptr); b.memory = VK_NULL_HANDLE;
      }
      vkDestroyBuffer(device_, b.buffer, nullptr);
      if (!may_shrink) break;
    }
    throw std::runtime_error("vulkan: the driver could not map a host-visible buffer");
  }

  void create_swapchain() {
    if (window_.drawable_size) window_.drawable_size(&client_w_, &client_h_);
    VkSurfaceCapabilitiesKHR caps; check(vkGetPhysicalDeviceSurfaceCapabilitiesKHR(physical_, surface_, &caps), "surface capabilities");
    VkExtent2D extent = caps.currentExtent;
    if (extent.width == 0xFFFFFFFFu) extent = {(uint32_t)client_w_, (uint32_t)client_h_};
    extent.width = std::clamp(extent.width, caps.minImageExtent.width, caps.maxImageExtent.width);
    extent.height = std::clamp(extent.height, caps.minImageExtent.height, caps.maxImageExtent.height);
    if (!extent.width || !extent.height) { swapchain_dirty_ = true; return; }   // minimized: try again later
    uint32_t n = 0; vkGetPhysicalDeviceSurfaceFormatsKHR(physical_, surface_, &n, nullptr);
    std::vector<VkSurfaceFormatKHR> formats(n); vkGetPhysicalDeviceSurfaceFormatsKHR(physical_, surface_, &n, formats.data());
    VkSurfaceFormatKHR format = formats.empty() ? VkSurfaceFormatKHR{VK_FORMAT_B8G8R8A8_UNORM, VK_COLOR_SPACE_SRGB_NONLINEAR_KHR} : formats[0];
    const auto is_sdr8 = [](const auto& f) {
      return (f.format == VK_FORMAT_B8G8R8A8_UNORM || f.format == VK_FORMAT_R8G8B8A8_UNORM) && f.colorSpace == VK_COLOR_SPACE_SRGB_NONLINEAR_KHR;
    };
    auto sdr8 = std::find_if(formats.begin(), formats.end(), [&](const auto& f) { return f.format == draw_format_ && is_sdr8(f); });
    if (sdr8 == formats.end()) sdr8 = std::find_if(formats.begin(), formats.end(), is_sdr8);
    if (sdr8 != formats.end()) format = *sdr8;
    else for (const auto& f : formats) if (f.colorSpace == VK_COLOR_SPACE_SRGB_NONLINEAR_KHR) { format = f; break; }
    // Exclusive fullscreen (Windows, VK_EXT_full_screen_exclusive): the swapchain is made with the
    // application-controlled chain and the mode acquired after it; a refusal falls back to borderless
    // fullscreen for the session, as the Direct3D renderers do.
    const bool exclusive = want_exclusive_;
    std::vector<VkPresentModeKHR> modes;
#ifdef _WIN32
    VkSurfaceFullScreenExclusiveInfoEXT fse{VK_STRUCTURE_TYPE_SURFACE_FULL_SCREEN_EXCLUSIVE_INFO_EXT};
    VkSurfaceFullScreenExclusiveWin32InfoEXT fse_win32{VK_STRUCTURE_TYPE_SURFACE_FULL_SCREEN_EXCLUSIVE_WIN32_INFO_EXT};
    fse.fullScreenExclusive = VK_FULL_SCREEN_EXCLUSIVE_APPLICATION_CONTROLLED_EXT;
    fse_win32.hmonitor = MonitorFromWindow((HWND)window_.window, MONITOR_DEFAULTTONEAREST);
    fse.pNext = &fse_win32;
    update_desktop_hdr(fse_win32.hmonitor);
    if (exclusive && vkGetPhysicalDeviceSurfacePresentModes2EXT) {
      VkPhysicalDeviceSurfaceInfo2KHR si{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_SURFACE_INFO_2_KHR, &fse, surface_};
      if (vkGetPhysicalDeviceSurfacePresentModes2EXT(physical_, &si, &n, nullptr) == VK_SUCCESS && n) {
        modes.resize(n); vkGetPhysicalDeviceSurfacePresentModes2EXT(physical_, &si, &n, modes.data());
      }
    }
#endif
    if (modes.empty()) {
      vkGetPhysicalDeviceSurfacePresentModesKHR(physical_, surface_, &n, nullptr);
      modes.resize(n); vkGetPhysicalDeviceSurfacePresentModesKHR(physical_, surface_, &n, modes.data());
    }
    auto has = [&](VkPresentModeKHR m) { return std::find(modes.begin(), modes.end(), m) != modes.end(); };
    // Synced (FIFO) with V-Sync on, and on a display that follows the frames (tear_free_, from the
    // presentation loop): there a frame starts its own refresh, so syncing costs nothing under the
    // refresh and a frame that comes a little early waits instead of tearing. Otherwise IMMEDIATE,
    // which is what DXGI_PRESENT_ALLOW_TEARING gives the Direct3D renderers; MAILBOX only where
    // IMMEDIATE is not offered. A change of either asks for the swapchain again (present()).
    if (present_synced_ != synced_wanted() && swapchain_)
      host::log("vulkan: switching presentation to %s", synced_wanted() ? "FIFO (tear-free)" : "unsynced");
    present_synced_ = synced_wanted();
    present_mode_ = VK_PRESENT_MODE_FIFO_KHR;
    if (!present_synced_) present_mode_ = has(VK_PRESENT_MODE_IMMEDIATE_KHR) ? VK_PRESENT_MODE_IMMEDIATE_KHR : has(VK_PRESENT_MODE_MAILBOX_KHR) ? VK_PRESENT_MODE_MAILBOX_KHR : VK_PRESENT_MODE_FIFO_KHR;
    VkSwapchainCreateInfoKHR info{VK_STRUCTURE_TYPE_SWAPCHAIN_CREATE_INFO_KHR};
#ifdef _WIN32
    if (exclusive) info.pNext = &fse;
#endif
    info.surface = surface_;
    info.minImageCount = std::max(caps.minImageCount, 3u);
    if (caps.maxImageCount) info.minImageCount = std::min(info.minImageCount, caps.maxImageCount);
    info.imageFormat = format.format; info.imageColorSpace = format.colorSpace; info.imageExtent = extent;
    info.imageArrayLayers = 1; info.imageUsage = VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT;
    info.imageSharingMode = VK_SHARING_MODE_EXCLUSIVE; info.preTransform = caps.currentTransform;
    info.compositeAlpha = VK_COMPOSITE_ALPHA_OPAQUE_BIT_KHR; info.presentMode = present_mode_; info.clipped = VK_TRUE;
    info.oldSwapchain = swapchain_;
    VkSwapchainKHR created = VK_NULL_HANDLE;
    bool scrgb = false;
#ifdef _WIN32
    scrgb = swapchain_colorspace_on_ && !scrgb_rejected_ && desktop_hdr_.value_or(false) &&
        host::window_is_fullscreen() && !exclusive && sdr8 != formats.end() && std::any_of(formats.begin(), formats.end(), [](const auto& f) {
          return f.format == VK_FORMAT_R16G16B16A16_SFLOAT && f.colorSpace == VK_COLOR_SPACE_EXTENDED_SRGB_LINEAR_EXT;
        });
    if (scrgb && !scrgb_pipeline_) {
      try {
        if (!blit_vs_) blit_vs_ = module(spirv_for(std::string("#define VERTEX 1\n") + kBlitShader, true));
        if (!scrgb_ps_) scrgb_ps_ = module(spirv_for(kSdrToScRgbShader, false));
        scrgb_pipeline_ = blit_pipeline(VK_FORMAT_R16G16B16A16_SFLOAT, scrgb_ps_);
      } catch (const std::exception&) {
        scrgb_rejected_ = true;
        scrgb = false;
      }
    }
    if (scrgb) {
      // The game draws its usual SDR picture, then tags the SDR values in the desktop's own color space.
      VkSwapchainCreateInfoKHR color = info;
      color.imageFormat = VK_FORMAT_R16G16B16A16_SFLOAT;
      color.imageColorSpace = VK_COLOR_SPACE_EXTENDED_SRGB_LINEAR_EXT;
      color.imageUsage = VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT;
      const VkResult result = vkCreateSwapchainKHR(device_, &color, nullptr, &created);
      if (result != VK_SUCCESS) {
        // Even a failed create retires oldSwapchain, so destroy it before retrying with the SDR pair.
        release_exclusive();
        destroy_swapchain();
        info.oldSwapchain = VK_NULL_HANDLE;
        if (result == VK_ERROR_DEVICE_LOST || result == VK_ERROR_SURFACE_LOST_KHR) check(result, "scRGB swapchain");
        scrgb_rejected_ = true;
        scrgb = false;
      } else {
        desktop_white_scale_ = desktop_sdr_white(fse_win32.hmonitor);
      }
    }
#endif
    if (!scrgb) check(vkCreateSwapchainKHR(device_, &info, nullptr, &created), "swapchain");
    release_exclusive();   // the old swapchain's, before it goes
    destroy_swapchain();
    swapchain_ = created; swap_extent_ = extent;
    update_draw_format(format.format);
    if (scrgb) for (auto& f : frames_) {
      f.sdr_picture = make_image(extent.width, extent.height, 1, draw_format_,
          VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT, VK_IMAGE_ASPECT_COLOR_BIT);
    }
    present_id_ = last_present_id_ = 0; present_wait_timeouts_ = 0;   // present ids count per swapchain
    timing_reset();
    vkGetSwapchainImagesKHR(device_, swapchain_, &n, nullptr);
    swap_images_.resize(n); vkGetSwapchainImagesKHR(device_, swapchain_, &n, swap_images_.data());
    for (VkImage image : swap_images_) {
      VkImageViewCreateInfo v{VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO};
      v.image = image; v.viewType = VK_IMAGE_VIEW_TYPE_2D; v.format = scrgb ? VK_FORMAT_R16G16B16A16_SFLOAT : draw_format_;
      v.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
      VkImageView view; check(vkCreateImageView(device_, &v, nullptr, &view), "swapchain view");
      swap_views_.push_back(view);
      VkSemaphoreCreateInfo sem{VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO};
      VkSemaphore done; check(vkCreateSemaphore(device_, &sem, nullptr, &done), "semaphore");
      swap_done_.push_back(done);
    }
    swapchain_dirty_ = false;
#ifdef GX_PC_SETTINGS
    if (settings_ready_) ImGui_ImplVulkan_SetMinImageCount(info.minImageCount);
#endif
#ifdef _WIN32
    log_desktop_present(exclusive, scrgb);
    if (exclusive) acquire_exclusive();   // last: a refusal marks the swapchain dirty, to be made again plain
#endif
  }
  void destroy_swapchain() {
    for (auto& f : frames_) destroy(f.sdr_picture);
    for (VkImageView v : swap_views_) vkDestroyImageView(device_, v, nullptr);
    for (VkSemaphore s : swap_done_) vkDestroySemaphore(device_, s, nullptr);
    swap_views_.clear(); swap_done_.clear(); swap_images_.clear();
    if (swapchain_) vkDestroySwapchainKHR(device_, swapchain_, nullptr);
    swapchain_ = VK_NULL_HANDLE;
  }

  int pick_scale() const {
    const int ssaa = std::clamp(opts_.ssaa, 1, 4);
    const int max_scale = 16;
    if (opts_.efb_scale > 0) return std::clamp(opts_.efb_scale * ssaa, 1, max_scale);
    const float aspect = 73.0f / 60.0f;
    return auto_efb_scale((float)client_w_, (float)client_h_, aspect, ssaa, max_scale);
  }

  VkSampleCountFlagBits supported_samples(int wanted) const {
    const VkSampleCountFlags ok = limits_.framebufferColorSampleCounts & limits_.framebufferDepthSampleCounts;
    for (int n = std::clamp(wanted, 1, 8); n > 1; n /= 2)
      if (ok & VkSampleCountFlags(n)) return VkSampleCountFlagBits(n);
    return VK_SAMPLE_COUNT_1_BIT;
  }

  // ---- Images ----
  Image make_image(uint32_t w, uint32_t h, uint32_t levels, VkFormat format, VkImageUsageFlags usage, VkImageAspectFlags aspect,
                   VkSampleCountFlagBits samples = VK_SAMPLE_COUNT_1_BIT) {
    Image img; img.width = w; img.height = h; img.levels = levels; img.format = format;
    VkImageCreateInfo info{VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO};
    info.imageType = VK_IMAGE_TYPE_2D; info.format = format; info.extent = {w, h, 1}; info.mipLevels = levels; info.arrayLayers = 1;
    info.samples = samples; info.tiling = VK_IMAGE_TILING_OPTIMAL; info.usage = usage;
    info.sharingMode = VK_SHARING_MODE_EXCLUSIVE; info.initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;
    check(vkCreateImage(device_, &info, nullptr, &img.image), "image");
    VkMemoryRequirements req; vkGetImageMemoryRequirements(device_, img.image, &req);
    img.memory = heap_.allocate(req, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT);
    check(vkBindImageMemory(device_, img.image, img.memory.memory, img.memory.offset), "image bind");
    VkImageViewCreateInfo v{VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO};
    v.image = img.image; v.viewType = VK_IMAGE_VIEW_TYPE_2D; v.format = format; v.subresourceRange = {aspect, 0, levels, 0, 1};
    check(vkCreateImageView(device_, &v, nullptr, &img.view), "image view");
    img.bytes = req.size;
    return img;
  }
  void destroy(Image& img) {
    if (img.view) vkDestroyImageView(device_, img.view, nullptr);
    if (img.image) vkDestroyImage(device_, img.image, nullptr);
    if (img.image) heap_.release(img.memory);
    img = Image{};
  }
  // An image the GPU may still read this frame or the frames in flight goes when this slot comes round again.
  void idle() {
    check(vkDeviceWaitIdle(device_), "wait idle");
  }
  void retire(Image& img) { if (img.image) frames_[slot_].dead.push_back(img); img = Image{}; }

  static void barrier(VkCommandBuffer cmd, Image& img, VkImageLayout to, VkImageAspectFlags aspect = VK_IMAGE_ASPECT_COLOR_BIT) {
    if (img.layout == to) return;
    VkImageMemoryBarrier b{VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER};
    b.srcAccessMask = VK_ACCESS_MEMORY_WRITE_BIT; b.dstAccessMask = VK_ACCESS_MEMORY_READ_BIT | VK_ACCESS_MEMORY_WRITE_BIT;
    b.oldLayout = img.layout; b.newLayout = to; b.srcQueueFamilyIndex = b.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    b.image = img.image; b.subresourceRange = {aspect, 0, img.levels, 0, 1};
    vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, 0, 0, nullptr, 0, nullptr, 1, &b);
    img.layout = to;
  }
  static void raw_barrier(VkCommandBuffer cmd, VkImage image, VkImageLayout from, VkImageLayout to) {
    VkImageMemoryBarrier b{VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER};
    b.srcAccessMask = VK_ACCESS_MEMORY_WRITE_BIT; b.dstAccessMask = VK_ACCESS_MEMORY_READ_BIT | VK_ACCESS_MEMORY_WRITE_BIT;
    b.oldLayout = from; b.newLayout = to; b.srcQueueFamilyIndex = b.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    b.image = image; b.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
    vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, 0, 0, nullptr, 0, nullptr, 1, &b);
  }

  void create_efb() {
    width_ = EFB_WIDTH * scale_; height_ = EFB_HEIGHT * scale_;
    efb_color_ = make_image(width_, height_, 1, VK_FORMAT_R8G8B8A8_UNORM,
                            VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT, VK_IMAGE_ASPECT_COLOR_BIT);
    efb_depth_ = make_image(width_, height_, 1, VK_FORMAT_D32_SFLOAT,
                            VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT | VK_IMAGE_USAGE_SAMPLED_BIT, VK_IMAGE_ASPECT_DEPTH_BIT);
    // MSAA: the draws go to multisampled copies, resolved into the images above (colour averaged,
    // depth from sample 0) whenever an EFB pass ends, which is before every copy and present.
    if (efb_blit_) { vkDestroyPipeline(device_, efb_blit_, nullptr); efb_blit_ = VK_NULL_HANDLE; }
    samples_ = supported_samples(opts_.msaa);
    if (samples_ != VK_SAMPLE_COUNT_1_BIT) {
      msaa_color_ = make_image(width_, height_, 1, VK_FORMAT_R8G8B8A8_UNORM, VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT, VK_IMAGE_ASPECT_COLOR_BIT, samples_);
      msaa_depth_ = make_image(width_, height_, 1, VK_FORMAT_D32_SFLOAT, VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT, VK_IMAGE_ASPECT_DEPTH_BIT, samples_);
    }
    msaa_applied_ = opts_.msaa;
    if (samples_ != VK_SAMPLE_COUNT_1_BIT) host::log("vulkan: %dx MSAA", (int)samples_);
    efb_cleared_ = false;
  }

  void create_white() {
    white_ = make_image(1, 1, 1, VK_FORMAT_R8G8B8A8_UNORM, VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT, VK_IMAGE_ASPECT_COLOR_BIT);
    pending_white_ = true;
  }

  // ---- Frame ----
  struct Frame_ {
    VkCommandPool commands = VK_NULL_HANDLE;
    VkCommandBuffer upload = VK_NULL_HANDLE, cmd = VK_NULL_HANDLE;
    VkFence fence = VK_NULL_HANDLE;
    VkSemaphore acquired = VK_NULL_HANDLE;
    VkDescriptorPool pool = VK_NULL_HANDLE;
    Buffer ring;
    Image sdr_picture;   // only allocated when the swapchain needs an scRGB conversion pass
    std::vector<Image> dead;
    std::vector<std::pair<VkBuffer, VkDeviceMemory>> dead_buffers;
    bool uploads = false;
    VkQueryPool timers = VK_NULL_HANDLE;
    uint32_t timer_mask = 0;   // which timestamps this slot's frame wrote (bit i: query i)
  };
  static constexpr uint32_t kTimers = 4;

  struct RingOverflow : std::runtime_error { using std::runtime_error::runtime_error; };

  VkDeviceSize ring_alloc(VkDeviceSize bytes, VkDeviceSize align) {
    Buffer& r = frames_[slot_].ring;
    const VkDeviceSize at = (r.used + align - 1) / align * align;
    if (at + bytes > r.size) throw RingOverflow("vulkan: a frame needed more than the per-frame buffer");
    r.used = at + bytes;
    return at;
  }

  void begin_frame(const Frame& frame) {
    if (worker_lost_) throw DeviceLost("pipeline worker");
    finish_prewarm();
    frame_widescreen_aspect_ = frame.widescreen_aspect;
    slot_ = (slot_ + 1) % kFrames;
    Frame_& f = frames_[slot_];
    present_wait_ = 0; acquire_wait_ = 0;   // a frame that presents nothing waited for nothing
    // The frames still running on the GPU when this one starts: the queue depth the player feels.
    unsigned queued = 0;
    for (const auto& other : frames_) if (vkGetFenceStatus && vkGetFenceStatus(device_, other.fence) == VK_NOT_READY) ++queued;
    check(vkWaitForFences(device_, 1, &f.fence, VK_TRUE, UINT64_MAX), "frame fence");
    slot_submission_[slot_] = ++submissions_;   // this slot's earlier submission has finished
    read_gpu_timers(slot_);
    if (++frame_counter_ % 300 == 0) {
      // As Direct3D 12's line: what a "gets laggier the longer I play" report needs.
      host::log("gpu: %.2f ms/frame (present pass %.2f), %u frames queued, solver pairs %zu, textures %zu, pipelines %zu",
                gpu_frame_samples_ ? gpu_frame_ms_ / gpu_frame_samples_ : 0.0, gpu_present_samples_ ? gpu_present_ms_ / gpu_present_samples_ : 0.0,
                queued, solver_pair_counter().load(std::memory_order_relaxed), textures_.size() + copies_.size(), (pipelines_.size() + prepared_count_.load()));
      gpu_frame_ms_ = gpu_present_ms_ = 0; gpu_frame_samples_ = gpu_present_samples_ = 0;
    }
    if (frame_counter_ % 30 == 1) update_vram();
    for (auto& img : f.dead) destroy(img);
    f.dead.clear();
    for (auto& b : f.dead_buffers) { vkDestroyBuffer(device_, b.first, nullptr); vkFreeMemory(device_, b.second, nullptr); }
    f.dead_buffers.clear();
    vkResetCommandPool(device_, f.commands, 0);
    vkResetDescriptorPool(device_, f.pool, 0);
    f.ring.used = 0; f.uploads = false;
    ++sequence_;
    swap_in_ready_replacements();
    VkCommandBufferBeginInfo begin{VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO};
    begin.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
    check(vkBeginCommandBuffer(f.upload, &begin), "begin upload");
    check(vkBeginCommandBuffer(f.cmd, &begin), "begin frame");
    f.timer_mask = 0;
    if (f.timers) {
      vkCmdResetQueryPool(f.upload, f.timers, 0, kTimers);
      vkCmdWriteTimestamp(f.upload, VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT, f.timers, 0);
      f.timer_mask |= 1;
    }
    rendering_ = false;
    if (pending_white_) {
      const uint32_t white = 0xFFFFFFFFu;
      upload_level(white_, 0, 1, 1, &white);
      finish_upload(white_);
      pending_white_ = false;
    }
#ifdef GX_PC_SETTINGS
    if (settings_ui_ready()) {
      if (settings_textures_dirty()) drop_textures();
      settings_set_game_aspect(presented_aspect(opts_, frame_widescreen_aspect_));
      settings_set_hud_snapshot(frame);
      const bool old_vsync = opts_.vsync;
      if (settings_frame(settings_state_, opts_)) {
        apply_fullscreen_mode();
        if (opts_.vsync != old_vsync) swapchain_dirty_ = true;
      }
    }
#endif
    // Fullscreen shortcuts (Alt+Enter, F11, and on Windows eligible F) and restoring exclusive
    // fullscreen after Alt+Tab, as in the Direct3D renderers.
    if (host::window_take_fullscreen_toggle()) {
      if (opts_.exclusive_fullscreen) opts_.exclusive_fullscreen = false;
      else opts_.fullscreen = !host::window_is_fullscreen();
      apply_fullscreen_mode();
    }
    if (host::window_take_activation() && opts_.exclusive_fullscreen) apply_fullscreen_mode();
    // The internal scale follows the window (auto scale) and the MSAA setting, whoever changed them:
    // the panel, a fullscreen shortcut, or a drag of the window edge (resize()).
    if (pick_scale() != scale_ || opts_.msaa != msaa_applied_) rebuild_efb();
    publish_arcade_look(opts_.arcade_look);
    match_scene_filter_ = match_scene_filter(frame);
#ifdef GX_PC_SETTINGS
    if (texture_replacements::configure(opts_.custom_textures) || texture_replacements::take_cosmetics_changed()) drop_textures();
#endif
    if (opts_.anisotropy != anisotropy_applied_) {
      anisotropy_applied_ = opts_.anisotropy;
      idle();
      for (auto& s : samplers_) vkDestroySampler(device_, s.second, nullptr);
      samplers_.clear();
    }
    if (!efb_cleared_) {
      barrier(f.cmd, efb_color_, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL);
      barrier(f.cmd, efb_depth_, VK_IMAGE_LAYOUT_DEPTH_ATTACHMENT_OPTIMAL, VK_IMAGE_ASPECT_DEPTH_BIT);
      begin_efb(true);
      efb_cleared_ = true;
    }
  }

  void end_frame(bool presented, const Frame& frame) {
    Frame_& f = frames_[slot_];
    end_efb();
    if (f.timers) { vkCmdWriteTimestamp(f.cmd, VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT, f.timers, 3); f.timer_mask |= 8; }
    check(vkEndCommandBuffer(f.upload), "end upload");
    check(vkEndCommandBuffer(f.cmd), "end frame");
    VkCommandBuffer buffers[] = {f.upload, f.cmd};
    VkSubmitInfo submit{VK_STRUCTURE_TYPE_SUBMIT_INFO};
    submit.commandBufferCount = 2; submit.pCommandBuffers = buffers;
    const VkPipelineStageFlags wait_stage = VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT;
    if (presented && acquired_) {
      submit.waitSemaphoreCount = 1; submit.pWaitSemaphores = &f.acquired; submit.pWaitDstStageMask = &wait_stage;
      submit.signalSemaphoreCount = 1; submit.pSignalSemaphores = &swap_done_[image_index_];
    }
    check(vkResetFences(device_, 1, &f.fence), "frame fence");
    // Dev-only, once in a live match: 4 loses the device, 5 also refuses its replacement.
    static const char* fault = host::test_env::automated_getenv("MELEE_TEST_VULKAN_FAULT");
    const bool lose = !replacing_ && fault && (*fault == '4' || *fault == '5') &&
                      presented && frame_in_match(frame) && frame.source_match_frame >= 180;
    check(lose ? VK_ERROR_DEVICE_LOST : vkQueueSubmit(queue_, 1, &submit, f.fence), "submit");
    if (presented && acquired_) {
      // As Direct3D 12: a shown frame waits for its place in the display queue after it is recorded
      // and submitted (the CPU records this frame while the GPU runs the last one), then for the
      // presentation loop's deadline; both are this frame's wait (presentation_wait_seconds).
      const double wait_start = host::now_seconds();
      wait_previous_present();
      const double spin_start = host::now_seconds();
      spin_to_deadline();
      const double present_call = host::now_seconds();
      VkPresentInfoKHR p{VK_STRUCTURE_TYPE_PRESENT_INFO_KHR};
      p.waitSemaphoreCount = 1; p.pWaitSemaphores = &swap_done_[image_index_];
      p.swapchainCount = 1; p.pSwapchains = &swapchain_; p.pImageIndices = &image_index_;
      const uint64_t id = present_id_ + 1;
      const void** tail = &p.pNext;
      VkPresentIdKHR present_id{VK_STRUCTURE_TYPE_PRESENT_ID_KHR};
      if (present_id_on_) { present_id.swapchainCount = 1; present_id.pPresentIds = &id; *tail = &present_id; tail = &present_id.pNext; }
#ifndef _WIN32
      VkPresentTimeGOOGLE present_time{(uint32_t)id, 0};
      VkPresentTimesInfoGOOGLE present_times{VK_STRUCTURE_TYPE_PRESENT_TIMES_INFO_GOOGLE};
      if (display_timing_on_) { present_times.swapchainCount = 1; present_times.pTimes = &present_time; *tail = &present_times; tail = &present_times.pNext; }
#endif
      (void)tail;
      const VkResult r = [&] { host::perf::Scope wait_cost(host::perf::Stage::Wait); return vkQueuePresentKHR(queue_, &p); }();
      const double present_end = host::now_seconds();
      present_wait_ = acquire_wait_ + (present_end - wait_start);
      stat_acquire_ += acquire_wait_; stat_wait_ += spin_start - wait_start; stat_spin_ += present_call - spin_start;
      stat_present_ += present_end - present_call; ++stat_frames_;
      if (r == VK_SUCCESS || r == VK_SUBOPTIMAL_KHR) { present_id_ = id; if (present_id_on_) last_present_id_ = id; }
      if (r == VK_ERROR_OUT_OF_DATE_KHR || r == VK_SUBOPTIMAL_KHR || exclusive_lost(r)) swapchain_dirty_ = true;
      else if (r != VK_SUCCESS) check(r, "present");
      ++presented_;
      if (r == VK_SUCCESS || r == VK_SUBOPTIMAL_KHR) {
        if (frame.test_fill < 0) host::startup_first_frame();
#ifndef _WIN32
        host::window_presented(presented_);
#endif
      }
      if ((presented_ & 31) == 0) update_variable_refresh();
#ifdef _WIN32
      if ((presented_ & 127) == 0) track_vblank();   // a move to another monitor restarts the clock there
#endif
      if (capture_pending_) write_capture();
    }
    acquired_ = false;
  }

  void begin_efb(bool clear_all = false) {
    if (rendering_) return;
    Frame_& f = frames_[slot_];
    barrier(f.cmd, efb_color_, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL);
    barrier(f.cmd, efb_depth_, VK_IMAGE_LAYOUT_DEPTH_ATTACHMENT_OPTIMAL, VK_IMAGE_ASPECT_DEPTH_BIT);
    const bool msaa = samples_ != VK_SAMPLE_COUNT_1_BIT;
    if (msaa) {
      barrier(f.cmd, msaa_color_, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL);
      barrier(f.cmd, msaa_depth_, VK_IMAGE_LAYOUT_DEPTH_ATTACHMENT_OPTIMAL, VK_IMAGE_ASPECT_DEPTH_BIT);
    }
    VkRenderingAttachmentInfo color{VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO};
    color.imageView = msaa ? msaa_color_.view : efb_color_.view; color.imageLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
    color.loadOp = clear_all ? VK_ATTACHMENT_LOAD_OP_CLEAR : VK_ATTACHMENT_LOAD_OP_LOAD; color.storeOp = VK_ATTACHMENT_STORE_OP_STORE;
    color.clearValue.color = {{0, 0, 0, 1}};
    VkRenderingAttachmentInfo depth{VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO};
    depth.imageView = msaa ? msaa_depth_.view : efb_depth_.view; depth.imageLayout = VK_IMAGE_LAYOUT_DEPTH_ATTACHMENT_OPTIMAL;
    depth.loadOp = color.loadOp; depth.storeOp = VK_ATTACHMENT_STORE_OP_STORE; depth.clearValue.depthStencil = {0.0f, 0};
    if (msaa) {
      color.resolveMode = VK_RESOLVE_MODE_AVERAGE_BIT; color.resolveImageView = efb_color_.view;
      color.resolveImageLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
      depth.resolveMode = VK_RESOLVE_MODE_SAMPLE_ZERO_BIT; depth.resolveImageView = efb_depth_.view;
      depth.resolveImageLayout = VK_IMAGE_LAYOUT_DEPTH_ATTACHMENT_OPTIMAL;
    }
    VkRenderingInfo info{VK_STRUCTURE_TYPE_RENDERING_INFO};
    info.renderArea = {{0, 0}, {width_, height_}}; info.layerCount = 1;
    info.colorAttachmentCount = 1; info.pColorAttachments = &color; info.pDepthAttachment = &depth;
    vkCmdBeginRendering(f.cmd, &info);
    rendering_ = true;
    bound_pipeline_ = VK_NULL_HANDLE;
  }
  void end_efb() {
    if (!rendering_) return;
    vkCmdEndRendering(frames_[slot_].cmd);
    rendering_ = false;
  }

  void rebuild_efb() {
    idle();
    host::log("vulkan: internal scale %d -> %d", scale_, pick_scale());
    end_efb();
    retire(efb_color_); retire(efb_depth_); retire(msaa_color_); retire(msaa_depth_);
    for (auto& c : copies_) retire(c.second);
    copies_.clear();
    scale_ = pick_scale();
    create_efb();
    Frame_& f = frames_[slot_];
    begin_efb(true);
    (void)f;
    efb_cleared_ = true;
  }

  void drop_textures() {
    for (auto& t : textures_) retire(t.second);
    textures_.clear();
    pending_hd_.clear();
    replacement_bytes_ = 0;
  }

  // A pack replacement that finished decoding in the background: the original drawn meanwhile goes,
  // so the next use builds the texture from the replacement (load() then returns it at once). The
  // retired image lives until this slot comes round again, past every frame that may still read it.
  void swap_in_ready_replacements() {
    if (pending_hd_.empty() || (sequence_ & 1)) return;
    // A few a frame: the background decoder finishes them in batches, and swapping a whole batch in
    // at once uploaded every one of its pictures in the same frame (a 0.3 s hitch in the middle of a
    // match with a large pack).
    int swapped = 0;
    for (auto it = pending_hd_.begin(); it != pending_hd_.end() && swapped < 6;) {
      auto tex = textures_.find(it->first);
      if (tex == textures_.end()) { it = pending_hd_.erase(it); continue; }
      if (!texture_replacements::ready(it->second)) { ++it; continue; }
      ++swapped;
      replacement_bytes_ -= std::min(replacement_bytes_, tex->second.charged);
      retire(tex->second);
      textures_.erase(tex);
      it = pending_hd_.erase(it);
    }
  }

  // ---- Shaders and pipelines ----
  VkShaderModule module(const std::vector<uint32_t>& words) {
    VkShaderModuleCreateInfo info{VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO};
    info.codeSize = words.size() * 4; info.pCode = words.data();
    VkShaderModule m; check(vkCreateShaderModule(device_, &info, nullptr, &m), "shader module");
    return m;
  }
  VkShaderModule cached_module(uint64_t key, const std::string& hlsl, bool vertex) {
    const uint64_t k = key ^ (vertex ? 0xA5A5000000000000ull : 0x5A5A000000000000ull);
    if (auto i = modules_.find(k); i != modules_.end()) return i->second;
    VkShaderModule m = module(spirv_for(hlsl, vertex));
    modules_.emplace(k, m);
    return m;
  }

  VkPipeline blit_pipeline(VkFormat format, VkShaderModule fragment = VK_NULL_HANDLE, bool efb = false) {
    VkPipelineShaderStageCreateInfo stages[2]{};
    stages[0] = {VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, nullptr, 0, VK_SHADER_STAGE_VERTEX_BIT, blit_vs_, "main", nullptr};
    stages[1] = {VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, nullptr, 0, VK_SHADER_STAGE_FRAGMENT_BIT,
                 fragment ? fragment : blit_ps_, "main", nullptr};
    VkPipelineVertexInputStateCreateInfo vi{VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO};
    VkPipelineColorBlendAttachmentState blend{}; blend.colorWriteMask = 0xF;
    return build_pipeline(stages, vi, VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST, VK_POLYGON_MODE_FILL, VK_CULL_MODE_NONE, blend,
                          false, false, VK_COMPARE_OP_ALWAYS, blit_layout_, format, efb ? VK_FORMAT_D32_SFLOAT : VK_FORMAT_UNDEFINED,
                          efb ? samples_ : VK_SAMPLE_COUNT_1_BIT);
  }

  VkPipeline build_pipeline(const VkPipelineShaderStageCreateInfo* stages, const VkPipelineVertexInputStateCreateInfo& vi,
                            VkPrimitiveTopology topology, VkPolygonMode fill, VkCullModeFlags cull,
                            const VkPipelineColorBlendAttachmentState& blend, bool depth_test, bool depth_write, VkCompareOp compare,
                            VkPipelineLayout layout, VkFormat color, VkFormat depth,
                            VkSampleCountFlagBits samples = VK_SAMPLE_COUNT_1_BIT,
                            VkPipelineCreationFeedback* feedback = nullptr) {
    VkPipelineInputAssemblyStateCreateInfo ia{VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO};
    ia.topology = topology;
    VkPipelineViewportStateCreateInfo vp{VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO};
    vp.viewportCount = 1; vp.scissorCount = 1;
    VkPipelineRasterizationStateCreateInfo rs{VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO};
    rs.polygonMode = fill; rs.cullMode = cull; rs.frontFace = VK_FRONT_FACE_CLOCKWISE; rs.lineWidth = 1.0f;
    VkPipelineMultisampleStateCreateInfo ms{VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO};
    ms.rasterizationSamples = samples;
    VkPipelineDepthStencilStateCreateInfo ds{VK_STRUCTURE_TYPE_PIPELINE_DEPTH_STENCIL_STATE_CREATE_INFO};
    ds.depthTestEnable = depth_test; ds.depthWriteEnable = depth_write; ds.depthCompareOp = compare;
    VkPipelineColorBlendStateCreateInfo cb{VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO};
    cb.attachmentCount = 1; cb.pAttachments = &blend;
    const VkDynamicState dyn[] = {VK_DYNAMIC_STATE_VIEWPORT, VK_DYNAMIC_STATE_SCISSOR};
    VkPipelineDynamicStateCreateInfo dy{VK_STRUCTURE_TYPE_PIPELINE_DYNAMIC_STATE_CREATE_INFO};
    dy.dynamicStateCount = 2; dy.pDynamicStates = dyn;
    VkPipelineRenderingCreateInfo rendering{VK_STRUCTURE_TYPE_PIPELINE_RENDERING_CREATE_INFO};
    rendering.colorAttachmentCount = 1; rendering.pColorAttachmentFormats = &color; rendering.depthAttachmentFormat = depth;
    // Vulkan 1.3 core: whether the pipeline came out of the pipeline cache (for the cache_hits line).
    VkPipelineCreationFeedbackCreateInfo feedback_info{VK_STRUCTURE_TYPE_PIPELINE_CREATION_FEEDBACK_CREATE_INFO};
    if (feedback) { *feedback = {}; feedback_info.pPipelineCreationFeedback = feedback; rendering.pNext = &feedback_info; }
    VkGraphicsPipelineCreateInfo info{VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO};
    info.pNext = &rendering; info.stageCount = 2; info.pStages = stages; info.pVertexInputState = &vi;
    info.pInputAssemblyState = &ia; info.pViewportState = &vp; info.pRasterizationState = &rs; info.pMultisampleState = &ms;
    info.pDepthStencilState = &ds; info.pColorBlendState = &cb; info.pDynamicState = &dy; info.layout = layout;
    const double start = pipeline_trace_start();
    VkPipeline p; check(vkCreateGraphicsPipelines(device_, pipeline_cache_, 1, &info, nullptr, &p), "pipeline");
    if (!feedback) trace_pipeline(start, "blit", 0, 0, color);
    return p;
  }

  // The GX blend, depth and cull state of a draw, packed into the pipeline key.
  static uint32_t pipeline_state(const DrawCall& dc, DrawTopology topology) {
    const uint32_t blend = dc.bp.blendmode(), zmode = dc.bp.zmode(), cull = dc.bp.cullmode();
    uint32_t sf = bits(blend, 8, 3), df = bits(blend, 5, 3);
    if ((dc.bp.zcontrol() & 7) != 1) {   // no destination alpha in this EFB format: it reads as 1
      if (sf == 6) sf = 1; if (sf == 7) sf = 0; if (df == 6) df = 1; if (df == 7) df = 0;
    }
    uint32_t s = 0;
    s |= (blend & 1);                       // 0: blending on
    s |= sf << 1;                           // 1..3
    s |= df << 4;                           // 4..6
    s |= ((blend >> 11) & 1) << 7;          // 7: reverse subtract
    s |= ((blend >> 3) & 1) << 8;           // 8: colour write
    s |= ((blend >> 4) & 1) << 9;           // 9: alpha write
    s |= (zmode & 1) << 10;                 // 10: depth test
    s |= (((zmode & 1) && (zmode & 16)) ? 1u : 0u) << 11;   // 11: depth write
    s |= bits(zmode, 1, 3) << 12;           // 12..14: compare
    s |= (cull & 3) << 15;                  // 15..16
    s |= (topology == DrawTopology::Lines ? 1u : 0u) << 17;
    return s;
  }

  PipelineKey pipeline_key(const DrawCall& dc, DrawTopology topology, const VSUid& vs, const PSUid& ps) const {
    // Bits 19 and up: the EFB's sample count, so an MSAA change builds its own pipelines.
    return {vs.hash(), ps.hash(), pipeline_state(dc, topology) | (uint32_t(samples_) << 19)};
  }

  // The owner builds the maps once. A draw can claim any unstarted job immediately,
  // waiting only if a worker is already creating that very pipeline.
  struct Program {
    PipelineKey key;
    VkShaderModule vs, ps;
    std::once_flag once;
    VkPipeline handle = VK_NULL_HANDLE;
    Program(PipelineKey k, VkShaderModule v, VkShaderModule p) : key(k), vs(v), ps(p) {}
  };
  std::deque<Program> programs_;
  std::unordered_map<PipelineKey, Program*, PipelineKeyHash> prepared_, prepared_programs_;
  std::atomic<size_t> next_program_{0}, prepared_count_{0};
  std::atomic<bool> stop_prewarm_{false};
  std::vector<std::thread> prewarm_threads_;
  std::exception_ptr prewarm_error_;
  std::mutex prewarm_mutex_;

  VkPipeline prepare(Program& p) {
    std::call_once(p.once, [&] {
      p.handle = make_game_pipeline(p.key, p.vs, p.ps);
      ++prepared_count_;
    });
    return p.handle;
  }

  VkPipeline find_pipeline(const PipelineKey& key) {
    if (auto found = prepared_.find(key); found != prepared_.end()) return prepare(*found->second);
    if (auto found = pipelines_.find(key); found != pipelines_.end()) return found->second;
    return VK_NULL_HANDLE;
  }

  Program* prepared_program(const Recipe& r) {
    const auto it = prepared_programs_.find({r.vs_spv, r.ps_spv, r.state});
    return it == prepared_programs_.end() ? nullptr : it->second;
  }

  VkPipeline alias_prepared_pipeline(const PipelineKey& key, const Recipe& recipe) {
    if (auto* p = prepared_program(recipe)) {
      prepared_.emplace(key, p);
      return prepare(*p);
    }
    return VK_NULL_HANDLE;
  }

  VkPipeline pipeline(const DrawCall& dc, DrawTopology topology) {
    auto vs = make_vs_uid(dc); auto ps = make_ps_uid(dc);
    const PipelineKey key = pipeline_key(dc, topology, vs, ps);
    if (const auto ready = find_pipeline(key)) {
      if (!seeded_recipes_.empty()) {
        if (auto recipe = seeded_recipes_.find(key); recipe != seeded_recipes_.end()) {
          remember_recipe(recipe->second);
          seeded_recipes_.erase(recipe);
        }
      }
      return ready;
    }
    const double start = pipeline_trace_start();
    const std::string vs_hlsl = generate_vertex_shader(vs), ps_hlsl = generate_pixel_shader(ps);
    const Recipe recipe{key.vs, key.ps, spirv_hash(vs_hlsl, true), spirv_hash(ps_hlsl, false), key.state, 0};
    if (const auto alias = alias_prepared_pipeline(key, recipe)) {
      remember_recipe(recipe);
      return alias;
    }
    // Saved recipes prewarm known pipelines. A new GX state still needs its exact pipeline before
    // recording the draw, including any EFB copy that can be sampled by later frames.
    VkPipeline p = game_pipeline(key, cached_module(key.vs, vs_hlsl, true), cached_module(key.ps, ps_hlsl, false));
    trace_pipeline(start, "draw-total", key.vs, key.ps, key.state);
    remember_recipe(recipe);
    return p;
  }

  // Each pipeline the game builds is recorded with its two SPIR-V files. At the next start the
  // recipes are built through the driver's cache. A recipe whose SPIR-V is gone is dropped.
  // Recipe is declared with the cache saver above (vk_recipes::Recipe, the file format).
  static constexpr size_t kMaxRecipes = vk_recipes::kMax;
  std::vector<Recipe> recipes_;
  std::unordered_map<PipelineKey, Recipe, PipelineKeyHash> seeded_recipes_;

  void prewarm_pipelines() {
    const auto dir = shader_cache_dir();
    const auto saved = vk_recipes::read(dir / "vk_recipes.bin", recipe_identity());
    const size_t built = prewarm_recipes(saved, nullptr);
    size_t seeded = 0;
    if (!built && seed_allowed_) {
      // Sys is part of the install. The writable shader cache remains empty on a fresh install
      // and uses the same isolated path as the rest of the game's cache in agent runs.
      const auto name = std::string("vulkan-") + shader_compiler() + ".seed";
      auto seed = vk_recipes::read_seed(std::filesystem::u8path(host::options.sys_dir) / name, seed_identity());
      seeded = prewarm_recipes(seed.recipes, &seed);
      if (!seeded) {
        const auto path = dir / "vk_recipes.shipped.bin";
        const auto packaged = vk_recipes::read(path, recipe_identity());
        seeded = prewarm_recipes(packaged.empty() ? vk_recipes::read_legacy_seed(path) : packaged, nullptr);
      }
    }
    { std::lock_guard<std::mutex> lock(recipes_mutex_); recipes_saved_ = recipes_.size(); }
    // A background seed may still be writing its modules. Don't publish recipes
    // pointing to missing files if the player exits before those writes finish.
    recipes_ready_ = prewarm_threads_.empty() || shader_files_.empty();
    if (prewarm_threads_.empty()) log_pipeline_stats("startup", cache_saver_.saved_bytes());
  }

  // Seed modules are already validated in memory. Populate the writable cache off
  // the window thread, so hundreds of small file writes cannot delay a direct join.
  struct ShaderFile { uint64_t hash; bool vertex; std::vector<uint32_t> words; };
  std::vector<ShaderFile> shader_files_;
  std::atomic<size_t> next_file_{0}, finished_workers_{0};

  VkShaderModule recipe_module(uint64_t uid, uint64_t spv, bool vertex, const vk_recipes::Seed* seed) {
    const uint64_t key = uid ^ (vertex ? 0xA5A5000000000000ull : 0x5A5A000000000000ull);
    if (auto known = modules_.find(key); known != modules_.end()) return known->second;
    if (seed) return modules_.emplace(key, module(seed->shaders.at(spv))).first->second;
    auto words = spirv_cache::read(spirv_path(spv, vertex));
    if (words.empty()) return VK_NULL_HANDLE;
    return modules_.emplace(key, module(words)).first->second;
  }

  void join_prewarm() {
    for (auto& t : prewarm_threads_) t.join();
    prewarm_threads_.clear();
    shader_files_.clear();
  }

  void prewarm_worker() {
    try {
      if (const auto* delay = host::test_env::automated_getenv("MELEE_TEST_VK_PREWARM_MS"))
        for (int ms = std::clamp(std::atoi(delay), 0, 60000); ms > 0 && !stop_prewarm_; ms -= 10)
          std::this_thread::sleep_for(std::chrono::milliseconds(10));
      while (!stop_prewarm_) {
        // Nearby recipes often share driver work. Keep them on the same worker.
        const size_t first = next_program_.fetch_add(16);
        if (first >= programs_.size()) break;
        for (size_t i = first; i < std::min(first + 16, programs_.size()) && !stop_prewarm_; ++i)
          prepare(programs_[i]);
      }
      while (!stop_prewarm_) {
        const size_t i = next_file_++;
        if (i >= shader_files_.size()) break;
        const auto& file = shader_files_[i];
        const auto path = spirv_path(file.hash, file.vertex);
        if (spirv_cache::read(path) != file.words) spirv_cache::write(path, file.words);
      }
    } catch (...) {
      std::lock_guard<std::mutex> lock(prewarm_mutex_);
      if (!prewarm_error_) prewarm_error_ = std::current_exception();
      stop_prewarm_ = true;
    }
    ++finished_workers_;
  }

  bool finish_prewarm() {
    if (prewarm_threads_.empty()) return true;
    if (finished_workers_ != prewarm_threads_.size()) return false;
    join_prewarm();
    if (prewarm_error_) {
      if (replacing_) throw DeviceLost("replacement pipeline build");
      std::rethrow_exception(prewarm_error_);
    }
    if (opts_.background_prewarm) {
      if (!recipes_ready_.exchange(true)) cache_saver_.mark_dirty();
      host::log("vulkan: background preparation finished (%zu Vulkan objects)", programs_.size());
    }
    return true;
  }

  size_t prewarm_recipes(const std::vector<Recipe>& saved, vk_recipes::Seed* seed) {
    if (saved.empty()) return 0;
    const auto start = std::chrono::steady_clock::now();
    progress_pacer_ = progress_frame::Pacer();
    for (Recipe r : saved) {
      if ((r.state >> 26) || (r.state & (1u << 18))) continue;  // reserved and legacy wireframe bits
      if (seed) r.state = (r.state & ((1u << 19) - 1)) | (uint32_t(samples_) << 19);
      if (state_samples(r.state) != samples_) { remember_recipe(r); continue; }
      const PipelineKey key{r.vs, r.ps, r.state};
      if (prepared_.count(key)) continue;
      // Different GX registers can generate the same program. Keep sample count,
      // attachment state and topology in the key. MoltenVK needs separate handles.
      auto* p = prepared_program(r);
      if (!p) {
        const auto vm = recipe_module(r.vs, r.vs_spv, true, seed);
        const auto pm = recipe_module(r.ps, r.ps_spv, false, seed);
        if (!vm || !pm) continue;
        p = &programs_.emplace_back(key, vm, pm);
        if (kReusePreparedPrograms) prepared_programs_.emplace(PipelineKey{r.vs_spv, r.ps_spv, r.state}, p);
      }
      prepared_.emplace(key, p);
      if (seed) seeded_recipes_.emplace(key, r);   // only drawn recipes join the next warm boot
      else remember_recipe(r);
    }
    if (programs_.empty()) return 0;
    if (seed) {
      auto queue_file = [&](uint64_t hash, bool vertex) {
        auto& words = seed->shaders.at(hash);
        if (!words.empty()) shader_files_.push_back({hash, vertex, std::move(words)});
      };
      for (const auto& r : saved) { queue_file(r.vs_spv, true); queue_file(r.ps_spv, false); }
    }
    const unsigned threads = std::clamp(std::thread::hardware_concurrency() / 2, 1u, 3u);
    for (unsigned i = 0; i < threads; ++i) prewarm_threads_.emplace_back([this] { prewarm_worker(); });
    if (!opts_.background_prewarm) {
      while (!finish_prewarm()) {
        show_progress(prepared_count_, programs_.size());
        std::this_thread::sleep_for(std::chrono::milliseconds(2));
      }
    }
    host::log("vulkan: %s %zu pipelines from %zu %s recipes in %.1f ms (%zu Vulkan objects) on %u threads",
              opts_.background_prewarm ? "queued" : "prewarmed", prepared_.size(), saved.size(), seed ? "startup seed" : "cached",
              std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - start).count(), programs_.size(), threads);
    return prepared_.size();
  }

  struct DeferredFrame {
    Frame frame;
    std::vector<PipelineKey> pipelines;
    size_t bytes;
  };
  std::deque<DeferredFrame> deferred_frames_;
  Frame deferred_recycle_;
  size_t deferred_bytes_ = 0, deferred_peak_ = 0, forced_deferred_ = 0;
  double last_deferred_present_ = 0.0;

  static size_t deferred_size(const Frame& frame) {
    return frame.vertices.capacity() * sizeof(Vertex) + frame.draws.capacity() * sizeof(DrawCall) +
           frame.segments.capacity() * sizeof(DrawSegment) + frame.commands.capacity() * sizeof(FrameCommand) +
           frame.copies.capacity() * sizeof(EfbCopy);
  }

  void render_deferred(bool skip) {
    auto& oldest = deferred_frames_.front();
    skip_present_ = skip;
    submit_frame(oldest.frame);
    skip_present_ = false;
    if (!skip) last_deferred_present_ = host::now_seconds();
    deferred_bytes_ -= oldest.bytes;
    deferred_recycle_ = std::move(oldest.frame);
    deferred_frames_.pop_front();
  }

  std::vector<PipelineKey> request_pipelines(const Frame& frame) {
    std::vector<PipelineKey> missing;
    for (const DrawCall& dc : frame.draws) {
      if (dc.primitive < 0x80 || dc.primitive > 0xB0 || dc.vertex_count < 2) continue;
      // The decoder only groups segments of the same topology.
      const auto topology = dc.primitive >= 0xA8 ? DrawTopology::Lines : DrawTopology::Triangles;
      const auto vs = make_vs_uid(dc);
      const auto ps = make_ps_uid(dc);
      const auto key = pipeline_key(dc, topology, vs, ps);
      if (find_pipeline(key) || worker_failed_.count(key)) continue;
      if (std::find(missing.begin(), missing.end(), key) != missing.end()) continue;
      if (!pending_pipelines_.count(key)) {
        PipelineJob job{key, generate_vertex_shader(vs), generate_pixel_shader(ps),
                        {frame.sequence, frame.scene_major, frame.scene_minor, frame.source_match_frame}};
        if constexpr (kReusePreparedPrograms) {
          const Recipe recipe{key.vs, key.ps, spirv_hash(job.vs_hlsl, true), spirv_hash(job.ps_hlsl, false), key.state, 0};
          if (alias_prepared_pipeline(key, recipe)) {
            remember_recipe(recipe);
            continue;
          }
        }
        pending_pipelines_.insert(key);
        std::lock_guard<std::mutex> lock(jobs_mutex_);
        jobs_.push_back(std::move(job));
        jobs_cv_.notify_one();
      }
      missing.push_back(key);
    }
    return missing;
  }

  // ---- The pipeline worker ----
  // Workers build the requested pipelines (compile, shader modules, pipeline) and hand them
  // back before the render thread checks which complete frames are ready.
  struct PipelineJob { PipelineKey key; std::string vs_hlsl, ps_hlsl; PipelineTraceFrame frame; };
  struct PipelineDone {
    PipelineKey key{};
    VkPipeline pipeline = VK_NULL_HANDLE;
    VkShaderModule vs = VK_NULL_HANDLE, ps = VK_NULL_HANDLE;
    uint64_t vs_spv = 0, ps_spv = 0;
  };
  std::mutex jobs_mutex_;
  std::condition_variable jobs_cv_;
  std::deque<PipelineJob> jobs_;
  std::vector<PipelineDone> done_;
  bool worker_stop_ = false;
  std::atomic<bool> worker_lost_{false};
  std::array<std::thread, 2> workers_;
  std::unordered_set<PipelineKey, PipelineKeyHash> pending_pipelines_, worker_failed_;   // render thread only

  void start_pipeline_workers() {
    for (auto& worker : workers_) worker = std::thread([this] { pipeline_worker(); });
  }
  void stop_pipeline_worker() {
    if (!workers_.front().joinable()) return;
    {
      std::lock_guard<std::mutex> lock(jobs_mutex_);
      worker_stop_ = true;
      jobs_.clear();
    }
    jobs_cv_.notify_all();
    for (auto& worker : workers_) if (worker.joinable()) worker.join();
    integrate_pipelines();
  }
  void pipeline_worker() {
    for (;;) {
      PipelineJob job;
      {
        std::unique_lock<std::mutex> lock(jobs_mutex_);
        jobs_cv_.wait(lock, [this] { return worker_stop_ || !jobs_.empty(); });
        if (worker_stop_) return;
        job = std::move(jobs_.front());
        jobs_.pop_front();
      }
      PipelineDone d;
      d.key = job.key;
      try {
        pipeline_trace_frame = job.frame;
        const double start = pipeline_trace_start();
        d.vs = module(spirv_for(job.vs_hlsl, true));
        d.ps = module(spirv_for(job.ps_hlsl, false));
        d.pipeline = make_game_pipeline(job.key, d.vs, d.ps);
        trace_pipeline(start, "worker-total", job.key.vs, job.key.ps, job.key.state);
        d.vs_spv = spirv_hash(job.vs_hlsl, true);
        d.ps_spv = spirv_hash(job.ps_hlsl, false);
      } catch (const DeviceLost&) {
        worker_lost_ = true;
      } catch (const std::exception& e) {
        host::log("vulkan: pipeline worker: %s", e.what());
      }
      std::lock_guard<std::mutex> lock(jobs_mutex_);
      done_.push_back(d);
    }
  }
  void integrate_pipelines() {
    std::vector<PipelineDone> done;
    {
      std::lock_guard<std::mutex> lock(jobs_mutex_);
      done.swap(done_);
    }
    for (const PipelineDone& d : done) {
      pending_pipelines_.erase(d.key);
      // A module already kept (the same shader in another pipeline) stays; the new copy goes, which
      // is allowed once a pipeline is built from it.
      const uint64_t vk = d.key.vs ^ 0xA5A5000000000000ull, pk = d.key.ps ^ 0x5A5A000000000000ull;
      if (d.vs && !modules_.emplace(vk, d.vs).second) vkDestroyShaderModule(device_, d.vs, nullptr);
      if (d.ps && !modules_.emplace(pk, d.ps).second) vkDestroyShaderModule(device_, d.ps, nullptr);
      if (!d.pipeline) { worker_failed_.insert(d.key); continue; }   // the next draw builds it here and says why
      if (!pipelines_.emplace(d.key, d.pipeline).second) { vkDestroyPipeline(device_, d.pipeline, nullptr); continue; }
      if (recipes_.size() < kMaxRecipes) remember_recipe({d.key.vs, d.key.ps, d.vs_spv, d.ps_spv, d.key.state, 0});
    }
  }

  VkPipeline game_pipeline(const PipelineKey& key, VkShaderModule vs_module, VkShaderModule ps_module) {
    VkPipeline p = make_game_pipeline(key, vs_module, ps_module);
    pipelines_.emplace(key, p);
    return p;
  }

  VkPipeline make_game_pipeline(const PipelineKey& key, VkShaderModule vs_module, VkShaderModule ps_module) {
    VkPipelineShaderStageCreateInfo stages[2]{};
    stages[0] = {VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, nullptr, 0, VK_SHADER_STAGE_VERTEX_BIT, vs_module, "main", nullptr};
    stages[1] = {VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, nullptr, 0, VK_SHADER_STAGE_FRAGMENT_BIT, ps_module, "main", nullptr};
    // gx::Vertex in declaration order of the generated vertex shader's inputs (locations 0..14).
    VkVertexInputBindingDescription binding{0, sizeof(Vertex), VK_VERTEX_INPUT_RATE_VERTEX};
    std::vector<VkVertexInputAttributeDescription> attrs;
    attrs.push_back({0, 0, VK_FORMAT_R32G32B32_SFLOAT, 0});
    attrs.push_back({1, 0, VK_FORMAT_R32G32B32_SFLOAT, 12});
    attrs.push_back({2, 0, VK_FORMAT_R8G8B8A8_UNORM, 24});
    attrs.push_back({3, 0, VK_FORMAT_R8G8B8A8_UNORM, 28});
    for (uint32_t i = 0; i < 8; ++i) attrs.push_back({4 + i, 0, VK_FORMAT_R32G32_SFLOAT, 32 + 8 * i});
    attrs.push_back({12, 0, VK_FORMAT_R8G8B8A8_UINT, 96});
    attrs.push_back({13, 0, VK_FORMAT_R8G8B8A8_UINT, 100});
    attrs.push_back({14, 0, VK_FORMAT_R8_UINT, 104});
    VkPipelineVertexInputStateCreateInfo vi{VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO};
    vi.vertexBindingDescriptionCount = 1; vi.pVertexBindingDescriptions = &binding;
    vi.vertexAttributeDescriptionCount = (uint32_t)attrs.size(); vi.pVertexAttributeDescriptions = attrs.data();
    static const VkBlendFactor src[] = {VK_BLEND_FACTOR_ZERO, VK_BLEND_FACTOR_ONE, VK_BLEND_FACTOR_DST_COLOR, VK_BLEND_FACTOR_ONE_MINUS_DST_COLOR,
                                        VK_BLEND_FACTOR_SRC_ALPHA, VK_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA, VK_BLEND_FACTOR_DST_ALPHA, VK_BLEND_FACTOR_ONE_MINUS_DST_ALPHA};
    static const VkBlendFactor dst[] = {VK_BLEND_FACTOR_ZERO, VK_BLEND_FACTOR_ONE, VK_BLEND_FACTOR_SRC_COLOR, VK_BLEND_FACTOR_ONE_MINUS_SRC_COLOR,
                                        VK_BLEND_FACTOR_SRC_ALPHA, VK_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA, VK_BLEND_FACTOR_DST_ALPHA, VK_BLEND_FACTOR_ONE_MINUS_DST_ALPHA};
    static const VkCompareOp compare[] = {VK_COMPARE_OP_NEVER, VK_COMPARE_OP_GREATER, VK_COMPARE_OP_EQUAL, VK_COMPARE_OP_GREATER_OR_EQUAL,
                                          VK_COMPARE_OP_LESS, VK_COMPARE_OP_NOT_EQUAL, VK_COMPARE_OP_LESS_OR_EQUAL, VK_COMPARE_OP_ALWAYS};
    const uint32_t s = key.state;
    VkPipelineColorBlendAttachmentState blend{};
    blend.blendEnable = s & 1;
    blend.srcColorBlendFactor = src[bits(s, 1, 3)]; blend.dstColorBlendFactor = dst[bits(s, 4, 3)];
    blend.colorBlendOp = bits(s, 7, 1) ? VK_BLEND_OP_REVERSE_SUBTRACT : VK_BLEND_OP_ADD;
    blend.srcAlphaBlendFactor = VK_BLEND_FACTOR_ONE; blend.dstAlphaBlendFactor = VK_BLEND_FACTOR_ZERO; blend.alphaBlendOp = VK_BLEND_OP_ADD;
    blend.colorWriteMask = (bits(s, 8, 1) ? (VK_COLOR_COMPONENT_R_BIT | VK_COLOR_COMPONENT_G_BIT | VK_COLOR_COMPONENT_B_BIT) : 0) |
                           (bits(s, 9, 1) ? VK_COLOR_COMPONENT_A_BIT : 0);
    const CullSelect culled = cull_select(PipelineBackend::Vulkan, bits(s, 15, 2));
    const VkCullModeFlags vk_cull = culled == CullSelect::CullBack ? VK_CULL_MODE_BACK_BIT
                                 : culled == CullSelect::CullFront ? VK_CULL_MODE_FRONT_BIT
                                 : VK_CULL_MODE_NONE;
    VkPipelineCreationFeedback feedback{};
    const double start = pipeline_trace_start();
    VkPipeline p = build_pipeline(stages, vi, bits(s, 17, 1) ? VK_PRIMITIVE_TOPOLOGY_LINE_LIST : VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST,
                                  VK_POLYGON_MODE_FILL, vk_cull,
                                  blend, bits(s, 10, 1), bits(s, 11, 1), compare[bits(s, 12, 3)], layout_,
                                  VK_FORMAT_R8G8B8A8_UNORM, VK_FORMAT_D32_SFLOAT, state_samples(s), &feedback);
    trace_pipeline(start, "game", key.vs, key.ps, key.state, feedback.flags);
    // Only a pipeline the cache did not already hold makes the cache worth saving again.
    if (!(feedback.flags & VK_PIPELINE_CREATION_FEEDBACK_VALID_BIT)) { ++pipelines_unreported_; cache_dirty_ = true; cache_saver_.mark_dirty(); }
    else if (feedback.flags & VK_PIPELINE_CREATION_FEEDBACK_APPLICATION_PIPELINE_CACHE_HIT_BIT) ++pipelines_hit_;
    else { ++pipelines_compiled_; cache_dirty_ = true; cache_saver_.mark_dirty(); }
    return p;
  }

  // ---- Textures ----
  void upload_level(Image& img, uint32_t level, uint32_t w, uint32_t h, const void* rgba) {
    Frame_& f = frames_[slot_];
    const VkDeviceSize bytes = VkDeviceSize(w) * h * 4;
    VkBuffer source = f.ring.buffer; VkDeviceSize offset = 0;
    if (frames_[slot_].ring.used + bytes + 16 <= frames_[slot_].ring.size) {
      offset = ring_alloc(bytes, 16);
      std::memcpy(f.ring.mapped + offset, rgba, bytes);
    } else {   // a texture pack's large picture: its own staging buffer, freed with this frame
      Buffer staging = mapped_buffer(bytes, VK_BUFFER_USAGE_TRANSFER_SRC_BIT, false);
      std::memcpy(staging.mapped, rgba, bytes);
      source = staging.buffer;
      f.dead_buffers.push_back({staging.buffer, staging.memory});
    }
    barrier(f.upload, img, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL);
    VkBufferImageCopy region{};
    region.bufferOffset = offset; region.imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, level, 0, 1}; region.imageExtent = {w, h, 1};
    vkCmdCopyBufferToImage(f.upload, source, img.image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &region);
    f.uploads = true;
  }
  void finish_upload(Image& img) { barrier(frames_[slot_].upload, img, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL); }

  Image* texture(const TextureRef& t) {
    if (auto c = copies_.find(t.addr & 0x3FFFFFFFu); c != copies_.end()) {
      c->second.used = sequence_;
      return &c->second;
    }
    if (!t.data || !t.width || !t.height) return nullptr;
#ifdef GX_PC_SETTINGS
    // Checked before the texture cache: a target may be learned after the guest texture was cached,
    // and the next frames must switch at once (as gx_d3d11.cpp get_texture).
#endif
    const uint64_t desc[] = {t.data->hash, t.width, t.height, t.format, t.tlut_format, t.mip_levels};
    const uint64_t key = hash_bytes(desc, sizeof desc);
    if (auto i = textures_.find(key); i != textures_.end()) { i->second.used = sequence_; return &i->second; }
    const VkImageUsageFlags usage = VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT;
#ifdef GX_PC_SETTINGS
    // A recording draws the game's own textures, as on Direct3D 12: a pack arrives a few frames late.
    if (!opts_.replay_recording && (texture_replacements::enabled() || texture_replacements::cosmetics_enabled())) {
      const std::string name = texture_replacements::base_name(t, *t.data);
      if (texture_replacements::has(name) && !texture_replacements::ready(name)) {
        // Not decoded yet: the original now, the replacement from the background (as on Direct3D 12).
        // Decoding the PNG here held the frame, a stutter at every new stage, effect and menu.
        texture_replacements::request(name);
        pending_hd_[key] = name;
      } else if (texture_replacements::has(name)) {
        auto r = texture_replacements::load(name, replacement_bytes_ < replacement_budget_ ? replacement_budget_ - replacement_bytes_ : 0);
        texture_replacements::note_lookup(r != nullptr);
        if (r) {
          const uint32_t levels = std::max(1u, std::min(r->levels, 16u));
          Image img = make_image(r->width, r->height, levels, VK_FORMAT_R8G8B8A8_UNORM, usage, VK_IMAGE_ASPECT_COLOR_BIT);
          for (uint32_t level = 0; level < levels; ++level)
            upload_level(img, level, r->level_width[level], r->level_height[level], r->pixels.data() + r->level_offset[level]);
          finish_upload(img);
          img.used = sequence_;
          img.charged = img.bytes;
          replacement_bytes_ += img.bytes;
          return &textures_.emplace(key, img).first->second;
        }
      }
    }
#endif
    const uint32_t levels = texture_mip_count(t.width, t.height, t.mip_levels);
    Image img = make_image(t.width, t.height, levels, VK_FORMAT_R8G8B8A8_UNORM, usage, VK_IMAGE_ASPECT_COLOR_BIT);
    const uint8_t* data = t.data->image.data(); size_t remaining = t.data->image.size();
    uint32_t w = t.width, h = t.height;
    for (uint32_t level = 0; level < levels; ++level) {
      const uint32_t bytes = texture_level_bytes(w, h, t.format);
      if (bytes > remaining) { destroy(img); throw std::runtime_error("GX texture mip exceeded snapshot bytes"); }
      decode_texture(data, w, h, t.format, t.data->palette.data(), t.tlut_format, decoded_);
      upload_level(img, level, w, h, decoded_.data());
      data += bytes; remaining -= bytes;
      w = std::max(1u, w / 2); h = std::max(1u, h / 2);
    }
    finish_upload(img);
    img.used = sequence_;
    return &textures_.emplace(key, img).first->second;
  }

  VkSampler sampler(uint32_t mode0, uint32_t mode1) {
    const uint64_t key = (uint64_t(mode0) << 32) | mode1;
    if (auto i = samplers_.find(key); i != samplers_.end()) return i->second;
    static const VkSamplerAddressMode wraps[] = {VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE, VK_SAMPLER_ADDRESS_MODE_REPEAT,
                                                 VK_SAMPLER_ADDRESS_MODE_MIRRORED_REPEAT, VK_SAMPLER_ADDRESS_MODE_REPEAT};
    VkSamplerCreateInfo s{VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO};
    s.addressModeU = wraps[bits(mode0, 0, 2)]; s.addressModeV = wraps[bits(mode0, 2, 2)]; s.addressModeW = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
    const uint32_t minf = bits(mode0, 5, 3), mip = minf & 3; const bool linear = minf & 4;
    s.minFilter = linear ? VK_FILTER_LINEAR : VK_FILTER_NEAREST;
    s.magFilter = bits(mode0, 4, 1) ? VK_FILTER_LINEAR : VK_FILTER_NEAREST;
    s.mipmapMode = mip == 2 ? VK_SAMPLER_MIPMAP_MODE_LINEAR : VK_SAMPLER_MIPMAP_MODE_NEAREST;
    s.mipLodBias = float(sbits(mode0, 9, 8)) / 32;
    s.minLod = bits(mode1, 0, 8) / 16.0f;
    s.maxLod = mip ? bits(mode1, 8, 8) / 16.0f : 0.0f;
    if (anisotropy_applied_ > 1 && anisotropy_supported_ && linear && bits(mode0, 4, 1)) {
      s.anisotropyEnable = VK_TRUE; s.maxAnisotropy = float(std::clamp(anisotropy_applied_, 1, 16));
    }
    VkSampler out; check(vkCreateSampler(device_, &s, nullptr, &out), "sampler");
    samplers_.emplace(key, out);
    return out;
  }

  // ---- Draws ----
  void draw(const Frame& frame, const DrawCall& dc, const DrawMatrices* matrices, size_t vertex_override) {
    if (skip_for_arcade_backdrop(match_scene_filter_, frame, dc)) return;
    const float* vp = reinterpret_cast<const float*>(&dc.xf_regs[0x1A]);
    float x = (vp[3] - vp[0] - 342) * scale_, y = (vp[4] + vp[1] - 342) * scale_;
    float w = vp[0] * 2 * scale_, h = -vp[1] * 2 * scale_;
    if (w < 0) { x += w; w = -w; }
    if (h < 0) { y += h; h = -h; }
    float znear = std::clamp(1 - vp[5] / 16777216.0f, 0.0f, 1.0f), zfar = std::clamp(1 - (vp[5] - vp[2]) / 16777216.0f, 0.0f, 1.0f);
    if (zfar < znear) std::swap(zfar, znear);
    const auto tl = dc.bp.reg[BP_SCISSORTL], br = dc.bp.reg[BP_SCISSORBR], so = dc.bp.reg[BP_SCISSOROFFSET];
    const int ox = bits(so, 0, 10) * 2 - 342, oy = bits(so, 10, 10) * 2 - 342;
    const int l = std::clamp(int(bits(tl, 12, 12)) - ox - 342, 0, EFB_WIDTH), t = std::clamp(int(bits(tl, 0, 12)) - oy - 342, 0, EFB_HEIGHT);
    const int r = std::clamp(int(bits(br, 12, 12)) - ox - 341, 0, EFB_WIDTH), b = std::clamp(int(bits(br, 0, 12)) - oy - 341, 0, EFB_HEIGHT);
    if (r <= l || b <= t) return;
    index_scratch_.clear();
    DrawTopology topology = DrawTopology::Unsupported;
    if (dc.segment_count) {
      for (uint32_t i = 0; i < dc.segment_count; ++i) {
        const auto& seg = frame.segments.at(dc.first_segment + i);
        const uint32_t base = vertex_override != kNoOverride ? uint32_t(vertex_override + seg.first_vertex - dc.first_vertex) : seg.first_vertex;
        topology = append_segment_indices(index_scratch_, seg.primitive, seg.vertex_count, base);
      }
    } else topology = append_segment_indices(index_scratch_, dc.primitive, dc.vertex_count, vertex_override != kNoOverride ? uint32_t(vertex_override) : dc.first_vertex);
    if (index_scratch_.empty()) return;
    const VkPipeline p = pipeline(dc, topology);
    Frame_& f = frames_[slot_];
    begin_efb();
    // Textures first: an upload goes to the upload buffer, which runs before this frame's draws.
    VkDescriptorImageInfo images[8]{}, samplers[8]{};
    for (int unit = 0; unit < 8; ++unit) {
      Image* img = nullptr;
      if (dc.textures[unit].used) img = texture(dc.textures[unit]);
      if (!img) img = &white_;
      if (img->layout != VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL) {   // an EFB copy drawn this frame
        end_efb(); barrier(f.cmd, *img, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL); begin_efb();
      }
      images[unit] = {VK_NULL_HANDLE, img->view, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL};
      samplers[unit] = {sampler(dc.textures[unit].mode0, dc.textures[unit].mode1),
                        VK_NULL_HANDLE, VK_IMAGE_LAYOUT_UNDEFINED};
    }
    VSConstants vc{}; PSConstants pc{};
    fill_vs_constants(dc, vc, scale_, matrices);
    fill_ps_constants(dc, pc, scale_);
    const VkDeviceSize align = std::max<VkDeviceSize>(limits_.minUniformBufferOffsetAlignment, 16);
    const VkDeviceSize vs_at = ring_alloc(sizeof vc, align), ps_at = ring_alloc(sizeof pc, align);
    std::memcpy(f.ring.mapped + vs_at, &vc, sizeof vc); std::memcpy(f.ring.mapped + ps_at, &pc, sizeof pc);
    const VkDeviceSize index_at = ring_alloc(index_scratch_.size() * 4, 4);
    std::memcpy(f.ring.mapped + index_at, index_scratch_.data(), index_scratch_.size() * 4);
    // Pushed (push_descriptors_on_): the constants' place in the ring is in the write. Otherwise a set
    // from this frame's pool, with the places as dynamic offsets.
    VkDescriptorSet set = VK_NULL_HANDLE;
    if (!push_descriptors_on_) {
      VkDescriptorSetAllocateInfo ai{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO};
      ai.descriptorPool = f.pool; ai.descriptorSetCount = 1; ai.pSetLayouts = &set_layout_;
      if (vkAllocateDescriptorSets(device_, &ai, &set) != VK_SUCCESS) { if (++pool_exhausted_ <= 3) host::log("vulkan: more than 8192 draws in one frame; the rest were skipped"); return; }
    }
    const VkDescriptorType constants = push_descriptors_on_ ? VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER : VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER_DYNAMIC;
    VkDescriptorBufferInfo vsb{f.ring.buffer, push_descriptors_on_ ? vs_at : 0, sizeof vc}, psb{f.ring.buffer, push_descriptors_on_ ? ps_at : 0, sizeof pc};
    VkWriteDescriptorSet writes[4]{};
    for (auto& wr : writes) wr.sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, wr.dstSet = set;
    writes[0].dstBinding = kBindingVS; writes[0].descriptorCount = 1; writes[0].descriptorType = constants; writes[0].pBufferInfo = &vsb;
    writes[1].dstBinding = kBindingPS; writes[1].descriptorCount = 1; writes[1].descriptorType = constants; writes[1].pBufferInfo = &psb;
    writes[2].dstBinding = kBindingTex; writes[2].descriptorCount = 8; writes[2].descriptorType = VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE; writes[2].pImageInfo = images;
    writes[3].dstBinding = kBindingSamp; writes[3].descriptorCount = 8; writes[3].descriptorType = VK_DESCRIPTOR_TYPE_SAMPLER; writes[3].pImageInfo = samplers;
    if (!push_descriptors_on_) vkUpdateDescriptorSets(device_, 4, writes, 0, nullptr);
    if (p != bound_pipeline_) { vkCmdBindPipeline(f.cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, p); bound_pipeline_ = p; }
    if (push_descriptors_on_) {
      vkCmdPushDescriptorSetKHR(f.cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, layout_, 0, 4, writes);
    } else {
      const uint32_t offsets[] = {(uint32_t)vs_at, (uint32_t)ps_at};
      vkCmdBindDescriptorSets(f.cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, layout_, 0, 1, &set, 2, offsets);
    }
    // Melee's viewport is top-down like Direct3D's: a negative height gives the same mapping.
    VkViewport viewport{x, y + std::max(h, 1.0f), std::max(w, 1.0f), -std::max(h, 1.0f), znear, zfar};
    vkCmdSetViewport(f.cmd, 0, 1, &viewport);
    VkRect2D scissor{{l * scale_, t * scale_}, {uint32_t((r - l) * scale_), uint32_t((b - t) * scale_)}};
    vkCmdSetScissor(f.cmd, 0, 1, &scissor);
    const bool reposed = vertex_override != kNoOverride;
    const VkBuffer vbuf = reposed ? f.ring.buffer : statics_buffer_;
    const VkDeviceSize vb = reposed ? override_base_ : statics_offset_;
    vkCmdBindVertexBuffers(f.cmd, 0, 1, &vbuf, &vb);
    vkCmdBindIndexBuffer(f.cmd, f.ring.buffer, index_at, VK_INDEX_TYPE_UINT32);
    vkCmdDrawIndexed(f.cmd, (uint32_t)index_scratch_.size(), 1, 0, 0, 0);
  }

  void clear(const EfbCopy& c) {
    begin_efb();
    const uint32_t colour = arcade_clear_colour(match_scene_filter_.in_match, c.clear_color);
    VkClearAttachment att[2]{};
    att[0].aspectMask = VK_IMAGE_ASPECT_COLOR_BIT; att[0].colorAttachment = 0;
    att[0].clearValue.color = {{((colour >> 16) & 255) / 255.0f, ((colour >> 8) & 255) / 255.0f, (colour & 255) / 255.0f, (colour >> 24) / 255.0f}};
    att[1].aspectMask = VK_IMAGE_ASPECT_DEPTH_BIT; att[1].clearValue.depthStencil = {float(1 - c.clear_z / 16777215.0), 0};
    const uint32_t x0 = std::min(c.src_x * scale_, width_), y0 = std::min(c.src_y * scale_, height_);
    const uint32_t w = std::min(c.src_w * scale_, width_ - x0), h = std::min(c.src_h * scale_, height_ - y0);
    if (!w || !h) return;
    VkClearRect rect{{{(int32_t)x0, (int32_t)y0}, {w, h}}, 0, 1};
    vkCmdClearAttachments(frames_[slot_].cmd, 2, att, 1, &rect);
  }

  void blit(VkCommandBuffer cmd, VkPipeline p, const Image& source, VkSampler s, const BlitConstants& constants) {
    VkDescriptorSetAllocateInfo ai{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO};
    ai.descriptorPool = frames_[slot_].pool; ai.descriptorSetCount = 1; ai.pSetLayouts = &blit_set_layout_;
    VkDescriptorSet set; check(vkAllocateDescriptorSets(device_, &ai, &set), "blit descriptors");
    VkDescriptorImageInfo image{VK_NULL_HANDLE, source.view, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL}, smp{s, VK_NULL_HANDLE, VK_IMAGE_LAYOUT_UNDEFINED};
    VkWriteDescriptorSet w[2]{};
    w[0] = {VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, nullptr, set, 0, 0, 1, VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE, &image, nullptr, nullptr};
    w[1] = {VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, nullptr, set, 1, 0, 1, VK_DESCRIPTOR_TYPE_SAMPLER, &smp, nullptr, nullptr};
    vkUpdateDescriptorSets(device_, 2, w, 0, nullptr);
    vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, p);
    vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, blit_layout_, 0, 1, &set, 0, nullptr);
    vkCmdPushConstants(cmd, blit_layout_, VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT, 0, sizeof constants, &constants);
    vkCmdDraw(cmd, 3, 1, 0, 0);
  }

  void copy(const EfbCopy& c) {
    if (!c.src_w || !c.src_h) return;
    const uint32_t w = std::max(1u, c.src_w / (c.half_scale ? 2 : 1)) * scale_, h = std::max(1u, c.src_h / (c.half_scale ? 2 : 1)) * scale_;
    Image& e = copies_[c.dest_addr & 0x3FFFFFFFu];
    if (!e.image || e.width != w || e.height != h) {
      retire(e);
      e = make_image(w, h, 1, VK_FORMAT_R8G8B8A8_UNORM, VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_SAMPLED_BIT, VK_IMAGE_ASPECT_COLOR_BIT);
    }
    e.used = sequence_;
    Frame_& f = frames_[slot_];
    end_efb();
    Image& source = c.is_depth ? efb_depth_ : efb_color_;
    barrier(f.cmd, source, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL, c.is_depth ? VK_IMAGE_ASPECT_DEPTH_BIT : VK_IMAGE_ASPECT_COLOR_BIT);
    barrier(f.cmd, e, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL);
    VkRenderingAttachmentInfo color{VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO};
    color.imageView = e.view; color.imageLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
    color.loadOp = VK_ATTACHMENT_LOAD_OP_DONT_CARE; color.storeOp = VK_ATTACHMENT_STORE_OP_STORE;
    VkRenderingInfo info{VK_STRUCTURE_TYPE_RENDERING_INFO};
    info.renderArea = {{0, 0}, {w, h}}; info.layerCount = 1; info.colorAttachmentCount = 1; info.pColorAttachments = &color;
    vkCmdBeginRendering(f.cmd, &info);
    VkViewport viewport{0, 0, float(w), float(h), 0, 1}; VkRect2D scissor{{0, 0}, {w, h}};
    vkCmdSetViewport(f.cmd, 0, 1, &viewport); vkCmdSetScissor(f.cmd, 0, 1, &scissor);
    BlitConstants k{};
    k.rect[0] = c.src_w / float(EFB_WIDTH); k.rect[1] = c.src_h / float(EFB_HEIGHT);
    k.rect[2] = c.src_x / float(EFB_WIDTH); k.rect[3] = c.src_y / float(EFB_HEIGHT);
    k.kind[0] = c.is_depth ? 2 : (c.efb_alpha ? 0 : 1);
    blit(f.cmd, copy_pipeline_, source, c.is_depth ? nearest_ : linear_, k);
    vkCmdEndRendering(f.cmd);
    barrier(f.cmd, e, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);
    barrier(f.cmd, source, c.is_depth ? VK_IMAGE_LAYOUT_DEPTH_ATTACHMENT_OPTIMAL : VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL,
            c.is_depth ? VK_IMAGE_ASPECT_DEPTH_BIT : VK_IMAGE_ASPECT_COLOR_BIT);
  }

  void present(const EfbCopy& c, int test_fill) {
    Frame_& f = frames_[slot_];
    if (opts_.replay_recording) {
      if (!record_copy_) return;   // a frame between two recorded ones: only its EFB copies matter
      if (!record_target_.image)
        record_target_ = make_image((uint32_t)client_w_, (uint32_t)client_h_, 1, draw_format_,
                                    VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT, VK_IMAGE_ASPECT_COLOR_BIT);
      end_efb();
      barrier(f.cmd, efb_color_, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);
      draw_window(c, test_fill);
      barrier(f.cmd, efb_color_, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL);
      record_done_ = true;
      return;
    }
    // A V-Sync change, or the presentation loop's verdict on the display (tear_free_), asks for
    // another present mode: the swapchain is made again for it.
    if (present_synced_ != synced_wanted()) swapchain_dirty_ = true;
    if (swapchain_dirty_) {
      idle();
      create_swapchain();
      if (swapchain_dirty_) return;   // minimized, or exclusive fullscreen refused (made again plain next frame)
    }
    // With three swapchain images and one frame in line this never waits on the display; the time
    // is counted all the same (presentation_wait_seconds), so a driver that does queue here shows up.
    const double acquire_start = host::now_seconds();
    const VkResult r = vkAcquireNextImageKHR(device_, swapchain_, UINT64_MAX, f.acquired, VK_NULL_HANDLE, &image_index_);
    acquire_wait_ = host::now_seconds() - acquire_start;
    if (r == VK_ERROR_OUT_OF_DATE_KHR || exclusive_lost(r)) { swapchain_dirty_ = true; return; }
    if (r != VK_SUCCESS && r != VK_SUBOPTIMAL_KHR) check(r, "acquire");
    if (r == VK_SUBOPTIMAL_KHR) swapchain_dirty_ = true;
    acquired_ = true;
    // Publish the native draw aspect at the next simulation retrace.
    const float native_aspect = native_widescreen_aspect(opts_, client_w_, client_h_);
    if (native_aspect != widescreen_sent_) {
      widescreen_sent_ = native_aspect;
      slippi::request_widescreen(native_aspect);
    }
    end_efb();
    barrier(f.cmd, efb_color_, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);
    capture_pending_ = false;
    draw_window(c, test_fill);
    barrier(f.cmd, efb_color_, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL);
  }

  void draw_window(const EfbCopy& c, int test_fill) {
    Frame_& f = frames_[slot_];
    // A recording's picture goes to its own image, tracked like the SDR picture of an scRGB chain.
    Image& sdr = record_copy_ ? record_target_ : f.sdr_picture;
    const VkExtent2D extent = record_copy_ ? VkExtent2D{sdr.width, sdr.height} : swap_extent_;
    const VkImage target = sdr.image ? sdr.image : swap_images_[image_index_];
    const VkImageView view = sdr.image ? sdr.view : swap_views_[image_index_];
    if (sdr.image) barrier(f.cmd, sdr, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL);
    else raw_barrier(f.cmd, target, VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL);
    const int w = (int)extent.width, h = (int)extent.height;
    VkRenderingAttachmentInfo color{VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO};
    color.imageView = view; color.imageLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
    color.loadOp = VK_ATTACHMENT_LOAD_OP_CLEAR; color.storeOp = VK_ATTACHMENT_STORE_OP_STORE;
    const float fill = test_fill > 0 ? 1.0f : 0.0f;
    color.clearValue.color = {{fill, fill, fill, 1}};
    VkRenderingInfo info{VK_STRUCTURE_TYPE_RENDERING_INFO};
    info.renderArea = {{0, 0}, extent}; info.layerCount = 1; info.colorAttachmentCount = 1; info.pColorAttachments = &color;
    if (f.timers) { vkCmdWriteTimestamp(f.cmd, VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT, f.timers, 1); f.timer_mask |= 2; }
    vkCmdBeginRendering(f.cmd, &info);
    if (test_fill < 0) {
      // Border art fills the window first; the picture is drawn over it (as the Direct3D renderers).
      border_art::set_border(opts_.border_art);
      bool art_reversed = false;
      if (present_plain_)
        if (const auto art = border_art::border_frame(&art_reversed))
          if (Image* texture = update_video_image(art, false)) {
            present_border(*texture, *art, art_reversed, w, h);
          }
      const double aspect = presented_aspect(opts_, frame_widescreen_aspect_);
      int pw = w, ph = (int)std::lround(w / aspect);
      if (ph > h) { ph = h; pw = (int)std::lround(h * aspect); }
      const float vx = std::floor((w - pw) * 0.5f), vy = std::floor((h - ph) * 0.5f);
      VkViewport viewport{vx, vy, float(pw), float(ph), 0, 1};
      VkRect2D scissor{{0, 0}, extent};
      vkCmdSetViewport(f.cmd, 0, 1, &viewport); vkCmdSetScissor(f.cmd, 0, 1, &scissor);
      if (present_plain_) present_picture(c, w, h);
      else {
        BlitConstants k{};
        const uint32_t sw = std::max(c.src_w, 1u), sh = std::max(c.src_h, 1u);
        k.rect[0] = sw / float(EFB_WIDTH); k.rect[1] = sh / float(EFB_HEIGHT);
        k.rect[2] = c.src_x / float(EFB_WIDTH); k.rect[3] = c.src_y / float(EFB_HEIGHT);
        k.box[0] = k.rect[0] / float(pw); k.box[1] = k.rect[1] / float(ph);
        k.kind[0] = 3;
        k.kind[1] = std::clamp((int)std::ceil(float(sw * scale_) / float(pw)), 1, 8);
        k.kind[2] = std::clamp((int)std::ceil(float(sh * scale_) / float(ph)), 1, 8);
        blit(f.cmd, present_pipeline_, efb_color_, linear_, k);
      }
    }
#ifdef GX_PC_SETTINGS
    if (settings_ui_ready()) {
      VkViewport viewport{0, 0, float(w), float(h), 0, 1};
      vkCmdSetViewport(f.cmd, 0, 1, &viewport);
      ImGui_ImplVulkan_RenderDrawData(ImGui::GetDrawData(), f.cmd);
    }
#endif
    vkCmdEndRendering(f.cmd);
    if (record_copy_) {
      barrier(f.cmd, sdr, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL);
      record_capture(target, extent);
      return;
    }
    if (sdr.image) present_scrgb(info, color, sdr);
    if (f.timers) { vkCmdWriteTimestamp(f.cmd, VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT, f.timers, 2); f.timer_mask |= 4; }
    VkImageLayout layout = sdr.image ? sdr.layout : VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL;
    const bool captured = test_fill < 0 && wants_capture();
    if (captured) {
      capture_pending_ = true;
      raw_barrier(f.cmd, target, layout, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL);
      layout = VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL;
      record_capture(target, swap_extent_);
    }
    if (sdr.image) sdr.layout = layout;
    else raw_barrier(f.cmd, target, layout, VK_IMAGE_LAYOUT_PRESENT_SRC_KHR);
  }

  void present_scrgb(const VkRenderingInfo& info, VkRenderingAttachmentInfo& color, Image& sdr) {
    // Convert the finished SDR picture after all sampling and blending. Captures read the SDR image.
    const VkCommandBuffer cmd = frames_[slot_].cmd;
    const VkImage target = swap_images_[image_index_];
    barrier(cmd, sdr, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);
    raw_barrier(cmd, target, VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL);
    color.imageView = swap_views_[image_index_];
    color.loadOp = VK_ATTACHMENT_LOAD_OP_DONT_CARE;
    vkCmdBeginRendering(cmd, &info);
    VkViewport viewport{0, 0, float(swap_extent_.width), float(swap_extent_.height), 0, 1};
    vkCmdSetViewport(cmd, 0, 1, &viewport);
    vkCmdSetScissor(cmd, 0, 1, &info.renderArea);
    BlitConstants constants{};
    constants.box[0] = desktop_white_scale_;
    blit(cmd, scrgb_pipeline_, sdr, nearest_, constants);
    vkCmdEndRendering(cmd);
    raw_barrier(cmd, target, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL, VK_IMAGE_LAYOUT_PRESENT_SRC_KHR);
  }

  // ---- Border art ----
  // The slot's image holds the newest published frame (BGRA, as the decoder writes it); a new size
  // makes a new image (the old one goes when this frame slot comes round again).
  Image* update_video_image(const std::shared_ptr<const border_art::Frame>& frame, bool css) {
    if (!frame || frame->bgra.empty() || !frame->width || !frame->height) return nullptr;
    if ((uint64_t)frame->width * frame->height * 4 > frame->bgra.size()) return nullptr;
    Image& img = video_images_[css];
    if (!img.image || img.width != frame->width || img.height != frame->height) {
      retire(img);
      try {
        img = make_image(frame->width, frame->height, 1, VK_FORMAT_B8G8R8A8_UNORM, VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT, VK_IMAGE_ASPECT_COLOR_BIT);
      } catch (const std::exception& e) {
        border_art::report_backend_failure(std::string("Vulkan video texture creation failed: ") + e.what());
        img = Image{};
        return nullptr;
      }
      video_frames_[css].reset();
    }
    // A new immutable frame object: the decoder published another picture.
    if (video_frames_[css] != frame) {
      upload_level(img, 0, frame->width, frame->height, frame->bgra.data());
      finish_upload(img);
      video_frames_[css] = frame;
    }
    img.used = sequence_;
    return &img;
  }
  void draw_video_background(const std::shared_ptr<const border_art::Frame>& frame, const EfbCopy& screen) {
    Image* video = update_video_image(frame, true);
    if (!video) return;
    if (!efb_blit_) {
      try { efb_blit_ = blit_pipeline(VK_FORMAT_R8G8B8A8_UNORM, VK_NULL_HANDLE, true); }
      catch (const std::exception& e) { host::log("character select video: %s", e.what()); return; }
    }
    begin_efb();
    Frame_& f = frames_[slot_];
    VkViewport vp{float(screen.src_x * scale_), float(screen.src_y * scale_), float(screen.src_w * scale_), float(screen.src_h * scale_), 0, 1};
    VkRect2D sc{{int32_t(screen.src_x * scale_), int32_t(screen.src_y * scale_)}, {screen.src_w * scale_, screen.src_h * scale_}};
    vkCmdSetViewport(f.cmd, 0, 1, &vp);
    vkCmdSetScissor(f.cmd, 0, 1, &sc);
    BlitConstants k{};
    k.rect[0] = 1; k.rect[1] = -1; k.rect[2] = 0; k.rect[3] = 1;
    k.kind[0] = 1;   // opaque: the backdrop is the bottom layer
    blit(f.cmd, efb_blit_, *video, linear_, k);
    bound_pipeline_ = VK_NULL_HANDLE;   // the next game draw binds its own
  }
  // Border art across the window through the shared present shader (its art_frame: the picture's
  // rectangle casts a soft shadow on the art), with the Direct3D renderers' constants.
  void present_border(const Image& texture, const border_art::Frame& art, bool reversed, int w, int h) {
    Frame_& f = frames_[slot_];
    const float window = (float)w / std::max((float)h, 1.0f), shape = (float)art.width / std::max((float)art.height, 1.0f);
    const float sx = shape > window ? window / shape : 1.0f, sy = shape > window ? 1.0f : shape / window;
    const float aspect = presented_aspect(opts_, frame_widescreen_aspect_);
    float pw = (float)w, ph = pw / aspect;
    if (ph > (float)h) { ph = (float)h; pw = ph * aspect; }
    const float px = ((float)w - pw) * 0.5f, py = ((float)h - ph) * 0.5f;
    const PresentConstants constants{{sx, reversed ? -sy : sy, (1.0f - sx) * 0.5f,
                                      reversed ? 1.0f - (1.0f - sy) * 0.5f : (1.0f - sy) * 0.5f},
                                     {}, {1, 1}, {px, py, px + pw, py + ph},
                                     opts_.border_edge ? std::clamp(std::max(px, py) * 0.6f, 12.0f, 160.0f) : 0.0f};
    VkViewport vp{0, 0, (float)w, (float)h, 0, 1};
    VkRect2D sc = VkRect2D{{0, 0}, swap_extent_};
    vkCmdSetViewport(f.cmd, 0, 1, &vp);
    vkCmdSetScissor(f.cmd, 0, 1, &sc);
    draw_present(texture.view, constants, present_plain_);
  }

  void create_present_pass() {
    try {
      const std::string plain = kPresentShader;
      present_vs_ = module(spirv_for(plain, true, "VS", true));
      present_ps_ = module(spirv_for(plain, false, "PS", true));
    } catch (const std::exception& e) {
      host::log("vulkan: the present shader did not compile (%s); plain present only", e.what());
      return;
    }
    const VkDescriptorSetLayoutBinding b[] = {
      {0, VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER_DYNAMIC, 1, VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT, nullptr},
      {1, VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE, 1, VK_SHADER_STAGE_FRAGMENT_BIT, nullptr},
      {2, VK_DESCRIPTOR_TYPE_SAMPLER, 1, VK_SHADER_STAGE_FRAGMENT_BIT, nullptr},
    };
    VkDescriptorSetLayoutCreateInfo li{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO};
    li.bindingCount = 3; li.pBindings = b;
    check(vkCreateDescriptorSetLayout(device_, &li, nullptr, &present_set_layout_), "present layout");
    VkPipelineLayoutCreateInfo pl{VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO};
    pl.setLayoutCount = 1; pl.pSetLayouts = &present_set_layout_;
    check(vkCreatePipelineLayout(device_, &pl, nullptr, &present_layout_), "present pipeline layout");
    present_plain_ = window_present_pipeline(present_ps_);
  }

  VkPipeline window_present_pipeline(VkShaderModule fragment) {
    VkPipelineVertexInputStateCreateInfo vi{VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO};
    VkPipelineColorBlendAttachmentState blend{}; blend.colorWriteMask = 0xF;
    VkPipelineShaderStageCreateInfo st[2]{};
    st[0] = {VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, nullptr, 0, VK_SHADER_STAGE_VERTEX_BIT, present_vs_, "VS", nullptr};
    st[1] = {VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO, nullptr, 0, VK_SHADER_STAGE_FRAGMENT_BIT, fragment, "PS", nullptr};
    return build_pipeline(st, vi, VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST, VK_POLYGON_MODE_FILL, VK_CULL_MODE_NONE,
                          blend, false, false, VK_COMPARE_OP_ALWAYS, present_layout_, draw_format_, VK_FORMAT_UNDEFINED);
  }

  // The CRT look's pipeline, built on its own thread the first time the look is on. The picture stays
  // plain until it is ready, so switching it on in a match never holds a frame.
  VkPipeline crt_pipeline() {
    if (!crt_pipeline_.valid())
      crt_pipeline_ = std::async(std::launch::async, [this] {
        VkShaderModule fragment = VK_NULL_HANDLE;
        VkPipeline pipeline = VK_NULL_HANDLE;
        try {
          fragment = module(spirv_for(kCrtShader, false, "PS", true));
          pipeline = window_present_pipeline(fragment);
        } catch (const std::exception& e) {
          host::log("vulkan: the CRT look is unavailable (%s)", e.what());
        }
        if (fragment) vkDestroyShaderModule(device_, fragment, nullptr);
        return pipeline;
      }).share();
    return crt_pipeline_.wait_for(std::chrono::seconds(0)) == std::future_status::ready ? crt_pipeline_.get() : VK_NULL_HANDLE;
  }
  void drop_crt_pipeline() {
    if (!crt_pipeline_.valid()) return;
    vkDestroyPipeline(device_, crt_pipeline_.get(), nullptr);
    crt_pipeline_ = {};
  }

  void update_draw_format(VkFormat format) {
    if (draw_format_ == format) return;
    drop_crt_pipeline();   // before the format its thread reads changes
    draw_format_ = format;
    if (present_pipeline_) {
      vkDestroyPipeline(device_, present_pipeline_, nullptr);
      present_pipeline_ = blit_pipeline(draw_format_);
    }
    if (present_plain_) {
      vkDestroyPipeline(device_, present_plain_, nullptr);
      present_plain_ = window_present_pipeline(present_ps_);
    }
#ifdef GX_PC_SETTINGS
    if (settings_ready_) {
      const auto pipeline = settings_pipeline_info();
      ImGui_ImplVulkan_CreateMainPipeline(&pipeline);
    }
#endif
  }
  void present_picture(const EfbCopy& c, int w, int h) {
    Frame_& f = frames_[slot_];
    const float aspect = presented_aspect(opts_, frame_widescreen_aspect_);
    float vw = (float)w, vh = (float)w / aspect;
    if (vh > h) { vh = (float)h; vw = h * aspect; }
    VkViewport vp{(w - vw) * 0.5f, (h - vh) * 0.5f, vw, vh, 0, 1};
    PresentConstants constants{{(float)c.src_w / EFB_WIDTH, (float)c.src_h / EFB_HEIGHT,
                                (float)c.src_x / EFB_WIDTH, (float)c.src_y / EFB_HEIGHT},
                               {1.0f / std::max((float)efb_color_.width, 1.0f), 1.0f / std::max((float)efb_color_.height, 1.0f)}};
    constants.taps[0] = (float)std::clamp((int)std::lround((double)c.src_w * scale_ / std::max(vw, 1.0f)), 1, 4);
    constants.taps[1] = (float)std::clamp((int)std::lround((double)c.src_h * scale_ / std::max(vh, 1.0f)), 1, 4);
    VkPipeline pipeline = present_plain_;
    if (const int look = RenderOptions::live_crt_filter().load(std::memory_order_relaxed))
      if (const VkPipeline crt = crt_pipeline()) {
        vp.x = std::floor(vp.x); vp.y = std::floor(vp.y);
        constants = crt_constants(look, constants, (float)c.src_h, vw, vh);
        pipeline = crt;
      }
    vkCmdSetViewport(f.cmd, 0, 1, &vp);
    draw_present(efb_color_.view, constants, pipeline);
  }

  void draw_present(VkImageView view, const PresentConstants& constants, VkPipeline pipeline) {
    Frame_& f = frames_[slot_];
    const VkDeviceSize align = std::max<VkDeviceSize>(limits_.minUniformBufferOffsetAlignment, 16);
    const VkDeviceSize at = ring_alloc(sizeof constants, align);
    std::memcpy(f.ring.mapped + at, &constants, sizeof constants);
    VkDescriptorSetAllocateInfo ai{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO};
    ai.descriptorPool = f.pool; ai.descriptorSetCount = 1; ai.pSetLayouts = &present_set_layout_;
    VkDescriptorSet set; check(vkAllocateDescriptorSets(device_, &ai, &set), "present descriptors");
    VkDescriptorBufferInfo ub{f.ring.buffer, 0, sizeof constants};
    VkDescriptorImageInfo img{VK_NULL_HANDLE, view, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL};
    VkDescriptorImageInfo smp{linear_, VK_NULL_HANDLE, VK_IMAGE_LAYOUT_UNDEFINED};
    VkWriteDescriptorSet wr[3]{};
    for (auto& x : wr) x.sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET, x.dstSet = set, x.descriptorCount = 1;
    wr[0].dstBinding = 0; wr[0].descriptorType = VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER_DYNAMIC; wr[0].pBufferInfo = &ub;
    wr[1].dstBinding = 1; wr[1].descriptorType = VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE; wr[1].pImageInfo = &img;
    wr[2].dstBinding = 2; wr[2].descriptorType = VK_DESCRIPTOR_TYPE_SAMPLER; wr[2].pImageInfo = &smp;
    vkUpdateDescriptorSets(device_, 3, wr, 0, nullptr);
    vkCmdBindPipeline(f.cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, pipeline);
    const uint32_t offset = (uint32_t)at;
    vkCmdBindDescriptorSets(f.cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, present_layout_, 0, 1, &set, 1, &offset);
    vkCmdDraw(f.cmd, 3, 1, 0, 0);
  }

  // ---- Captures (--capture-frame and friends, for hidden checks) ----
  bool wants_capture() {
    const RenderOptions& o = opts_;
    if (o.capture_path.empty()) return false;
    const uint32_t n = presented_ + 1;
    if (o.capture_sim_frame && !capture_frame_ && sequence_ >= o.capture_sim_frame) capture_frame_ = n;
    const uint32_t at = capture_frame_ ? capture_frame_ : o.capture_frame;
    const bool burst = o.capture_burst && at && n >= at && n < at + o.capture_burst;
    if (n == at && !burst) { capture_file_ = o.capture_path; return true; }
    if (burst || (o.capture_every && n % o.capture_every == 0)) {
      const std::string& base = o.capture_path;
      char suffix[48]; std::snprintf(suffix, sizeof suffix, "_%05u.ppm", n);
      capture_file_ = base.substr(0, base.size() > 4 && base.compare(base.size() - 4, 4, ".ppm") == 0 ? base.size() - 4 : base.size()) + suffix;
      return true;
    }
    return false;
  }
  void record_capture(VkImage target, VkExtent2D extent) {
    Frame_& f = frames_[slot_];
    const VkDeviceSize bytes = VkDeviceSize(extent.width) * extent.height * 4;
    if (capture_buffer_.size < bytes) {
      if (capture_buffer_.buffer) { idle(); vkDestroyBuffer(device_, capture_buffer_.buffer, nullptr); vkFreeMemory(device_, capture_buffer_.memory, nullptr); }
      capture_buffer_ = mapped_buffer(bytes, VK_BUFFER_USAGE_TRANSFER_DST_BIT, false, VK_MEMORY_PROPERTY_HOST_CACHED_BIT);
    }
    VkBufferImageCopy region{}; region.imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1}; region.imageExtent = {extent.width, extent.height, 1};
    vkCmdCopyImageToBuffer(f.cmd, target, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, capture_buffer_.buffer, 1, &region);
  }
  void write_capture() {
    capture_pending_ = false;
    check(vkWaitForFences(device_, 1, &frames_[slot_].fence, VK_TRUE, UINT64_MAX), "frame fence");
    const uint32_t w = swap_extent_.width, h = swap_extent_.height;
    const bool bgra = draw_format_ == VK_FORMAT_B8G8R8A8_UNORM;
    std::ofstream file(capture_file_, std::ios::binary);
    write_ppm(file, w, h, capture_buffer_.mapped, w * 4, 4, false, false, bgra ? 2 : 0, 1, bgra ? 0 : 2);
    host::log("vulkan: frame %u written to %s", presented_, capture_file_.c_str());
#ifdef __APPLE__
    host::log("captured %s (sim frame %llu)", capture_file_.c_str(), (unsigned long long)sequence_);
#endif
  }

  // Textures and EFB copies nothing drew for a while go; the GPU is done with them by then.
  void trim() {
    if (sequence_ % 600) return;
    for (auto it = textures_.begin(); it != textures_.end();) {
      if (sequence_ - it->second.used > 1800) {
        // Its share of the replacement budget comes back. It used to stay charged, so after enough
        // stages and menus the budget read as spent and every pack texture fell back to the original.
        replacement_bytes_ -= std::min(replacement_bytes_, it->second.charged);
        retire(it->second); it = textures_.erase(it);
      } else ++it;
    }
    for (auto it = copies_.begin(); it != copies_.end();) {
      if (sequence_ - it->second.used > 1800) { retire(it->second); it = copies_.erase(it); } else ++it;
    }
  }

#ifdef GX_PC_SETTINGS
  // ---- Settings panel (the shared panel drawn through Dear ImGui's Vulkan renderer) ----
  bool settings_ui_ready() const { return settings_ready_; }
  ImGui_ImplVulkan_PipelineInfo settings_pipeline_info() const {
    ImGui_ImplVulkan_PipelineInfo info{};
    info.PipelineRenderingCreateInfo = {VK_STRUCTURE_TYPE_PIPELINE_RENDERING_CREATE_INFO};
    info.PipelineRenderingCreateInfo.colorAttachmentCount = 1;
    info.PipelineRenderingCreateInfo.pColorAttachmentFormats = &draw_format_;
    return info;
  }
  void create_settings_ui() {
    settings_state_.open = settings_fills_window();   // the panel shows only in the settings window
    settings_state_.running_vulkan = true;
    settings_context_create(window_.window);
    ImGui_ImplVulkan_LoadFunctions(VK_API_VERSION_1_3, [](const char* name, void* user) {
      auto* self = static_cast<VulkanBackend*>(user);
      PFN_vkVoidFunction fn = vkGetDeviceProcAddr(self->device_, name);
      return fn ? fn : vkGetInstanceProcAddr(self->instance_, name);
    }, this);
    ImGui_ImplVulkan_InitInfo info{};
    info.ApiVersion = VK_API_VERSION_1_3; info.Instance = instance_; info.PhysicalDevice = physical_; info.Device = device_;
    info.QueueFamily = queue_family_; info.Queue = queue_; info.DescriptorPoolSize = 64;
    info.MinImageCount = 2; info.ImageCount = (uint32_t)std::max<size_t>(swap_images_.size(), 2);
    info.UseDynamicRendering = true;
    info.PipelineInfoMain = settings_pipeline_info();
    settings_ready_ = ImGui_ImplVulkan_Init(&info);
    if (!settings_ready_) { host::log("vulkan: settings panel unavailable"); settings_context_destroy(); return; }
  }
  void destroy_settings_ui() {
    if (!settings_ready_) return;
    ImGui_ImplVulkan_Shutdown();
    settings_context_destroy();
    settings_ready_ = false;
  }
  SettingsState settings_state_;
  bool settings_ready_ = false;
#endif

  VulkanWindow window_;
  RenderOptions& opts_;
  bool replacing_;
  int client_w_, client_h_;
  VkInstance instance_ = VK_NULL_HANDLE;
  VkSurfaceKHR surface_ = VK_NULL_HANDLE;
  VkPhysicalDevice physical_ = VK_NULL_HANDLE;
  VkPhysicalDeviceLimits limits_{};
  std::string device_name_;
  uint32_t queue_family_ = 0;
  VkDevice device_ = VK_NULL_HANDLE;
  VkQueue queue_ = VK_NULL_HANDLE;
  VkPipelineCache pipeline_cache_ = VK_NULL_HANDLE;
  bool anisotropy_supported_ = false;
  Heap heap_;
  VkDescriptorSetLayout set_layout_ = VK_NULL_HANDLE, blit_set_layout_ = VK_NULL_HANDLE;
  VkPipelineLayout layout_ = VK_NULL_HANDLE, blit_layout_ = VK_NULL_HANDLE;
  std::array<Frame_, kFrames> frames_{};
  int slot_ = 0;
  VkSwapchainKHR swapchain_ = VK_NULL_HANDLE;
  VkFormat draw_format_ = VK_FORMAT_UNDEFINED;   // the SDR picture, either offscreen or straight to the swapchain
  VkExtent2D swap_extent_{};
  VkPresentModeKHR present_mode_ = VK_PRESENT_MODE_FIFO_KHR;
  std::vector<VkImage> swap_images_;
  std::vector<VkImageView> swap_views_;
  std::vector<VkSemaphore> swap_done_;
  bool swapchain_dirty_ = false, acquired_ = false;
  uint32_t image_index_ = 0;
  int scale_ = 1;
  uint32_t width_ = 0, height_ = 0;
  Image efb_color_, efb_depth_, white_, msaa_color_, msaa_depth_;
  VkSampleCountFlagBits samples_ = VK_SAMPLE_COUNT_1_BIT;
  int msaa_applied_ = 1;
  bool efb_cleared_ = false, pending_white_ = false, rendering_ = false, skip_present_ = false;
  VkShaderModule blit_vs_ = VK_NULL_HANDLE, blit_ps_ = VK_NULL_HANDLE;
  VkShaderModule scrgb_ps_ = VK_NULL_HANDLE;
  VkPipeline scrgb_pipeline_ = VK_NULL_HANDLE;
  float desktop_white_scale_ = 1.0f;
  VkPipeline copy_pipeline_ = VK_NULL_HANDLE, present_pipeline_ = VK_NULL_HANDLE, bound_pipeline_ = VK_NULL_HANDLE;
  VkSampler linear_ = VK_NULL_HANDLE, nearest_ = VK_NULL_HANDLE;
  VkShaderModule present_vs_ = VK_NULL_HANDLE, present_ps_ = VK_NULL_HANDLE;
  VkDescriptorSetLayout present_set_layout_ = VK_NULL_HANDLE;
  VkPipelineLayout present_layout_ = VK_NULL_HANDLE;
  VkPipeline present_plain_ = VK_NULL_HANDLE;
  std::shared_future<VkPipeline> crt_pipeline_;
  std::unordered_map<uint64_t, VkShaderModule> modules_;
  std::unordered_map<PipelineKey, VkPipeline, PipelineKeyHash> pipelines_;
  std::unordered_map<uint64_t, Image> textures_, copies_;
  std::unordered_map<uint64_t, VkSampler> samplers_;
  std::vector<uint8_t> decoded_;
  std::vector<uint32_t> index_scratch_;
  static constexpr size_t kNoOverride = ~size_t(0);
  std::vector<size_t> vertex_offsets_;   // per draw: its re-posed vertices' place after override_base_, or kNoOverride
  VkBuffer statics_buffer_ = VK_NULL_HANDLE;
  VkDeviceSize statics_offset_ = 0, override_base_ = 0;
  // A game frame's vertices, uploaded once and drawn by each of its presents. Reused least recently
  // used first, after the GPU has finished the last submission that read it.
  struct Geometry { Buffer buf; uint64_t sequence = 0; size_t count = 0; uint64_t last_use = 0; int slot = -1; uint64_t submission = 0; };
  Geometry geometry_[3];
  uint64_t geometry_uses_ = 0, submissions_ = 0;
  uint64_t slot_submission_[kFrames] = {};
  bool select_geometry(const Frame& frame) {
    if (!frame.sequence || geometry_failed_) return false;
    const size_t count = frame.vertices.size(), bytes = count * sizeof(Vertex);
    ++geometry_uses_;
    Geometry* pick = nullptr;
    for (Geometry& g : geometry_)
      if (g.sequence == frame.sequence && g.count == count && g.buf.buffer) { pick = &g; break; }
    if (!pick) {
      pick = &geometry_[0];
      for (Geometry& g : geometry_) if (g.last_use < pick->last_use) pick = &g;
      // The last submission that read it (an earlier one finished before it on the one queue).
      if (pick->slot >= 0 && pick->slot != slot_ && slot_submission_[pick->slot] == pick->submission)
        check(vkWaitForFences(device_, 1, &frames_[pick->slot].fence, VK_TRUE, UINT64_MAX), "frame fence");
      if (pick->buf.size < bytes) {
        destroy_geometry(*pick);
        try {
          pick->buf = mapped_buffer(std::max<VkDeviceSize>(bytes + bytes / 4, 8ull << 20), VK_BUFFER_USAGE_VERTEX_BUFFER_BIT, false);
        } catch (const std::exception&) {
          geometry_failed_ = true;   // the ring path, as before, for the rest of the session
          host::log("vulkan: no memory for frame geometry buffers; vertices are uploaded every present");
          return false;
        }
      }
      std::memcpy(pick->buf.mapped, frame.vertices.data(), bytes);
      pick->sequence = frame.sequence; pick->count = count;
    }
    pick->last_use = geometry_uses_;
    pick->slot = slot_; pick->submission = slot_submission_[slot_];
    statics_buffer_ = pick->buf.buffer; statics_offset_ = 0;
    return true;
  }
  void destroy_geometry(Geometry& g) {
    if (g.buf.buffer) { vkDestroyBuffer(device_, g.buf.buffer, nullptr); vkFreeMemory(device_, g.buf.memory, nullptr); }
    g = Geometry{};
  }
  bool geometry_failed_ = false;
  uint64_t sequence_ = 0, replacement_bytes_ = 0, replacement_budget_ = 512ull << 20;
  std::unordered_map<uint64_t, std::string> pending_hd_;   // textures drawn as the original while their replacement decodes
  uint32_t presented_ = 0, capture_frame_ = 0;
  int anisotropy_applied_ = 0;
  int pool_exhausted_ = 0, ring_overflows_ = 0;
  MatchSceneFilter match_scene_filter_{};
  float frame_widescreen_aspect_ = 0.0f;
  float widescreen_sent_ = -1.0f;
  Buffer capture_buffer_;
  bool capture_pending_ = false;
  Image record_target_;
  bool record_copy_ = false, record_done_ = false;
  std::string capture_file_;
  // Border art
  Image video_images_[2];
  std::shared_ptr<const border_art::Frame> video_frames_[2];
  VkPipeline efb_blit_ = VK_NULL_HANDLE;
  // ---- GPU timers, validation ----
  uint32_t timestamp_bits_ = 0;
  uint64_t frame_counter_ = 0;
  double gpu_frame_ms_ = 0, gpu_present_ms_ = 0;
  uint32_t gpu_frame_samples_ = 0, gpu_present_samples_ = 0;
  bool validation_on_ = false;
  VkDebugUtilsMessengerEXT messenger_ = VK_NULL_HANDLE;
  // ---- Pacing and the display (see the Backend overrides above) ----
  bool surface_caps2_on_ = false, present_id_on_ = false, present_wait_on_ = false, memory_budget_on_ = false, display_timing_on_ = false;
  bool push_descriptors_on_ = false;   // VK_KHR_push_descriptor: draws push their bindings (create_layouts, draw)
  bool fse_supported_ = false, fse_failed_ = false, fse_logged_ = false, want_exclusive_ = false;
  FullscreenState fullscreen_state_;
  uint64_t present_id_ = 0, last_present_id_ = 0;
  int present_wait_timeouts_ = 0;
  double present_deadline_ = 0, present_wait_ = 0, acquire_wait_ = 0;
  bool present_synced_ = true, tear_free_ = false, vrr_readable_ = false;
  double vrr_nominal_hz_ = 0;
  mutable double stat_acquire_ = 0, stat_wait_ = 0, stat_spin_ = 0, stat_present_ = 0;
  mutable uint64_t stat_frames_ = 0;
  uint32_t timing_shown_ = 0;
  uint64_t timing_blanks_ = 0;
#ifdef _WIN32
  Microsoft::WRL::ComPtr<IDXGIFactory1> desktop_factory_;
  HMONITOR desktop_monitor_ = nullptr;
  std::optional<bool> desktop_hdr_, logged_desktop_hdr_;
  std::string_view logged_color_path_;
  bool swapchain_colorspace_on_ = false, scrgb_rejected_ = false;
  HANDLE present_timer_ = CreateWaitableTimerExW(nullptr, nullptr, 0x2 /* high resolution */, TIMER_ALL_ACCESS);
  VBlankClock vblank_;
  bool vblank_tracked_ = false;
  vrr::Detector vrr_;
#else
  uint64_t last_actual_present_ = 0;
  std::array<std::pair<uint32_t, uint64_t>, 64> present_times_{};   // presentID, actualPresentTime
  size_t present_times_next_ = 0;
  uint32_t timing_intervals_ = 0, timing_on_grid_ = 0, timing_line_intervals_ = 0, timing_line_on_grid_ = 0;
  double timing_window_start_ = 0;
  uint32_t timing_window_presents_ = 0;
  int timing_state_ = -1, timing_pending_ = -1, timing_votes_ = 0;
#endif
  // Last member, so it is destroyed first: its thread reads the pipeline cache and the recipes.
  cache_store::Saver cache_saver_;
};

// The decoder and the presentation loop keep one stable Backend pointer. Only
// graphics resources are replaced, on the thread owning the window.
class VulkanSession final : public Backend {
  VulkanWindow window_;
  RenderOptions options_;   // keeps the loop's live_options reference valid across a loss
  std::unique_ptr<Backend> renderer_;
  bool retried_ = false;

  void start(int w, int h, uint32_t presented) {
    auto vk = std::make_unique<VulkanBackend>(window_, w, h, options_, retried_);
    vk->initialize(presented);
    renderer_ = std::move(vk);
  }

  void recover(const DeviceLost& error) {
    if (options_.replay_recording || options_.prewarm_only) throw;
    uint32_t presented = 0;
    renderer_->presentation_stats(&presented, nullptr, nullptr);
    host::log("vulkan: device lost during %s after %u presents (match frame %lld)", error.what(), presented,
              static_cast<long long>(pipeline_trace_frame.match));
    renderer_.reset();   // join workers and saver before reloading the device dispatch table
    RenderOptions::live_variable_refresh().store(-1);
    if (!retried_) {
      retried_ = true;
      options_.background_prewarm = true;
      int w, h;
      host::window_client_size(&w, &h);
      try {
        start(w, h, presented);
        host::log("vulkan: device and swapchain restored, continuing play");
        return;
      } catch (const std::exception& e) {
        host::log("vulkan: could not restore the device: %s", e.what());
      }
    }
    std::ofstream(shader_cache_dir() / "startup.pending", std::ios::binary) << 2;
    renderer_.reset(create_fallback_backend(options_, !host::window_keep_hidden()));
    if (!renderer_) throw std::runtime_error("no renderer could restart after device loss");
    host::log("vulkan: continuing play on %s", started_render_backend());
  }

 public:
  VulkanSession(const VulkanWindow& window, int w, int h, const RenderOptions& options)
      : window_(window), options_(options) { start(w, h, 0); }
  void submit_frame(const Frame& f) override { submit_frame(f, nullptr); }
  void submit_frame(const Frame& f, const DrawMatrices* m) override {
    try { renderer_->submit_frame(f, m); } catch (const DeviceLost& e) { recover(e); }
  }
  void submit_and_recycle(Frame& f) override {
    try { renderer_->submit_and_recycle(f); } catch (const DeviceLost& e) { recover(e); f.clear(); }
  }
  void reset_game_state() override {
    try { renderer_->reset_game_state(); } catch (const DeviceLost& e) { recover(e); }
  }
  bool supports_game_reset() const override { return renderer_->supports_game_reset(); }
  void resize(int w, int h) override { if (renderer_) renderer_->resize(w, h); }
  const RenderOptions* presentation_options() const override { return renderer_->presentation_options(); }
  PrewarmStats prewarm_stats() const override { return renderer_->prewarm_stats(); }
  void presentation_stats(uint32_t* f, uint32_t* p, uint32_t* t) const override { renderer_->presentation_stats(f, p, t); }
  std::string profile_line() const override { return renderer_->profile_line(); }
  void set_skip_present(bool skip) override { renderer_->set_skip_present(skip); }
  bool display_lag(double& s, uint64_t& serial) const override { return renderer_->display_lag(s, serial); }
  void note_shown_moment(double s) override { renderer_->note_shown_moment(s); }
  void set_submit_cancel(const std::function<bool()>* cancel) override { renderer_->set_submit_cancel(cancel); }
  bool submit_cancelled() const override { return renderer_->submit_cancelled(); }
  double submit_cancel_time() const override { return renderer_->submit_cancel_time(); }
  void set_present_deadline(double d) override { renderer_->set_present_deadline(d); }
  double presentation_wait_seconds() const override { return renderer_->presentation_wait_seconds(); }
  std::string display_timing_line() override { return renderer_->display_timing_line(); }
  int variable_refresh() const override { return renderer_->variable_refresh(); }
  bool display_counts_readable() const override { return renderer_->display_counts_readable(); }
  void set_display_refresh(double hz, bool sync) override { renderer_->set_display_refresh(hz, sync); }
  bool vblank_next(double a, double hz, double* w, double* p, std::string* why) override {
    return renderer_->vblank_next(a, hz, w, p, why);
  }
  uint64_t probe_present_id() override { return renderer_->probe_present_id(); }
  int probe_presented(uint64_t id, double* s) override { return renderer_->probe_presented(id, s); }
  bool record_frame(const Frame& f, const DrawMatrices* m, std::vector<uint8_t>& rgb) override {
    return renderer_->record_frame(f, m, rgb);
  }
};

}  // namespace

int vulkan_failed_starts() {
  std::ifstream f(shader_cache_dir() / "startup.pending", std::ios::binary);
  if (!f) return 0;
  int n = 0;
  return (f >> n) && n > 0 ? n : 1;
}

void vulkan_forget_failed_starts() {
  std::error_code ec;
  std::filesystem::remove(shader_cache_dir() / "startup.pending", ec);
}

bool vulkan_available() {
  if (g_vulkan_running) return true;
  static const bool available = [] {
    // MELEE_TEST_VULKAN_FAULT=1 (tests): no Vulkan driver on this machine. With 2 the probe passes
    // and the device is refused when the renderer starts; with 3 the start fails later, once the
    // window has had a Vulkan swapchain.
    if (const char* fault = host::test_env::getenv("MELEE_TEST_VULKAN_FAULT"); fault && *fault == '1') return false;
    if (!load_loader()) return false;
    uint32_t version = VK_API_VERSION_1_0;
    if (vkEnumerateInstanceVersion) vkEnumerateInstanceVersion(&version);
    if (version < VK_API_VERSION_1_3) return false;
    VkApplicationInfo app{VK_STRUCTURE_TYPE_APPLICATION_INFO}; app.apiVersion = VK_API_VERSION_1_3;
    VkInstanceCreateInfo info{VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO}; info.pApplicationInfo = &app;
    VkInstance instance = VK_NULL_HANDLE;
    if (vkCreateInstance(&info, nullptr, &instance) != VK_SUCCESS) return false;
    auto destroy = (PFN_vkDestroyInstance)vkGetInstanceProcAddr(instance, "vkDestroyInstance");
    auto enumerate = (PFN_vkEnumeratePhysicalDevices)vkGetInstanceProcAddr(instance, "vkEnumeratePhysicalDevices");
    auto properties = (PFN_vkGetPhysicalDeviceProperties)vkGetInstanceProcAddr(instance, "vkGetPhysicalDeviceProperties");
    uint32_t count = 0; enumerate(instance, &count, nullptr);
    std::vector<VkPhysicalDevice> devices(count); enumerate(instance, &count, devices.data());
    // A Vulkan 1.3 device that can also map memory: some drivers (Mesa's lavapipe under WSL) report
    // success and return MAP_FAILED, which no renderer can draw with. One device and a 1 MB mapping
    // are tried, then let go.
    auto get = [&](const char* name) { return vkGetInstanceProcAddr(instance, name); };
    auto create_device = (PFN_vkCreateDevice)get("vkCreateDevice");
    auto device_proc = (PFN_vkGetDeviceProcAddr)get("vkGetDeviceProcAddr");
    auto memory_props = (PFN_vkGetPhysicalDeviceMemoryProperties)get("vkGetPhysicalDeviceMemoryProperties");
    bool ok = false;
    for (VkPhysicalDevice d : devices) {
      VkPhysicalDeviceProperties p; properties(d, &p);
      if (p.apiVersion < VK_API_VERSION_1_3) continue;
      const float priority = 1.0f;
      VkDeviceQueueCreateInfo q{VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO}; q.queueCount = 1; q.pQueuePriorities = &priority;
      VkDeviceCreateInfo di{VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO}; di.queueCreateInfoCount = 1; di.pQueueCreateInfos = &q;
#ifdef __APPLE__
      const char* portability = "VK_KHR_portability_subset";
      di.enabledExtensionCount = 1; di.ppEnabledExtensionNames = &portability;
#endif
      VkDevice device = VK_NULL_HANDLE;
      if (create_device(d, &di, nullptr, &device) != VK_SUCCESS) continue;
      auto alloc = (PFN_vkAllocateMemory)device_proc(device, "vkAllocateMemory");
      auto map = (PFN_vkMapMemory)device_proc(device, "vkMapMemory");
      auto free_memory = (PFN_vkFreeMemory)device_proc(device, "vkFreeMemory");
      auto destroy_device = (PFN_vkDestroyDevice)device_proc(device, "vkDestroyDevice");
      VkPhysicalDeviceMemoryProperties mp; memory_props(d, &mp);
      const VkMemoryPropertyFlags want = VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT;
      for (uint32_t t = 0; t < mp.memoryTypeCount && !ok; ++t) {
        if ((mp.memoryTypes[t].propertyFlags & want) != want) continue;
        VkMemoryAllocateInfo mi{VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO, nullptr, 1u << 20, t};
        VkDeviceMemory memory = VK_NULL_HANDLE; void* ptr = nullptr;
        if (alloc(device, &mi, nullptr, &memory) != VK_SUCCESS) continue;
        ok = map(device, memory, 0, 1u << 20, 0, &ptr) == VK_SUCCESS && ptr && ptr != reinterpret_cast<void*>(~uintptr_t(0));
        free_memory(device, memory, nullptr);
      }
      destroy_device(device, nullptr);
      if (ok) break;
      host::log("vulkan: %s cannot map memory; not offered", p.deviceName);
    }
    destroy(instance, nullptr);
    return ok;
  }();
  return available;
}

void vulkan_set_shader_cache(const std::string& folder) {
  std::lock_guard<std::mutex> lock(g_cache_mutex);
  g_cache_root = folder.empty() ? std::filesystem::path("shadercache") : std::filesystem::u8path(folder);
}

std::string vulkan_shader_cache() {
  std::lock_guard<std::mutex> lock(g_cache_mutex);
  std::error_code ec;
  return std::filesystem::absolute(g_cache_root, ec).u8string();
}

// DXGI can hang on a window previously used by Vulkan. SDL likewise needs
// a fresh window for OpenGL. Both startup and mid-game fallback run here.
Backend* create_fallback_backend(RenderOptions& options, bool visible) {
  host::window_destroy();
  host::window_prefer_vulkan(false);
  options.api = RenderApi::D3D12;
  int w = options.window_w, h = options.window_h;
  void* window = host::window_create(w, h, host::window_title_base().c_str(), visible
#ifdef _WIN32
      , true
#endif
  );
  if (!window) return nullptr;
  if (options.fullscreen && !options.exclusive_fullscreen) host::window_set_fullscreen(true);
  if (!options.replay_recording) host::window_client_size(&w, &h);
  return create_render_backend(window, std::max(w, 1), std::max(h, 1), options);
}

Backend* create_vulkan_backend(const VulkanWindow& window, int client_w, int client_h, const RenderOptions& options) {
  vulkan_set_shader_cache(options.shader_cache);
  try {
    return new VulkanSession(window, client_w, client_h, options);
  } catch (const std::exception& e) {
    host::log("%s", e.what());
    return nullptr;
  }
}

}  // namespace gx
