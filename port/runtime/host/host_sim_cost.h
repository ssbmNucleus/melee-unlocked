// SPDX-License-Identifier: GPL-2.0-or-later
#pragma once
#include "host_timing.h"
#include <cstdint>
#ifdef _MSC_VER
#include <intrin.h>
#elif defined(__APPLE__) && defined(__aarch64__)
#include <windows.h>  // The host compatibility shim supplies the Mach counter.
#else
#include <x86intrin.h>
#endif

namespace host {

// Per-draw scopes run tens of thousands of times a frame, so they read the CPU time stamp counter
// (one instruction) instead of QueryPerformanceCounter; tsc_seconds is calibrated once at startup.
extern const double tsc_seconds;
struct SimCostScope {
  int slot;
  uint64_t t0;
  explicit SimCostScope(int s) : slot(s), t0(__rdtsc()) {}
  ~SimCostScope() { sim_cost_add(slot, (double)(__rdtsc() - t0) * tsc_seconds); }
};

}  // namespace host
