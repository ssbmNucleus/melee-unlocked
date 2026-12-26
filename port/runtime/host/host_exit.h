// SPDX-License-Identifier: GPL-2.0-or-later
#pragma once
#include <string>

namespace host {

// Ends the process now, with everything of ours already saved, without running DLL unload code
// (see end_process in host.cpp for why).
[[noreturn]] void end_process(int code);
// A file being written on a thread of its own (a match's replay, so the game does not wait on the
// disk at GAME!). end_process waits for these first, up to 20 s, so quitting right after a match
// still keeps the file. wait_file_writes waits for them without ending anything.
void file_write_begin();
void file_write_end();
void wait_file_writes(unsigned max_ms = 20000);
// A crash path calls this before it saves anything: every wait_file_writes after it waits at most 2 s.
void mark_dying();
// The game is ending on purpose (end_process, or the Source Port's shutdown). From here an exception
// nobody catches on some other thread (a driver's or an overlay's, tearing down) ends the process
// quietly instead of reporting a crash.
void set_process_ending();
bool process_ending();
// Called by die() with its message before the process exits, so a fatal error leaves the same crash
// report as an exception (the app registers it).
void set_die_hook(void (*hook)(const char* message));
// Nobody is there to answer a message box: a hidden or headless run, --no-dialogs / --no-crash-dialog,
// or a one-shot mode a launcher or script runs (--print-info, --version, --help, the skin catalog
// commands). Set before anything else runs (app/main.cpp). Every start-up refusal and fatal error
// checks it and only logs, writes its report and exits with its own code.
extern bool g_no_dialogs;

bool exit_requested();
void request_exit(int code);
// The player closed the replay viewer before it finished, including during a takeover.
// This is a clean cancellation that tells a launcher's replay queue to stop.
constexpr int kViewerClosedExit = 4;
// The game refused to start a replay's match (MU_STOP_REPLAY_REFUSED): a fighter, stage or costume it
// names is not in this game, or it was recorded with installed fighters this game does not have. The
// log has one line saying which ("replay: ...; the match is not started"); nothing crashed.
constexpr int kReplayRefusedExit = 5;
// The process's exit code after die(): the game stopped on an error it reported (melee_port_crash.txt
// and the log say which). 3 before, which was also the code for a processor without AVX2. Every code
// the game exits with is listed in main.cpp's usage(): 0 normal, 1 could not start, 2 bad command line
// or unusable disc, 3 no AVX2, 4 kViewerClosedExit, 5 kReplayRefusedExit, 70 this, or an exception
// code after a crash.
constexpr int kDieExit = 70;
void request_user_exit();
void set_replay_viewing(bool on);
// Relaunch this executable with the same command line, then shut down the way request_exit does,
// so the replay is finalised and the pipeline cache written before the new process takes over.
// Used for settings a running device cannot adopt, the graphics backend being the one that
// matters today.
void request_restart();
// Open the settings dialog from the game without starting a second game session.
void open_settings_window(const std::string& settings_path);
// Called before launching the replacement game process.
void set_before_restart(void (*hook)());
// The graphics device was lost (a driver reset, a display change): the game starts again in a new
// process with the same command line and this one ends quietly, with no crash report. A loss again
// within 10 minutes of such a restart calls `switch_backend` first (Direct3D 11 in the settings), so
// the new process starts on the other renderer. Returns false, and does nothing, after two restarts
// within 10 minutes (or when the new process cannot start): the caller reports the loss as before.
// Direct3D 11 passes no `switch_backend`: it has no other renderer to go to.
bool restart_after_device_loss(const char* why, bool (*switch_backend)());
// What a lost device changed in the saved settings, one line for the player: the process that lost it
// sets it before restart_after_device_loss, and the new process takes it once as it starts, to show
// it ("" when there is none; taking it clears it, so a later restart does not say it again).
void set_device_loss_notice(const std::string& text);
std::string take_device_loss_notice();
int exit_code();

}  // namespace host

// Unwind a normal game stop so renderer threads can drain and join.
struct ExitRequested { int code; };
