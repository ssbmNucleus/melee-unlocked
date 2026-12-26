// Render thread: owns the window and the D3D12 backend, consumes simulation frames from a bounded
// queue, and presents on its own timeline. With a sub-frame mode enabled it renders new frames
// between 60 Hz simulation frames from re-posed geometry (see subframe.h); the simulation is never
// touched. The bounded source queue can back-pressure simulation when rendering is slow.
// SPDX-License-Identifier: GPL-2.0-or-later
#include "threaded_backend.h"
#include "frame_queue.h"
#include "gx_backend.h"
#include "gx_vulkan.h"
#include "render_options.h"
#include "host_exit.h"
#include "host_input.h"
#include "host_log.h"
#include "host_sim_cost.h"
#include "host_timing.h"
#include "tick_timing.h"
#include <atomic>
#include <exception>
#include <functional>
#include "rollback_perf.h"
#include "subframe.h"
#include "authored_pose.h"
#include "window.h"
#include "test_env.h"
#include "gx_core.h"
#include "vrr_detect.h"
#include "replay_control.h"
#include "replay_record.h"
#include <algorithm>
#include <numeric>
#include <vector>
#include <chrono>
#include <string>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <future>
#include <cmath>
#include <thread>
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
namespace gx {
namespace {

constexpr double SIM_PERIOD = 1.0 / 60.0;

class ThreadedBackend final : public Backend {
  FrameQueue queue;
  std::thread worker;
  RenderOptions options_;
  std::mutex reset_mutex_;
  std::shared_ptr<std::promise<void>> reset_;
  std::atomic<bool> reset_pending_{false};
  std::atomic<bool> reset_supported_{false};

  void record_replay(Backend& renderer, const ReplayRecording& recording) {
    std::vector<size_t> order(recording.samples.size());
    std::iota(order.begin(), order.end(), size_t{0});
    std::stable_sort(order.begin(), order.end(), [&](size_t a, size_t b) {
      const auto& lhs = recording.samples[a];
      const auto& rhs = recording.samples[b];
      return lhs.frame == rhs.frame ? lhs.phase < rhs.phase : lhs.frame < rhs.frame;
    });
    SubFrameSolver solver;
    std::vector<DrawMatrices> overrides;
    std::vector<uint8_t> rgb;
    std::optional<ReplayImageWriter> writer;
    Frame frame, previous;
    size_t next = 0;
    while (!queue.drained()) {
      host::window_pump();
      if (!queue.pop(frame)) continue;
      const int32_t current = frame.source_replay_frame;
      if (current > recording.samples[order[next]].frame)
        throw std::runtime_error("Replay skipped a requested recording frame");
      double shown = -1;
      size_t shown_at = 0;
      if (current == recording.samples[order[next]].frame) {
        if (!writer) writer.emplace(recording);
        const bool paired = previous.source_replay_frame == current - 1 && !frame.hard_cut;
        bool solver_ready = false;
        do {
          const size_t index = order[next++];
          const double phase = paired ? recording.samples[index].phase : 1.0;
          if (phase == shown) {
            writer->hold(index, shown_at);
          } else {
            const DrawMatrices* matrices = nullptr;
            if (phase < 1.0) {
              if (!solver_ready) { solver.set_frames(&previous, &frame); solver_ready = true; }
              solver.build(phase, true, overrides, true);
              matrices = overrides.data();
            }
            if (!renderer.record_frame(frame, matrices, rgb))
              throw std::runtime_error("This backend cannot record replay video");
            writer->write(index, {current, phase}, rgb);
            shown = phase;
            shown_at = index;
          }
          if (next == order.size()) {
            writer->finish();
            host::log("replay: recorded %zu images through frame %d", next, current);
            host::request_exit(0);
            return;
          }
        } while (recording.samples[order[next]].frame == current);
      }
      // Establish the exact EFB copies for the next game tick, even for a frame
      // the schedule did not sample or sampled only at fractional phases.
      if (shown != 1.0) {
        renderer.set_skip_present(true);
        renderer.submit_frame(frame);
        renderer.set_skip_present(false);
      }
      queue.recycle(std::move(previous));
      previous = std::move(frame);
    }
  }

  // Runs on the render thread.
  void present_loop(Backend* renderer) {
    static const bool diag_logged = [] {
      if (subframe_menu_hold_diag_enabled())
        host::log("subframe: MELEE_SUBFRAME_DIAG 64 on (menu draws hold their current frame, the behaviour before build 47)");
      return true;
    }();
    (void)diag_logged;
    SubFrameSolver solver;
    std::vector<DrawMatrices> overrides;
    Frame frames[2];             // ring: previous and current simulation frames
    int cur = -1;                // index of the current frame in `frames`, -1 until the first arrives
    bool have_prev = false;
    uint64_t rendered_sequence = 0, submitted = 0, presented = 0, burst_logged = 0;
    bool subframes = options_.subframe != SubFrameMode::Off;
    bool authored = options_.subframe == SubFrameMode::Authored || options_.subframe == SubFrameMode::AuthoredInterpolate;
    bool interpolate = options_.subframe == SubFrameMode::Interpolate || options_.subframe == SubFrameMode::AuthoredInterpolate;
    double cap_period = options_.fps_cap > 0 ? 1.0 / options_.fps_cap : 0.0;
    double refresh_check = 0;
    double last_refresh = 60.0;
    int probe_state = 0;          // the variable refresh check below: 0 not run, 1 running, 2 done
    double probe_until = 0;
    double probe_refresh = 0;
    int previous_vrr = -1;
    bool stats_were_readable = false;
    double render_budget = 0.004;
    // "Frame cap off" presents as fast as this thread can go: the game never lowers the frame rate the
    // player chose on its own (owner, 11-10). It was held at twice the display's refresh since an earlier
    // release, so "unlocked" showed 120 on a 60 Hz screen (a report, 11-10).
    struct Trace {
      FILE* file = nullptr;
      explicit Trace(const std::string& path) {
        if (!path.empty()) {
          file = std::fopen(path.c_str(), "w");
          if (!file) throw std::runtime_error("cannot open frame timing CSV");
          std::setvbuf(file, nullptr, _IOFBF, 1024 * 1024);
          std::fputs("presentation,simulation,phase,source_age_ms,interval_ms,solver_ms,submit_ms,present_wait_ms,authored_draws,paired_draws,sim_ms,draws,missing,hud,state,geometry,projection,state_register,skinned,posed,posed_skinned,source_retrace,source_scene_major,source_scene_minor,source_match_frame,source_replay_frame\n", file);
        }
      }
      ~Trace() { if (file) std::fclose(file); }
    } trace(options_.frame_times);
    host::rollback::PresentObserver rollback_present;
    double last_submission = 0; uint64_t drained = 0, discontinuities = 0;
    uint64_t backlog_shown = 0, stale_counted = 0;   // backlog frames presented because the screen stood a period (the drain below)
    double next_present = host::now_seconds();
    double idle_repaint = 0.0;   // when a standing picture is next submitted again (replay_control::repaint_wanted)
    double stats_time = next_present; uint64_t stats_presented = 0, stats_sim = 0, stats_lines = 0;
    uint32_t phase_bins[5] = {};
    double build_seconds = 0, submit_seconds = 0; uint64_t cost_presented = 0;
    // Frame pacing for "it feels choppy" reports: the time between two frames handed to the display,
    // summarised every five seconds (median, p99, worst, how many ran long) with each spike logged
    // as it happens. The average fps above cannot show uneven frames; this can.
    std::vector<float> pacing_intervals; pacing_intervals.reserve(4096);
    double pacing_spike_logged = 0; uint32_t pacing_spikes_quiet = 0;   // presented phases: [0,.25) [.25,.5) [.5,.75) [.75,1) exactly 1
    // MELEE_TRACE_LATENCY=1: the path of each new simulation frame from its tick to the return of
    // its first Present, in milliseconds, summarised as median and p95 every 600 frames.
    enum { LT_WAKE, LT_PAD, LT_SIM, LT_POP, LT_PAIR, LT_SLOT, LT_PICKUP, LT_SUBMIT, LT_WAIT, LT_TOTAL, LT_AGE, LT_COUNT };
    static const char* const kLatencyNames[LT_COUNT] = {"wake late", "pad read after wake", "pad read to queued", "queued to pop", "pairing", "pop to render start", "queued to submit", "submit", "present wait", "pad read to Present return", "adapter report age"};
    double frame_popped = 0.0, frame_pair_s = 0.0;   // of the frame in frames[cur]: when the render thread took it, and its pairing time
    std::vector<double> latency[LT_COUNT];
    const bool latency_trace = host::latency_trace_enabled();
    uint64_t latency_sequence = 0;
    // Latency probe (with an input script): one line per injected press, from the first present of a
    // frame that has it in, once the display time is known or known to be unavailable (1 s at most).
    // "presented" is when the driver says the frame reached the screen (renderer probe_presented).
    struct Probe { unsigned press; double inject, pad, present_return; uint64_t present_id; double give_up; };
    std::vector<Probe> probes;
    unsigned probe_logged = 0;
    const auto log_probe = [](const Probe& p, const double* shown) {
      char presented[32] = "n/a";
      if (shown && *shown >= p.inject) std::snprintf(presented, sizeof presented, "%.2f", (*shown - p.inject) * 1000.0);
      host::log("latency probe: press %u injected %.3f pad read %.2f present return %.2f presented %s", p.press,
                p.inject * 1000.0, (p.pad - p.inject) * 1000.0, (p.present_return - p.inject) * 1000.0, presented);
    };
    // Predict phases from the tick's schedule (above, where t is set). Measured 2026-10-23 on the
    // same scripted match back to back: steps in the shown time over 2 ms fell from 262 to 15 per
    // 40 s, over 1 ms from 1032 to 230, with latency, pair rejection and the endpoint check
    // unchanged.
    double typical_span = 0.0, replay_span = 0.0; uint64_t timeline_sequence = 0;
    // Present on hand-over (variable refresh only): a new game frame is drawn the moment it arrives
    // instead of waiting for the next slot of the cap's grid; the in-between presents of that tick are
    // then spaced evenly up to the predicted next hand-over, so the next one never meets the display's
    // minimum interval. A fixed-refresh display keeps the plain grid (uneven presents judder there).
    // Still off (measured again 11-21 at a cap of 189, hidden, variable refresh assumed): about 1.3 ms less
    // delay, but steps over 2 ms in the shown time rose from 13-48 to 124-195 per 1000 frames, and the
    // frame-locked grid did the same (193). The even grid stays.
    double handover_span = 0.0; uint64_t handover_span_seq = 0;
    // Without V-Sync a frame reaches the screen when the GPU finishes it, and that took 2 to 6 ms after
    // its moment was chosen as busy scenes came and went (a 0.9.210 report: a 60 Hz screen, frame cap
    // 480, V-Sync off, "the game feels faster and slower"). Taken at the render start, every frame shown
    // in a busy stretch was a few ms older than in a quiet one, so motion slowed down and caught up.
    // The moment now moves with how much longer or shorter than usual the frame is expected to take
    // (the last few measured frames against the long average), so the average stays where it was.
    double lag_fast = 0.0, lag_slow = 0.0, solve_fast = 0.0, solve_slow = 0.0; uint64_t lag_serial = 0;
    // An in-between present whose game frame is superseded while its re-pose is being built is not
    // submitted: the new frame takes that slot instead of waiting a whole period for the next one.
    uint64_t stale_discards = 0;
    // The same for the part after the re-pose: a repeated present being recorded when a newer game
    // frame is pushed is cut short by the renderer (Backend::set_submit_cancel) and not shown. Before,
    // the new frame waited for that present to be recorded and presented first: up to a whole present,
    // 0.6 ms on average at 340 frames a second.
    uint64_t submit_cancels = 0;
    // Latency trace: for a frame that cut a present short, from its push to the cut being noticed,
    // from there to the renderer returning, and from there to this thread taking the frame.
    double cut_noticed = 0.0, cut_returned = 0.0;
    std::vector<double> cut_trace[3];
    // Uncapped Predict: a new game frame whose first present would show a moment within 1.5 ms of
    // the frame itself is presented exactly as the game drew it, at once: no re-pose for it (about
    // 1 ms) and its pairing with the previous frame (about 0.8 ms) runs after the present instead
    // of before. The in-between presents that follow are re-posed as before. Measured with a
    // Lossless adapter 11-20: uncapped was 2.4 ms slower to the screen than 60 locked, which is
    // these two steps plus the wait above.
    constexpr double kArrivalPhase = 0.0015 / SIM_PERIOD;
    bool pair_pending = false;   // frames[cur] is not paired with its previous frame yet
    uint64_t arrival_exacts = 0, arrival_glides = 0;
    // The frame queue's condition variable wakes this thread 0.2 ms after a push on a quiet PC and
    // 1 ms or more on a busy one. With sub-frames off (60 locked) that is added to every frame, so
    // from 1.5 ms before the next frame is expected this thread watches the push counter instead of
    // sleeping. Not on a PC with fewer than 8 logical processors, where the simulation needs the core.
    static const bool handover_spin = std::thread::hardware_concurrency() >= 8;
    uint64_t popped_total = 0;
    // The frame a new one replaces is handed back to the queue after the new frame's present, not
    // before: emptying it (a few hundred draws with their poses) took 0.2 ms the new frame waited for.
    Frame retired; bool retired_pending = false;
    host::log("presentation: phase timeline tick, keyframe off");
    double upkeep_seconds = 0; uint64_t upkeep_passes = 0;
    for (;;) {
      const double upkeep_start = host::now_seconds();
      std::shared_ptr<std::promise<void>> reset;
      if (reset_pending_.load(std::memory_order_acquire)) {
        std::lock_guard<std::mutex> lock(reset_mutex_);
        reset.swap(reset_);
        reset_pending_.store(false, std::memory_order_relaxed);
      }
      if (reset) {
        try {
          queue.discard_pending();
          solver = SubFrameSolver{};
          for (auto& f : frames) f.clear();
          overrides.clear(); cur = -1; have_prev = false; pair_pending = false;
          popped_total = queue.pushed();   // the simulation waits for this reset, so nothing is pushed meanwhile
          renderer->reset_game_state();
          next_present = host::now_seconds();
          reset->set_value();
        } catch (...) { reset->set_exception(std::current_exception()); throw; }
      }
      host::window_pump();
      const auto& live_options = render_options(renderer);
      // A fixed cap the monitor's rate is not a whole multiple of (60 on 144 or 175 Hz) shows each
      // frame for an uneven number of refreshes, which reads as choppy, unless variable refresh is
      // on. Reports of "60 feels like 30" give no monitor rate, so it is logged once, and again
      // when the cap or the monitor changes.
      {
        static int told_cap = -2; static long told_hz = -1;
        const long hz = std::lround(host::window_refresh_rate());
        if (live_options.fps_cap > 0 && hz > 0 && (live_options.fps_cap != told_cap || hz != told_hz)) {
          told_cap = live_options.fps_cap; told_hz = hz;
          const double ratio = (double)hz / live_options.fps_cap;
          if (live_options.fps_cap < hz && std::fabs(ratio - std::round(ratio)) > 0.05)
            host::log("display: monitor %ld Hz, frame cap %d: %.2f refreshes a frame, so frames are shown for uneven times "
                      "(choppy) unless G-Sync or FreeSync is on; the Monitor cap or a cap that divides %ld is even",
                      hz, live_options.fps_cap, ratio, hz);
          else host::log("display: monitor %ld Hz, frame cap %d", hz, live_options.fps_cap);
        }
      }
      if (host::now_seconds() >= refresh_check) {
        last_refresh = std::max(host::window_refresh_rate(), 1.0);
        refresh_check = host::now_seconds() + 1.0;
      }
      // Leave the saved V-Sync choice alone. A VRR verdict requests a tear-free
      // present independently (DXGI interval one or Vulkan FIFO).
      int vrr = renderer->variable_refresh();
      // Measurement only: hidden test windows read as fixed refresh; MELEE_ASSUME_VRR=1 treats the
      // display as variable refresh so the hand-over present path can be timed there.
      static const bool assume_vrr = [] { const char* v = std::getenv("MELEE_ASSUME_VRR"); return v && *v == '1'; }();
      if (assume_vrr) vrr = 1;
      RenderOptions::live_variable_refresh().store(vrr, std::memory_order_relaxed);
      const bool stats_readable = renderer->display_counts_readable();
      // Alt-tab, a new swap chain, or moving to another monitor can invalidate the detector.
      // Re-run the below-refresh probe instead of leaving the new display at an undecidable,
      // full-refresh rate for the rest of the session (with tearing allowed when VSync is off).
      if (std::fabs(last_refresh - probe_refresh) > 0.5 ||
          (stats_readable && !stats_were_readable) || (vrr < 0 && previous_vrr >= 0))
        probe_state = 0;
      probe_refresh = last_refresh;
      stats_were_readable = stats_readable;
      previous_vrr = vrr;
      double wanted = vrr::presentation_cap(live_options.fps_cap, last_refresh, vrr);
      // Frames as fast as the refresh look alike on both kinds of display, so the counts cannot tell
      // them apart. Once, for four seconds at the start, frames are held to 90% of the refresh to
      // find out. Melee's own frames stay 60 a second; only the in-between frames thin out.
      if (vrr < 0 && probe_state == 0 && stats_readable && last_refresh >= 75.0 &&
          (wanted <= 0.0 || wanted > 0.96 * last_refresh)) {
        probe_state = 1;
        probe_until = host::now_seconds() + 4.0;
      }
      if (probe_state == 1) {
        if (vrr < 0 && host::now_seconds() < probe_until) wanted = 0.9 * last_refresh;
        else probe_state = 2;
      }
      cap_period = wanted > 0.0 ? 1.0 / wanted : 0.0;
      if (host::window_closed()) { queue.finish(true); break; }
      renderer->set_display_refresh(last_refresh, vrr == 1);
      // Menus interpolate even in Authored Predict mode so a cursor that suddenly stops cannot overshoot.
      const int previous_cur = cur;
      // A present dropped for a newer frame comes straight back here: the upkeep above (window messages,
      // display checks) took 0.2 ms, which the new frame then waited for. Its results from this pass stand.
      upkeep_seconds += host::now_seconds() - upkeep_start; ++upkeep_passes;
      take_frame:
      // Render every source at least once: EFB resources can depend on earlier commands.
      bool got_new = false;
      Frame incoming;
      if ((cur < 0 || frames[cur].sequence == rendered_sequence) && queue.try_pop(incoming)) {
        int next = cur < 0 ? 0 : cur ^ 1;
        if (retired_pending) queue.recycle(std::move(retired));   // of a pass that never reached its present
        retired = std::move(frames[next]); retired_pending = true;   // the buffers this slot drops, returned below
        frames[next] = std::move(incoming);
        // A frame that follows a rollback (Frame::discontinuous) is not the neighbour of the one
        // before it, but the solver still pairs it against that previous frame: SubFrameSolver::set_frames
        // holds world/stage draws at their exact pose across the discontinuity while still letting a
        // fighter's authored pose interpolate through the correction.
        have_prev = cur >= 0 && !frames[next].hard_cut;
        if (frames[next].discontinuous) ++discontinuities;
        cur = next;
        got_new = true;
        frame_popped = host::now_seconds(); frame_pair_s = 0.0;
        ++submitted; ++stats_sim; ++popped_total;
        if (latency_trace && cut_returned > 0.0 && cut_noticed > 0.0) {
          cut_trace[0].push_back((cut_noticed - frames[cur].time) * 1000.0);
          cut_trace[1].push_back((cut_returned - cut_noticed) * 1000.0);
          cut_trace[2].push_back((frame_popped - cut_returned) * 1000.0);
          if (cut_trace[0].size() == 600) {
            for (auto& v : cut_trace) std::sort(v.begin(), v.end());
            host::log("cut trace (600 cut presents, median/p95 ms): push to noticed %.3f/%.3f | noticed to returned %.3f/%.3f | returned to pop %.3f/%.3f",
                      cut_trace[0][300], cut_trace[0][570], cut_trace[1][300], cut_trace[1][570], cut_trace[2][300], cut_trace[2][570]);
            for (auto& v : cut_trace) v.clear();
          }
        }
        cut_noticed = cut_returned = 0.0;
      }
      if (cur < 0) {
        if (queue.drained()) break;
        queue.wait_available(std::chrono::milliseconds(2));
        continue;
      }
      // Read the speed from the queued frame. A change, seek or takeover can already have reached
      // the simulation thread while the renderer is still presenting a frame from the old speed.
      const Frame& current = frames[cur];
      if (frame_in_match(current) && replay_control::before_launch_start(current.source_replay_frame)) {
        if (got_new) {
          renderer->set_skip_present(true);
          renderer->submit_frame(current);
          renderer->set_skip_present(false);
          rendered_sequence = current.sequence;
          if (retired_pending) { queue.recycle(std::move(retired)); retired_pending = false; }
        } else {
          if (queue.drained()) break;
          queue.wait_available(std::chrono::milliseconds(2));
        }
        continue;
      }
      const bool slow_replay = current.replay_period > 0.0;
      const double sim_period = slow_replay ? current.replay_period : SIM_PERIOD;
      const double presented_rate = cap_period > 0.0 ? 1.0 / cap_period : 0.0;
      // At normal speed re-posing buys nothing with one present per tick. A slow replay has room
      // for in-betweens even on a 60 Hz display, and prediction is too visible at that scale.
      const bool now_sub = slow_replay || (live_options.subframe != SubFrameMode::Off &&
                                          (presented_rate <= 0.0 || presented_rate > 60.5));
      set_subframes_active(now_sub);
      if (now_sub && !subframes && !got_new) solver.set_frames(have_prev ? &frames[cur ^ 1] : nullptr, &current);
      subframes = now_sub;
      authored = slow_replay || live_options.subframe == SubFrameMode::Authored || live_options.subframe == SubFrameMode::AuthoredInterpolate;
      interpolate = slow_replay || live_options.subframe == SubFrameMode::Interpolate || live_options.subframe == SubFrameMode::AuthoredInterpolate;
      set_authored_capture_wanted(subframes && authored);
      set_predict_owners(subframes && authored && !interpolate);
      if (authored && subframes && (slow_replay || previous_cur >= 0)) {
        const bool in_menus = !slow_replay && !frame_in_match(frames[previous_cur]);
        if (in_menus) interpolate = true;
        solver.set_menu_mode(in_menus);
      }
      // Pairing must follow every new frame, including drained ones: the index maps this frame's
      // draws onto the previous frame's, and the ring slots are refilled underneath it.
      // Put off until after this frame's first present where that present needs no pairing;
      // every other path pairs here, as before.
      const auto pair_now = [&](bool before_present) {
        if (!pair_pending) return;
        pair_pending = false;
        const double p0 = host::now_seconds();
        solver.set_frames(have_prev ? &frames[cur ^ 1] : nullptr, &frames[cur]);
        if (before_present) frame_pair_s = host::now_seconds() - p0;
      };
      if (got_new && subframes) {
        pair_pending = true;
        const bool may_wait = authored && !interpolate && cap_period <= 0.0 &&
                              options_.pin_phase < 0 && have_prev && queue.size() == 0;
        if (!may_wait) pair_now(true);
      }
      if (!subframes) pair_pending = false;
      if (got_new && frames[cur].tick.target > 0.0) {
        const double span = frames[cur].time - frames[cur].tick.target;
        if (!slow_replay && span > 0.0 && span < sim_period) handover_span = handover_span > 0.0 ? handover_span + 0.05 * (span - handover_span) : span;
        handover_span_seq = frames[cur].sequence;
      }
      // Backlog (the renderer fell behind, or a compile burst): execute older frames without
      // the solver or a present so their EFB copies exist, then catch up to the newest one. The
      // simulation never waits on this.
      // Only while the screen changed within the last display period: a renderer slower than the
      // game always has a newer frame queued, so draining every time it fell behind never presented
      // anything and the picture froze while the match went on. A screen that has stood for a whole
      // period shows this frame instead (the sub-frame path below still waits for its slot).
      const double display_period = cap_period > 0.0 ? cap_period : 1.0 / std::max(last_refresh, 1.0);
      const bool shown_recently = last_submission > 0.0 && host::now_seconds() - last_submission < display_period;
      if (frames[cur].sequence != rendered_sequence && queue.size() > 0 && !shown_recently && frames[cur].sequence != stale_counted) {
        stale_counted = frames[cur].sequence;
        ++backlog_shown;
        if (backlog_shown == 1 || backlog_shown % 300 == 0)
          host::log("renderer: behind the game, showing a queued frame because the screen had not changed for %.1f ms (%llu so far)",
                    (host::now_seconds() - last_submission) * 1000.0, (unsigned long long)backlog_shown);
      }
      if (frames[cur].sequence != rendered_sequence && queue.size() > 0 && shown_recently &&
          !replay_control::has_launch_range()) {
        pair_now(true);
        renderer->set_skip_present(true);
        renderer->submit_frame(frames[cur]);
        renderer->set_skip_present(false);
        rendered_sequence = frames[cur].sequence;
        ++drained;
        if (drained == 1 || drained % 300 == 0) host::log("renderer: draining a backlog of %zu queued frames (%llu drained so far)", queue.size() + 1, (unsigned long long)drained);
        continue;
      }
      bool should_render;
      bool arrival_exact = false;   // this present is the new frame exactly as the game drew it
      double t = 0.0, shown_moment = 0.0;
      if (!subframes) {
        should_render = current.sequence != rendered_sequence;   // once per simulation frame
        // A paused replay sends no new frames, but its bar and the settings panel still have to be
        // drawn: the frame on screen is submitted again, 60 times a second.
        if (!should_render && !queue.drained() && (replay_control::repaint_wanted()) && host::now_seconds() >= idle_repaint)
          should_render = true;
        // Lag test ledger, "report": the fill changed with an adapter report; the frame on screen goes out again with it.
        static int flash_drawn = -1;
        const bool flash_on = host::lagtest_flash_mode() == 1;
        if (flash_on && host::lagtest_flash_report_fill() != flash_drawn) { flash_drawn = host::lagtest_flash_report_fill(); should_render = true; }
        if (!should_render) {
          if (queue.drained()) break;
          const double due = handover_spin && current.tick.target > 0.0 && handover_span > 0.0
                           ? current.tick.target + sim_period + handover_span : 0.0;
          const double now = host::now_seconds();
          if (flash_on) {
            std::this_thread::yield();   // tests: the report's change is picked up within microseconds
          } else if (due > 0.0 && now >= due - 0.0015 && now < due + 0.0015) {
            while (queue.pushed() == popped_total && host::now_seconds() < due + 0.0015) YieldProcessor();
          } else {
            const double until_spin = due > 0.0 && now < due ? due - 0.0015 - now : 0.002;
            queue.wait_available(std::chrono::microseconds((long long)(std::min(std::max(until_spin, 0.0002), 0.002) * 1e6)));
          }
          continue;
        }
        idle_repaint = host::now_seconds() + SIM_PERIOD;
      } else {
        double now = host::now_seconds();
        // The moment a game frame stands for. Its hand-over time moves with how long the game took
        // to compute it (2 to 5 ms from frame to frame), so phases measured from it make motion
        // speed up and slow down by that much. The tick's own scheduled start is even; adding the
        // usual compute time keeps the average where it was. Slow replays use the replay gate's
        // release time and interval, since the regular retrace can start before the gate opens.
        double base = current.time;
        if (current.tick.target > 0.0) {
          const double span = current.time - current.tick.target;
          if (span > 0.0 && span < sim_period) {
            double& typical = slow_replay ? replay_span : typical_span;
            if (current.sequence != timeline_sequence) {
              timeline_sequence = current.sequence;
              typical = typical > 0.0 ? typical + 0.05 * (span - typical) : span;
            }
            base = current.tick.target + typical;
          }
        }
        // The phase of a present whose render starts at `when`.
        // With the hand-over lever every present takes its phase from the moment it is expected to be
        // shown, less one typical submit, so the two kinds of present agree: a grid present is shown
        // at its slot; a hand-over present one submit after now, or at its floor (half a period after
        // the last present) if that is later. Taken at the render start instead, a present that then
        // waited inside Present showed a phase that was too old by that wait: the measured steps.
        // Anchoring every frame at phase 0 stalls motion on every game frame (measured 10-23 in
        // Interpolate: steps over 2 ms 164 -> 3291 a match against 0.9.17, which never anchored).
        const auto phase_for = [&](double when) {
          double ph = (when - base) / sim_period;
          ph = std::min(std::max(ph, 0.0), 1.0);   // never extrapolate more than one frame ahead
          return ph;
        };
        double lead = 0.0;
        if (!live_options.vsync && options_.pin_phase < 0 && lag_slow > 0.0)
          lead = std::min(std::max((lag_fast - lag_slow) + (solve_fast - solve_slow), -0.004), 0.004);
        t = phase_for(now + lead);
        shown_moment = base + t * sim_period;
        if (pair_pending && current.sequence != rendered_sequence && !interpolate && t <= kArrivalPhase) {
          arrival_exact = true; t = 0.0; shown_moment = base;
        }
        if (options_.pin_phase >= 0) {
          // Development: one presented frame per simulation frame at a fixed phase, so two runs of
          // the same script produce pictures that can be compared one for one.
          t = std::min(options_.pin_phase, 1.0);
          if (current.sequence == rendered_sequence) {
            if (queue.drained()) break;
            queue.wait_available(std::chrono::milliseconds(2));
            continue;
          }
        } else if (cap_period > 0 && now < next_present - render_budget) {
          // Start early enough to finish GPU submission before the presentation deadline.
          double wait = next_present - render_budget - now;
          if (wait > 0.0005 + host::sleep_slack()) std::this_thread::sleep_for(std::chrono::microseconds((long long)(std::min(wait - 0.0003, 0.001) * 1e6)));   // not on a system whose sleeps overshoot
          else std::this_thread::yield();
          continue;
        }
        should_render = true;
        if (queue.drained() && current.sequence == rendered_sequence) break;
      }
      // A hand-over present goes out now: the grid slot it replaces is no deadline for it, only half
      // a period after the last present, so two presents never queue back to back.
      renderer->set_present_deadline(subframes && cap_period > 0 ? next_present : 0);
      solver_pair_counter().store(subframes ? solver.pair_count() : 0, std::memory_order_relaxed);   // for the backends' "gpu:" line
      renderer->note_shown_moment(shown_moment);
      const double render_start = host::now_seconds();
      double solver_ms = 0;
      const bool end_frame = replay_control::launch_end_frame(current.source_replay_frame);
      const bool exact_bound = end_frame || (current.sequence != rendered_sequence &&
          replay_control::launch_start_frame(current.source_replay_frame));
      if (!arrival_exact) pair_now(true);
      if (exact_bound) {
        t = 1.0;
        renderer->submit_frame(current);
        solver.present_as_drawn();
      } else if (arrival_exact) {
        double t1 = host::now_seconds();
        // The last in-between frame may have put a draw ahead of where this frame turns it back: the
        // frame then goes out with that overshoot kept, to fade over this tick (predict glide).
        if (solver.arrival_glide(current, overrides)) {
          renderer->submit_frame(current, overrides.data());
          ++arrival_glides;
        } else {
          renderer->submit_frame(current);
          solver.present_as_drawn();   // the exact frame is on screen: no predict overshoot to glide back from
        }
        submit_seconds += host::now_seconds() - t1; ++cost_presented; ++arrival_exacts;
      } else if (subframes && have_prev) {
        double t0 = host::now_seconds();
        // A repeated present's re-pose stops the moment a newer game frame is pushed (polled by the
        // solver's workers), and is dropped: the newer frame takes this slot.
        const uint64_t pushed_at_start = queue.pushed();
        const bool repeat = current.sequence == rendered_sequence && options_.pin_phase < 0;
        const std::function<bool()> newer = [&] { return queue.pushed() != pushed_at_start; };
        const bool built = solver.build(t, interpolate, overrides, authored, repeat ? &newer : nullptr);
        double t1 = host::now_seconds();
        if (repeat && (!built || queue.pushed() != pushed_at_start)) {
          build_seconds += t1 - t0; ++stale_discards;
          goto take_frame;   // the newer frame is picked up and presented in this slot
        }
        solver_ms = (t1-t0)*1000.0;
        const bool cancellable = repeat;
        if (cancellable) renderer->set_submit_cancel(&newer);
        renderer->submit_frame(current, overrides.data());
        if (cancellable) {
          renderer->set_submit_cancel(nullptr);
          if (renderer->submit_cancelled()) {
            build_seconds += t1 - t0; submit_seconds += host::now_seconds() - t1; ++submit_cancels;
            cut_noticed = renderer->submit_cancel_time(); cut_returned = host::now_seconds();
            goto take_frame;   // nothing was shown: the newer frame is picked up at once
          }
        }
        solver.present_shown();   // only now does this build count as what the screen showed (predict glide)
        build_seconds += t1 - t0; submit_seconds += host::now_seconds() - t1; ++cost_presented;
      } else {
        double t1 = host::now_seconds();
        renderer->submit_frame(current);
        solver.present_as_drawn();
        submit_seconds += host::now_seconds() - t1; ++cost_presented;
      }
      const double render_end = host::now_seconds();
      pair_now(false);   // after a frame presented as drawn: for the in-between presents that follow, not on its way to the screen
      if (retired_pending) { queue.recycle(std::move(retired)); retired_pending = false; }
      // Logged after the submit: a re-pose dropped for a newer frame (above) never reached the display.
      if (options_.capture_burst && options_.capture_sim_frame && current.sequence >= options_.capture_sim_frame && burst_logged < options_.capture_burst) {
        host::log("present %llu: sim frame %llu phase %.3f", presented + 1, (unsigned long long)current.sequence, t);
        ++burst_logged;
      }
      // CPU-side intervals between presentation returns, including repeated/subframes.
      // A sequence change catches an entire catch-up between two presents.
      rollback_present.present(host::rollback::presentation, host::rollback::now_ns());
      const double present_wait = renderer->presentation_wait_seconds();
      render_budget = std::max(render_budget * 0.95, render_end-render_start-present_wait+0.0002);
      if (subframes) {
        // The two parts of a frame's time to the screen that change with the scene: the re-pose
        // here, and the recording plus GPU work the backend measures (a frame or two later).
        const double s = std::min(solver_ms / 1000.0, 0.010);
        if (!arrival_exact) {   // a frame presented as drawn has no re-pose to time
          solve_fast = solve_fast > 0.0 ? solve_fast + 0.35 * (s - solve_fast) : s;
          solve_slow = solve_slow > 0.0 ? solve_slow + 0.01 * (s - solve_slow) : s;
        }
        double lag = 0.0; uint64_t serial = 0;
        if (renderer->display_lag(lag, serial) && serial != lag_serial) {
          lag_serial = serial;
          lag_fast = lag_fast > 0.0 ? lag_fast + 0.35 * (lag - lag_fast) : lag;
          lag_slow = lag_slow > 0.0 ? lag_slow + 0.01 * (lag - lag_slow) : lag;
        }
      }
      if (trace.file) std::fprintf(trace.file, "%llu,%llu,%.6f,%.3f,%.3f,%.3f,%.3f,%.3f,%u,%u,%.3f,%u,%u,%u,%u,%u,%u,%u,%u,%u,%u,%u,%u,%u,%u,%d\n",
          (unsigned long long)(presented+1), (unsigned long long)current.sequence, t,
          (render_start-current.time)*1000.0, last_submission ? (render_end-last_submission)*1000.0 : 0.0,
          solver_ms, (render_end-render_start-present_wait)*1000.0-solver_ms, present_wait*1000.0, solver.stats().authored, solver.stats().paired, host::last_sim_frame_ms(),
          solver.stats().draws, solver.stats().missing, solver.stats().hud, solver.stats().state, solver.stats().geometry,
          solver.stats().projection, solver.stats().state_register, solver.stats().skinned,
          solver.stats().posed, solver.stats().posed_skinned, current.source_retrace,
          (unsigned)current.scene_major, (unsigned)current.scene_minor, current.source_match_frame,
          current.source_replay_frame);
      if (end_frame) {
        host::log("replay: showed requested end frame %d", current.source_replay_frame);
        host::request_exit(0);
        break;
      }
      if (latency_trace && current.sequence != latency_sequence && current.tick.pad > 0) {
        latency_sequence = current.sequence;
        const host::TickTiming& k = current.tick;
        const double v[LT_COUNT] = {k.wake - k.target, k.pad - k.wake, current.time - k.pad,
                                    frame_popped - current.time, frame_pair_s, render_start - frame_popped - frame_pair_s, render_start - current.time,
                                    render_end - render_start - present_wait, present_wait, render_end - k.pad, k.pad_age / 1000.0};
        for (int i = 0; i < LT_COUNT; ++i) if (i != LT_AGE || k.pad_age >= 0) latency[i].push_back(v[i] * 1000.0);
        if (latency[LT_TOTAL].size() == 600) {
          std::string line = "latency trace (600 frames, median/p95 ms):";
          for (int i = 0; i < LT_COUNT; ++i) {
            auto& s = latency[i];
            if (s.empty()) continue;
            std::sort(s.begin(), s.end());
            char part[96];
            std::snprintf(part, sizeof part, " %s %.2f/%.2f |", kLatencyNames[i], s[s.size() / 2], s[s.size() * 95 / 100]);
            line += part;
            s.clear();
          }
          host::log("%s adapter %.0f Hz", line.c_str(), host::gcadapter_poll_rate_hz());
        }
      }
      if (latency_trace && current.tick.probe > probe_logged) {
        probe_logged = current.tick.probe;
        probes.push_back({current.tick.probe, current.tick.probe_inject, current.tick.probe_pad, render_end,
                          renderer->probe_present_id(), render_end + 1.0});
      }
      if (latency_trace && !probes.empty()) {
        const double now = host::now_seconds();
        for (size_t i = 0; i < probes.size();) {
          double shown = 0;
          const int known = probes[i].present_id ? renderer->probe_presented(probes[i].present_id, &shown) : -1;
          if (known == 0 && now < probes[i].give_up) { ++i; continue; }
          log_probe(probes[i], known == 1 ? &shown : nullptr);
          probes.erase(probes.begin() + (std::ptrdiff_t)i);
        }
      }
      if (last_submission > 0) {
        const double interval = render_end - last_submission;
        pacing_intervals.push_back((float)(interval * 1000.0));
        // A spike: well past this cap's frame time (or 50 ms when uncapped). One line a second at most.
        const double expected = cap_period > 0 ? cap_period : 1.0 / 60.0;
        if (interval > std::max(0.050, 3.0 * expected)) {
          if (render_end - pacing_spike_logged >= 1.0) {
            // Where the time went: waiting for the next simulated frame, drawing it, or inside the
            // swap chain's Present (Windows taking the window back from the game, an overlay).
            host::log("pacing: a frame took %.1f ms to reach the display (expected %.1f), sim frame %llu, simulation %.1f ms; "
                      "%.1f ms waiting for the frame, %.1f drawing, %.1f in Present%s",
                      interval * 1000.0, expected * 1000.0, (unsigned long long)current.sequence, host::last_sim_frame_ms(),
                      (render_start - last_submission) * 1000.0, (render_end - render_start - present_wait) * 1000.0,
                      present_wait * 1000.0, pacing_spikes_quiet ? " (more since the last line)" : "");
            pacing_spike_logged = render_end; pacing_spikes_quiet = 0;
          } else {
            ++pacing_spikes_quiet;
          }
        }
      }
      last_submission = render_end;
      rendered_sequence = current.sequence;
      ++presented; ++stats_presented;
      ++phase_bins[t >= 1.0 ? 4 : (int)(t * 4.0)];
      if (cap_period > 0) {
        double now = host::now_seconds();
        // Skip missed slots; never emit catch-up bursts after a stall.
        next_present += cap_period;
        if (next_present <= now) next_present += (std::floor((now-next_present)/cap_period)+1.0)*cap_period;
      }
      double now = host::now_seconds();
      if (now - stats_time >= 1.0) {
        const SubFrameStats& s = solver.stats();
        // The rates in the title only with the Performance overlay on; otherwise just the product name (product_identity.h).
        static bool stats_title = false;
        if (live_options.performance_overlay) {
          wchar_t title[256];
          _snwprintf_s(title, _TRUNCATE, L"%ls  |  DISPLAY %.0f fps%s  |  game logic %.0f Hz (always 60, like Rivals' physics)  |  %s  |  draws %u paired %u",
                       host::window_title_debug().c_str(), stats_presented / (now - stats_time),
                       cap_period <= 0 ? L" (uncapped)" : live_options.fps_cap == 0 ? L" (uncapped, held at 2x refresh)" : L" (capped)", stats_sim / (now - stats_time),
                       !subframes ? L"locked" : authored ? L"authored" : interpolate ? L"interpolate" : L"extrapolate", s.draws, s.paired);
          host::window_set_title(title);
          stats_title = true;
        } else if (stats_title) {
          host::window_set_title(host::window_title_base().c_str());
          stats_title = false;
        }
        if (++stats_lines % 5 == 0) {
          // The cap the pacing actually used, not the setting: "uncapped" is held at twice the
          // display's refresh unless MELEE_PRESENT_UNCAPPED=1, and -1 is whatever the monitor runs at.
          char cap_text[64];
          if (vrr == 1 && cap_period > 0)
            std::snprintf(cap_text, sizeof cap_text, "cap %.0f, synced under the G-Sync or FreeSync refresh", 1.0 / cap_period);
          else if (cap_period <= 0) std::snprintf(cap_text, sizeof cap_text, "no cap");
          else std::snprintf(cap_text, sizeof cap_text, "cap %.0f%s", 1.0 / cap_period, live_options.fps_cap == 0 ? " = 2x refresh" : live_options.fps_cap < 0 ? " = monitor" : "");
          host::log("display: %.0f fps (%s, sim %.0f Hz, %s, %u draws, %u paired, %u cuts)", stats_presented / (now - stats_time), cap_text, stats_sim / (now - stats_time),
                    !subframes ? "locked" : authored ? "authored" : interpolate ? "interpolate" : "extrapolate", s.draws, s.paired, s.cuts);
          if (subframes) host::log("pair rejection: missing %u, HUD %u, geometry %u, state %u (last BP %02X), projection %u, rollback %u, authored %u, camera-only %u, vertex-blended %u, FLIPS %u | phases <.25:%u <.5:%u <.75:%u <1:%u =1:%u, menu route-6 held %u advanced %u",
                                   s.missing, s.hud, s.geometry, s.state, s.state_register, s.projection, s.discontinuity, s.authored, s.carried, s.vertex_blended, s.pair_flips, phase_bins[0], phase_bins[1], phase_bins[2], phase_bins[3], phase_bins[4], s.menu_held, s.menu_advanced);
          if (subframes) {
            // What the solver got wrong at the one phase where there is a right answer to compare
            // against. Anything other than zero here is geometry that jumps once per simulation
            // frame, so this is the number to watch when a stage flickers.
            static EndpointStats last_endpoint;
            const EndpointStats& e = subframe_endpoint_stats();
            const uint64_t checked = e.checked - last_endpoint.checked, off = e.off - last_endpoint.off;
            if (checked) host::log("endpoint check: %llu of %llu draws not at the simulation pose at phase 1 (worst %.2f units, identity %016llX) | stage-locked %u",
                                   (unsigned long long)off, (unsigned long long)checked, e.worst, (unsigned long long)e.worst_identity, s.stage_locked);
            last_endpoint = e;
            const_cast<EndpointStats&>(e).worst = 0;
            static PhaseFlipStats last_flips;
            const PhaseFlipStats& f = subframe_phase_flips();
            const uint64_t compared = f.compared - last_flips.compared, flipped = f.flipped - last_flips.flipped,
                           skinned = f.flipped_skinned - last_flips.flipped_skinned;
            if (compared) host::log("phase flips: %llu of %llu draws changed route between two frames of the same tick (%llu of them skinned)",
                                    (unsigned long long)flipped, (unsigned long long)compared, (unsigned long long)skinned);
            last_flips = f;
            static PredictGlideStats last_glide;
            const PredictGlideStats& g = subframe_predict_glide();
            if (g.ticks != last_glide.ticks)
              host::log("predict glide: %llu draws glided back from an overshoot over %llu ticks (%llu of them from a frame presented on arrival; largest %.2f units)",
                        (unsigned long long)(g.draws - last_glide.draws), (unsigned long long)(g.ticks - last_glide.ticks),
                        (unsigned long long)(g.arrival_ticks - last_glide.arrival_ticks), g.largest);
            last_glide = g;
            const StageSplitAudit& a = subframe_stage_split_audit();
            if (a.checked)
              host::log("stage split audit: %llu of %llu static draws placed off the camera transform, worst %.4f units",
                        (unsigned long long)a.split, (unsigned long long)a.checked, a.worst);
          }
          if (subframes) std::memset(phase_bins, 0, sizeof phase_bins);
          if (pacing_intervals.size() >= 16) {
            std::vector<float>& v = pacing_intervals;
            std::sort(v.begin(), v.end());
            const float median = v[v.size() / 2], p99 = v[v.size() * 99 / 100], worst = v.back();
            size_t long15 = 0, long2 = 0;
            for (float x : v) { if (x > 1.5f * median) ++long15; if (x > 2.0f * median) ++long2; }
            host::log("pacing: %zu frames, interval median %.2f ms, p99 %.2f, worst %.2f | %zu over 1.5x median, %zu over 2x | %s",
                      v.size(), median, p99, worst, long15, long2, renderer->display_timing_line().c_str());
          }
          pacing_intervals.clear();
          host::log("render cost: solver %.2f ms/frame, submit %.2f ms/frame (%s)", 1000.0 * build_seconds / std::max<uint64_t>(1, cost_presented), 1000.0 * submit_seconds / std::max<uint64_t>(1, cost_presented), render_profile_line(renderer).c_str());
          host::log("render loop: upkeep %.3f ms a pass over %llu passes", 1000.0 * upkeep_seconds / std::max<uint64_t>(1, upkeep_passes), (unsigned long long)upkeep_passes);
          upkeep_seconds = 0; upkeep_passes = 0;
          build_seconds = submit_seconds = 0; cost_presented = 0;
          if (authored) {
            const AuthoredStats& a = authored_stats();
            std::string line = "authored: captured " + std::to_string(a.captured) + " sampled " + std::to_string(a.sampled) + " | capture fails:";
            for (int i = 1; i < 24; ++i) if (a.capture[i]) line += " c" + std::to_string(i) + "=" + std::to_string(a.capture[i]);
            line += " | sample fails:";
            for (int i = 1; i < 32; ++i) if (a.sample[i]) line += " s" + std::to_string(i) + "=" + std::to_string(a.sample[i]);
            // c4 only says "some joint feature has no evaluator". This says which, so the next
            // evaluator to write is chosen by what real matches use rather than by guesswork.
            std::string features;
            for (int i = 0; i < FEAT_COUNT; ++i)
              if (a.feature[i]) features += std::string(" ") + kCaptureFeatureNames[i] + "=" + std::to_string(a.feature[i]);
            if (!features.empty()) line += " | unevaluated joint features:" + features;
            line += " | envelope captured " + std::to_string(a.captured_envelope) + " sampled " + std::to_string(a.sampled_envelope);
            line += " | posed draws " + std::to_string(a.posed_draws) + " (envelope " + std::to_string(a.posed_draws_envelope) + ", skinned draws " + std::to_string(a.skinned_draws) + ")";
            host::log("%s", line.c_str());
          }
        }
        {
          // The frame rate is the player's: nothing here lowers it when the game falls behind.
          host::set_game_rate(stats_sim / (now - stats_time));
        }
        stats_time = now; stats_presented = 0; stats_sim = 0;
      }
    }
    host::log("renderer: %llu in-between presents dropped for a newer frame while re-posing, %llu while recording; %llu new frames presented on arrival (%llu of them gliding back an overshoot)",
              (unsigned long long)stale_discards, (unsigned long long)submit_cancels, (unsigned long long)arrival_exacts, (unsigned long long)arrival_glides);
    host::log("renderer: %llu simulation frames, %llu presented frames on its own thread, %llu drained without presenting, %llu with stage held across a rollback",
              submitted, presented, (unsigned long long)drained, (unsigned long long)discontinuities);
  }

 public:
  // Started through Steam (a non-Steam shortcut), its overlay is inside this process and draws into
  // the picture. With exclusive fullscreen on top of that a report had the graphics driver hang until
  // a restart, while the same PC was fine in Big Picture, which runs games borderless. Exclusive
  // fullscreen is left for runs without the overlay.
  static RenderOptions without_exclusive_under_overlay(RenderOptions options) {
    if (options.fullscreen && options.exclusive_fullscreen && GetModuleHandleW(L"GameOverlayRenderer64.dll")) {
      options.exclusive_fullscreen = false;
      host::log("display: the Steam overlay is loaded; using borderless fullscreen instead of exclusive");
    }
    return options;
  }
  ThreadedBackend(RenderOptions requested, bool visible) : options_(without_exclusive_under_overlay(requested)) {
    std::promise<void> initialized;
    auto ready = initialized.get_future();
    worker = std::thread([this, options = options_, visible, init = std::move(initialized)]() mutable {
      // Above normal so other programs cannot delay presentation; below the simulation thread
      // (main.cpp), which an unlocked renderer would otherwise starve.
      SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_ABOVE_NORMAL);
      bool started = false;
      try {
        if (options.api == RenderApi::Vulkan && !vulkan_available()) {
          host::log("vulkan: not usable on this system; starting on the fallback renderer");
          options.api = options_.api = RenderApi::D3D12;
        }
        host::window_prefer_vulkan(options.api == RenderApi::Vulkan);
        void* window = host::window_create(options.window_w, options.window_h, host::window_title_base().c_str(), visible
#ifdef _WIN32
            , true
#endif
        );
        if (options.fullscreen && !options.exclusive_fullscreen) host::window_set_fullscreen(true);
        // The swapchain must match the window as it is now (fullscreen covers the monitor, not window_w x window_h).
        int client_w = options.window_w, client_h = options.window_h;
        if (!options.replay_recording) host::window_client_size(&client_w, &client_h);
        // The graphics device and the shaders start on a worker while this thread keeps the window
        // answering OS events during startup.
        std::unique_ptr<Backend> renderer;
        host::window_responsive([&] {
          // MELEE_TEST_STARTUP_STALL_MS (hidden test runs): a slow driver start, in milliseconds.
          if (std::getenv("MELEE_NO_GC_ADAPTER"))
            if (const char* stall = host::test_env::getenv("MELEE_TEST_STARTUP_STALL_MS"))
              std::this_thread::sleep_for(std::chrono::milliseconds(std::atoi(stall)));
          renderer.reset(create_render_backend(window, std::max(client_w, 1), std::max(client_h, 1), options));
        });
        // Vulkan passed the probe and still did not start: the window is made again for the fallback
        // renderer (gx_backend.cpp).
        if (!renderer && options.api == RenderApi::Vulkan && !options.prewarm_only) {
          host::log("vulkan: could not start; starting on the fallback renderer");
          renderer.reset(create_fallback_backend(options, visible));
          options_.api = options.api;
        }
        if (!renderer) throw std::runtime_error("no renderer could start");
        if (!options.replay_recording)
          host::window_set_resize_callback([&renderer](int w, int h) { render_resize(renderer.get(), w, h); });
        // The window answered during startup, so it may have been sized meanwhile: the swap chain follows.
        if (!options.replay_recording) {
          int now_w = client_w, now_h = client_h;
          host::window_client_size(&now_w, &now_h);
          if (now_w > 0 && now_h > 0 && (now_w != client_w || now_h != client_h)) render_resize(renderer.get(), now_w, now_h);
        }
        reset_supported_ = renderer->supports_game_reset();
        init.set_value(); started = true;
        if (options.replay_recording) record_replay(*renderer, *options.replay_recording);
        else present_loop(renderer.get());
        host::window_set_resize_callback({});
        renderer.reset();
        host::window_destroy();
      } catch (const std::exception& e) {
        host::log("renderer: fatal error on the render thread: %s", e.what());
        if (options.replay_recording) std::fprintf(stderr, "Replay recording failed: %s\n", e.what());
        if (!started) init.set_exception(std::current_exception());
        else host::request_exit(options.replay_recording ? 1 : 3);
        queue.finish(true);
      } catch (...) {
        host::log("renderer: fatal error on the render thread");
        if (!started) init.set_exception(std::current_exception());
        else host::request_exit(3);
        queue.finish(true);
      }
    });
    try { ready.get(); }
    catch (...) { queue.finish(true); worker.join(); throw; }
  }
  bool supports_game_reset() const override { return reset_supported_; }
  void reset_game_state() override {
    auto request = std::make_shared<std::promise<void>>();
    auto done = request->get_future();
    {
      std::lock_guard<std::mutex> lock(reset_mutex_);
      reset_ = request;
      reset_pending_.store(true, std::memory_order_release);
    }
    while (done.wait_for(std::chrono::milliseconds(5)) != std::future_status::ready) {
      if (queue.drained()) throw ExitRequested{host::exit_code()};
    }
    done.get();
  }
  ~ThreadedBackend() override {
    queue.finish();
    if (worker.joinable()) worker.join();
  }
  void submit_frame(const Frame& frame) override {
    host::SimCostScope cost(host::SIM_QUEUE);
    if (!queue.push(frame)) throw ExitRequested{host::exit_code()};
  }
  void submit_and_recycle(Frame& frame) override {
    host::SimCostScope cost(host::SIM_QUEUE);
    const bool last = replay_control::launch_end_frame(frame.source_replay_frame);
    if (!queue.push_and_recycle(frame)) throw ExitRequested{host::exit_code()};
    // Give the last requested frame time to reach the display or finish writing
    // before the simulation can shut down and fix the process's exit code.
    if (last) { queue.finish(); worker.join(); }
  }
};
}
std::unique_ptr<Backend> create_threaded_backend(const RenderOptions& options, bool visible) {
  return std::make_unique<ThreadedBackend>(options, visible);
}
}
