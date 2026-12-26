// Host services: the disc image. Reads (and the file-cache warm-up), file reads with the served
// override files in front of the disc, FST lookups and the main.dol's data. Split from host.cpp.
// SPDX-License-Identifier: GPL-2.0-or-later
#include "host_diagnostics.h"
#include "host_optional_work.h"
#include "host_internal.h"
#include "cosmetic_mods.h"
#include "disc_fst_paths.h"
#include <windows.h>
#include "window.h"
#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstring>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

namespace host {

static FILE* g_disc = nullptr;
uint32_t g_fst_offset, g_fst_size, g_fst_max;

// ---------------- disc ----------------
// Reads the whole disc image once, in the background at the lowest I/O priority, so the file cache
// holds it. Every game read is synchronous on the simulation thread (as the console's drive
// interrupt only ever arrives between frames), so a read that has to seek a hard drive or wait for
// a busy disk stalled a frame: files loaded during a match (items, Pokemon, stage changes) showed up
// as stutter. Load timing never reaches the game state: replays and online are unaffected.
static std::atomic<bool> g_disc_prefetch_done{true};
static std::atomic<uint64_t> g_disc_prefetch_bytes{0};
static void prefetch_disc_image(const std::string& path) {
  static std::atomic<bool> started{false};
  if (started.exchange(true)) return;
  g_disc_prefetch_done = false;
  std::thread([path] { optional_work("disc", [&] {
    struct Completion { ~Completion() { g_disc_prefetch_done.store(true, std::memory_order_release); } } completion;
    SetThreadPriority(GetCurrentThread(), THREAD_MODE_BACKGROUND_BEGIN);   // low CPU and I/O priority
    const auto begin = std::chrono::steady_clock::now();
    FILE* f = std::fopen(path.c_str(), "rb");
    if (!f) return;
    std::vector<uint8_t> chunk(4u << 20);
    uint64_t total = 0;
    for (size_t got; (got = std::fread(chunk.data(), 1, chunk.size(), f)) > 0;) {
      total += got;
      g_disc_prefetch_bytes.store(total, std::memory_order_relaxed);
    }
    std::fclose(f);
    SetThreadPriority(GetCurrentThread(), THREAD_MODE_BACKGROUND_END);
    log("disc: image prefetched into the file cache (%llu MB in %.1f s)%s", (unsigned long long)(total >> 20),
        std::chrono::duration<double>(std::chrono::steady_clock::now() - begin).count(), startup_mark().c_str());
  }); }).detach();
}

void disc_prefetch_wait() {
  // Overlap file-cache warming with graphics initialization, but finish it before simulation.
  // In particular, a slow disk must not be competing with the first stage's synchronous reads.
  while (!g_disc_prefetch_done.load(std::memory_order_acquire)) {
    const size_t mb = (size_t)(g_disc_prefetch_bytes.load(std::memory_order_relaxed) >> 20);
    loading_show(L"Reading game assets into the file cache (MB)", mb, mb + 1);
    std::this_thread::sleep_for(std::chrono::milliseconds(20));
  }
  loading_close();
}

bool disc_open(const std::string& path) {
  g_disc = std::fopen(path.c_str(), "rb");
  if (!g_disc) return false;
  prefetch_disc_image(path);
  uint8_t hdr[0x440];
  if (!disc_read(0, hdr, sizeof hdr)) return false;
  auto be = [&](int o) { return ((uint32_t)hdr[o] << 24) | ((uint32_t)hdr[o + 1] << 16) | ((uint32_t)hdr[o + 2] << 8) | hdr[o + 3]; };
  g_fst_offset = be(0x424);
  g_fst_size = be(0x428);
  g_fst_max = be(0x42C);
  if (std::memcmp(hdr, "GALE01", 6) != 0) log("warning: disc id is not GALE01");
  return true;
}
std::atomic<uint64_t> g_disc_reads{0}, g_disc_bytes{0};
static std::mutex g_disc_mutex;   // the DVD worker and the simulation thread share the file
bool disc_read(uint32_t offset, void* dst, uint32_t size) {
  std::lock_guard<std::mutex> lk(g_disc_mutex);
  if (!g_disc) return false;
  std::clearerr(g_disc);
  if (_fseeki64(g_disc, offset, SEEK_SET) != 0) return false;
  g_disc_reads.fetch_add(1, std::memory_order_relaxed);
  g_disc_bytes.fetch_add(size, std::memory_order_relaxed);
  bool ok = std::fread(dst, 1, size, g_disc) == size;
  auto* output = (uint8_t*)dst;
  if (ok && ram && output >= ram && output <= ram + ppc::RAM_SIZE &&
      size <= (uint32_t)(ram + ppc::RAM_SIZE - output))
    ppc::mark_ram_write(ppc::RAM_BASE + (uint32_t)(output - ram), size);
  return ok;
}
bool disc_read_file(uint32_t vanilla_file_start, uint32_t file_offset, void* dst, uint32_t size) {
  switch (cosmetics::read(vanilla_file_start, file_offset, dst, size)) {
    case cosmetics::OverrideRead::Success:
      if (ram) {
        auto* output = (uint8_t*)dst;
        if (output >= ram && output <= ram + ppc::RAM_SIZE &&
            size <= (uint32_t)(ram + ppc::RAM_SIZE - output))
          ppc::mark_ram_write(ppc::RAM_BASE + (uint32_t)(output - ram), size);
      }
      return true;
    case cosmetics::OverrideRead::Failed: return false;
    case cosmetics::OverrideRead::NotOverridden: break;
  }
  uint64_t absolute = (uint64_t)vanilla_file_start + file_offset;
  if (absolute > UINT32_MAX) return false;
  return disc_read((uint32_t)absolute, dst, size);
}
uint32_t disc_fst_offset() { return g_fst_offset; }
uint32_t disc_fst_size() { return g_fst_size; }

namespace {
const std::vector<uint8_t>* disc_file_table() {
  static std::vector<uint8_t> fst;
  static std::mutex mutex;
  std::lock_guard<std::mutex> lock(mutex);
  if (fst.empty() && g_fst_size) disc_fst::read_table_at(disc_read, g_fst_offset, g_fst_size, &fst);
  return fst.empty() ? nullptr : &fst;
}
}  // namespace

DiscFileResult disc_find_file(const std::string& name, uint32_t* offset, uint32_t* size) {
  if (!g_fst_size) return DiscFileResult::Missing;
  const auto* fst = disc_file_table();
  if (!fst) return DiscFileResult::ReadFailed;
  return disc_fst::find_file(*fst, name, offset, size) ? DiscFileResult::Found : DiscFileResult::Missing;
}

bool disc_visit_paths(int32_t (*visit)(void*, const char*, uint32_t), void* user) {
  const auto* fst = disc_file_table();
  return fst && disc_fst::visit_paths(*fst, visit, user);
}

uint32_t disc_fst_max_size() { return g_fst_max; }
bool dol_data_read(uint32_t address, void* dst, uint32_t size) {
  const auto be = [](const uint8_t* p) { return ((uint32_t)p[0] << 24) | ((uint32_t)p[1] << 16) | ((uint32_t)p[2] << 8) | p[3]; };
  uint8_t at[4], header[0xD8];
  if (!disc_read(0x420, at, 4)) return false;
  const uint32_t dol = be(at);
  if (!disc_read(dol, header, sizeof header)) return false;
  for (int i = 0; i < 18; ++i) {
    const uint32_t offset = be(header + i * 4), start = be(header + 0x48 + i * 4), length = be(header + 0x90 + i * 4);
    if (length && address >= start && (uint64_t)address + size <= (uint64_t)start + length)
      return disc_read(dol + offset + (address - start), dst, size);
  }
  return false;
}

}  // namespace host
