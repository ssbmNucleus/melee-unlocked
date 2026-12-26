// SPDX-License-Identifier: GPL-2.0-or-later
#pragma once
#include "host_log.h"
#include <exception>
#include <new>

namespace host {

// The body of a worker thread whose work the game can do without (a song, a video background, a
// texture, a thumbnail, a file cache warm-up). An exception left a thread function and stopped the
// whole game: a 0.8.99 report ran out of memory late in a session and the music thread's allocation
// for the next song took the match down ("bad allocation"). Here it ends only that piece of work.
template <class Body> void optional_work(const char* what, Body&& body) noexcept {
  try {
    body();
  } catch (const std::bad_alloc&) {
    log("%s: not enough memory; skipped", what);
  } catch (const std::exception& e) {
    log("%s: stopped (%s)", what, e.what());
  } catch (...) {
    log("%s: stopped", what);
  }
}

}  // namespace host
