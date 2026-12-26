// Native game thread stack diagnostics.
// SPDX-License-Identifier: GPL-2.0-or-later
#include "host_state_observers.h"
#include "host_diagnostics.h"
#include "test_env.h"
#include "host_internal.h"
#include <windows.h>
#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <string>
#include <vector>

namespace host {

// How deep the game thread's stack has been: the lowest page Windows has had to commit for it. The
// game's model loaders call themselves once per joint and per drawn part, each such call is a host
// call here, and a retrace interrupt that arrives mid-load runs on top of them. With the default
// 1 MB that depth ran out after an online match (exception C00000FD while the next screen loaded),
// though ordinary play uses about a tenth of it. This line says how much a session really used.
void log_stack_peak(bool at_exit) {
  static size_t logged = 0;
  const NT_TIB* tib = reinterpret_cast<const NT_TIB*>(NtCurrentTeb());
  const size_t used = (size_t)((uintptr_t)tib->StackBase - (uintptr_t)tib->StackLimit);
  if (!at_exit && used < logged + 128 * 1024) return;   // a new high by 128 KB, so a session logs a handful
  ULONG_PTR low = 0, high = 0;
  GetCurrentThreadStackLimits(&low, &high);
  uint32_t major = 0, minor = 0, match_frame = 0;
  current_scene(&major, &minor, &match_frame);
  logged = std::max(logged, used);
  log("stack: the game thread has used %zu KB of %zu KB at most (scene %02X:%02X)", logged / 1024, (size_t)(high - low) / 1024, major, minor);

}

// MELEE_TEST_STACK_DEPTH=1 (tests): the shallowest point of the game thread's stack seen at a retrace
// during each scene, logged when the scene changes. That is the depth the scene loop itself runs at,
// so a number that climbs from scene to scene is host frames that never returned. Each new high by
// 4 KB is followed by the host return addresses at that point (offsets into this program, for the map).
void test_stack_depth(bool at_exit) {
  static const bool on = [] { const char* v = host::test_env::getenv("MELEE_TEST_STACK_DEPTH"); return v && *v == '1'; }();
  if (!on) return;
  static uint32_t scene = ~0u;
  static size_t least = SIZE_MAX, high = 0;
  static void* frames[4096];
  static USHORT count = 0;
  const NT_TIB* tib = reinterpret_cast<const NT_TIB*>(NtCurrentTeb());
  volatile char here = 0;
  const size_t depth = (size_t)((uintptr_t)tib->StackBase - (uintptr_t)&here);
  if (depth < least) { least = depth; count = RtlCaptureStackBackTrace(0, 4096, frames, nullptr); }
  uint32_t major = 0, minor = 0, match_frame = 0;
  current_scene(&major, &minor, &match_frame);
  const uint32_t now = major << 8 | minor;
  if (now == scene && !at_exit) return;
  if (scene != ~0u && least != SIZE_MAX) {
    log("stack: scene %02X:%02X ran no shallower than %zu bytes, %u host frames", scene >> 8, scene & 0xFF, least, (unsigned)count);
    if (least >= high + 4096) {
      high = least;
      const uintptr_t module = (uintptr_t)GetModuleHandleW(nullptr);
      std::string line;
      for (USHORT i = 0; i < count; ++i) {
        char one[24];
        std::snprintf(one, sizeof one, " %zX", (size_t)((uintptr_t)frames[i] - module));
        line += one;
        if (i % 16 == 15 || i + 1 == count) { log("stack frames:%s", line.c_str()); line.clear(); }
      }
    }
  }
  scene = now; least = SIZE_MAX;
}

}  // namespace host
