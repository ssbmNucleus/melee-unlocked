// SPDX-License-Identifier: GPL-2.0-or-later
#pragma once
#include <cstdint>

namespace host {

struct TickTiming;

// ---- simulation-thread cost accounting (per retrace; logged when a frame exceeds 20 ms) ----
enum SimCost { SIM_DVD, SIM_AX, SIM_JUKEBOX, SIM_EXI, SIM_SNAPSHOT, SIM_QUEUE, SIM_OBSERVE, SIM_RECORD, SIM_DECODE,
               // Where a frame's time goes besides work: reading the controllers, the frame's own timed waits
               // (the audio steps), and how far past their deadlines those waits returned.
               SIM_INPUT, SIM_WAIT, SIM_LATE, SIM_COST_COUNT };
void sim_cost_add(int slot, double seconds);
double last_sim_frame_ms();            // wall time of the most recent simulation interval (in-frame waits included)
void report_sim_work();                // once, at orderly quit; completed intervals only
double last_sim_frame_work_ms();       // the same frame without its in-frame pacing waits: the thread's own work            // work time of the most recent simulation frame (sleep excluded)
bool last_sim_frame_late();          // the most recent frame finished after its 60 Hz deadline (the pacer had nothing to wait)

// ---- time ----
constexpr uint64_t TB_HZ = 40500000ull;   // bus clock / 4
constexpr uint64_t TB_PER_FRAME = TB_HZ / 60;
uint64_t console_time();
void advance_time(uint64_t ticks);
// Idle-wait pacing: waits until the real time of console time `tb` inside the frame now running
// (the frame started at its tick deadline; the coming retrace is one frame later on both clocks),
// then advances the timebase to `tb`. False, without waiting, when `tb` is not before the coming
// retrace or when running unpaced (--fast).
bool wait_until_console_time(uint64_t tb);
uint64_t console_epoch_ticks(); // the console clock at start: ticks since 2000-01-01, local time
// Retrace pacing multiplier (Slippi Online nudges it by up to 1% to keep peers in step).
void set_emulation_speed(double speed);
double emulation_speed();
// Host steady-clock seconds of the current simulation frame's retrace (the scheduled deadline when
// paced, wall time when --fast). Sub-frame presentation measures its phase from this.
double frame_time();
double now_seconds();
// Seconds a short timed sleep wakes late by on this system, as last measured (0 on a healthy one).
// A wait that must end on time sleeps only when it has that much room, and spins otherwise.
double sleep_slack();
// Game frames a second over the last second (the render thread measures it; 0 paused or not known). The
// FPS counter shows it beside the presented rate when the game runs slower than 60 Hz.
void set_game_rate(double hz);
double game_rate();
bool latency_trace_enabled();
// Lag test ledger (MELEE_LAGTEST_FLASH, tests): where the whole picture turns white (X) or black (A)
// for a Lossless adapter lag test, to split its reading into parts. 0 off: the game's own path.
// 1 "report": the moment the adapter's report with the button arrives, past the game entirely (the
// floor of the adapter, the display and this renderer). 2 "tick": on the frame of the tick whose
// pad read saw it (adds the wait for the tick, the game's frame and its drawing).
int lagtest_flash_mode();
void lagtest_flash_report(int fill);        // adapter reader thread: 1 white, 0 black
int lagtest_flash_report_fill(double* since = nullptr);   // -1 none yet; *since: when it last changed (now_seconds)
TickTiming& tick_timing();

}  // namespace host
