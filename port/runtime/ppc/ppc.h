// Console address constants, endian helpers, and texture invalidation.
// SPDX-License-Identifier: GPL-2.0-or-later
#pragma once
#include <atomic>
#include <cstdint>
#if defined(_M_X64) || defined(__x86_64__)
#include <immintrin.h>
#endif
#ifdef _MSC_VER
#include <intrin.h>
#else
#if defined(__x86_64__)
#include <x86intrin.h>
#endif
#ifndef MU_BYTESWAP_DEFINED
#define MU_BYTESWAP_DEFINED
inline uint16_t _byteswap_ushort(uint16_t v) { return __builtin_bswap16(v); }
inline uint32_t _byteswap_ulong(uint32_t v) { return __builtin_bswap32(v); }
inline uint64_t _byteswap_uint64(uint64_t v) { return __builtin_bswap64(v); }
#endif
#endif

namespace ppc {

constexpr uint32_t RAM_BASE = 0x80000000u;
// Guest RAM as the host backs it. The console's 24 MB (CONSOLE_RAM_SIZE) is what the game is told
// it has and where its file table, arena and heaps sit; the 24 MB above it is used only when one of
// the game's heaps would otherwise run out (host.cpp grow_object_heap), so a scene that fits on a
// console uses exactly the console's addresses.
constexpr uint32_t CONSOLE_RAM_SIZE = 0x01800000u;
constexpr uint32_t RAM_SIZE = 0x03000000u;
// Coarse write generations for renderer-owned snapshots. A 64 KB block keeps the hot RAM-write
// path to one relaxed byte load and (only for blocks containing captured textures) one increment.
// False invalidations are safe; an unchanged generation proves every byte in the block is unchanged.
constexpr uint32_t RAM_WATCH_SHIFT = 16;
constexpr uint32_t RAM_WATCH_SIZE = 1u << RAM_WATCH_SHIFT;
constexpr uint32_t RAM_WATCH_COUNT = RAM_SIZE / RAM_WATCH_SIZE;
extern std::atomic<uint8_t> g_ram_watched[RAM_WATCH_COUNT];
extern std::atomic<uint32_t> g_ram_versions[RAM_WATCH_COUNT];

inline void mark_ram_write(uint32_t ea, uint32_t bytes) {
  if (!bytes) return;
  const uint32_t off = ea & 0x3FFFFFFFu;
  if (off >= RAM_SIZE || bytes > RAM_SIZE - off) return;
  const uint32_t first = off >> RAM_WATCH_SHIFT;
  const uint32_t last = (off + bytes - 1) >> RAM_WATCH_SHIFT;
  for (uint32_t block = first; block <= last; ++block)
    if (g_ram_watched[block].load(std::memory_order_relaxed))
      g_ram_versions[block].fetch_add(1, std::memory_order_relaxed);
}

inline uint64_t watch_ram_range(uint32_t off, uint32_t bytes) {
  if (!bytes || off >= RAM_SIZE || bytes > RAM_SIZE - off) return 0;
  const uint32_t first = off >> RAM_WATCH_SHIFT;
  const uint32_t last = (off + bytes - 1) >> RAM_WATCH_SHIFT;
  uint64_t version = 1469598103934665603ull;
  for (uint32_t block = first; block <= last; ++block) {
    g_ram_watched[block].store(1, std::memory_order_relaxed);
    version ^= ((uint64_t)block << 32) | g_ram_versions[block].load(std::memory_order_relaxed);
    version *= 1099511628211ull;
  }
  return version;
}

}  // namespace ppc
