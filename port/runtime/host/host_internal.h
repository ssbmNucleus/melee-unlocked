// What the host.cpp pieces (host.cpp and host_*.cpp) share among themselves: state one piece owns and
// another reads, and the functions one calls in another. Only those files include this; everything
// public is in host.h.
// SPDX-License-Identifier: GPL-2.0-or-later
#pragma once
#include "../abi/mu_host.h"
#include "host_disc.h"
#include "host_events.h"
#include "host_exit.h"
#include "host_game_options.h"
#include "host_input.h"
#include "host_log.h"
#include "host_memory.h"
#include "host_options.h"
#include "host_sim_cost.h"
#include "host_timing.h"
#include "host_video.h"
#include "phob.h"
#include "ppc.h"
#include "tick_timing.h"
#include <atomic>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <filesystem>


namespace host {

// host.cpp, the frame loop
extern uint32_t g_retraces;
extern std::atomic<int> g_exit_code;
extern std::chrono::steady_clock::time_point g_next_frame;

// host_log.cpp
extern FILE* g_log_file;   // die() writes its FATAL line there too
void close_log_file();

// host_disc.cpp
extern uint32_t g_fst_offset, g_fst_size, g_fst_max;

// host_timing.cpp
void wait_for_tick(std::chrono::steady_clock::time_point deadline);

// host_digest.cpp
void test_peek_and_dump();
void digest_state();

// host_exit.cpp
void check_automatic_exit();

// host_stack.cpp
void log_stack_peak(bool at_exit);
void test_stack_depth(bool at_exit);

}  // namespace host
