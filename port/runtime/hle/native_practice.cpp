#include "test_env.h"
// SPDX-License-Identifier: GPL-2.0-or-later
#include "native_practice.h"

#include "host_events.h"
#include "host_input.h"
#include "host_log.h"
#include "../abi/mu_host.h"
#include "practice_cpu.h"
#include "slippi_online.h"
#include "../gx/render_options.h"

#include <atomic>
#include <cstdlib>
#include <mutex>
#include <string>
#include <vector>

namespace slippi::native_practice {
namespace {

constexpr uint8_t kOnlineMajor = 8;
constexpr uint8_t kTrainingMajor = 0x1C;

std::mutex g_mutex;
Snapshot g_snapshot;
// After an online session: on the way back to Training (request_major asked for it).
bool g_returning = false;
uint32_t g_return_ticks = 0;
constexpr uint32_t kReturnTimeoutTicks = 600;   // ten seconds of frames
uint32_t g_return_wait_ticks = 0;   // since the return was asked for, whatever scene the game is in

NativeBridge g_bridge = nullptr;
std::atomic<uint32_t> g_unlocked{0xFFFFFFFFu};   // tick(): the card's unlocked characters, read in Training

uint8_t current_major() {
  int32_t a[2] = {};
  g_bridge(MU_PRACTICE_SCENE, a, 2);
  return (uint8_t)a[0];
}
uint8_t current_minor() {
  int32_t a[2] = {};
  g_bridge(MU_PRACTICE_SCENE, a, 2);
  return (uint8_t)a[1];
}
uint8_t online_mode() {
  int32_t a[1] = {};
  g_bridge(MU_PRACTICE_GET_ONLINE_MODE, a, 1);
  return (uint8_t)a[0];
}

bool is_training() { return current_major() == kTrainingMajor; }
bool is_online_scene() { return current_major() == kOnlineMajor; }
// Training and offline events can open the Practice tools.
bool is_offline_gameplay() {
  const uint8_t major = current_major();
  return (major == kTrainingMajor || major == 0x2B) && is_offline_gameplay_scene(major, current_minor());
}

// Returns whether the game is frozen. Pause: 1 freeze, 0 run, -1 leave as is.
bool frame_pause(int pause, bool step) {
  int32_t a[2] = {pause, step ? 1 : 0};
  g_bridge(MU_PRACTICE_FRAME_PAUSE, a, 2);
  return a[0] != 0;
}

void cpu_move(float dx, float dy) {
  int32_t a[2] = {(int32_t)(dx * 100.0f), (int32_t)(dy * 100.0f)};
  g_bridge(MU_PRACTICE_CPU_MOVE, a, 2);
}

// Frame advance (Practice > Tools): in an offline Training match, L+R+Z freezes the game and
// unfreezes it; while frozen Z steps one frame, and held Z keeps stepping (every fourth frame
// after a short wait). Anything else (leaving Training, an online session, the option off)
// lets the game run again.
void frame_advance_tick() {
  static bool frozen = false, combo_was = false, z_was = false;
  static uint32_t z_held = 0;
  // Tests (hidden VS matches): MELEE_TEST_FRAME_ADVANCE=1 turns the option on outside Training.
  static const bool test = host::test_env::getenv("MELEE_TEST_FRAME_ADVANCE") != nullptr;
  const bool allowed = ((practice_cpu::config().tools & MU_PC_TOOL_FRAME_ADVANCE) || test) && (is_training() || test) &&
                       (test ? is_offline_gameplay_scene(current_major(), current_minor()) : is_offline_gameplay()) && !g_returning &&
                       slippi::online::session_mode() < 0;
  if (!allowed) {
    if (test) {   // tests: say which condition holds frame advance off when L+R+Z is pressed
      host::PadState pads[4];
      host::input_last_pads(pads);
      static uint32_t told = 0;
      if ((pads[0].button & 0x0070u) == 0x0070u && told++ < 3)
        host::log("practice: frame advance held off: scene %02X/%02X returning %d playback %d session %d",
                  current_major(), current_minor(), (int)g_returning, 0,
                  slippi::online::session_mode());
    }
    if (frozen) { frame_pause(0, false); frozen = false; host::log("practice: frame advance off, the game runs"); }
    combo_was = z_was = false;
    return;
  }
  host::PadState pads[4];
  host::input_last_pads(pads);
  bool combo = false, z = false;
  for (const host::PadState& p : pads) {
    if ((p.button & 0x0070u) == 0x0070u) combo = true;           // L + R + Z
    else if ((p.button & 0x0010u) && !(p.button & 0x0060u)) z = true;
  }
  // Tests: MELEE_TEST_FRAME_ADVANCE=<freeze retrace>:<step retrace>,... presses the buttons itself.
  if (test) {
    static uint32_t freeze_at = 0; static std::vector<uint32_t> steps; static bool parsed = false;
    if (!parsed) {
      parsed = true;
      const std::string v = host::test_env::getenv("MELEE_TEST_FRAME_ADVANCE");
      freeze_at = (uint32_t)std::strtoul(v.c_str(), nullptr, 10);
      for (size_t at = v.find(':'); at != std::string::npos; at = v.find(',', at + 1))
        steps.push_back((uint32_t)std::strtoul(v.c_str() + at + 1, nullptr, 10));
    }
    const uint32_t now = host::retrace_count();
    if (now == freeze_at) combo = true;
    for (uint32_t s : steps) if (now == s) z = true;
  }
  if (combo && !combo_was) {
    frozen = !frozen;
    frame_pause(frozen ? 1 : 0, false);
    host::log("practice: frame advance %s", frozen ? "froze the game" : "let the game run");
  }
  combo_was = combo;
  if (frozen) {
    if (frame_pause(-1, false) == false) frame_pause(1, false);   // keep it frozen
    z_held = z ? z_held + 1 : 0;
    if (z && (!z_was || (z_held > 20 && z_held % 4 == 0))) frame_pause(1, true);
    // While frozen the D-pad places the CPU (a step on each press, then quickly while held).
    static uint32_t dpad_held = 0;
    uint16_t dpad = 0;
    for (const host::PadState& p : pads) dpad |= p.button & 0x000Fu;
    if (test && host::retrace_count() >= 2265 && host::retrace_count() <= 2285) dpad |= 0x2;   // tests: hold right
    dpad_held = dpad ? dpad_held + 1 : 0;
    if (dpad && (dpad_held == 1 || (dpad_held > 15 && dpad_held % 2 == 0))) {
      const float step = 2.0f;
      cpu_move((dpad & 0x2) ? step : (dpad & 0x1) ? -step : 0.0f, (dpad & 0x8) ? step : (dpad & 0x4) ? -step : 0.0f);
      frame_pause(1, true);   // one frame so the move shows (and the game settles the fighter there)
    }
  }
  z_was = z;
}

void request_major(uint8_t major) {
  int32_t a[1] = {major};
  g_bridge(MU_PRACTICE_REQUEST_MAJOR, a, 1);
}

void publish_snapshot() {
  Snapshot out;
  out.in_practice = is_training();
  out.scene_major = current_major();
  out.scene_minor = current_minor();
  out.unlocked = g_unlocked.load(std::memory_order_relaxed);
  out.returning = g_returning;
  const bool online_match = slippi::online::is_online_match() || is_online_scene();
  const bool session_active = slippi::online::session_mode() >= 0;
  out.tab_available = !g_returning && !online_match && !session_active && is_offline_gameplay();
  std::lock_guard<std::mutex> lock(g_mutex);
  g_snapshot = out;
}

}  // namespace

Snapshot snapshot() {
  std::lock_guard<std::mutex> lock(g_mutex);
  return g_snapshot;
}

void tick() {
  if (!g_bridge) return;
  frame_advance_tick();

  // Which characters the memory card has, once a second in Training (a game library without the
  // question leaves it unknown).
  {
    static int unlocked_ticks = 0;
    if (is_training() && ++unlocked_ticks >= 60) {
      unlocked_ticks = 0;
      int32_t a[1] = {0};
      if (g_bridge(MU_PRACTICE_UNLOCKED, a, 1) == 0) g_unlocked.store((uint32_t)a[0], std::memory_order_relaxed);
    }
  }

  // "After an online session ends, go back to Training mode" (Game tab, Online): when the session
  // ends with at least one match played (the other player left, Z held to leave, the connection
  // dropped) and the player is still on the online screens, Training's character select. Only once
  // the session is over, so nothing changes during a match or between a pair's games.
  {
    static bool played = false, session_was = false;
    static int session_mode_seen = -1;
    const bool session = slippi::online::connection_mode() >= 0;   // a drill between games ends nothing
    const bool match_running = slippi::online::is_online_match();
    const bool session_ended = session_was && !session;
    session_was = session;
    if (session) session_mode_seen = slippi::online::connection_mode();
    if (session && match_running) played = true;
    if (session_ended && played) {
      played = false;
      // The guest mode also covers local Ranked practice, which has no real
      // matchmaking session and must not inherit an earlier session's return.
      const bool allow_training = session_mode_seen != 0 && online_mode() != 0;
      if (allow_training && gx::RenderOptions::live_online_return_training() && !g_returning && is_online_scene()) {
        host::log("native practice: online session over; going to Training (setting on)");
        request_major(kTrainingMajor);
        g_returning = true;
        g_return_ticks = 0;
        g_return_wait_ticks = 0;
        host::log("native practice: returning to offline scene %02X", kTrainingMajor);
      }
    }
  }

  if (g_returning) {
    if (current_major() == kTrainingMajor) ++g_return_ticks;
    else g_return_ticks = 0;
    if (g_return_ticks >= 3) {
      g_returning = false;
      host::log("native practice: offline scene %02X restored", kTrainingMajor);
    }
    // The return is a request to the game, and the player can leave for somewhere else before it
    // lands (or it never lands). Time spent in Training itself is not counted.
    else if (slippi::online::is_online_match() ||
             (current_major() != kTrainingMajor && ++g_return_wait_ticks > kReturnTimeoutTicks)) {
      host::log("native practice: return to offline scene %02X given up (%s)", kTrainingMajor,
                slippi::online::is_online_match() ? "an online match started" : "timed out");
      g_returning = false;
    }
  }

  publish_snapshot();
}

void shutdown() {
  g_returning = false;
  if (g_bridge) publish_snapshot();
  g_bridge = nullptr;
}

void set_native_bridge(NativeBridge bridge) { g_bridge = bridge; }

}  // namespace slippi::native_practice
