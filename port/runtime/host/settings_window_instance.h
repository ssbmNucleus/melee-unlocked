// SPDX-License-Identifier: GPL-2.0-or-later
#pragma once
#include <cstdint>
#include <string>

namespace host {

// A visible settings dialog owns one slot for its settings file. Standby
// processes take the slot when the launcher first asks them to show.
class SettingsWindowInstance {
 public:
  // game_pid: the game that asked for the window (F1), passed on to an open window.
  explicit SettingsWindowInstance(const std::string& settings_path, unsigned long game_pid = 0);
  ~SettingsWindowInstance();
  SettingsWindowInstance(const SettingsWindowInstance&) = delete;
  SettingsWindowInstance& operator=(const SettingsWindowInstance&) = delete;
  bool acquire();
  void attach(void* window);
  // Raises the window when another launch asked for it; returns the game that asked (F1), or 0.
  unsigned long pump();

 private:
  std::string key_;
  unsigned long game_pid_ = 0;
  void* window_ = nullptr;
#ifdef _WIN32
  void* mutex_ = nullptr;
#else
  int lock_ = -1;
#endif
};

// Brings the open window for this settings file forward; game_pid, when not 0, is the game
// the window shows from now on.
bool activate_settings_window(const std::string& settings_path, unsigned long game_pid = 0);
// True for the activation message; *game_pid is the game it names, or 0.
bool settings_window_message(void* window, unsigned message, uintptr_t wparam = 0,
                             unsigned long* game_pid = nullptr);
bool settings_process_alive(unsigned long pid);
// The process `pid` is running and is the one that started at `started_ms` (Unix milliseconds),
// not a later process given the same PID.
bool settings_game_alive(unsigned long pid, uint64_t started_ms);
#ifdef _WIN32
void show_settings_window(void* window);
#endif

}  // namespace host
