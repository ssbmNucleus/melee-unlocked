// Host file chooser for the Linux Settings window: the desktop's XDG file chooser portal, else Zenity,
// else KDialog. It runs on a thread of its own, never the game's or the Settings window's: the window
// keeps drawing, shows a Cancel while it waits and asks poll() each frame. There is no time limit on the
// player's own choosing. Cancel, or the window closing (which destroys the picker), ends the question:
// the portal's request is closed (a portal that never answers is ended that way too) and a Zenity or
// KDialog the picker started is killed.
// SPDX-License-Identifier: GPL-2.0-or-later
#pragma once
#include <filesystem>
#include <memory>
#include <optional>
#include <string>

namespace host {
enum class DesktopPick { DolphinIni, Folder };

// An empty path with an empty error means the player canceled (or the window did).
struct DesktopPickResult {
  std::filesystem::path path;
  std::string error;
};

class DesktopPathPicker {
 public:
  DesktopPathPicker(DesktopPick kind, const std::string& title);   // the chooser opens at once
  ~DesktopPathPicker();   // cancel(), then waits the moment it takes the chooser to close
  DesktopPathPicker(const DesktopPathPicker&) = delete;
  DesktopPathPicker& operator=(const DesktopPathPicker&) = delete;

  void cancel();                              // returns at once; poll() answers "canceled" soon after
  std::optional<DesktopPickResult> poll();    // the answer, once there is one; never waits

 private:
  struct State;
  std::unique_ptr<State> state_;
};
}  // namespace host
