// SPDX-License-Identifier: GPL-2.0-or-later
#pragma once
#include <cstddef>
#include <cstdint>
#include <string>

namespace host {

// ---- logging ----
void log(const char* fmt, ...);
[[noreturn]] void die(const char* fmt, ...);

}  // namespace host
