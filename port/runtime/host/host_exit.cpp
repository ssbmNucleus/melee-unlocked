// Host services: how the process ends. The ending itself (end_process, files still being written),
// die() for a fatal error, exit on a closed window, restarts (a setting, a lost graphics device, a mod
// disc's looks) and the end after a --lobby-direct match. Split from host.cpp.
// SPDX-License-Identifier: GPL-2.0-or-later
#include "host_diagnostics.h"
#include "test_env.h"
#include "user_data.h"
#include "host_internal.h"
#include "settings_window_instance.h"
#include "settings_runtime.h"
#include <windows.h>
#include "pipeline_cache_store.h"
#include "jukebox.h"
#include "slippi_online.h"
#include <algorithm>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdarg>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <filesystem>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

namespace host {

// Ends the process without running DLL unload code. The game saves replays, settings, its shader
// cache and the log before this, then lets Windows reclaim the graphics driver and other libraries.
static std::atomic<bool> g_process_ending{false};
void set_process_ending() { g_process_ending.store(true); }
bool process_ending() { return g_process_ending.load(); }

// die() is ending the process: a crash, an abort or a lost device. The caches are not flushed then
// (the device may be gone, and an abort may hold the very locks a flush takes), and the savers are
// frozen (no save starts or renames a file from then on); what they already wrote stays.
static std::atomic<bool> g_dying{false};

static std::mutex g_file_writes_mutex;
static std::condition_variable g_file_writes_done;
static int g_file_writes = 0;
void file_write_begin() { std::lock_guard<std::mutex> lock(g_file_writes_mutex); ++g_file_writes; }
void file_write_end() {
  { std::lock_guard<std::mutex> lock(g_file_writes_mutex); --g_file_writes; }
  g_file_writes_done.notify_all();
}
void mark_dying() { g_dying.store(true); }

void wait_file_writes(unsigned max_ms) {
  if (g_dying.load() && max_ms > 2000u) max_ms = 2000u;   // a crashing process never waits 20 s for a replay
  std::unique_lock<std::mutex> lock(g_file_writes_mutex);
  g_file_writes_done.wait_for(lock, std::chrono::milliseconds(max_ms), [] { return g_file_writes <= 0; });
}

[[noreturn]] void end_process(int code) {
  // A replay still being written is kept (upstream 0.9.110); a dying process waits less for it.
  wait_file_writes();   // 2 s once dying (wait_file_writes caps it)
  set_process_ending();
  // The shader and pipeline caches are saved as the game runs; this writes whatever is still new
  // (bounded) so a process ended here never makes the next start compile again. Nothing to do when
  // the renderer is already gone (its destructor saved).
  if (!g_dying.load()) ::gx::cache_store::flush_all("exit", std::chrono::milliseconds(1500));
  log_flush();
  if (!g_dying.load() && user_data::has_agent_temp_dir()) {
    close_log_file();
    user_data::remove_agent_temp_dir();
  }
  std::fflush(nullptr);
  TerminateProcess(GetCurrentProcess(), (UINT)code);
  std::abort();   // not reached
}

static void (*g_die_hook)(const char*) = nullptr;
void set_die_hook(void (*hook)(const char*)) { g_die_hook = hook; }
bool g_no_dialogs = false;   // constant-initialised: main.cpp sets it from an initialiser that runs first

[[noreturn]] void die(const char* fmt, ...) {
  ::gx::cache_store::freeze();
  g_dying.store(true);
  log_flush();
  va_list ap; va_start(ap, fmt);
  std::fprintf(stderr, "\nFATAL: ");
  std::vfprintf(stderr, fmt, ap);
  std::fprintf(stderr, "\n");
  va_end(ap);
  if (g_log_file) {
    va_list ap2; va_start(ap2, fmt);
    std::fprintf(g_log_file, "\nFATAL: ");
    std::vfprintf(g_log_file, fmt, ap2);
    std::fprintf(g_log_file, "\n");
    va_end(ap2);
    std::fflush(g_log_file);
  }
  std::fflush(stderr);
  std::fflush(stdout);
  // MELEE_TEST_RAM_DUMP=<file> (tests): the guest memory as it was when the game stopped, so a stop
  // inside a mod's own code can be read afterwards (the code a mod writes at run time is in no file).
  if (const char* path = host::test_env::getenv("MELEE_TEST_RAM_DUMP"); path && *path && ram && ram_size) {
    if (FILE* f = std::fopen(path, "wb")) { std::fwrite(ram, 1, ram_size, f); std::fclose(f); }
  }
  if (void (*hook)(const char*) = g_die_hook) {
    g_die_hook = nullptr;   // once, even if the hook itself fails
    char message[512];
    va_list ap3; va_start(ap3, fmt);
    std::vsnprintf(message, sizeof message, fmt, ap3);
    va_end(ap3);
    hook(message);
  }
  // Not std::exit: a crash in a library's unload code would replace the report just written.
  end_process(kDieExit);
}

static std::atomic<bool> g_replay_viewing{false};
void set_replay_viewing(bool on) { g_replay_viewing.store(on); }
// The player closed the window. If the game is stuck and never gets to its own exit, the process stayed
// in the background holding the controllers and the adapter (a frozen replay: the adapter read "in use
// by another program" until Task Manager ended it). A closed window ends the process within
// kStuckExitSeconds whatever the game thread is doing, through end_process (files still being written
// and the shader caches are saved first). A normal exit marks process_ending first and is left alone.
constexpr int kStuckExitSeconds = 10;
void request_user_exit() {
  request_exit(g_replay_viewing.load() ? kViewerClosedExit : 0);
  static std::atomic<bool> armed{false};
  if (armed.exchange(true)) return;
  std::thread([] {
    std::this_thread::sleep_for(std::chrono::seconds(kStuckExitSeconds));
    if (process_ending()) return;
    log("exit: still running %d s after the window was closed (the game is stuck); ending the process so it "
        "lets go of the controllers", kStuckExitSeconds);
    end_process(g_exit_code.load());
  }).detach();
}
static void (*g_before_restart)() = nullptr;
void set_before_restart(void (*hook)()) { g_before_restart = hook; }
void request_restart() {
  // Start the replacement first and only then ask for a clean shutdown: if the launch fails there
  // is nothing to recover to, so the running game is left alone rather than closed into nothing.
  wchar_t exe[MAX_PATH];
  if (!GetModuleFileNameW(nullptr, exe, MAX_PATH)) { log("restart: cannot find this executable"); return; }
  std::wstring cmd = GetCommandLineW();
  // The replacement reads the shader and pipeline caches as it starts: write them first.
  ::gx::cache_store::flush_all("relaunch", std::chrono::milliseconds(3000));
  if (g_before_restart) g_before_restart();
  STARTUPINFOW si{}; si.cb = sizeof si; PROCESS_INFORMATION pi{};
  // The new process must not inherit the window or the adapter, so it waits for this one to go.
  if (!CreateProcessW(exe, cmd.data(), nullptr, nullptr, FALSE, 0, nullptr, nullptr, &si, &pi)) {
    log("restart: CreateProcess failed, error %lu", (unsigned long)GetLastError());
    return;
  }
  CloseHandle(pi.hThread); CloseHandle(pi.hProcess);
  log("restart: relaunched, shutting down this instance");
  request_exit(0);
}

bool restart_after_device_loss(const char* why, bool (*switch_backend)()) {
  // MELEE_DEVICE_LOST="<restarts>:<unix seconds of the last one>", passed to the new process.
  int restarts = 0;
  long long last = 0;
  if (const char* v = std::getenv("MELEE_DEVICE_LOST")) std::sscanf(v, "%d:%lld", &restarts, &last);
  const long long now = (long long)std::time(nullptr);
  if (now - last > 600) restarts = 0;   // a loss long after the last restart starts the count again
  if (restarts >= 2) { log("device lost again (%s) after %d restarts: reporting it", why, restarts); return false; }
  const bool switched = restarts >= 1 && switch_backend && switch_backend();
  wchar_t exe[MAX_PATH];
  if (!GetModuleFileNameW(nullptr, exe, MAX_PATH)) return false;
  char env[64];
  std::snprintf(env, sizeof env, "%d:%lld", restarts + 1, now);
  SetEnvironmentVariableA("MELEE_DEVICE_LOST", env);
  // Pass one bounded line to the new process, clearing any inherited reason.
  std::string reason = why ? why : "";
  if (reason.size() > 200) reason.resize(200);
  for (char& ch : reason) {
    if (ch == '\r' || ch == '\n') ch = ' ';
  }
  SetEnvironmentVariableA("MELEE_DEVICE_LOST_WHY",
                          reason.find_first_not_of(" \t") == std::string::npos ? nullptr : reason.c_str());
  std::wstring cmd = GetCommandLineW();
  if (g_before_restart) g_before_restart();
  STARTUPINFOW si{}; si.cb = sizeof si; PROCESS_INFORMATION pi{};
  if (!CreateProcessW(exe, cmd.data(), nullptr, nullptr, FALSE, 0, nullptr, nullptr, &si, &pi)) {
    log("device lost (%s): the game could not start again (error %lu)", why, (unsigned long)GetLastError());
    return false;
  }
  CloseHandle(pi.hThread); CloseHandle(pi.hProcess);
  log("device lost (%s): the game starts again (restart %d%s, new process %lu)", why, restarts + 1,
      switched ? ", on the other renderer" : "", (unsigned long)pi.dwProcessId);
  end_process(0);
}

// MELEE_DEVICE_LOST_NOTICE: what the process that lost the device lowered, for the new one to say.
void set_device_loss_notice(const std::string& text) {
  std::string line = text.substr(0, 400);
  for (char& ch : line) {
    if (ch == '\r' || ch == '\n') ch = ' ';
  }
  SetEnvironmentVariableA("MELEE_DEVICE_LOST_NOTICE", line.empty() ? nullptr : line.c_str());
}
std::string take_device_loss_notice() {
  const char* v = std::getenv("MELEE_DEVICE_LOST_NOTICE");
  std::string text = v ? std::string(v, std::min<size_t>(std::strcspn(v, "\r\n"), 400)) : std::string();
  SetEnvironmentVariableA("MELEE_DEVICE_LOST_NOTICE", nullptr);   // a later restart does not repeat it
  return text;
}

// Splits a Windows command line the way the C runtime does: spaces outside quotes separate, 2n
// backslashes before a quote are n backslashes and a quote that toggles, 2n+1 are n and a literal quote.
static std::vector<std::wstring> split_command_line(const std::wstring& line) {
  std::vector<std::wstring> out;
  size_t i = 0;
  while (i < line.size()) {
    while (i < line.size() && (line[i] == L' ' || line[i] == L'\t')) ++i;
    if (i >= line.size()) break;
    std::wstring arg;
    bool quoted = false;
    while (i < line.size() && (quoted || (line[i] != L' ' && line[i] != L'\t'))) {
      size_t slashes = 0;
      while (i < line.size() && line[i] == L'\\') { ++slashes; ++i; }
      if (i < line.size() && line[i] == L'"') {
        arg.append(slashes / 2, L'\\');
        if (slashes % 2) arg += L'"'; else quoted = !quoted;
        ++i;
      } else {
        arg.append(slashes, L'\\');
        if (i < line.size() && (quoted || (line[i] != L' ' && line[i] != L'\t'))) arg += line[i++];
      }
    }
    out.push_back(arg);
  }
  return out;
}
static std::wstring quote_argument(const std::wstring& arg) {
  std::wstring out = L"\"";
  size_t slashes = 0;
  for (const wchar_t ch : arg) {
    if (ch == L'\\') { ++slashes; continue; }
    if (ch == L'"') { out.append(slashes * 2 + 1, L'\\'); out += L'"'; }
    else { out.append(slashes, L'\\'); out += ch; }
    slashes = 0;
  }
  out.append(slashes * 2, L'\\');
  return out + L"\"";
}

static std::wstring quote_utf8_argument(const std::string& arg) {
  const int size = static_cast<int>(arg.size());
  const int length = MultiByteToWideChar(CP_UTF8, 0, arg.data(), size, nullptr, 0);
  std::wstring wide(length, L'\0');
  if (length) MultiByteToWideChar(CP_UTF8, 0, arg.data(), size, wide.data(), length);
  return quote_argument(wide);
}

void open_settings_window(const std::string& settings_path) {
  const bool test = test_env::automated && (test_env::getenv("MELEE_TEST_SETTINGS_SHOT") ||
                                           test_env::getenv("MELEE_TEST_SETTINGS_INPUT"));
  if (test_env::automated && !test) return;
  const auto& user_dir = gx::settings_runtime::user_dir_argument();
  if (test_env::agent_copy() && user_dir.empty()) return;

  // An open window shows this game from now on.
  if (activate_settings_window(settings_path, GetCurrentProcessId())) return;
  static HANDLE child = nullptr;
  if (child) {
    if (WaitForSingleObject(child, 0) == WAIT_TIMEOUT) return;
    CloseHandle(child);
    child = nullptr;
  }
  wchar_t exe[MAX_PATH]{};
  if (!GetModuleFileNameW(nullptr, exe, MAX_PATH)) return;
  auto command = quote_argument(exe) + L" --settings-window --settings-path " + quote_utf8_argument(settings_path) +
      L" --settings-game-parent " + std::to_wstring(GetCurrentProcessId());
  if (!user_dir.empty()) command += L" --user-dir " + quote_utf8_argument(user_dir);
  const auto& disc = options.iso;
  if (!disc.empty()) command += L" --iso " + quote_utf8_argument(disc);
  // So Month folders shows this game's default while nothing is saved.
  if (options.replay_month_folders_launch) command += L" --replay-month-folders";
  if (test) command += L" --hidden --no-dialogs --load-settings";
  STARTUPINFOW startup{};
  startup.cb = sizeof startup;
  PROCESS_INFORMATION process{};
  if (!CreateProcessW(exe, command.data(), nullptr, nullptr, FALSE, 0, nullptr, nullptr, &startup, &process)) {
    log("settings: could not open the settings window (%lu)", (unsigned long)GetLastError());
    return;
  }
  CloseHandle(process.hThread);
  child = process.hProcess;
  log("settings: opened the settings window from the game");
}

void check_automatic_exit() {
#ifndef NUCLEUS_PUBLIC_BUILD
  // A paced fixture signals both clients once their final evidence is ready. Use the normal
  // exit path so shutdown still writes replays and the final netplay result.
  static const char* finish = test_env::agent_copy() ? test_env::automated_getenv("MELEE_TEST_FINISH_FILE") : nullptr;
  if (finish && *finish && retrace_count() % 8 == 0 && !exit_requested()) {
    std::error_code error;
    if (std::filesystem::is_regular_file(finish, error)) {
      log("test: fixture requested shutdown at retrace %u", retrace_count());
      request_exit(0);
    }
  }
#endif
  // --lobby-direct exits after one match (0), or if a match never started (2).
  const auto& cfg = slippi::online::config();
  if (cfg.lobby_code.empty()) return;
  static auto last = std::chrono::steady_clock::time_point{};
  const auto now = std::chrono::steady_clock::now();
  if (now - last < std::chrono::seconds(1)) return;
  last = now;
  const bool in_match = slippi::online::is_online_match() && !slippi::online::in_online_menus();
  static const auto started = now;
  static bool played = false;
  if (in_match) played = true;
  if ((game_image && played && !in_match) || (!played && now - started > std::chrono::seconds(90))) request_exit(played ? 0 : 2);
}

}  // namespace host
