// Native console timing, frame pacing, and host diagnostics.
// SPDX-License-Identifier: GPL-2.0-or-later
#include "host_state_observers.h"
#include "host_diagnostics.h"
#include "test_env.h"
#include "host_internal.h"
#include "sim_work.h"
#include "audio.h"
#include <windows.h>
#include "gx_core.h"
#include "authored_pose.h"
#include "window.h"
#include "slippi_host.h"
#include "jukebox.h"
#include "slippi_online.h"
#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <functional>
#include <string>
#include <thread>
#include <vector>

namespace host {

Options options;
uint8_t* ram = nullptr;
uint32_t ram_size = ppc::RAM_SIZE;
uint8_t* aram = nullptr;

uint32_t g_retraces = 0;
static std::atomic<uint32_t> g_profiler_frame{0};
static std::vector<uint32_t> g_slow_sim_frames;
static double g_next_slow_sim_log = 0.0;
static uint64_t g_slow_sim_logs_suppressed = 0;
static std::atomic<bool> g_exit{false};
std::atomic<int> g_exit_code{0};
std::chrono::steady_clock::time_point g_next_frame;

bool exit_requested() { return g_exit; }
// A normal completion can arrive while a requested shutdown is already underway.
void request_exit(int code) {
  if (code) g_exit_code.store(code);
  g_exit.store(true);
}
int exit_code() { return g_exit_code.load(); }
uint32_t retrace_count() { return g_retraces; }
uint32_t profiler_frame_id() { return g_profiler_frame.load(std::memory_order_relaxed); }
const std::vector<uint32_t>& slow_sim_frames() { return g_slow_sim_frames; }
// Virtual time advances in the game's native poll and retrace callbacks.
static uint64_t g_console_ticks = 0;
static uint64_t g_next_retrace_tb = TB_PER_FRAME;
static bool g_in_retrace = false;
void (*native_retrace)() = nullptr;
void (*native_state_snapshot)(MuStatePod*) = nullptr;
float (*native_draw_aspect)() = nullptr;
bool retrace_due() { return g_console_ticks >= g_next_retrace_tb && !g_in_retrace; }
uint64_t next_retrace_tb() { return g_next_retrace_tb; }
uint64_t console_time() { return g_console_ticks; }
void advance_time(uint64_t ticks) { g_console_ticks += ticks; }
static void advance_frame() {
  if (g_console_ticks < g_next_retrace_tb) g_console_ticks = g_next_retrace_tb;   // idle: jump to the boundary
  g_next_retrace_tb += TB_PER_FRAME;
}

std::function<void()> capture_native_boot_clock() {
  const auto tb = g_console_ticks, next = g_next_retrace_tb;
  const auto retraces = g_retraces;
  return [=] {
    g_console_ticks = tb; g_next_retrace_tb = next; g_retraces = retraces;
    g_profiler_frame.store(retraces);
    g_next_frame = std::chrono::steady_clock::now();
    g_in_retrace = false;
  };
}
bool g_has_window = false;

static double g_frame_time = 0.0;
static double g_emulation_speed = 1.0;
void set_emulation_speed(double speed) {
  g_emulation_speed = speed < 0.5 ? 0.5 : speed > 2.0 ? 2.0 : speed;
  // The game makes its sound at this speed too (Slippi's time sync nudges it by up to 1% online):
  // the output follows it directly, since its own drift correction is capped far below that.
  audio_set_speed(g_emulation_speed);
}
double emulation_speed() { return g_emulation_speed; }
double now_seconds() { return std::chrono::duration<double>(std::chrono::steady_clock::now().time_since_epoch()).count(); }
double frame_time() { return g_frame_time; }
static TickTiming g_tick_timing;
TickTiming& tick_timing() { return g_tick_timing; }

// Simulation-thread cost accounting: HLE entry points add their time to a slot; at the next
// retrace the frame's wall time (including in-frame waits) is logged when it exceeds 20 ms, with the
// slots that explain it, so a hitch is attributed instead of guessed.
// Seconds per time stamp counter tick, measured against the performance counter over 20 ms at startup.
const double tsc_seconds = [] {
  LARGE_INTEGER freq, q0, q1; QueryPerformanceFrequency(&freq);
  QueryPerformanceCounter(&q0); const uint64_t t0 = __rdtsc();
  Sleep(20);
  QueryPerformanceCounter(&q1); const uint64_t t1 = __rdtsc();
  return t1 > t0 ? (double)(q1.QuadPart - q0.QuadPart) / (double)freq.QuadPart / (double)(t1 - t0) : 0.0;
}();
static double g_sim_costs[SIM_COST_COUNT];
static double g_sim_costs_window[SIM_COST_COUNT];   // accumulated over the 60-frame log interval
static double g_sim_ms_window = 0, g_sim_ms_worst = 0;
static ULONG64 g_slow_frame_cycles = 0;   // this thread's cycle count at the start of the frame, for the slow-frame line
static const char* const g_sim_cost_names[SIM_COST_COUNT] = {"disc", "ax", "jukebox", "exi", "texsnap", "queue", "observe", "record", "gxdecode", "input", "wait", "late"};   // record includes texsnap and observe; gxdecode includes record and queue
static double g_sim_frame_start = 0.0, g_last_sim_ms = 0.0, g_last_sim_work_ms = 0.0;
static FILE* g_sim_times = nullptr;
static bool g_last_sim_late = false;   // the most recent frame missed its place on the 60 Hz schedule
#ifndef NUCLEUS_PUBLIC_BUILD
static uint64_t g_paced_frames = 0, g_late_frames = 0;   // for the "pacer:" line at quit

static double test_pace_scale() {
  if (!test_env::automated) return 1.0;
  static const double scale = [] {
    const char* value = test_env::automated_getenv("MELEE_TEST_TIME_SCALE");
    if (!value || !test_env::agent_copy()) return 1.0;
    char* end = nullptr;
    const double k = std::strtod(value, &end);
    return *end == '\0' && k > 1.0 && k <= 16.0 ? k : 1.0;
  }();
  return scale;
}
#endif

static double frame_period_us(double fraction = 1.0) {
  double period = fraction * 16667.0 / g_emulation_speed;
#ifndef NUCLEUS_PUBLIC_BUILD
  period /= test_pace_scale();
#endif
  return period;
}
static ULONG64 g_sim_frame_start_cycles = 0;   // this thread's cycle count at g_sim_frame_start (MELEE_SIM_TIMES)
void sim_cost_add(int slot, double seconds) { if (slot >= 0 && slot < SIM_COST_COUNT) { g_sim_costs[slot] += seconds; g_sim_costs_window[slot] += seconds; } }
// "sim: 3.1 ms/frame (worst 12.4) | observe 0.9 texsnap 0.4" for the periodic frame log.
static std::string sim_cost_line(uint32_t frames) {
  char buf[320];
  size_t n = (size_t)std::snprintf(buf, sizeof buf, "sim: %.1f ms/frame (worst %.1f)",
                                  g_sim_ms_window / std::max(1u, frames), g_sim_ms_worst);
  bool first = true;
  for (int i = 0; i < SIM_COST_COUNT; ++i) {
    double ms = g_sim_costs_window[i] * 1000.0 / std::max(1u, frames);
    if (ms < 0.05) continue;
    n += (size_t)std::snprintf(buf + n, sizeof buf - n, "%s %s %.2f", first ? " |" : "", g_sim_cost_names[i], ms);
    first = false;
  }
  std::memset(g_sim_costs_window, 0, sizeof g_sim_costs_window);
  g_sim_ms_window = 0; g_sim_ms_worst = 0;
  return buf;
}
double last_sim_frame_ms() { return g_last_sim_ms; }
void report_sim_work() {
  static std::atomic<bool> reported{false};
  if (reported.exchange(true)) return;
  if (g_sim_times) std::fflush(g_sim_times);
  const auto& t = perf::sim_timer;
  log("perf: sim work mean %.2f ms p99 %.2f ms max %.2f ms over %llu frames (excluding pacing waits); game step mean %.2f p99 %.2f, gxdecode mean %.2f, submit mean %.2f, input mean %.2f; waits mean %.2f ms; resim frames %llu",
      t.work.mean(), t.work.p99(), t.work.maximum, (unsigned long long)t.work.count,
      t.step.mean(), t.step.p99(), t.mean(perf::Stage::Decode), t.mean(perf::Stage::Submit),
      t.mean(perf::Stage::Input), t.mean(perf::Stage::Wait), (unsigned long long)t.resim_frames);
#ifndef NUCLEUS_PUBLIC_BUILD
  if (g_paced_frames)
    log("pacer: %llu of %llu paced frames ended after their deadline (time scale %g)",
        (unsigned long long)g_late_frames, (unsigned long long)g_paced_frames, test_pace_scale());
#endif
  log("%s", cpu_power_line("at the end").c_str());
  if (g_slow_sim_logs_suppressed)
    log("sim: %llu slow frames suppressed after the last report", (unsigned long long)g_slow_sim_logs_suppressed);
}
double last_sim_frame_work_ms() { return g_last_sim_work_ms; }
bool last_sim_frame_late() { return g_last_sim_late; }

bool wait_until_console_time(uint64_t tb) {
  if (options.fast || tb >= g_next_retrace_tb || g_next_retrace_tb - tb > TB_PER_FRAME) return false;
  perf::Scope wait_cost(perf::Stage::Wait);
  // Position of `tb` inside the frame, as a fraction, mapped onto the frame's real-time period.
  const double into_frame = 1.0 - (double)(g_next_retrace_tb - tb) / (double)TB_PER_FRAME;
  const auto deadline = g_next_frame + std::chrono::microseconds((long long)frame_period_us(into_frame));
  const auto before = std::chrono::steady_clock::now();
  if (deadline > before) {
    wait_for_tick(deadline);
    const auto after = std::chrono::steady_clock::now();
    sim_cost_add(SIM_WAIT, std::chrono::duration<double>(after - before).count());
    sim_cost_add(SIM_LATE, std::chrono::duration<double>(after - deadline).count());
  }
  if (g_console_ticks < tb) g_console_ticks = tb;
  return true;
}

void retrace() {
  if (!perf::active) perf::active = &perf::sim_timer;
  struct Guard { Guard() { g_in_retrace = true; } ~Guard() { g_in_retrace = false; } } guard;
  // Tests: MELEE_TEST_GAME_LOAD_MS=<ms> adds that much work to every game frame, offline too: a PC whose
  // CPU cannot step the game at 60 Hz (the pacing hold in threaded_backend.cpp).
  static const double test_load_ms = [] { const char* v = host::test_env::getenv("MELEE_TEST_GAME_LOAD_MS"); return v ? std::atof(v) : 0.0; }();
  if (test_load_ms > 0.0)
    for (const double until = now_seconds() + test_load_ms / 1000.0; now_seconds() < until;) {}
  ++g_retraces;
  // Work sampled since the prior retrace belongs to the prior frame id. Publish
  // the new id only after that interval is complete so a slow-frame report can
  // select the samples that actually occurred inside it.
  const uint32_t completed_frame = g_retraces - 1;
  g_profiler_frame.store(g_retraces, std::memory_order_relaxed);
  {
    double now = now_seconds();
    const auto work_frame = perf::active->finish();
    if (g_sim_frame_start > 0.0) {
      g_last_sim_ms = (now - g_sim_frame_start) * 1000.0;
      g_last_sim_work_ms = g_last_sim_ms - g_sim_costs[SIM_WAIT] * 1000.0;
      g_sim_ms_window += g_last_sim_ms;
      if (g_last_sim_ms > g_sim_ms_worst) g_sim_ms_worst = g_last_sim_ms;
      const bool slow = g_last_sim_ms > 20.0;
      if (slow) g_slow_sim_frames.push_back(completed_frame);
      if (slow && now < g_next_slow_sim_log) ++g_slow_sim_logs_suppressed;
      if (slow && now >= g_next_slow_sim_log) {
        g_next_slow_sim_log = now + 1.0;
        char detail[256] = ""; size_t n = 0;
        for (int i = 0; i < SIM_COST_COUNT; ++i) if (g_sim_costs[i] * 1000.0 >= 0.5) n += (size_t)std::snprintf(detail + n, sizeof detail - n, " %s %.1f", g_sim_cost_names[i], g_sim_costs[i] * 1000.0);
        // How long this thread actually ran during the frame: far below the frame's length means it
        // was waiting or pushed aside, close to it means the work itself was slow.
        ULONG64 cycles = 0; QueryThreadCycleTime(GetCurrentThread(), &cycles);
        const double ran_ms = g_slow_frame_cycles ? (double)(cycles - g_slow_frame_cycles) * tsc_seconds * 1000.0 : 0.0;
        log("sim frame %u took %.1f ms, thread ran %.1f ms (ms:%s%s); exclusive decode %.3f submit %.3f step %.3f wait %.3f; %llu slow frames suppressed",
            g_retraces, g_last_sim_ms, ran_ms, detail, n ? "" : " guest code",
            work_frame.get(perf::Stage::Decode), work_frame.get(perf::Stage::Submit),
            work_frame.get(perf::Stage::Step), work_frame.get(perf::Stage::Wait),
            (unsigned long long)g_slow_sim_logs_suppressed);
        g_slow_sim_logs_suppressed = 0;
        // This is end-of-frame context rather than attribution. With --profile, the sampling
        // report below also names routines sampled during this exact slow frame.
      }
      // MELEE_SIM_TIMES=<csv>: every simulation interval's wall time and its cost slots, for
      // percentile comparisons between the engines (the log above only names frames over 20 ms).
      static FILE* sim_times = [] {
        const char* path = host::test_env::getenv("MELEE_SIM_TIMES");
          FILE* f = path && *path ? std::fopen(path, "w") : nullptr;
        if (f) {
          std::setvbuf(f, nullptr, _IOFBF, 1 << 20);
          std::fputs("retrace,scene_major,scene_minor,match_frame,sim_ms,cpu_ms", f);
          for (int i = 0; i < SIM_COST_COUNT; ++i) std::fprintf(f, ",%s", g_sim_cost_names[i]);
          std::fputs(",work_ms,step_ms,decode_excl_ms,submit_ms,wait_excl_ms\n", f);
        }
        g_sim_times = f;
        return f;
      }();
      if (sim_times) {
        uint32_t major = 0, minor = 0, match_frame = 0;
        current_scene(&major, &minor, &match_frame);
        // Cycles this thread actually ran during the frame (waits and preemption by other processes
        // excluded): separates the frame's own cost from contention.
        ULONG64 cycles = 0; QueryThreadCycleTime(GetCurrentThread(), &cycles);
        const double cpu_ms = g_sim_frame_start_cycles ? (double)(cycles - g_sim_frame_start_cycles) * tsc_seconds * 1000.0 : 0.0;
        std::fprintf(sim_times, "%u,%u,%u,%u,%.3f,%.3f", completed_frame, major, minor, match_frame, g_last_sim_ms, cpu_ms);
        for (int i = 0; i < SIM_COST_COUNT; ++i) std::fprintf(sim_times, ",%.3f", g_sim_costs[i] * 1000.0);
        std::fprintf(sim_times, ",%.3f,%.3f,%.3f,%.3f,%.3f\n", work_frame.work_ms(), work_frame.get(perf::Stage::Step),
                     work_frame.get(perf::Stage::Decode), work_frame.get(perf::Stage::Submit), work_frame.get(perf::Stage::Wait));
        if (g_retraces % 600 == 0) std::fflush(sim_times);
      }
    }
    std::memset(g_sim_costs, 0, sizeof g_sim_costs);
  }
  slippi::poll_options();
  {
    // Gameplay for the audio output's Auto mode: a match whose frame counter moves, past its first
    // second (the match start itself can hitch).
    static uint32_t last_match_frame = 0;
    uint32_t major = 0, minor = 0, match_frame = 0;
    current_scene(&major, &minor, &match_frame);
    audio_set_gameplay(match_frame != last_match_frame && match_frame > 60);
    last_match_frame = match_frame;
  }
  advance_frame();
  if (g_has_window) window_pump();
  if (!options.fast) {
    g_next_frame += std::chrono::microseconds((long long)frame_period_us());
    auto now = std::chrono::steady_clock::now();
    g_last_sim_late = !(g_next_frame > now);   // no time left to wait: the frame finished after its deadline
#ifndef NUCLEUS_PUBLIC_BUILD
    if (test_pace_scale() > 1.0) {
      ++g_paced_frames;
      if (g_last_sim_late) ++g_late_frames;
    }
#endif
    if (g_next_frame > now) wait_for_tick(g_next_frame);
    else if (now - g_next_frame > std::chrono::milliseconds(34)) g_next_frame = now;   // after a stall, resume at 60 Hz instead of sprinting to catch up (audio would crackle)
    g_frame_time = std::chrono::duration<double>(g_next_frame.time_since_epoch()).count();
  } else {
    g_frame_time = now_seconds();
  }
  perf::active->begin();
  g_sim_frame_start = now_seconds();
  QueryThreadCycleTime(GetCurrentThread(), &g_slow_frame_cycles);
  static const bool sim_times_wanted = [] { const char* v = host::test_env::getenv("MELEE_SIM_TIMES"); return v && *v; }();
  if (sim_times_wanted) QueryThreadCycleTime(GetCurrentThread(), &g_sim_frame_start_cycles);
  // The latency probe's newest press is carried on (tick_timing.h); without the trace it stays 0.
  g_tick_timing.target = g_frame_time; g_tick_timing.wake = g_sim_frame_start;
  g_tick_timing.pad = 0; g_tick_timing.pad_age = -1;
  if (native_retrace) native_retrace();
  digest_state();
  test_peek_and_dump();
  check_automatic_exit();
  if (g_retraces % 60 == 0 || (options.frames && g_retraces >= options.frames)) {
    uint64_t commands, draws, vertices; uint32_t copies;
    gx_stats(&commands, &draws, &vertices, &copies);
    log("[frame %u] gx: %llu cmds %llu draws %llu verts %u efb-copies | disc: %llu reads %.1f MB | %s",
        g_retraces, commands, draws, vertices, copies, g_disc_reads.load(std::memory_order_relaxed),
        g_disc_bytes.load(std::memory_order_relaxed) / 1048576.0, sim_cost_line(60).c_str());
    if (draws) {
      uint64_t dl_draws = 0, dl_vertices = 0;
      gx::display_list_stats(&dl_draws, &dl_vertices);
      log("[frame %u] gx sources: display lists %llu draws %llu verts, immediate %llu draws %llu verts",
          g_retraces, dl_draws, dl_vertices, draws - dl_draws, vertices - dl_vertices);
    }
    // Same-thread, fixed-frame reading of authored coverage: comparable between the two engines.
    if (const auto& a = gx::authored_stats(); a.posed_draws)
      log("[frame %u] authored coverage: posed draws %u (envelope %u), skinned draws %u",
          g_retraces, (unsigned)a.posed_draws, (unsigned)a.posed_draws_envelope, (unsigned)a.skinned_draws);
    if (gx::native_draw_audit_enabled()) {
      const auto audit = gx::native_draw_audit_stats();
      log("native PObj scope audit: %llu submitted, %llu streamed, %llu matched, %llu mismatched, %llu sequence errors, %llu scope errors, %llu/%llu scopes, %llu scoped / %llu unscoped draws, depth %llu, %llu pending, %llu open",
          (unsigned long long)audit.submitted_events, (unsigned long long)audit.streamed_events,
          (unsigned long long)audit.matched_events, (unsigned long long)audit.mismatched_events,
          (unsigned long long)audit.sequence_errors, (unsigned long long)audit.invalid_scope_events,
          (unsigned long long)audit.scopes_ended, (unsigned long long)audit.scopes_started,
          (unsigned long long)audit.scoped_draws, (unsigned long long)audit.unscoped_draws,
          (unsigned long long)audit.max_scope_depth, (unsigned long long)audit.pending_events,
          (unsigned long long)audit.open_scopes);
    }
  }
  // MELEE_TEST_RESIZE_AT=<retrace>:<w>x<h> (tests): the window changes size at that retrace, the
  // way a maximized or fullscreen window does shortly after start.
  static const struct ResizeAt {
    uint32_t at = 0; int w = 0, h = 0;
    ResizeAt() { if (const char* v = host::test_env::getenv("MELEE_TEST_RESIZE_AT")) std::sscanf(v, "%u:%dx%d", &at, &w, &h); }
  } resize_at;
  if (resize_at.at && g_retraces == resize_at.at) window_set_client_size(resize_at.w, resize_at.h);
  // MELEE_TEST_RESIZE_EVERY=<retraces>:<w1>x<h1>,<w2>x<h2> (tests): the window switches between the
  // two sizes over and over, a stress run for what a resize does to the renderer.
  static const struct ResizeEvery {
    uint32_t every = 0; int w1 = 0, h1 = 0, w2 = 0, h2 = 0;
    ResizeEvery() { if (const char* v = host::test_env::getenv("MELEE_TEST_RESIZE_EVERY")) std::sscanf(v, "%u:%dx%d,%dx%d", &every, &w1, &h1, &w2, &h2); }
  } resize_every;
  if (resize_every.every && g_retraces > 0 && g_retraces % resize_every.every == 0) {
    const bool second = (g_retraces / resize_every.every) % 2 == 1;
    window_set_client_size(second ? resize_every.w2 : resize_every.w1, second ? resize_every.h2 : resize_every.h1);
  }
  if (options.frames && g_retraces >= options.frames) request_exit(0);
  {
    // MELEE_TEST_CLOSE_STUCK=<retrace> (tests only): the window is closed at that retrace and the game
    // thread then hangs, as a stuck game does; the process must still end (request_user_exit).
    static const uint32_t close_stuck = [] {
      const char* v = test_env::getenv("MELEE_TEST_CLOSE_STUCK");
      return v ? (uint32_t)std::strtoul(v, nullptr, 10) : 0u;
    }();
    if (close_stuck && g_retraces >= close_stuck) {
      log("test: closing the window at retrace %u, then the game thread hangs", g_retraces);
      request_user_exit();
      for (;;) std::this_thread::sleep_for(std::chrono::milliseconds(100));
    }
  }
  log_stack_peak(false);
  test_stack_depth(false);
  if (g_exit) {
    test_stack_depth(true);
    log_stack_peak(true);
    log("exit requested after %u retraces", g_retraces);
    std::fflush(stdout);
    throw ExitRequested{g_exit_code.load()};
  }
}

}  // namespace host

namespace host {

// ---------------- GX glue ----------------
void gx_write(uint32_t value, int bytes) { gx::write_fifo(value, bytes); }
void gx_frame_present(uint32_t) {}
void gx_stats(uint64_t* commands, uint64_t* draws, uint64_t* vertices, uint32_t* efb_copies) {
  gx::stats(commands, draws, vertices, efb_copies);
}

}  // namespace host
