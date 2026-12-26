// SPDX-License-Identifier: GPL-2.0-or-later
#pragma once
#include <cstdint>
#include <functional>
#include <vector>

struct MuStatePod;

namespace host {

void retrace();                        // one VI retrace: time, alarms, VI interrupt
bool retrace_due();                    // the timebase has reached the next retrace boundary
std::function<void()> capture_native_boot_clock();
uint64_t next_retrace_tb();            // timebase of the next retrace boundary
// Native game callback for each retrace.
extern void (*native_retrace)();

uint32_t retrace_count();


}  // namespace host
