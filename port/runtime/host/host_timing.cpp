// Host services: real time beside console time. Sleeps that are measured before they are trusted and
// the wait for the next tick, the console's clock, and the latency and lag test switches.
// SPDX-License-Identifier: GPL-2.0-or-later
#include "test_env.h"
#include "host_internal.h"
#include <windows.h>
#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <iterator>
#include <mutex>
#include <thread>

namespace host {

// The console clock when the game starts, in timebase ticks since 2000-01-01 (--time-base presets
// it, which is what keeps a test run repeatable). Dolphin presets the timebase from the RTC the
// same way. The console's clock holds local time, so this is the local wall-clock reading taken as
// if it were UTC: a stage that shows the time of day, or a save's date, reads it from here.
uint64_t console_epoch_ticks() {
  static const uint64_t value = [] {
    if (options.time_base) return options.time_base;
    const std::time_t now = std::time(nullptr);
    std::tm local{};
    localtime_s(&local, &now);
    const long long local_secs = _mkgmtime64(&local);
    const long long GC_EPOCH = 946684800ll;
    return (uint64_t)(local_secs > GC_EPOCH ? local_secs - GC_EPOCH : 0) * TB_HZ;
  }();
  return value;
}
bool latency_trace_enabled() {
  static const bool enabled = [] { const char* v = host::test_env::getenv("MELEE_TRACE_LATENCY"); return v && *v && *v != '0'; }();
  return enabled;
}
int lagtest_flash_mode() {
  static const int mode = [] {
    const char* v = std::getenv("MELEE_LAGTEST_FLASH");
    const int m = !v ? 0 : !std::strcmp(v, "report") ? 1 : !std::strcmp(v, "tick") ? 2 : 0;
    if (m) log("lag test ledger: the picture turns white on X and black on A %s", m == 1 ? "when the adapter's report arrives (past the game)" : "on the frame of the tick that read it");
    return m;
  }();
  return mode;
}
static std::atomic<int> g_lagtest_fill{-1};
static std::atomic<double> g_lagtest_since{0.0};
void lagtest_flash_report(int fill) {
  if (g_lagtest_fill.load(std::memory_order_relaxed) == fill) return;
  g_lagtest_since.store(now_seconds(), std::memory_order_relaxed);
  g_lagtest_fill.store(fill, std::memory_order_release);
}
int lagtest_flash_report_fill(double* since) {
  const int fill = g_lagtest_fill.load(std::memory_order_acquire);
  if (since) *since = g_lagtest_since.load(std::memory_order_relaxed);
  return fill;
}

// ---- sleeps that can be trusted ----
// A report: the game ran at a steady 48 Hz, every frame 20 to 23 ms long, with almost none of that
// time spent on game work. 48 Hz is three frames per four ticks of Windows' default 15.6 ms timer:
// on that system the frame wait's short sleeps were ending on the coarse tick instead of on time
// (a power saving state can do this to a process whatever resolution it asked for). The frame wait
// has a short sleep before each 5 ms audio step, and one that overshoots past the frame's end makes
// the whole frame late.
// So sleeping is trusted only as far as it is measured: a helper thread times a 1 ms sleep four
// times a second, with the same call the frame wait uses, and publishes how late it wakes. The
// frame wait sleeps only when there is room for that lateness and spins the rest. On a healthy
// system the lateness is a few hundred microseconds and nothing changes.
// MELEE_TEST_COARSE_SLEEP=1 makes every such sleep end on the next 15.625 ms boundary, to stand in
// for such a system; =2 does the same with the measurement ignored, which is the old behaviour.
static std::atomic<double> g_sleep_slack{0.0};   // seconds a timed sleep wakes late by, as last measured
static int coarse_sleep_test() {
  static const int mode = [] { const char* v = host::test_env::getenv("MELEE_TEST_COARSE_SLEEP"); return v ? std::atoi(v) : 0; }();
  return mode;
}
// One timed sleep of about `seconds`: the high resolution timer, or a millisecond sleep before
// Windows 1803. False when there is no timer and the time is too short to hand to Sleep.
static bool timed_sleep(HANDLE timer, double seconds) {
  if (coarse_sleep_test()) {
    const double tick = 0.015625;
    const double until = std::ceil((now_seconds() + seconds) / tick) * tick;
    for (double left = until - now_seconds(); left > 0.0; left = until - now_seconds()) {
      LARGE_INTEGER due; due.QuadPart = -(LONGLONG)(std::max(left - 0.0004, 0.0001) * 1e7);
      if (left > 0.0008 && timer && SetWaitableTimer(timer, &due, 0, nullptr, nullptr, FALSE)) WaitForSingleObject(timer, INFINITE);
      else YieldProcessor();
    }
    return true;
  }
  LARGE_INTEGER due; due.QuadPart = -(LONGLONG)(seconds * 1e7);
  if (timer && SetWaitableTimer(timer, &due, 0, nullptr, nullptr, FALSE)) { WaitForSingleObject(timer, INFINITE); return true; }
  if (seconds > 0.0016) { Sleep(1); return true; }
  return false;
}
static void sleep_probe_start() {
  static std::once_flag once;
  std::call_once(once, [] {
    std::thread([] {
      SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_HIGHEST);   // measured as the simulation thread sleeps
      const HANDLE timer = CreateWaitableTimerExW(nullptr, nullptr, 0x2 /* CREATE_WAITABLE_TIMER_HIGH_RESOLUTION */, TIMER_ALL_ACCESS);
      double late[8] = {};
      bool coarse = false;
      for (unsigned n = 0;; ++n) {
        const double before = now_seconds();
        timed_sleep(timer, 0.001);
        late[n % 8] = std::max(0.0, now_seconds() - before - 0.001);
        // The median of the last eight: one sleep cut into by another program is not the system's timer.
        double sorted[8]; std::copy(std::begin(late), std::end(late), sorted); std::sort(std::begin(sorted), std::end(sorted));
        const double typical = n < 7 ? sorted[7] : sorted[4];
        g_sleep_slack.store(typical > 0.0007 ? typical : 0.0, std::memory_order_relaxed);
        const bool now_coarse = typical > 0.002;
        if (now_coarse != coarse && n >= 7) {
          coarse = now_coarse;
          if (coarse) log("timing: sleeps on this system wake %.1f ms late (a power saving state does this); the frame wait spins instead of sleeping so the game keeps 60 Hz", typical * 1000.0);
          else log("timing: sleeps wake on time again; the frame wait sleeps as usual");
        }
        Sleep(250);
      }
    }).detach();
  });
}
static std::atomic<double> g_game_rate{0.0};
void set_game_rate(double hz) { g_game_rate.store(hz, std::memory_order_relaxed); }
double game_rate() { return g_game_rate.load(std::memory_order_relaxed); }
double sleep_slack() {
  sleep_probe_start();
  return coarse_sleep_test() == 2 ? 0.0 : g_sleep_slack.load(std::memory_order_relaxed);
}

// Every input waits for the next tick, so the tick wakes on time rather than on the millisecond
// sleep granularity (0.7 ms late on average, 1.2 ms at p95): a high resolution timer to just
// before the deadline, then a short spin. Without the high resolution timer (Windows before 1803)
// a millisecond sleep stands in for it. The sleep is as long as the measured lateness leaves room
// for (sleep_slack): on a system whose sleeps overshoot, the wait spins instead.
void wait_for_tick(std::chrono::steady_clock::time_point deadline) {
  static const HANDLE timer = CreateWaitableTimerExW(nullptr, nullptr, 0x2 /* CREATE_WAITABLE_TIMER_HIGH_RESOLUTION */, TIMER_ALL_ACCESS);
  for (;;) {
    const double remaining = std::chrono::duration<double>(deadline - std::chrono::steady_clock::now()).count();
    if (remaining <= 0.0) return;
    const double slack = sleep_slack();
    if (remaining > 0.0006 + slack) {
      if (!timed_sleep(timer, remaining - 0.0004 - slack)) YieldProcessor();
    } else {
      YieldProcessor();
    }
  }
}

}  // namespace host
