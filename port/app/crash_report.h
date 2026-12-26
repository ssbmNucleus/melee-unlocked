// Crash reporting (crash_report.cpp), moved out of main.cpp.
// SPDX-License-Identifier: GPL-2.0-or-later
#pragma once
#include <cstdint>
#include <string>
#ifdef _WIN32
#include <windows.h>
// The unhandled-exception filter, the throw capture, the reporter thread that writes a report (and the
// thread that saves a crashed match's replay for it), and the thread that checks once a second which
// filter is installed. From the game's thread.
void crash_install();
LONG WINAPI crash_filter(EXCEPTION_POINTERS* info);   // SetUnhandledExceptionFilter
LONG WINAPI note_throw(EXCEPTION_POINTERS* info);     // AddVectoredExceptionHandler: remembers where each C++ exception was thrown
#else
void linux_install_crash_handlers();
void linux_abort_note();
#endif
#if !defined(_WIN32) && !defined(__APPLE__)
#include <csignal>
#endif
void crash_set_dialog(bool on);                // false: no message box after a crash or a fatal error
void die_report(const char* message);          // host::set_die_hook
void arm_test_crash(bool automated);           // MELEE_TEST_CRASH, hidden runs only
// The Source Port host's part (source_host_boot.cpp): what a report adds about the game, and the hooks
// the MELEE_TEST_CRASH kinds use inside the game's own calls.
struct CrashGameHooks {
#ifdef _WIN32
  // Right after the report's text, on a thread of its own and within 15 s: for a fault in the game's
  // own code, the match's replay saved.
  void (*replay)(EXCEPTION_POINTERS* info);
  // After the minidump, on the reporter's thread: the game's frames and registers in the log.
  void (*notes)(EXCEPTION_POINTERS* info);
#elif !defined(__APPLE__)
  // Linux (port/linux/full/crash_linux.inl), the same two steps from the signal handler, with what the
  // handler was handed (uc: its ucontext_t). Right after the report's text, on a thread of its own and
  // within 15 s: for a fault in the game's own code, the match's replay saved.
  void (*replay)(int sig, siginfo_t* si, void* uc);
  // Then, on the thread that crashed: the game's frames and registers in the log.
  void (*notes)(int sig, siginfo_t* si, void* uc);
#endif
  // A crashed match's replay past its 15 s that is whole and under its real name, its file's close the
  // slow part (antivirus checks a file as it closes): its path and the seconds since it was named, for
  // the log. False when no replay is in that state.
  bool (*replay_closing)(const char** path, unsigned* seconds);
  void (*break_call)(uintptr_t to);           // game-call: the game's next call to the host goes to `to` (no code there)
  void (*run_in_call)(void (*fn)());          // the game's next call to the host runs fn first, on the game's thread
  int (*game_read)(const volatile int* p);    // one read inside the game library (mu_test_read); null when it has none
};
void crash_set_game_hooks(const CrashGameHooks& hooks);
[[noreturn]] void report_unhandled();          // terminate handler and SIGABRT handler
