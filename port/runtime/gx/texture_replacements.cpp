// Renderer texture identity, decode scheduling and cache. SPDX-License-Identifier: GPL-2.0-or-later
#define NOMINMAX
#include "host_optional_work.h"
#include "test_env.h"
#include <windows.h>

#include "texture_replacements.h"

#include <algorithm>
#include <thread>
#include <atomic>
#include <chrono>
#include <cctype>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <cstdlib>
#include <mutex>
#include <condition_variable>
#include <deque>
#include <unordered_set>
#include <system_error>
#include <unordered_map>

#include "gx_core.h"
#include "gx_texture.h"
#include "host_log.h"
#include <new>
#include <string>
#include <vector>
#include "texture_snapshot.h"
#include <map>
#include "companion_texture_match.h"

#define STBI_ONLY_PNG
#define STBI_NO_STDIO
#define STB_IMAGE_IMPLEMENTATION
#include "stb/stb_image.h"

gx::DolphinTextureName gx::parse_dolphin_texture_name(std::string stem, std::string extension) {
  using Kind = DolphinTextureKind;
  for (char& c : extension) c = (char)std::tolower((unsigned char)c);
  if (extension == ".dds") return {Kind::Dds};
  if (extension != ".png") return {Kind::Other};
  if (stem.rfind("tex1_", 0) != 0) {
    if (stem.rfind("GALE01_", 0) == 0 || stem.rfind("GAL_", 0) == 0) return {Kind::Legacy};
    return {Kind::Other};
  }
  // Dolphin's material map companions are separate from color replacements.
  for (const std::string_view tag : {".mat", ".nrm", ".bump", ".spec", ".lum", "_lum"})
    if (stem.size() >= tag.size() && stem.compare(stem.size() - tag.size(), tag.size(), tag) == 0)
      return {Kind::Material};

  // Dolphin's trailing _mipN tag.
  unsigned level = 0;
  const auto underscore = stem.find_last_of('_');
  if (underscore != std::string::npos && stem.compare(underscore + 1, 3, "mip") == 0) {
    const long parsed = std::strtol(stem.c_str() + underscore + 4, nullptr, 10);
    if (parsed < 0 || parsed > 15) return {Kind::Other};
    level = (unsigned)parsed;
    stem.resize(underscore);
  }
  return {Kind::Image, std::move(stem), level};
}

namespace gx::texture_replacements {
namespace {

// ---------------- XXH64 ----------------
// Dolphin hashes custom textures with XXH64, seed 0 (HiresTextures.cpp:388 calls the Ishiiruka
// XXH64(input, len) whose extra "samples" argument defaults to 0; with samples 0 the loop in
// slippi/Externals/xxhash/xxhash.cpp:410 keeps blockdist 8 and bEnd at input+len, which is the
// stock algorithm). Reproduced here rather than pulled in as a dependency: it is 40 lines and the
// bit pattern is the whole point of the feature.
constexpr uint64_t P1 = 0x9E3779B185EBCA87ull, P2 = 0xC2B2AE3D27D4EB4Full,
                   P3 = 0x165667B19E3779F9ull, P4 = 0x85EBCA77C2B2AE63ull, P5 = 0x27D4EB2F165667C5ull;
inline uint64_t rotl64(uint64_t v, int r) { return (v << r) | (v >> (64 - r)); }
inline uint64_t read64(const uint8_t* p) { uint64_t v; std::memcpy(&v, p, 8); return v; }   // x86: little endian
inline uint32_t read32(const uint8_t* p) { uint32_t v; std::memcpy(&v, p, 4); return v; }
inline uint64_t round64(uint64_t acc, uint64_t input) { return rotl64(acc + input * P2, 31) * P1; }
inline uint64_t merge64(uint64_t h, uint64_t v) { return (h ^ (rotl64(v * P2, 31) * P1)) * P1 + P4; }

uint64_t xxh64(const void* data, size_t len) {
  const uint8_t* p = (const uint8_t*)data;
  const uint8_t* const end = p + len;
  uint64_t h;
  if (len >= 32) {
    const uint8_t* const limit = end - 32;
    uint64_t v1 = P1 + P2, v2 = P2, v3 = 0, v4 = 0 - P1;
    do {
      v1 = round64(v1, read64(p)); p += 8;
      v2 = round64(v2, read64(p)); p += 8;
      v3 = round64(v3, read64(p)); p += 8;
      v4 = round64(v4, read64(p)); p += 8;
    } while (p <= limit);
    h = rotl64(v1, 1) + rotl64(v2, 7) + rotl64(v3, 12) + rotl64(v4, 18);
    h = merge64(h, v1); h = merge64(h, v2); h = merge64(h, v3); h = merge64(h, v4);
  } else {
    h = P5;
  }
  h += (uint64_t)len;
  while (p + 8 <= end) { h ^= rotl64(read64(p) * P2, 31) * P1; h = rotl64(h, 27) * P1 + P4; p += 8; }
  if (p + 4 <= end) { h ^= (uint64_t)read32(p) * P1; h = rotl64(h, 23) * P2 + P3; p += 4; }
  while (p < end) { h ^= (uint64_t)(*p) * P5; h = rotl64(h, 11) * P1; ++p; }
  h ^= h >> 33; h *= P2; h ^= h >> 29; h *= P3; h ^= h >> 32;
  return h;
}

// The engine owns decoded pixels and the lifetime of uploads, including companions.
struct State {
  std::atomic<bool> on{false};
  uint64_t lookups = 0, matched = 0;
  std::atomic<uint64_t> decoded{0}, decode_failed{0}, mips_ignored{0};
  std::atomic<bool> reported_budget{false};
  std::unordered_map<uint64_t, std::string> cosmetic_csp, cosmetic_stock;
  std::map<std::pair<uint64_t, uint64_t>, std::string> cosmetic_stock_palette;
};
State g;
const TextureSource* g_source = nullptr;
std::vector<std::string> g_disabled;
// Limit PNG inputs before the decoder expands their pixel data.
constexpr uint32_t MAX_DIM = 4096;
constexpr uint64_t MAX_IMAGE_BYTES = 64ull * 1024 * 1024;

std::vector<uint8_t> read_file(const std::string& path, bool* too_big) {
  *too_big = false;
  std::vector<uint8_t> bytes;
#ifdef _WIN32
  FILE* f = _wfopen(std::filesystem::u8path(path).c_str(), L"rb");
#else
  FILE* f = std::fopen(path.c_str(), "rb");
#endif
  if (!f) return bytes;
  std::fseek(f, 0, SEEK_END);
  long size = std::ftell(f);
  std::fseek(f, 0, SEEK_SET);
  if (size <= 0 || (uint64_t)size > MAX_IMAGE_BYTES) { *too_big = size > 0; std::fclose(f); return bytes; }
  bytes.resize((size_t)size);
  if (std::fread(bytes.data(), 1, bytes.size(), f) != bytes.size()) bytes.clear();
  std::fclose(f);
  return bytes;
}

// Memory ran out while a replacement was being decoded. A report (0.8.89, a pack of 5242 files, at
// startup): eight decodes fail with "outofmem", then one allocation throws on the prefetch thread
// and the game stops with "bad allocation" before its first frame. From the first such failure the
// prefetch stops, and a replacement that cannot be decoded leaves the game's own texture in place.
std::atomic<bool> g_low_memory{false};
void note_low_memory(const std::string& path) {
  if (!g_low_memory.exchange(true, std::memory_order_relaxed))
    host::log("textures: not enough memory to decode %s; replacements load only as the game draws them, "
              "and one that does not fit keeps the game's own texture", path.c_str());
}

// Decodes one PNG to RGBA8. Dimensions are checked before the pixels are expanded, so a bad or
// enormous file costs a header read rather than an allocation.
bool decode_png(const std::string& path, std::vector<uint8_t>& out, uint32_t* width, uint32_t* height) {
  bool too_big = false;
  std::vector<uint8_t> file = read_file(path, &too_big);
  if (file.empty()) {
    host::log("textures: %s (%s)", path.c_str(), too_big ? "larger than the 64 MB limit" : "unreadable or empty");
    return false;
  }
  int w = 0, h = 0, channels = 0;
  if (!stbi_info_from_memory(file.data(), (int)file.size(), &w, &h, &channels)) {
    host::log("textures: %s is not a readable PNG (%s)", path.c_str(), stbi_failure_reason());
    return false;
  }
  if (w <= 0 || h <= 0 || (uint32_t)w > MAX_DIM || (uint32_t)h > MAX_DIM ||
      (uint64_t)w * (uint64_t)h * 4 > MAX_IMAGE_BYTES) {
    host::log("textures: %s is %dx%d, outside the supported range (1..%u per side)", path.c_str(), w, h, MAX_DIM);
    return false;
  }
  stbi_uc* pixels = stbi_load_from_memory(file.data(), (int)file.size(), &w, &h, &channels, 4);
  if (!pixels) {
    const char* why = stbi_failure_reason();
    if (why && !std::strcmp(why, "outofmem")) note_low_memory(path);
    else host::log("textures: %s failed to decode (%s)", path.c_str(), why ? why : "unknown");
    return false;
  }
  out.assign(pixels, pixels + (size_t)w * h * 4);
  stbi_image_free(pixels);
  *width = (uint32_t)w; *height = (uint32_t)h;
  return true;
}

// The companion maps can change while the game runs (a skin picked on the character select), and
// the loader thread reads them too, so every look at them holds this lock and copies the path out.
std::mutex g_cosmetic_mutex;
std::atomic<bool> g_cosmetic_any{false};
// The set waiting for the render thread (refresh_cosmetic_companions), and the list it was built from.
std::vector<CosmeticCompanion> g_cosmetic_list, g_cosmetic_pending;
std::string g_cosmetic_pause_text;
std::atomic<bool> g_cosmetic_refresh{false};

bool cosmetic_path(const std::string& base, std::string* path = nullptr) {
  if (!g_cosmetic_any.load(std::memory_order_relaxed)) return false;
  if (base == "tex1_108x20_c68e0bb8472069de_14" || base == "tex1_108x20_m_c68e0bb8472069de_14") {
    std::lock_guard<std::mutex> lk(g_cosmetic_mutex);
    if (g_cosmetic_pause_text.empty()) return false;
    if (path) *path = g_cosmetic_pause_text;
    return true;
  }
  const native_companions::TextureName name = native_companions::parse_texture_name(base);
  if (!name.ok) return false;
  std::lock_guard<std::mutex> lk(g_cosmetic_mutex);
  const std::string* hit = nullptr;
  if (!name.stock) {
    auto found = g.cosmetic_csp.find(name.tex);
    if (found != g.cosmetic_csp.end()) hit = &found->second;
  } else {
    auto found = g.cosmetic_stock.find(name.tex);
    if (found != g.cosmetic_stock.end()) hit = &found->second;
    else if (name.has_tlut) {
      auto shared = g.cosmetic_stock_palette.find({name.tex, name.tlut});
      if (shared != g.cosmetic_stock_palette.end()) hit = &shared->second;
    }
  }
  if (hit && path) *path = *hit;
  return hit != nullptr;
}

bool same_companions(const std::vector<CosmeticCompanion>& a, const std::vector<CosmeticCompanion>& b) {
  if (a.size() != b.size()) return false;
  for (size_t i = 0; i < a.size(); ++i)
    if (a[i].kind != b[i].kind || a[i].target_path != b[i].target_path || a[i].path != b[i].path) return false;
  return true;
}

}  // namespace

void invalidate_cache();

void set_cosmetic_companions(std::vector<CosmeticCompanion> companions) {
  size_t portraits = 0, stocks = 0;
  {
    std::lock_guard<std::mutex> lk(g_cosmetic_mutex);
    g.cosmetic_csp.clear();
    g.cosmetic_stock.clear();
    g.cosmetic_stock_palette.clear();
    g_cosmetic_pause_text.clear();
    for (const auto& companion : companions) {
      if (companion.kind == "pause_text" && companion.target_path == "GmPause.usd") {
        g_cosmetic_pause_text = companion.path;
        continue;
      }
      const auto found = native_companions::identities(companion.kind, companion.target_path);
      if (found.empty())
        host::log("cosmetics: no retail %s texture is known for %s; using vanilla",
                  companion.kind.c_str(), companion.target_path.c_str());
      for (const auto& identity : found) {
        if (companion.kind == "csp") g.cosmetic_csp[identity.tex] = companion.path;
        else if (identity.needs_tlut) g.cosmetic_stock_palette[{identity.tex, identity.tlut}] = companion.path;
        else g.cosmetic_stock[identity.tex] = companion.path;
      }
    }
    portraits = g.cosmetic_csp.size();
    stocks = g.cosmetic_stock.size() + g.cosmetic_stock_palette.size();
    g_cosmetic_any.store(portraits || stocks || !g_cosmetic_pause_text.empty(), std::memory_order_relaxed);
    g_cosmetic_list = std::move(companions);
  }
  invalidate_cache();
  host::log("cosmetics: %zu CSP and %zu stock texture identities active", portraits, stocks);
}

void refresh_cosmetic_companions(std::vector<CosmeticCompanion> companions) {
  std::lock_guard<std::mutex> lk(g_cosmetic_mutex);
  // The same pictures as now (a skin with no portrait of its own): nothing to rebuild.
  if (!g_cosmetic_refresh.load(std::memory_order_relaxed) && same_companions(companions, g_cosmetic_list)) return;
  g_cosmetic_pending = std::move(companions);
  g_cosmetic_refresh.store(true, std::memory_order_release);
}

bool take_cosmetics_changed() {
  if (!g_cosmetic_refresh.load(std::memory_order_acquire)) return false;
  std::vector<CosmeticCompanion> companions;
  {
    std::lock_guard<std::mutex> lk(g_cosmetic_mutex);
    companions = std::move(g_cosmetic_pending);
    g_cosmetic_pending.clear();
    g_cosmetic_refresh.store(false, std::memory_order_release);
  }
  set_cosmetic_companions(std::move(companions));
  return true;
}

bool enabled() { return g.on; }
bool cosmetics_enabled() { return g_cosmetic_any.load(std::memory_order_relaxed); }

void bind_source(const TextureSource* source) { g_source = source; }
void refresh_source() { if (g_source) g_source->refresh(); }

// Decoded replacements, kept after the renderer has taken one: a texture it drops (its texture
// cache over budget, a device reset) and builds again found nothing here before and drew the game's
// own texture until its PNG was decoded again, so a stage background could flash between the two
// over and over. Least recently used entries go once the budget is passed.
struct CacheEntry {
  std::shared_ptr<const Replacement> image;
  uint64_t used = 0;   // g_cache_clock when last decoded or taken
};
std::mutex g_cache_mutex;
std::unordered_map<std::string, CacheEntry> g_cache;
uint64_t g_cache_bytes = 0, g_cache_clock = 0;
uint64_t g_cache_budget = 0;   // set by prefetch_begin, or the first time the cache is filled
// Decoded PNGs are CPU-side staging data, and on an integrated GPU they compete with the GPU for
// the same physical RAM. Keep the old 1.5 GB ceiling on ordinary machines, but do not reserve that
// much of a small machine's memory before the game has even started. A quarter leaves room for the
// ISO, the emulator, the OS and the GPU's shared allocation; the lower bound still lets a single
// useful replacement be prefetched on a 2 GB machine.
constexpr uint64_t kMaxCacheBudget = 1536ull * 1024 * 1024;
constexpr uint64_t kMinCacheBudget = 256ull * 1024 * 1024;

uint64_t prefetch_cache_budget() {
  MEMORYSTATUSEX memory{};
  memory.dwLength = sizeof memory;
  if (!GlobalMemoryStatusEx(&memory) || !memory.ullTotalPhys) return kMaxCacheBudget;
  // Also no more than a third of what is free right now, in RAM and in what Windows will still
  // commit: a machine with most of its memory in use at launch has no room for the full budget.
  const uint64_t free_now = std::min<uint64_t>(memory.ullAvailPhys, memory.ullAvailPageFile) / 3;
  return std::clamp<uint64_t>(std::min<uint64_t>(memory.ullTotalPhys / 4, free_now), kMinCacheBudget, kMaxCacheBudget);
}

std::unique_ptr<Replacement> decode_entry(const std::string& base, uint64_t budget_bytes);

// Adds a decoded replacement (g_cache_mutex held), then lets the least recently used others go
// until the cache fits its budget again. One wanted right now always goes in.
void cache_put_locked(const std::string& name, std::shared_ptr<const Replacement> image) {
  if (!g_cache_budget) g_cache_budget = prefetch_cache_budget();
  auto at = g_cache.find(name);
  if (at != g_cache.end()) { g_cache_bytes -= at->second.image->pixels.size(); g_cache.erase(at); }
  const uint64_t bytes = image->pixels.size();
  g_cache.emplace(name, CacheEntry{std::move(image), ++g_cache_clock});
  g_cache_bytes += bytes;
  while (g_cache_bytes > g_cache_budget && g_cache.size() > 1) {
    auto oldest = g_cache.end();
    for (auto it = g_cache.begin(); it != g_cache.end(); ++it)
      if (it->first != name && (oldest == g_cache.end() || it->second.used < oldest->second.used)) oldest = it;
    if (oldest == g_cache.end()) break;
    g_cache_bytes -= oldest->second.image->pixels.size();
    g_cache.erase(oldest);
  }
}
std::unique_ptr<Replacement> decode_entry_unchecked(const std::string& base, uint64_t budget_bytes);

bool configure(bool on) {
  if (!g_source) return false;
  if (on == g.on) return false;
  const bool was_on = g.on;
  if (was_on && !on) report();   // last word on what the pack did before its counters are dropped
  g.on = on;
  if (!on) invalidate_cache();
  if (on) g_source->activate();
  return true;
}

// HiresTextures.cpp:323 GenBaseName, new-format branch (line 351 onward). Dolphin feeds it the raw
// GX bytes of level 0 only (TextureCacheBase.cpp:525 texture_size), the TLUT slice at texTlut, the
// BP width/height before block expansion, the GX format, and whether the sampler asks for mipmaps.
std::string base_name(const TextureRef& t, const TextureSnapshot& s) {
  const uint32_t texture_size = texture_level_bytes(t.width, t.height, t.format);
  if (s.image.size() < texture_size) return {};
  const uint8_t* texture = s.image.data();

  // Paletted formats hash only the range of palette entries the texture actually indexes
  // (HiresTextures.cpp:355-387), so two textures sharing a big TLUT still get distinct names.
  const uint8_t* tlut = s.palette.data();
  size_t tlut_size = s.palette.size();
  uint32_t low = 0xffff, high = 0;
  switch (tlut_size) {
    case 0: break;
    case 16 * 2:
      for (size_t i = 0; i < texture_size; i++) {
        low = std::min<uint32_t>(low, texture[i] & 0xf);
        low = std::min<uint32_t>(low, texture[i] >> 4);
        high = std::max<uint32_t>(high, texture[i] & 0xf);
        high = std::max<uint32_t>(high, texture[i] >> 4);
      }
      break;
    case 256 * 2:
      for (size_t i = 0; i < texture_size; i++) {
        low = std::min<uint32_t>(low, texture[i]);
        high = std::max<uint32_t>(high, texture[i]);
      }
      break;
    case 16384 * 2:
      for (size_t i = 0; i < texture_size / 2; i++) {
        uint32_t v = (uint32_t)(((uint32_t)texture[i * 2] << 8) | texture[i * 2 + 1]) & 0x3fff;
        low = std::min(low, v);
        high = std::max(high, v);
      }
      break;
    default: tlut_size = 0; break;   // not a GameCube palette size; behave as unpaletted
  }
  if (tlut_size > 0) {
    tlut_size = 2 * (size_t)(high + 1 - low);
    tlut += 2 * low;
    if ((size_t)(tlut - s.palette.data()) + tlut_size > s.palette.size()) return {};
  }

  const uint64_t tex_hash = xxh64(texture, texture_size);
  const uint64_t tlut_hash = tlut_size ? xxh64(tlut, tlut_size) : 0;
  // SamplerCommon.h IsBpTexMode0MipmapsEnabled: min_filter is TexMode0 bits 5..7, and any of its
  // low two bits selects a mip filter. Deliberately not "mip_levels > 1": Dolphin passes the raw
  // sampler predicate (TextureCacheBase.cpp:493,711), so a texture too small for a mip chain still
  // gets the _m tag.
  const bool has_mipmaps = (((t.mode0 >> 5) & 7) & 3) != 0;

  char name[128];
  int n = std::snprintf(name, sizeof name, "tex1_%ux%u%s_%016llx", t.width, t.height,
                        has_mipmaps ? "_m" : "", (unsigned long long)tex_hash);
  if (tlut_size)
    n += std::snprintf(name + n, sizeof name - n, "_%016llx", (unsigned long long)tlut_hash);
  std::snprintf(name + n, sizeof name - n, "_%u", t.format);
  return name;
}

std::vector<std::string> installed_names() {
  return g_source ? g_source->names() : std::vector<std::string>{};
}

std::vector<std::string> disabled_sources() { return g_disabled; }

void set_disabled_sources(std::vector<std::string> names) {
  g_disabled = std::move(names);
  if (g_source) g_source->set_disabled(g_disabled);
}

// Prefetch runs on its own thread: the decode is pure CPU work on files, touches no device object,
// and the only thing it shares is the cache below, so the game keeps booting while it works.
std::thread g_prefetch;
std::atomic<bool> g_prefetching{false};
std::atomic<uint64_t> g_prefetch_done{0}, g_prefetch_total{0};
std::atomic<int> g_req_waiting{0};   // requests not decoded yet: prefetch yields to these


void open_source_folder() { if (g_source) g_source->open_folder(); }

void prefetch_begin() {
  if (g_prefetching.load(std::memory_order_relaxed)) return;
  refresh_source();
  if (!g.on) return;
  auto names = g_source->keys();
  if (names.empty()) return;
  const uint64_t cache_budget = prefetch_cache_budget();
  { std::lock_guard<std::mutex> lk(g_cache_mutex); g_cache_budget = cache_budget; }
  if (g_prefetch.joinable()) g_prefetch.join();
  g_prefetch_done.store(0, std::memory_order_relaxed);
  g_prefetch_total.store(names.size(), std::memory_order_relaxed);
  g_prefetching.store(true, std::memory_order_release);
  g_prefetch = std::thread([cache_budget, names = std::move(names)] {
    host::optional_work("textures", [&] {
    // Several decoders: a large pack took a single thread long enough that the stage select's
    // textures were still in the game's own look when it opened. Each steps aside while the game
    // waits on a texture it needs now (request), so those are decoded first.
    std::atomic<size_t> next{0};
    auto work = [&] { host::optional_work("textures", [&] {
      for (size_t i; (i = next.fetch_add(1, std::memory_order_relaxed)) < names.size();) {
        const std::string& name = names[i];
        if (!g.on) break;   // switched off mid-run: stop rather than finish work nobody wants
        if (g_low_memory.load(std::memory_order_relaxed)) break;   // no room: the rest load when drawn
        while (g_req_waiting.load(std::memory_order_relaxed) && g.on) std::this_thread::sleep_for(std::chrono::milliseconds(2));
        {
          std::lock_guard<std::mutex> lk(g_cache_mutex);
          if (g_cache_bytes >= cache_budget || g_cache.count(name)) { g_prefetch_done.fetch_add(1, std::memory_order_relaxed); continue; }
        }
        if (auto r = decode_entry(name, ~0ull)) {   // decoded into the cache; the draw path then finds it ready
          std::lock_guard<std::mutex> lk(g_cache_mutex);
          if (!g_cache.count(name) && g_cache_bytes < cache_budget && r->pixels.size() <= cache_budget - g_cache_bytes) {
            g_cache_bytes += r->pixels.size();
            g_cache.emplace(name, CacheEntry{std::shared_ptr<const Replacement>(std::move(r)), ++g_cache_clock});
          }
        }
        g_prefetch_done.fetch_add(1, std::memory_order_relaxed);
      }
    }); };
    const unsigned cores = std::thread::hardware_concurrency();
    const unsigned workers = std::clamp(cores > 2 ? cores / 2 : 1u, 1u, 4u);
    std::vector<std::thread> pool;
    pool.reserve(workers - 1);
    for (unsigned k = 1; k < workers; ++k) {
      try { pool.emplace_back(work); }
      catch (const std::system_error&) { break; }   // existing workers and this thread finish the queue
    }
    work();
    for (auto& t : pool) t.join();
    {
      std::lock_guard<std::mutex> lk(g_cache_mutex);
      host::log("textures: prefetched %llu of %llu replacements, %zu kept decoded (%.0f MB of %.0f MB)",
                (unsigned long long)g_prefetch_done.load(), (unsigned long long)g_prefetch_total.load(),
                g_cache.size(), g_cache_bytes / 1048576.0, cache_budget / 1048576.0);
    }
    });
    g_prefetching.store(false, std::memory_order_release);
  });
}

bool prefetching() { return g_prefetching.load(std::memory_order_relaxed); }

void prefetch_progress(uint64_t* done, uint64_t* total) {
  if (done) *done = g_prefetch_done.load(std::memory_order_relaxed);
  if (total) *total = g_prefetch_total.load(std::memory_order_relaxed);
}

void note_lookup(bool was_matched) {
  ++g.lookups;
  if (was_matched) ++g.matched;
}

// Decoded replacements kept for the draw path. "Load them at startup" used to decode every PNG and
// throw the result away, so it cost a core at startup and every texture was still decoded again on
// the render thread the first time it appeared (a hitch per new texture, such as the time-up
// graphics at the end of a match). Prefetch now fills this, and load() takes from it. Capped so a
// large pack cannot take all of RAM; past the cap the rest decode on first use as before.

void invalidate_cache() {
  std::lock_guard<std::mutex> lk(g_cache_mutex);
  g_cache.clear();
  g_cache_bytes = 0;
}

std::unique_ptr<Replacement> decode_entry(const std::string& base, uint64_t budget_bytes);

std::shared_ptr<const Replacement> load(const std::string& base, uint64_t budget_bytes) {
  if (base.empty()) return nullptr;
  const bool cosmetic = cosmetic_path(base);
  if (!cosmetic && !g.on) return nullptr;
  {
    std::lock_guard<std::mutex> lk(g_cache_mutex);
    auto hit = g_cache.find(base);
    if (hit != g_cache.end() && hit->second.image->cosmetic == cosmetic) {
      hit->second.used = ++g_cache_clock;
      std::shared_ptr<const Replacement> r = hit->second.image;
      if (!cosmetic && g_source->lookup(base, nullptr) == TextureFiles::Disabled) return nullptr;
      if (!cosmetic && r->pixels.size() > budget_bytes) return nullptr;
      return r;
    }
  }
  std::shared_ptr<const Replacement> r;
  try {
    r = decode_entry(base, budget_bytes);
    if (r) { std::lock_guard<std::mutex> lk(g_cache_mutex); cache_put_locked(base, r); }
  } catch (const std::bad_alloc&) {
    note_low_memory(base);   // shared ownership and the cache index also allocate
  }
  return r;
}

// An allocation that fails here (the PNG's bytes, the pixels, the mip chain) is this texture's
// problem alone: it throws on whichever thread decodes, and nothing above used to catch it.
// MELEE_TEST_TEXTURE_OOM=<n> (tests only, hidden and headless runs): the nth decode runs out of memory.
std::unique_ptr<Replacement> decode_entry(const std::string& base, uint64_t budget_bytes) {
  try {
    static const int test_at = (std::getenv("MELEE_NO_GC_ADAPTER") != nullptr) && host::test_env::getenv("MELEE_TEST_TEXTURE_OOM") ? std::atoi(host::test_env::getenv("MELEE_TEST_TEXTURE_OOM")) : 0;
    static std::atomic<int> decodes{0};
    if (test_at > 0 && decodes.fetch_add(1, std::memory_order_relaxed) + 1 == test_at) throw std::bad_alloc();
    return decode_entry_unchecked(base, budget_bytes);
  } catch (const std::bad_alloc&) {
    if (!((std::getenv("MELEE_NO_GC_ADAPTER") != nullptr) && host::test_env::getenv("MELEE_TEST_TEXTURE_OOM_UNCAUGHT"))) {
      note_low_memory(base);
      ++g.decode_failed;
      return nullptr;
    }
    throw;   // tests: the old behaviour, to show the stop
  }
}

std::unique_ptr<Replacement> decode_entry_unchecked(const std::string& base, uint64_t budget_bytes) {
  if (base.empty()) return nullptr;
  std::string cosmetic;
  if (cosmetic_path(base, &cosmetic)) {
    auto out = std::make_unique<Replacement>();
    out->cosmetic = true;
    uint32_t width = 0, height = 0;
    if (!decode_png(cosmetic, out->pixels, &width, &height)) { ++g.decode_failed; return nullptr; }
    // No budget here: the budget keeps a huge pack from exhausting video memory, and a pack that
    // had used it up took the player's portraits and stock icons down with it. These are a few
    // small pictures the player chose one by one.
    (void)budget_bytes;
    out->width = width; out->height = height; out->levels = 1;
    out->level_offset = {0}; out->level_width = {width}; out->level_height = {height};
    ++g.decoded;
    return out;
  }
  if (!g.on) return nullptr;
  std::vector<std::string> paths;
  const auto files = g_source->lookup(base, &paths);
  if (files == TextureFiles::MissingBase)
    host::log("textures: %s has mips but no level 0, ignored", base.c_str());
  if (files != TextureFiles::Ready) return nullptr;

  auto out = std::make_unique<Replacement>();
  std::vector<uint8_t> level;
  uint32_t w = 0, h = 0;
  if (!decode_png(paths[0], level, &w, &h)) { ++g.decode_failed; return nullptr; }

  // Refuse before allocating the mip chain rather than after: the budget exists so a huge pack
  // degrades into "some textures replaced" instead of exhausting video memory.
  if ((uint64_t)w * h * 4 > budget_bytes) {
    if (!g.reported_budget.exchange(true, std::memory_order_relaxed)) {
      host::log("textures: replacement budget reached; the rest of the pack stays at native resolution");
    }
    return nullptr;
  }

  out->width = w; out->height = h; out->levels = 1;
  out->level_offset.push_back(0);
  out->level_width.push_back(w);
  out->level_height.push_back(h);
  out->pixels = std::move(level);

  // Extra levels are used only while they form the chain D3D expects. A pack that supplies a
  // wrongly sized mip loses that level and everything past it, not the whole texture.
  for (uint32_t i = 1; i < paths.size(); ++i) {
    const uint32_t want_w = std::max(1u, w >> i), want_h = std::max(1u, h >> i);
    if (paths[i].empty()) { ++g.mips_ignored; break; }
    std::vector<uint8_t> mip;
    uint32_t mw = 0, mh = 0;
    if (!decode_png(paths[i], mip, &mw, &mh)) { ++g.decode_failed; break; }
    if (mw != want_w || mh != want_h) {
      host::log("textures: %s_mip%u is %ux%u but level %u of a %ux%u texture must be %ux%u, ignored from here",
                base.c_str(), i, mw, mh, i, w, h, want_w, want_h);
      ++g.mips_ignored;
      break;
    }
    if (out->pixels.size() + mip.size() > budget_bytes) { ++g.mips_ignored; break; }
    out->level_offset.push_back((uint32_t)out->pixels.size());
    out->level_width.push_back(mw);
    out->level_height.push_back(mh);
    out->pixels.insert(out->pixels.end(), mip.begin(), mip.end());
    ++out->levels;
  }
  ++g.decoded;
  return out;
}

// ---- background loader ----
std::mutex g_req_mutex;
std::condition_variable g_req_cv;
std::deque<std::string> g_req_queue;
std::unordered_set<std::string> g_req_pending;
std::thread g_req_thread;
bool g_req_started = false;

bool has(const std::string& base) {
  if (base.empty()) return false;
  if (cosmetic_path(base)) return true;
  if (!g.on) return false;
  return g_source->lookup(base, nullptr) == TextureFiles::Ready;
}

bool ready(const std::string& base) {
  std::lock_guard<std::mutex> lk(g_cache_mutex);
  return g_cache.count(base) != 0;
}

void request(const std::string& base) {
  std::lock_guard<std::mutex> lk(g_req_mutex);
  if (!g_req_pending.insert(base).second) return;
  g_req_queue.push_back(base);
  g_req_waiting.fetch_add(1, std::memory_order_relaxed);
  if (!g_req_started) {
    g_req_started = true;
    g_req_thread = std::thread([] {
      for (;;) {
        std::string name;
        {
          std::unique_lock<std::mutex> lk(g_req_mutex);
          g_req_cv.wait(lk, [] { return !g_req_queue.empty(); });
          name = std::move(g_req_queue.front());
          g_req_queue.pop_front();
        }
        host::optional_work("textures", [&] {
        bool cached;
        { std::lock_guard<std::mutex> lk(g_cache_mutex); cached = g_cache.count(name) != 0; }
        if (!cached && has(name)) {
          // Wanted right now: it goes in, and the least recently used others make room.
          if (auto r = decode_entry(name, ~0ull)) {
            std::lock_guard<std::mutex> lk(g_cache_mutex);
            cache_put_locked(name, std::shared_ptr<const Replacement>(std::move(r)));
          }
        }
        });
        std::lock_guard<std::mutex> lk(g_req_mutex);
        g_req_pending.erase(name);
        g_req_waiting.fetch_sub(1, std::memory_order_relaxed);
      }
    });
    g_req_thread.detach();
  }
  g_req_cv.notify_one();
}

void report() {
  if (g.on) g_source->report({g.lookups, g.matched, g.decoded.load(), g.decode_failed.load(), g.mips_ignored.load()});
}

}  // namespace gx::texture_replacements
