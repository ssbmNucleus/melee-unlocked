// Host services: the per-retrace state digest (--state-digest, and Squad Strike's confirmed rows), the
// game's scene as scripts and reports read it, and the other test-run hooks read at each retrace
// (RAM peeks and dumps, and widescreen toggles). Split from host.cpp.
// SPDX-License-Identifier: GPL-2.0-or-later
#include "host_state_observers.h"
#include "test_env.h"
#include "host_internal.h"
// Based on Squad Strike by Chris (x9x9x9x9x9), https://github.com/x9x9x9x9x9/squad-strike v1.0.0, used with the author's permission (11-03-2026)
#include "squad_digest.h"
#include <windows.h>
#include "slippi_host.h"
#include "jukebox.h"
#include "slippi_online.h"
#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <initializer_list>
#include <string>
#include <utility>
#include <vector>

namespace host {

static FILE* g_state_digest = nullptr;

// MELEE_TEST_PEEK=<addr>[,<addr>...]@<retrace>: logs those RAM words at that retrace (test runs).
void test_peek_and_dump() {
  static const auto peek = [] {
    std::pair<std::vector<uint32_t>, uint32_t> out{{}, 0};
    const char* v = host::test_env::getenv("MELEE_TEST_PEEK");
    if (!v) return out;
    const char* at = std::strchr(v, '@');
    if (!at) return out;
    out.second = (uint32_t)std::strtoul(at + 1, nullptr, 0);
    for (const char* p = v; p < at;) {
      char* end = nullptr;
      const uint32_t a = (uint32_t)std::strtoul(p, &end, 16);
      if (end == p) break;
      out.first.push_back(a);
      p = (*end == ',') ? end + 1 : end;
    }
    return out;
  }();
  if (!peek.first.empty() && g_retraces == peek.second)
    for (uint32_t a : peek.first) log("peek %08X = %08X", a, try_ptr(a, 4) ? rd32(a) : 0u);
  static const auto dump = [] {
    std::pair<uint32_t, std::string> out{0, {}};
    const char* v = host::test_env::getenv("MELEE_DIGEST_RAM_DUMP");
    if (!v) return out;
    const char* colon = std::strchr(v, ':');
    if (!colon) return out;
    out.first = (uint32_t)std::strtoul(v, nullptr, 0);
    out.second = colon + 1;
    return out;
  }();
  // MELEE_TEST_WIDESCREEN_TOGGLES=<retrace>[,<retrace>...]: flips Slippi widescreen at those retraces,
  // as the settings panel would (a switch during a session, in hidden test runs).
  static const std::vector<uint32_t> toggles = [] {
    std::vector<uint32_t> out;
    if (const char* v = host::test_env::getenv("MELEE_TEST_WIDESCREEN_TOGGLES"))
      for (const char* p = v; *p;) { char* end = nullptr; out.push_back((uint32_t)std::strtoul(p, &end, 0)); if (end == p) break; p = (*end == ',') ? end + 1 : end; }
    return out;
  }();
  if (std::find(toggles.begin(), toggles.end(), g_retraces) != toggles.end()) {
    const bool enable = slippi::widescreen_aspect() == 0.0f;
    slippi::request_widescreen(enable ? 16.0f / 9.0f : 0.0f);
    log("test: widescreen switched %s at retrace %u", enable ? "on" : "off", g_retraces);
  }
  if (!dump.second.empty() && g_retraces == dump.first) {
    if (FILE* f = std::fopen(dump.second.c_str(), "wb")) {
      std::fwrite(ram, 1, ppc::RAM_SIZE, f);
      std::fclose(f);
      log("ram: written to %s at retrace %u", dump.second.c_str(), g_retraces);
    }
  }
}

void init_state_digest() {
  if (!options.state_digest.empty()) {
    g_state_digest = std::fopen(options.state_digest.c_str(), "w");
    if (!g_state_digest) die("cannot open state digest");
    std::fprintf(g_state_digest, "frame,rng,scene");
    for (unsigned slot = 0; slot < 6; ++slot)
      for (const char* field : {"present", "stocks", "action", "anim_frame", "pos_x", "pos_y", "pos_z",
                                "vel_x", "vel_y", "vel_z", "percent", "facing"})
        std::fprintf(g_state_digest, ",p%u_%s", slot, field);
    std::fprintf(g_state_digest, ",scene_major,match_frame");
    std::fputc('\n', g_state_digest);
  }
}

// Just the scene fields, cheap enough to call every retrace when an @scene script needs to know
// when the game reaches a particular mode/state (window.cpp). Shares the same addresses
// digest_state() uses for the full snapshot so the two never disagree about what "scene" means.
void current_scene(uint32_t* major, uint32_t* minor, uint32_t* match_frame) {
  if (native_state_snapshot) {
    MuStatePod state{};
    native_state_snapshot(&state);
    *major = state.scene_major;
    *minor = state.scene;
    *match_frame = state.match_frame;
  } else {
    *major = *minor = *match_frame = 0;
  }
}

static void read_digest_state(MuStatePod& state) {
  if (native_state_snapshot) native_state_snapshot(&state);
}

// Based on Squad Strike by Chris (x9x9x9x9x9), https://github.com/x9x9x9x9x9/squad-strike v1.0.0, used with the author's permission (11-03-2026)
// Only the squad/local-peer command interceptor calls this. No test hook needed.
static FILE* g_squad_confirmed = nullptr;
static FILE* g_squad_presented_frontier = nullptr;
static FILE* g_squad_late = nullptr;
static squad_digest::Pending g_squad_pending;
static int32_t g_squad_body = -1, g_squad_frontier = -1;
static uint32_t g_squad_match_frame = 0, g_squad_late_same = 0, g_squad_late_unknown = 0;
void squad_digest_observe(int32_t body, int32_t frontier, bool ending) {
  if (!g_state_digest || !native_state_snapshot) return;
  if (!g_squad_confirmed) {
    g_squad_confirmed = std::fopen((options.state_digest + ".confirmed.csv").c_str(), "w");
    g_squad_presented_frontier = std::fopen((options.state_digest + ".presented-frontier.csv").c_str(), "w");
    g_squad_late = std::fopen((options.state_digest + ".late.csv").c_str(), "w");
    if (!g_squad_confirmed || !g_squad_presented_frontier || !g_squad_late) die("cannot open squad digest");
    squad_digest::header(g_squad_confirmed);
    std::fprintf(g_squad_presented_frontier, "frame,match_frame,body_frame,confirmed_frontier\n");
    squad_digest::late_header(g_squad_late);
    std::fflush(g_squad_late);
  }
  if (!ending) {
    MuStatePod state{};
    read_digest_state(state); // exactly the presented digest's source, no new state fields
    squad_digest::LateRow late{};
    switch (g_squad_pending.sample(body, g_retraces, state, &late)) {
    case squad_digest::Late::none: break;
    case squad_digest::Late::same: ++g_squad_late_same; break; // e.g. a selftest rollback
    case squad_digest::Late::unknown: ++g_squad_late_unknown; break;
    case squad_digest::Late::different:
      squad_digest::write_late(g_squad_late, late);
      std::fflush(g_squad_late);
      log("squad digest: confirmed body %d (match frame %u) re-simulated with a different state", late.body,
          late.confirmed_match_frame);
      break;
    }
    g_squad_match_frame = state.match_frame;
    g_squad_body = body;
  }
  // Received inputs are not enough until their rollback has actually run. During
  // catch-up publish only through this completed body, after replacing its row.
  g_squad_frontier = std::min(body, frontier);
  g_squad_pending.confirm(g_squad_frontier, [](const squad_digest::Row& row) {
    squad_digest::write(g_squad_confirmed, row);
  });
  std::fflush(g_squad_confirmed);
  if (ending) {
    g_squad_pending.discard_tail(); // never promote an unconfirmed tail
    g_squad_body = -1; // menu retraces can retain the VS counter; they are not match presentations
    g_squad_match_frame = 0;
    log("squad digest: %u late resims with the same state, %u beyond the kept window",
        g_squad_late_same, g_squad_late_unknown);
    log("squad digest: %u new bodies on a held match frame", g_squad_pending.held());
  }
}

void digest_state() {
  if (!g_state_digest) return;
  MuStatePod state{};
  read_digest_state(state);
  std::fprintf(g_state_digest, "%u,%08X,%08X", g_retraces, state.rng, state.scene);
  for (const auto& f : state.player) {
    const uint32_t* words = &f.present;
    for (unsigned index = 0; index < 12; ++index) std::fprintf(g_state_digest, ",%08X", words[index]);
  }
  std::fprintf(g_state_digest, ",%08X,%08X", state.scene_major, state.match_frame);
  std::fputc('\n', g_state_digest);
  std::fflush(g_state_digest);
  // Based on Squad Strike by Chris (x9x9x9x9x9), https://github.com/x9x9x9x9x9/squad-strike v1.0.0, used with the author's permission (11-03-2026)
  // A separate sidecar preserves the presented CSV schema for all existing tools.
  if (g_squad_presented_frontier && state.match_frame == g_squad_match_frame && state.match_frame) {
    std::fprintf(g_squad_presented_frontier, "%u,%u,%d,%d\n", g_retraces, state.match_frame,
                 g_squad_body, g_squad_frontier);
    std::fflush(g_squad_presented_frontier);
  }
}

}  // namespace host
